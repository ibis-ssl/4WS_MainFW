/* 非実行スロットだけを書き換え、全体の照合後に仮起動を指定する。 */
#include "boot_update.h"
#include "boot_image.h"
#include "boot_flash.h"
#include "boot_crc32c.h"
#include <string.h>
#define UPDATE_CHUNK_SIZE 896U
static uint32_t image_size, image_crc, received, generation;
static boot_slot_t target_slot;
static bool begun;
static uint16_t load_u16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8U); }
static uint32_t load_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}
static bool vector_is_valid(uint32_t base, uint32_t size) {
    const uint32_t stack = *(const uint32_t *)base, reset = *(const uint32_t *)(base + 4U),
                   handler = reset & ~UINT32_C(1);
    const bool stack_ok = ((stack >= BOOT_SRAM1_BASE && stack <= BOOT_SRAM1_END) ||
                           (stack >= BOOT_CCMRAM_BASE && stack <= BOOT_CCMRAM_END)) &&
                          (stack & 7U) == 0U;
    return stack_ok && (reset & 1U) != 0U && handler >= base && handler < base + size;
}

boot_result_t boot_update_handle(uint8_t type, const uint8_t *payload, uint16_t length) {
    boot_image_metadata_t metadata;
    const uint32_t base = boot_slot_base(target_slot);
    if (type == MSG_INFO) {
        const bool a = boot_slot_is_valid(BOOT_SLOT_A, true, NULL),
                   b = boot_slot_is_valid(BOOT_SLOT_B, true, NULL);
        return (boot_result_t){STATUS_OK, (uint8_t)target_slot, 0U,
                               (uint8_t)((a ? 1U : 0U) | (b ? 2U : 0U)), generation};
    }
    if (type == MSG_BEGIN) {
        if (length != 12U || payload[0] != (uint8_t)target_slot) {
            return (boot_result_t){STATUS_RANGE, (uint8_t)target_slot, 0U, 0U, received};
        }
        image_size = load_u32(&payload[4]);
        image_crc = load_u32(&payload[8]);
        received = 0U;
        begun = false;
        if (image_size < 8U || image_size > BOOT_SLOT_A_SIZE) {
            return (boot_result_t){STATUS_RANGE, (uint8_t)target_slot, 0U, 0U, 0U};
        }
        if (!boot_flash_erase_page(boot_slot_metadata_base(target_slot))) {
            return (boot_result_t){STATUS_FLASH, (uint8_t)target_slot, 0U, 0U, 0U};
        }
        for (uint32_t offset = 0U; offset < image_size; offset += BOOT_FLASH_PAGE_SIZE)
            if (!boot_flash_erase_page(base + offset)) {
                return (boot_result_t){STATUS_FLASH, (uint8_t)target_slot, 0U, 0U, offset};
            }
        begun = true;
        return (boot_result_t){STATUS_OK, (uint8_t)target_slot, BOOT_IMAGE_STATE_RECEIVING, 0U, 0U};
    }
    if (type == MSG_CHUNK) {
        if (length < 10U || !begun) {
            return (boot_result_t){STATUS_STATE, (uint8_t)target_slot, 0U, 0U, received};
        }
        const uint32_t offset = load_u32(payload), chunk_crc = load_u32(&payload[4]);
        const uint16_t chunk_length = load_u16(&payload[8]);
        if (offset != received) {
            return (boot_result_t){STATUS_SEQUENCE, (uint8_t)target_slot, 0U, 0U, received};
        }
        if (chunk_length == 0U || chunk_length > UPDATE_CHUNK_SIZE || length != 10U + chunk_length ||
            offset + chunk_length > image_size) {
            return (boot_result_t){STATUS_RANGE, (uint8_t)target_slot, 0U, 0U, received};
        }
        if (boot_crc32c(&payload[10], chunk_length) != chunk_crc) {
            return (boot_result_t){STATUS_CRC, (uint8_t)target_slot, 0U, 0U, received};
        }
        if (!boot_flash_program(base + offset, &payload[10], chunk_length)) {
            return (boot_result_t){STATUS_FLASH, (uint8_t)target_slot, 0U, 0U, received};
        }
        received += chunk_length;
        return (boot_result_t){STATUS_OK, (uint8_t)target_slot, BOOT_IMAGE_STATE_RECEIVING, 0U,
                               received};
    }
    if (type == MSG_FINALIZE) {
        if (!begun || received != image_size) {
            return (boot_result_t){STATUS_SEQUENCE, (uint8_t)target_slot, 0U, 0U, received};
        }
        if (image_size < 0x408U || memcmp((const void *)(base + 0x400U), "ATLASJ13", 8U) ||
            !vector_is_valid(base, image_size) ||
            boot_crc32c((const void *)base, image_size) != image_crc) {
            return (boot_result_t){STATUS_CRC, (uint8_t)target_slot, 0U, 0U, received};
        }
        metadata = (boot_image_metadata_t){BOOT_IMAGE_METADATA_MAGIC,
                                           BOOT_IMAGE_METADATA_FORMAT,
                                           sizeof(metadata),
                                           generation,
                                           BOOT_IMAGE_STATE_PENDING,
                                           (uint32_t)target_slot,
                                           base,
                                           image_size,
                                           image_crc,
                                           0U};
        metadata.record_crc32c = boot_crc32c(&metadata, offsetof(boot_image_metadata_t, record_crc32c));
        begun = false;
        if (!boot_metadata_write(target_slot, &metadata) ||
            !boot_control_write(target_slot, generation, 0U)) {
            return (boot_result_t){STATUS_FLASH, (uint8_t)target_slot, 0U, 0U, received};
        }
        return (boot_result_t){STATUS_OK, (uint8_t)target_slot, BOOT_IMAGE_STATE_PENDING, 0U, received};
    }
    if (type == MSG_REBOOT)
        return (boot_result_t){STATUS_OK, (uint8_t)target_slot, BOOT_IMAGE_STATE_PENDING, 0U, received};
    return (boot_result_t){STATUS_FRAME, (uint8_t)target_slot, 0U, 0U, 0U};
}

void boot_update_init(boot_slot_t running_slot) {
    target_slot = running_slot == BOOT_SLOT_A ? BOOT_SLOT_B : BOOT_SLOT_A;
    boot_image_metadata_t a = {0}, b = {0};
    const bool va = boot_slot_is_valid(BOOT_SLOT_A, true, &a),
               vb = boot_slot_is_valid(BOOT_SLOT_B, true, &b);
    generation = (va ? a.generation : 0U);
    if (vb && b.generation >= generation)
        generation = b.generation;
    generation++;
}

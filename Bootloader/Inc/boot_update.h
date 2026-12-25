/* UARTとSPIで非実行スロットの消去、書込み、照合を共有する。 */
#pragma once
#include "boot_config.h"
enum { MSG_INFO = 1, MSG_BEGIN, MSG_CHUNK, MSG_FINALIZE, MSG_REBOOT };
enum {
    STATUS_OK = 0,
    STATUS_FRAME,
    STATUS_RANGE,
    STATUS_SEQUENCE,
    STATUS_CRC,
    STATUS_FLASH,
    STATUS_STATE
};

typedef struct {
    uint8_t status, slot, state, flags;
    uint32_t value;
} boot_result_t;
void boot_update_init(boot_slot_t running_slot);
boot_result_t boot_update_handle(uint8_t type, const uint8_t *payload, uint16_t length);
void boot_spi_update(boot_slot_t running_slot) __attribute__((noreturn));

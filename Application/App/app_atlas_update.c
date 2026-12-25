/* J13とJ15の保守要求を検証し、停止中だけMainのA/B起動とCAN更新APIへ渡す。 */
#include "App/app_atlas_update.h"
#include "Device/buzzer.h"
#include "App/app_steer_update.h"
#include "App/app_power_update.h"
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "App/app_power_features.h"
#include "App/app_upper_input.h"
#include "Board/board_cm4_uart.h"
#include "boot_crc32c.h"
#include "atlas_spi.h"
#include "Board/board_spi_probe.h"
#include "boot_image.h"
#include "stm32g474xx.h"
#include <string.h>

__attribute__((section(".atlas_tag"),used)) const struct {
    char tag[8], marker[4];
    uint32_t build;
    char transport[4];
} atlas_tag = {"ATLASJ13", "BID1", ATLAS_BUILD, "AFW1"};
enum { MAIN = 0, POWER = 3 };
enum { INFO, BEGIN, DATA, COMMIT, ENTER, CONFIRM, VERSION, ABORT, RESTART, VERSION_QUERY, VERSION_READ, BEGIN_V2 };
typedef struct __attribute__((packed)) {
    char magic[4];
    uint8_t target, op;
    uint16_t sequence;
    uint8_t rejected, state, step, error;
    uint32_t size, staged, written, crc, build, checksum;
} reply_t;
_Static_assert(sizeof(reply_t) == 36, "J13 reply");
static reply_t reply;
static bool pending;

static uint32_t word(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void request_reset(uint32_t request)
{
    buzzer_stop();
    RCC->APB1ENR1 |= RCC_APB1ENR1_PWREN | RCC_APB1ENR1_RTCAPBEN;
    (void)RCC->APB1ENR1;
    PWR->CR1 |= PWR_CR1_DBP;
    while (!(PWR->CR1 & PWR_CR1_DBP)) {}
    TAMP->BKP1R = ATLAS_SLOT;
    TAMP->BKP0R = request;
    __DSB();
    NVIC_SystemReset();
}

/* 版照会は更新状態を上書きしない。一度に一対象だけを保持する。 */
static uint8_t selected = UINT8_MAX;
static uint32_t selected_slot;

static uint32_t checked_bytes, slot_crc;
static uint8_t slot_state;

/* Flash全体の照合中もCANの受信と電源の維持を続ける。 */
static void check_slot(uint32_t slot)
{
    const boot_image_metadata_t *m = (const void *)(slot ? BOOT_METADATA_SLOT_B_BASE : BOOT_METADATA_SLOT_A_BASE);
    const uint32_t base = slot ? BOOT_SLOT_B_BASE : BOOT_SLOT_A_BASE;
    const uint8_t *app = (const void *)base;
    if (m->magic == UINT32_MAX) { slot_state = 0; return; }
    slot_state = 4;
    if (m->magic != BOOT_IMAGE_METADATA_MAGIC || m->format_version != BOOT_IMAGE_METADATA_FORMAT ||
        m->record_size != sizeof(*m) || m->slot != slot || m->image_base != base ||
        (m->state != BOOT_IMAGE_STATE_CONFIRMED && m->state != BOOT_IMAGE_STATE_PENDING) ||
        m->image_size < 0x408U || m->image_size > BOOT_SLOT_A_SIZE ||
        boot_crc32c(m, offsetof(boot_image_metadata_t,record_crc32c)) != m->record_crc32c ||
        memcmp(app+0x400,"ATLASJ13",8)) return;
    uint32_t end = checked_bytes + 1024U;
    if (end > m->image_size) end = m->image_size;
    while (checked_bytes < end) {
        slot_crc ^= app[checked_bytes++];
        for (unsigned bit=0; bit<8; ++bit)
            slot_crc = (slot_crc >> 1) ^ ((0U - (slot_crc & 1U)) & 0x82F63B78U);
    }
    if (checked_bytes < m->image_size) slot_state = 2;
    else if (~slot_crc == m->image_crc32c) slot_state = 3;
}

static bool version(uint8_t target, uint8_t op, uint32_t slot, uint32_t now)
{
    if (slot > (target == MAIN ? 1U : 0U) || app_steer_update_locked() || app_power_update_locked()) return false;
    if (op == VERSION_QUERY) {
        selected = UINT8_MAX;
        if (target == MAIN) {
            slot_state = 2;
            slot_crc = UINT32_MAX;
            checked_bytes = 0;
        }
        if (target == POWER && !app_power_version_request()) return false;
        if (target == 1 || target == 2) app_steer_version_request(target-1, now);
        selected = target;
        selected_slot = slot;
    }
    if (target != selected || slot != selected_slot) return true;
    if (target == MAIN) {
        reply.state = slot_state;
        if (slot_state == 3) {
            const boot_image_metadata_t *m = (const void *)(slot ? BOOT_METADATA_SLOT_B_BASE : BOOT_METADATA_SLOT_A_BASE);
            const uint8_t *app = (const void *)(slot ? BOOT_SLOT_B_BASE : BOOT_SLOT_A_BASE);
            reply.size = m->image_size;
            reply.crc = m->image_crc32c;
            if (m->image_size >= 0x410U && !memcmp(app+0x408,"BID1",4)) reply.build = word(app+0x40c);
        }
    } else if (target == POWER) {
        uint32_t build,crc;
        reply.state = 2;
        if (app_power_version_read(&build,&crc)) {
            reply.state = 3;
            reply.build = build;
            reply.crc = crc;
        }
    } else {
        steer_version_t v = app_steer_version_read();
        reply.state = v.valid ? 3 : 2;
        if (v.valid) {
            reply.build = v.build;
            reply.crc = v.crc;
            reply.size = v.size;
            reply.step = v.ofw;
        }
    }
    return true;
}

static bool dispatch(const uint8_t *p, uint32_t now, bool spi)
{
    uint8_t target = p[5], op = p[6], n = p[9];
    uint32_t at = word(p + 10);
    const uint8_t *data = p + 14;
    if (target > POWER || n > 48 || ((op == BEGIN || op == BEGIN_V2) ? n != 8 : op == DATA ? !n : n != 0)) return false;
    if (op == INFO) return true;
    if (op == VERSION && target == POWER) return app_power_version_request();
    if (op == BEGIN || op == BEGIN_V2 || op == VERSION_QUERY || op == VERSION_READ || target == MAIN) {
        if (app_upper_input_read(now).source != UPPER_NONE || !app_motor_debug_idle() ||
            !app_power_features_bench_idle() || app_board_reset_status() == BOARD_RESET_PENDING) return false;
    }
    if (op == VERSION_QUERY || op == VERSION_READ) return version(target,op,at,now);
    if (op == BEGIN || op == BEGIN_V2) selected = UINT8_MAX;
    if (target == MAIN) {
        const boot_image_metadata_t *m = (const void *)(ATLAS_SLOT ? BOOT_METADATA_SLOT_B_BASE : BOOT_METADATA_SLOT_A_BASE);
        if (app_steer_update_locked() || app_power_update_locked() || at != m->image_crc32c) return false;
        if (op == ENTER && m->state == BOOT_IMAGE_STATE_CONFIRMED) request_reset(spi ? BOOT_REQUEST_SPI : BOOT_REQUEST_UPDATE);
        if (op == RESTART) request_reset(0U);
        if (op == CONFIRM && app_board_reset_status() == BOARD_RESET_READY &&
            m->state == BOOT_IMAGE_STATE_PENDING) request_reset(BOOT_REQUEST_CONFIRM);
        return false;
    }
    if (target == POWER) {
        switch (op) {
        case BEGIN: return app_power_update_begin(at, word(data), word(data+4), now);
        case DATA: return app_power_update_stage(at, data, n, now);
        case COMMIT: return app_power_update_commit(now);
        case ABORT: return app_power_update_abort();
        default: return false;
        }
    }
    if (op == BEGIN_V2) return app_steer_update_ofw(target-1U, at, word(data), word(data+4), now);
    if (op == BEGIN) return app_steer_update_begin(target-1U, at, word(data), now);
    if (app_steer_update_status().board != target-1U) return false;
    switch (op) {
    case DATA: return app_steer_update_stage(at, data, n, now);
    case COMMIT: return app_steer_update_commit(now);
    case ABORT: return app_steer_update_abort();
    default: return false;
    }
}

static bool process(const uint8_t *p, uint32_t now, bool spi)
{
    reply = (reply_t){.magic="ATU1", .target=p[5], .op=p[6], .sequence=p[7] | (p[8]<<8)};
    reply.rejected = !dispatch(p,now,spi);
    if (p[6] == VERSION_QUERY || p[6] == VERSION_READ) {
        /* version() が応答欄を設定済み。 */
    } else if (p[5] == MAIN) {
        const boot_image_metadata_t *m = (const void *)(ATLAS_SLOT ? BOOT_METADATA_SLOT_B_BASE : BOOT_METADATA_SLOT_A_BASE);
        reply.state=m->state; reply.step=ATLAS_SLOT; reply.error=app_board_reset_status();
        reply.size=m->image_size; reply.crc=m->image_crc32c; reply.build=m->generation;
    } else if (p[5] == POWER) {
        power_update_status_t s=app_power_update_status();
        reply.state=s.state; reply.step=s.step; reply.error=s.error;
        reply.size=s.size; reply.staged=s.staged; reply.written=s.written; reply.crc=s.crc; reply.build=s.build;
        uint32_t build, crc;
        if (s.state == POWER_UP_IDLE && app_power_version_read(&build,&crc)) {
            reply.build=build; reply.crc=crc;
        }
    } else {
        steer_update_status_t s=app_steer_update_status();
        if (s.board+1U == p[5]) {
            reply.state=s.state; reply.step=s.step; reply.error=s.error;
            reply.size=s.size; reply.staged=s.staged; reply.written=s.written; reply.crc=s.image_crc; reply.build=s.build;
        }
    }
    reply.checksum=boot_crc32c(&reply,32);
    pending=!spi;
    return !reply.rejected;
}

bool app_atlas_request(const uint8_t *p, uint32_t now)
{
    if (pending || memcmp(p+1,"FWUP",4) || memcmp(p+62,"ATJ13",5) ||
        boot_crc32c(p,67) != word(p+67)) return false;
    return process(p,now,false);
}

bool app_atlas_spi(uint32_t now)
{
    static atlas_spi_t q, response;
    static uint32_t previous;
    if (pending || !board_spi_fw_read(&q) || !atlas_valid(&q) ||
        q.length > 48 || q.target > POWER || q.op > BEGIN_V2) return false;
    if (response.length && previous == q.crc && response.seq == q.seq) {
        board_spi_fw_reply(&response);
        return false;
    }
    uint8_t p[62] = {0};
    p[5] = q.target;
    p[6] = q.op;
    memcpy(p+7,&q.seq,2);
    p[9] = q.length;
    memcpy(p+10,&q.arg,4);
    memcpy(p+14,q.data,q.length);
    bool accepted = process(p,now,true);
    atlas_response(&response,&q,reply.rejected,&reply,sizeof(reply));
    previous = q.crc;
    board_spi_fw_reply(&response);
    return accepted;
}

bool app_atlas_reply(void)
{
    if (selected == MAIN && slot_state == 2) check_slot(selected_slot);
    if (!pending) return false;
    if (board_cm4_uart_write((const uint8_t *)&reply,sizeof(reply))) pending=false;
    return true;
}

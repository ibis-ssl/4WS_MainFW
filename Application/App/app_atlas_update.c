/* J13の保守要求を検証し、停止中だけMainのA/B起動とCAN更新APIへ渡す。 */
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
#include "boot_image.h"
#include "stm32g474xx.h"
#include <string.h>

__attribute__((section(".atlas_tag"),used)) const char atlas_tag[8] = "ATLASJ13";
enum { MAIN = 0, POWER = 3 };
enum { INFO, BEGIN, DATA, COMMIT, ENTER, CONFIRM, VERSION, ABORT, RESTART };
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

static bool dispatch(const uint8_t *p, uint32_t now)
{
    uint8_t target = p[5], op = p[6], n = p[9];
    uint32_t at = word(p + 10);
    const uint8_t *data = p + 14;
    if (target > POWER || n > 48 || (op == BEGIN ? n != 8 : op == DATA ? !n : n != 0)) return false;
    if (op == INFO) return true;
    if (op == VERSION && target == POWER) return app_power_version_request();
    if (op == BEGIN || target == MAIN) {
        if (app_upper_input_read(now).source != UPPER_NONE || !app_motor_debug_idle() ||
            !app_power_features_bench_idle() || app_board_reset_status() == BOARD_RESET_PENDING) return false;
    }
    if (target == MAIN) {
        const boot_image_metadata_t *m = (const void *)(ATLAS_SLOT ? BOOT_METADATA_SLOT_B_BASE : BOOT_METADATA_SLOT_A_BASE);
        if (app_steer_update_locked() || app_power_update_locked() || at != m->image_crc32c) return false;
        if (op == ENTER && m->state == BOOT_IMAGE_STATE_CONFIRMED) request_reset(BOOT_REQUEST_UPDATE);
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
    if (op == BEGIN) return app_steer_update_begin(target-1U, at, word(data), now);
    if (app_steer_update_status().board != target-1U) return false;
    switch (op) {
    case DATA: return app_steer_update_stage(at, data, n, now);
    case COMMIT: return app_steer_update_commit(now);
    case ABORT: return app_steer_update_abort();
    default: return false;
    }
}

void app_atlas_request(const uint8_t *p, uint32_t now)
{
    if (pending || memcmp(p+1,"FWUP",4) || memcmp(p+62,"ATJ13",5) ||
        boot_crc32c(p,67) != word(p+67)) return;
    reply = (reply_t){.magic="ATU1", .target=p[5], .op=p[6], .sequence=p[7] | (p[8]<<8)};
    reply.rejected = !dispatch(p,now);
    if (p[5] == MAIN) {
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
            reply.size=s.size; reply.staged=s.staged; reply.written=s.written; reply.crc=s.image_crc;
        }
    }
    reply.checksum=boot_crc32c(&reply,32);
    pending=true;
}

bool app_atlas_reply(void)
{
    if (!pending) return false;
    if (board_cm4_uart_write((const uint8_t *)&reply,sizeof(reply))) pending=false;
    return true;
}

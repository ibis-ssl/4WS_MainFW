/* J15の保守転送とCAN1のAtlas Sub（ノード4）の間で要求を1件ずつ中継する。 */
#include "App/app_sub_update.h"
#ifdef ATLAS_SPI
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "App/app_power_features.h"
#include "App/app_power_update.h"
#include "App/app_steer_update.h"
#include "App/app_upper_input.h"
#include "Board/board_spi_probe.h"
#include <string.h>

enum { QUERY = 0x611, CONTROL = 0x610, ENTER = 0x600, ID_REPLY = 0x664, ACK = 0x654 };
enum { OK, BUSY, DENIED, TX_FULL, TIMEOUT };
static uint8_t request[SPI_SUB];
static uint32_t started;
static uint16_t waiting, sending;
static uint32_t sent_at;
static unsigned attempts;
static bool locked, identified, boot, dirty;

bool app_sub_update_locked(void) { return locked; }

static uint32_t checksum(const uint8_t *p)
{
    uint32_t crc = UINT32_MAX;
    for (unsigned n = 0; n < SPI_SUB - 4; ++n) {
        crc ^= p[n];
        for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((0U - (crc & 1U)) & 0x82f63b78U);
    }
    return ~crc;
}

static void finish(uint8_t status, const uint8_t *data)
{
    uint8_t reply[SPI_SUB] = {'S','U','B','R'};
    memcpy(reply + 4, request + 4, 6);
    if (data) memcpy(reply + 10, data, 8);
    reply[18] = status;
    uint32_t sum = checksum(reply);
    memcpy(reply + 28, &sum, 4);
    board_spi_sub_reply(reply);
    waiting = sending = 0;
}

void app_sub_update_accept(const board_can_frame_t *f)
{
    if (!waiting || f->id != waiting || f->length != 8) return;
    const uint8_t *p = f->data;
    if (waiting == ACK) {
        if (p[0] != (request[10] | 128U) || p[2] != 4 || p[3] != request[12]) return;
    } else if (request[11]) {
        if (memcmp(p, "ASB1APP1", 8) && memcmp(p, "ASB1BOOT", 8)) return;
        identified = true;
        boot = !memcmp(p, "ASB1BOOT", 8);
        if (!boot) dirty = false;
    }
    finish(OK, p);
}

void app_sub_update_process(uint32_t now)
{
    /* CAN1は自動再送なし。調停で負けた場合は同じフレームを再投入する。
     * データはSubがトークンと位置で重複排除する。制御要求の再試行は上位で行う。 */
    if (sending) {
        bool data = sending >= 0x480 && sending <= 0x4ff;
        if (board_can_tracked_sent(BOARD_CAN_1)) {
            sending = 0;
            if (!waiting) finish(OK, NULL);
        } else if (now - started >= 100U) {
            if (!waiting) finish(TX_FULL, NULL);
            sending = 0;
        } else if (now - sent_at >= 1U + (attempts % 3U) &&
                   (board_can_tracked_unsent(BOARD_CAN_1) || (data && now - sent_at >= 8U))) {
            if (board_can_send_tracked(BOARD_CAN_1, sending, request + 10)) {
                sent_at = now;
                ++attempts;
            }
        }
        if (sending) return;
    }
    if (waiting && now - started >= (request[10] == 2 ? 1800U : 250U)) finish(TIMEOUT, NULL);
    /* 消去を要求した後は、アプリ復帰を確認するまで通信断でも駆動禁止を維持する。 */
    if (locked && !dirty && now - started >= 3000U) locked = identified = boot = false;
    if (waiting || !board_spi_sub_read(request)) return;
    uint32_t sum;
    memcpy(&sum, request + 28, 4);
    if (sum != checksum(request)) return;
    uint16_t id = request[8] | ((uint16_t)request[9] << 8);
    const uint8_t *p = request + 10;
    if (!id) {
        if (dirty) { finish(DENIED, NULL); return; }
        locked = identified = boot = false;
        finish(OK, NULL);
        return;
    }
    bool identify = id == QUERY && !memcmp(p, "\004ASB?\0\0\0", 8);
    bool data = id >= 0x480 && id <= 0x4ff;
    if (!identify && !(identified && (
        (id == QUERY && !memcmp(p, "\004\0\0\0\0\0\0\0", 8)) ||
        (id == ENTER && !boot && !memcmp(p, "OFWUP\004\0\0", 8)) ||
        (boot && ((data && dirty) || (id == CONTROL && p[1] == 4 && p[0] >= 1 && p[0] <= 7)))))) {
        finish(DENIED, NULL);
        return;
    }
    if (!locked && (app_steer_update_locked() || app_power_update_locked() ||
        app_board_reset_status() == BOARD_RESET_PENDING || !app_motor_debug_idle() ||
        !app_power_features_bench_idle() || app_upper_input_read(now).source != UPPER_NONE)) {
        finish(BUSY, NULL);
        return;
    }
    if (!board_can_send_tracked(BOARD_CAN_1, id, p)) { finish(TX_FULL, NULL); return; }
    started = sent_at = now;
    sending = id;
    attempts = 0;
    locked = true;
    if (identify || id == ENTER) identified = false;
    if (id == CONTROL && p[0] == 2) dirty = true;
    if (id == QUERY) waiting = ID_REPLY;
    else if (id == CONTROL) waiting = ACK;
}
#endif

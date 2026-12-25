/* 主要な周期IDは最新1件、共通エラーは直近4件だけを保持する。main専用。 */
#include "App/app_oled_rx.h"
#include "App/app_oled_pages.h"
#include <string.h>

const oled_node_t oled_nodes[RX_COUNT] = {
    [G0_RX] = {0x201, 0}, [G1_RX] = {0x202, 0}, [G2_RX] = {0x203, 1}, [G3_RX] = {0x204, 1},  [STR0] = {0x230, 0},
    [STR1] = {0x232, 1},  [CAL0] = {0x510, 0},  [CAL1] = {0x512, 1},  [TMP0] = {0x290, 0},   [TMP1] = {0x292, 1},
    [BAT] = {0x215, 1},   [CAP] = {0x216, 1},   [IBAT] = {0x234, 1},  [FET] = {0x224, 1},    [FLAGS] = {0x244, 1},
    [DRIB] = {0x204, 0},  [BALL1] = {0x240, 0}, [BALL2] = {0x240, 1}, [OPTICAL] = {0x241, 1},
    [SUB_VOLT] = {0x214, 0}};
static oled_rx_t latest[RX_COUNT];
const oled_rx_t *const oled_rx = latest;
static oled_fault_t faults[4];
static unsigned fault_count, next_fault;
static uint32_t started, prior[BOARD_CAN_COUNT];
uint32_t oled_bus_hz[BOARD_CAN_COUNT];

void app_oled_rx_init(uint32_t now)
{
    started = now;
    fault_count = next_fault = 0;
    memset(latest, 0, sizeof(latest));
    memset(prior, 0, sizeof(prior));
    memset(oled_bus_hz, 0, sizeof(oled_bus_hz));
}

void app_oled_pages_observe(board_can_bus_t bus, const board_can_frame_t *frame)
{
    if (frame->id == 0 && frame->length == 8) {
        oled_fault_t *f = &faults[next_fault];
        f->at = frame->received_ms;
        f->bus = bus;
        memcpy(f->data, frame->data, 8);
        next_fault = (next_fault + 1) % 4;
        if (fault_count < 4) {
            ++fault_count;
        }
        return;
    }
    if (!frame->length || frame->length > 8) {
        return;
    }
    for (unsigned i = 0; i < RX_COUNT; ++i) {
        if (oled_nodes[i].id != frame->id || oled_nodes[i].bus != bus) {
            continue;
        }
        oled_rx_t *r = &latest[i];
        r->at = frame->received_ms;
        r->dlc = frame->length;
        memcpy(r->data, frame->data, frame->length);
        ++r->count;
        return;
    }
}

const oled_fault_t *app_oled_fault(unsigned index)
{
    return index < fault_count ? &faults[(next_fault + 3 - index) % 4] : NULL;
}

void app_oled_rx_tick(uint32_t now)
{
    uint32_t elapsed = now - started;
    if (elapsed < 1000U) {
        return;
    }
    started = now;
    for (unsigned i = 0; i < RX_COUNT; ++i) {
        latest[i].hz = latest[i].count * 1000U / elapsed;
        latest[i].count = 0;
    }
    for (unsigned b = 0; b < BOARD_CAN_COUNT; ++b) {
        board_can_stats_t stats;
        if (board_can_get_stats((board_can_bus_t)b, &stats)) {
            oled_bus_hz[b] = (stats.rx_received - prior[b]) * 1000U / elapsed;
            prior[b] = stats.rx_received;
        }
    }
}

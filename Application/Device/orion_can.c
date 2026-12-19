/* 既知IDだけ固定長で保持し、旧機体のアクチュエーター指令は送信しない。 */
#include "Device/orion_can.h"
#include <stddef.h>
#include <string.h>
static const uint16_t ids[] = {0x000, 0x001, 0x200, 0x201, 0x202, 0x203, 0x204, 0x210, 0x211, 0x212,
                               0x213, 0x214, 0x215, 0x216, 0x220, 0x221, 0x222, 0x223, 0x224, 0x230,
                               0x231, 0x232, 0x233, 0x234, 0x240, 0x241, 0x500, 0x501, 0x502, 0x503};
/* 復号済みの全フィールドを60件分確保せず、検証済みの原文を保持する。 */
typedef struct {
    uint32_t received_ms, count;
    uint8_t data[8], length;
} stored_t;
static stored_t samples[BOARD_CAN_COUNT][sizeof(ids) / sizeof(ids[0])];
static uint32_t received[BOARD_CAN_COUNT];
static int slot(uint16_t id)
{
    for (unsigned int i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        if (ids[i] == id) {
            return (int)i;
        }
    }
    return -1;
}
bool orion_can_accept(board_can_bus_t bus, const board_can_frame_t *frame)
{
    if ((unsigned int)bus >= BOARD_CAN_COUNT || frame == NULL) {
        return false;
    }
    int index = slot(frame->id);
    orion_value_t value;
    if (index < 0 || !orion_telemetry_decode(frame->id, frame->data, frame->length, &value)) {
        return false;
    }
    stored_t *s = &samples[bus][index];
    memcpy(s->data, frame->data, frame->length);
    s->length = frame->length;
    s->received_ms = frame->received_ms;
    s->count++;
    received[bus]++;
    return true;
}
bool orion_can_read(board_can_bus_t bus, uint16_t id, uint32_t now, uint32_t max_age_ms, orion_can_sample_t *out)
{
    int index = slot(id);
    if ((unsigned int)bus >= BOARD_CAN_COUNT || index < 0 || out == NULL) {
        return false;
    }
    const stored_t *s = &samples[bus][index];
    *out = (orion_can_sample_t){.received_ms = s->received_ms, .count = s->count};
    out->received = s->length && orion_telemetry_decode(id, s->data, s->length, &out->value);
    out->fresh = out->received && (uint32_t)(now - out->received_ms) <= max_age_ms;
    return out->fresh;
}
uint32_t orion_can_received(board_can_bus_t bus)
{
    return (unsigned int)bus < BOARD_CAN_COUNT ? received[bus] : 0U;
}

bool orion_can_select(unsigned position, board_can_bus_t *bus, uint16_t *id, uint8_t *length)
{
    for (unsigned b = 0; b < BOARD_CAN_COUNT; ++b) {
        for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
            if (!samples[b][i].length || position-- != 0U) {
                continue;
            }
            *bus = (board_can_bus_t)b;
            *id = ids[i];
            *length = samples[b][i].length;
            return true;
        }
    }
    return false;
}

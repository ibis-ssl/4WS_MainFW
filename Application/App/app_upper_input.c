/* 上位指令の復号と入力元選択。駆動の許可条件は出力側で判定する。 */
#include "App/app_upper_input.h"
#include <string.h>
#include <math.h>

enum { FIELD_YAW = 4, STEER_INIT = 0x10, PAD_POLAR = 0x20, RATE_BUCKET_MS = 100, RATE_BUCKETS = 10 };
typedef struct {
    uint32_t at, count;
} rate_bucket_t;
typedef struct {
    bool seen, pickable;
    uint32_t at, accepted, rejected;
    int32_t pad_vx, pad_vy;
    uint8_t data[UPPER_PACKET_SIZE];
    rate_bucket_t rate[RATE_BUCKETS];
} input_t;
static input_t cm4, rtt;

void app_upper_input_init(void)
{
    cm4 = (input_t){0};
    rtt = (input_t){0};
}

static bool fresh(const input_t *input, uint32_t now)
{
    return input->seen && now - input->at < UPPER_SOURCE_TIMEOUT_MS;
}

static uint16_t be16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] << 8U) | data[1];
}

static bool rtt_speed_allowed(const uint8_t *data)
{
    if (data[23] == UPPER_RTT_MANUAL) {
        int32_t vx = (int32_t)be16(data + 24) - 32767;
        int32_t vy = (int32_t)be16(data + 26) - 32767;
        int32_t omega = (int32_t)be16(data + 28) - 32767;
        uint16_t limit = be16(data + 38);
        uint16_t accel = be16(data + 40);
        return vx >= -5000 && vx <= 5000 && vy >= -5000 && vy <= 5000 &&
            vx * vx + vy * vy <= 25000000 && omega >= -10000 && omega <= 10000 &&
            (limit == 0U || (limit >= UPPER_MANUAL_MIN_MM_S && limit <= UPPER_MANUAL_MAX_MM_S)) &&
            (accel == 0U || (accel >= UPPER_MANUAL_MIN_MM_S2 && accel <= UPPER_MANUAL_MAX_MM_S2)) &&
            (data[42] & 0xFEU) == 0U &&
            (data[30] & 0xFCU) == 0U && data[10] == 0U && data[11] == 0U &&
            be16(data + 8) != UINT16_MAX;
    }
    unsigned int wheels = data[23] == 5U ? 4U : 1U;
    int32_t min = wheels == 4U ? -5000 : 0;
    for (unsigned int i = 0; i < wheels; ++i) {
        int32_t speed = (int32_t)be16(data + 24U + 4U*i) - 32767;
        if (speed < min || speed > 5000) { return false; }
    }
    return true;
}

/* GUIの極座標入力は通常のAI指令と区別し、受信時に一度だけ直交変換する。 */
static bool accept_polar(input_t *input, const uint8_t *data, uint32_t now)
{
    if (data[23] == 5U) {
        if (data[44] && (data[44] != 1 || data[40] != 1 || be16(data+24) != 32767 || (data[22]&8U))) { return false; }
        if (be16(data + 28) != 0x4131U || data[40] > 3U || data[43] > 80U || be16(data + 41) > 500U) { return false; }
        for (unsigned i = 32; i < 40; i += 2) {
            if (be16(data+i) == 65535U) { return false; }
        }
    } else if (data[23] != 3U) { return false; }
    if ((data[22] & ~(PAD_POLAR | FIELD_YAW | 11U)) || data[1] > 200U) { return false; }
    if (data[22] & 8U) { input->pad_vx = input->pad_vy = 0; return true; }
    /* 充電は専用の許可値に限定し、通常AIの強度指定とは分ける。 */
    if ((data[11] && data[11] != 20U) ||
        (data[10] && (data[10] != 20U || memcmp(data + 50, "KCK1", 4) != 0)) ||
        ((data[22] & 2U) && !data[10])) return false;
    int32_t speed = (int32_t)be16(data + 24) - 32767;
    int32_t angle = (int32_t)be16(data + 26) - 32767;
    int32_t limit = (int32_t)be16(data + 14) - 32767;
    int32_t accel = (int32_t)be16(data + 12) - 32767;
    int32_t omega = (int32_t)be16(data + 16) - 32767;
    if (speed < 0 || speed > limit || limit < 10 || limit > 5000 || angle < -3142 || angle > 3142 ||
        accel < 100 || accel > 20000 || omega < 100 || omega > 10000 ||
        be16(data + 8) == UINT16_MAX) { return false; }
    if (fresh(input, now) && (input->data[22] & PAD_POLAR)) {
        unsigned int delta = (201U + data[1] - input->data[1]) % 201U;
        if (delta == 0U || delta > 100U) { return false; }
    }
    input->pad_vx = (int32_t)lroundf(speed * cosf(angle * 0.001f));
    input->pad_vy = (int32_t)lroundf(speed * sinf(angle * 0.001f));
    return true;
}

bool app_upper_input_accept(upper_source_t source, const uint8_t *data, size_t size, uint32_t now)
{
    if (source != UPPER_CM4 && source != UPPER_RTT) { return false; }
    input_t *input = source == UPPER_CM4 ? &cm4 : &rtt;
    if (!data || size != UPPER_PACKET_SIZE || data[0] != 0xFEU ||
        (data[23] != 3U && data[23] != 5U &&
         !(source == UPPER_RTT && data[23] == UPPER_RTT_MANUAL)) || (data[22] & 0xC0U) != 0U ||
        ((data[22] & FIELD_YAW) && !(data[22] & PAD_POLAR)) ||
        ((data[22] & PAD_POLAR) && (source != UPPER_CM4 || !accept_polar(input, data, now))) ||
        ((data[22] & STEER_INIT) && (source != UPPER_CM4 || data[23] != 3U ||
            (!(data[22] & 8U) && (data[22] != STEER_INIT || data[10] || data[11] ||
                be16(data + 24) != 32767U))))) {
        input->rejected++;
        return false;
    }
    /* 同じ校正フレームの再送で有効期限を延長しない。 */
    if ((data[22] & STEER_INIT) && !(data[22] & 8U) && input->seen &&
        input->data[22] == STEER_INIT && data[1] == input->data[1]) { return false; }
    if (data[23] == 5U && !(data[22] & PAD_POLAR)) {
        for (unsigned int i = 24; i < 40U; i += 2U) {
            if (be16(data + i) == UINT16_MAX) { input->rejected++; return false; }
        }
    }
    if (source == UPPER_RTT && !rtt_speed_allowed(data)) { input->rejected++; return false; }
    uint32_t start = now - now % RATE_BUCKET_MS;
    rate_bucket_t *bucket = &input->rate[(start / RATE_BUCKET_MS) % RATE_BUCKETS];
    if (bucket->at != start) { *bucket = (rate_bucket_t){.at = start}; }
    bucket->count++;
    input->at = now;
    input->accepted++;
    input->seen = true;
    memcpy(input->data, data, size);
    /* RTT引継ぎ前のCM4指令を再利用すると、意図しない再開につながる。 */
    if (source == UPPER_RTT) { cm4.pickable = false; }
    else { cm4.pickable = !fresh(&rtt, now); }
    return true;
}

static upper_link_t link_status(const input_t *input, uint32_t now)
{
    upper_link_t link = {.accepted = input->accepted, .rejected = input->rejected,
                         .age_ms = input->seen ? now - input->at : UINT32_MAX};
    uint32_t window = RATE_BUCKETS * RATE_BUCKET_MS;
    for (unsigned int i = 0; i < RATE_BUCKETS; ++i) {
        if (now - input->rate[i].at < window) { link.hz += input->rate[i].count; }
    }
    return link;
}

upper_input_t app_upper_input_read(uint32_t now)
{
    upper_input_t out = {.cm4 = link_status(&cm4, now), .rtt = link_status(&rtt, now)};
    const uint8_t *data;
    if (fresh(&rtt, now)) { out.source = UPPER_RTT; data = rtt.data; }
    else if (cm4.pickable && fresh(&cm4, now)) { out.source = UPPER_CM4; data = cm4.data; }
    else { return out; }
    out.mode = data[23];
    out.kick = data[10];
    out.dribble = data[11];
    out.stop = (data[22] & 8U) != 0U;
    out.steer_init = (data[22] & STEER_INIT) != 0U;
    out.pad_polar = (data[22] & PAD_POLAR) != 0U;
    out.pad_charge = out.pad_polar && !out.stop && memcmp(data + 50, "KCK1", 4) == 0;
    out.chip = (data[22] & 2U) != 0U;
    out.field_yaw = (data[22] & FIELD_YAW) != 0U;
    out.vision = (data[22] & 1U) != 0U;
    out.vision_x_mm = (int32_t)be16(data + 2) - 32767;
    out.vision_y_mm = (int32_t)be16(data + 4) - 32767;
    out.vision_yaw_raw = (int32_t)be16(data + 6) - 32767;
    out.vision_age_ms = be16(data + 20);
    out.latency_ms = be16(data + 18);
    out.heading_mrad = ((int32_t)be16(data + 8) - 32767) * 3142 / 32767;
    if (out.mode == 5U && !out.pad_polar) {
        for (unsigned int i = 0; i < 4U; ++i) {
            out.wheel_mm_s[i] = (int32_t)be16(data + 24 + 4U*i) - 32767;
            out.steer_mrad[i] = ((int32_t)be16(data + 26 + 4U*i) - 32767) * 31416 / 32767;
            out.drive |= (uint8_t)(out.wheel_mm_s[i] != 0);
        }
        out.steer = 1;
    } else if (out.mode == UPPER_RTT_MANUAL) {
        out.manual_vx_mm_s = (int32_t)be16(data + 24) - 32767;
        out.manual_vy_mm_s = (int32_t)be16(data + 26) - 32767;
        out.manual_omega_mrad_s = (int32_t)be16(data + 28) - 32767;
        out.manual_limit_mm_s = be16(data + 38);
        if (out.manual_limit_mm_s == 0U) { out.manual_limit_mm_s = UPPER_MANUAL_DEFAULT_MM_S; }
        out.manual_accel_mm_s2 = be16(data + 40);
        if (out.manual_accel_mm_s2 == 0U) { out.manual_accel_mm_s2 = UPPER_MANUAL_DEFAULT_MM_S2; }
        out.manual_no_ff = (data[42] & 1U) != 0U;
        out.manual_world = (data[30] & 1U) != 0U;
        out.manual_heading = (data[30] & 2U) != 0U;
        out.drive = out.manual_vx_mm_s != 0 || out.manual_vy_mm_s != 0 ||
                    out.manual_omega_mrad_s != 0 || out.manual_heading;
        out.steer = out.drive;
    } else {
        out.direction_mrad = (int32_t)be16(data + 26) - 32767;
        out.speed_mm_s = (int32_t)be16(data + 24) - 32767;
        out.drive = (uint8_t)(out.speed_mm_s != 0);
        if (out.pad_polar) {
            if (out.mode == 5U) {
                out.agility = data[30];
                out.yaw_priority = data[31];
                out.strategy = data[40];
                out.lead_ms = data[43];
                out.unwind = data[44];
                out.reverse_mm_s = be16(data + 41);
                for (unsigned i = 0; i < 4; ++i) {
                    out.steer_mrad[i] = (int32_t)be16(data + 32 + 2*i) - 32767;
                }
            }
            out.manual_vx_mm_s = cm4.pad_vx;
            out.manual_vy_mm_s = cm4.pad_vy;
            out.manual_limit_mm_s = (int32_t)be16(data + 14) - 32767;
            out.manual_accel_mm_s2 = (int32_t)be16(data + 12) - 32767;
            out.manual_omega_limit_mrad_s = (int32_t)be16(data + 16) - 32767;
            out.manual_world = out.manual_heading = true;
        }
    }
    return out;
}

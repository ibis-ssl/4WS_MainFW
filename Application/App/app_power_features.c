/* 電源の復帰と、手動操作・ベンチ操作の補機出力を管理する。 */
#include "App/app_power_features.h"
#include "App/app_upper_input.h"
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "Device/power_board.h"
#include "Device/user_switch.h"
#include "Protocol/orion_telemetry.h"
#include <string.h>
#include <math.h>
#include "App/app_yaw.h"

enum { DRIBBLER_MODE = 4, KICKER_AUTO = 5, KICKER_MANUAL = 6, DEBOUNCE_MS = 30,
       FAULT_MODE = 9, TELEMETRY_MS = 200, HOLD_RESET_MS = 500, ARM_LIMIT_MS = 15000, KICK_INTERVAL_MS = 500 };
static uint32_t key_at, mode_at, armed_at, drive_at, last_kick;
static uint8_t mode, notified;
static uint8_t dribbler_duty_percent;
static user_switch_t key;
static bool neutral, press_used, armed, dribbler_active, dribbler_zero_sent, reset_sent;
static bool fault_reset_neutral;
static bool armed_remote, dribbler_remote;
static bool pad_charge_used, pad_kick_held;
static const char *block;
static app_mouse_status_t mouse;
static struct { bool seen; uint32_t at; float speed_raw; } dribbler;
static struct { bool seen, detected; uint32_t at; } ball;

void app_power_features_start(uint32_t now)
{
    mode = UINT8_MAX;
    key = USER_SWITCH_INVALID;
    key_at = mode_at = now;
    last_kick = now - KICK_INTERVAL_MS;
    neutral = press_used = armed = dribbler_active = dribbler_zero_sent = reset_sent = false;
    notified = 0;
    pad_charge_used = pad_kick_held = false;
    dribbler_duty_percent = 0;
    fault_reset_neutral = false;
    block = "STARTUP";
    mouse = (app_mouse_status_t){0};
}

bool app_power_features_accept(board_can_bus_t bus, const board_can_frame_t *frame)
{
    uint16_t id = frame->id;
    if (!((bus == POWER_BOARD_CAN_BUS && id == 0x241U) ||
          (bus == BOARD_CAN_1 && id == 0x204U) || id == 0x240U)) { return false; }
    orion_value_t value;
    if (!orion_telemetry_decode(id, frame->data, frame->length, &value)) { return true; }
    if (id == 0x241U) {
        mouse.seen = true;
        mouse.received_ms = frame->received_ms;
        mouse.samples++;
        mouse.dx = (int16_t)value.integer[0];
        mouse.dy = (int16_t)value.integer[1];
        mouse.quality = (uint16_t)value.integer[2];
        /* CAN通知ごとに一度だけ加算する。X/Yの符号はOrionのマウス座標に揃える。 */
        mouse.x_counts -= mouse.dx;
        mouse.y_counts -= mouse.dy;
        /* OrionのmouseOdometryUpdateと同じ換算・取付補正。速度欄はCAN更新ごとの差分。 */
        float yaw = app_yaw_mouse_rad(frame->received_ms);
        mouse.odom_valid = isfinite(yaw);
        if (mouse.odom_valid) {
            float c = cosf(yaw), s = sinf(yaw);
            float x = -mouse.dx / 20.0f, y = -mouse.dy / 20.0f;
            mouse.floor[0] += c*x - s*y;
            mouse.floor[1] += s*x + c*y;
            const float k = (0.066f / 1.56f) / 3;
            float next[2] = {k*(mouse.floor[0]-c+1), k*(mouse.floor[1]-s)};
            for (unsigned i=0; i<2; ++i) {
                mouse.step[i] = next[i] - mouse.odom[i];
                mouse.odom[i] = next[i];
            }
        }
    } else if (id == 0x204U) {
        dribbler.seen = true; dribbler.at = frame->received_ms; dribbler.speed_raw = value.value[0];
    } else {
        ball.seen = true;
        ball.detected = value.integer[0] == 1;
        ball.at = frame->received_ms;
    }
    return true;
}

bool app_power_features_mouse(uint32_t now, app_mouse_status_t *out)
{
    /* 電源基板で分解能を読戻すまでは、ADNS-3080のリセット値で暫定換算する。 */
    const float mm_per_count = 25.4f / 400.0f;
    *out = mouse;
    out->x_mm = (float)mouse.x_counts * mm_per_count;
    out->y_mm = (float)mouse.y_counts * mm_per_count;
    return mouse.seen && now - mouse.received_ms < TELEMETRY_MS;
}

bool app_power_features_dribbler(uint32_t now, float *speed_raw)
{
    *speed_raw = dribbler.speed_raw;
    return dribbler.seen && now - dribbler.at < TELEMETRY_MS;
}

bool app_power_features_bench_idle(void) { return !armed && !dribbler_active; }

app_power_test_status_t app_power_features_status(uint32_t now)
{
    bool ball_fresh = ball.seen && now - ball.at < TELEMETRY_MS;
    return (app_power_test_status_t){.armed = armed, .ready = block == NULL,
        .block = block, .reset_sent = reset_sent, .ball_fresh = ball_fresh,
        .ball_present = ball_fresh && ball.detected, .dribbler_duty_percent = dribbler_duty_percent};
}

static bool send_dribbler(float duty)
{
    uint32_t bits;
    memcpy(&bits, &duty, sizeof(bits));
    const uint8_t data[8] = {(uint8_t)bits, (uint8_t)(bits >> 8), (uint8_t)(bits >> 16), (uint8_t)(bits >> 24)};
    return board_can_send_immediate(BOARD_CAN_1, 0x104U, data, 8);
}

void app_power_features_publish_fault(void)
{
    if (!power_board_supply_fault()) { return; }
    const uint8_t error[8] = {0};
    for (unsigned int i = 0; i < BOARD_CAN_COUNT; ++i) {
        if (!(notified & (1U << i)) && board_can_send_immediate((board_can_bus_t)i, 0x000U, error, 8)) {
            notified |= (uint8_t)(1U << i);
        }
    }
}

void app_power_features_process(uint32_t now, bool update_locked, uint8_t selected, user_switch_t pressed, bool remote_button)
{
    bool mode_changed = selected != mode;
    if (key != pressed) { key = pressed; key_at = now; press_used = false; }
    if (mode_changed) { mode = selected; mode_at = now; neutral = false; reset_sent = false; fault_reset_neutral = false; }
    bool fault = app_motor_debug_status() == MOTOR_DEBUG_FAULT || power_board_supply_fault();
    if (update_locked || !fault) { fault_reset_neutral = false; }
    if (!update_locked && fault && selected == FAULT_MODE && now - mode_at >= DEBOUNCE_MS) {
        if (key == USER_SWITCH_NONE && now - key_at >= DEBOUNCE_MS) { fault_reset_neutral = true; }
        if (key == USER_SWITCH_CENTER && now - key_at >= HOLD_RESET_MS && fault_reset_neutral) {
            reset_sent = power_board_request_reset() != 0U;
            if (reset_sent) { fault_reset_neutral = false; }
        }
    }
    bool interlock = update_locked || fault || app_board_reset_status() != BOARD_RESET_READY ||
                     !power_board_battery_fresh(now) || !power_board_supply_on() || pressed == USER_SWITCH_INVALID;
    upper_input_t input = app_upper_input_read(now);
    bool pad = selected <= 2U && !interlock && !mode_changed && pressed == USER_SWITCH_NONE &&
               app_motor_j13_state() == J13_ACTIVE && input.source == UPPER_CM4 &&
               input.pad_polar && !input.stop && input.cm4.age_ms < 100U;
    bool charge = pad && input.pad_charge;
    bool kick_edge = charge && input.kick && !pad_kick_held;
    pad_kick_held = input.kick != 0U;
    if (!input.pad_charge || input.cm4.age_ms >= 100U) pad_charge_used = false;
    bool kicker_mode = selected == KICKER_AUTO || selected == KICKER_MANUAL;
    power_board_status_t power;
    (void)power_board_get_status(POWER_BOARD_CAN_BUS, &power);
    bool kicker_ready = power.capacitor_valid && now - power.capacitor_ms < TELEMETRY_MS &&
                        power.capacitor_voltage <= 110.0f && power.flags_valid &&
                        now - power.flags_ms < TELEMETRY_MS && (power.flags & 0x18U) == 0x18U;
    if (interlock || mode_changed || (!kicker_mode && !charge) || !kicker_ready || pressed == USER_SWITCH_LEFT ||
        (armed && armed_remote && !remote_button) ||
        (armed && now - armed_at >= ARM_LIMIT_MS)) {
        if (armed) { neutral = false; }
        armed = false;
        power_board_test_stop();
    }
    /* 未充電時の押下は保留しない。15秒の期限後は許可を一度解除する。 */
    if (charge && kicker_ready && !pad_charge_used && !input.kick) {
        pad_charge_used = true;
        armed = power_board_test_charge();
        armed_remote = false;
        armed_at = now;
    }
    bool ball_present = ball.detected && now - ball.at < TELEMETRY_MS;
    if (kick_edge && armed && kicker_ready && now - last_kick >= KICK_INTERVAL_MS &&
        power_board_test_kick(input.chip, now)) last_kick = now;
    float speed_raw;
    if (dribbler.seen && !dribbler_zero_sent) { dribbler_zero_sent = send_dribbler(0.0f); }
    bool local_drive = selected == DRIBBLER_MODE && neutral && pressed == USER_SWITCH_CENTER &&
                       (!dribbler_active || dribbler_remote == remote_button);
    bool drive = !interlock && !mode_changed && dribbler_zero_sent && power_board_supply_on() &&
                 (local_drive || (pad && input.dribble)) && app_power_features_dribbler(now, &speed_raw);
    if (!drive && dribbler_active) {
        if (pressed == USER_SWITCH_CENTER) { neutral = false; }
        board_can_cancel_immediate_id(BOARD_CAN_1, 0x104U);
        if (send_dribbler(0.0f)) { dribbler_active = false; dribbler_duty_percent = 0; }
    }
    block = NULL;
    if (update_locked) { block = "FW UPDATE"; }
    else if (fault) { block = "FAULT"; }
    else if (app_board_reset_status() != BOARD_RESET_READY) { block = "STARTUP"; }
    else if (!power_board_battery_fresh(now)) { block = "POWER NO RX"; }
    else if (!power_board_supply_on()) { block = "SUPPLY OFF"; }
    else if (pressed == USER_SWITCH_INVALID) { block = "BTN INVALID"; }
    else if (!neutral) { block = "RELEASE BTN"; }
    else if (selected == DRIBBLER_MODE && !app_power_features_dribbler(now, &speed_raw)) { block = "DRIB NO RX"; }
    else if (kicker_mode && !kicker_ready) { block = "POWER NOT READY"; }
    else if (armed && power.capacitor_voltage < 90.0f) { block = "CHARGING"; }
    else if (armed && selected == KICKER_AUTO && !(ball.detected && now - ball.at < TELEMETRY_MS)) { block = "WAIT BALL"; }
    if (interlock || now - mode_at < DEBOUNCE_MS || now - key_at < DEBOUNCE_MS) {
        if (interlock) { neutral = false; }
        return;
    }
    if (pressed == USER_SWITCH_NONE) { neutral = true; }
    if (!neutral) { return; }
    if (drive && (!dribbler_active || now - drive_at >= 20U)) {
        if (send_dribbler(ball_present ? 0.5f : 0.2f)) {
            dribbler_active = true; dribbler_remote = remote_button;
            dribbler_duty_percent = ball_present ? 50U : 20U; drive_at = now;
        }
        else { neutral = false; }
    }
    if (pressed == USER_SWITCH_NONE || !kicker_mode || !kicker_ready || press_used) { return; }
    press_used = true;
    if (pressed == USER_SWITCH_FORWARD && !armed) {
        armed = power_board_test_charge();
        armed_remote = remote_button;
        armed_at = now;
    } else if (armed && (selected == KICKER_MANUAL || ball_present) &&
               (pressed == USER_SWITCH_CENTER || pressed == USER_SWITCH_BACK) && now - last_kick >= KICK_INTERVAL_MS) {
        if (power_board_test_kick(pressed == USER_SWITCH_BACK, now)) { last_kick = now; }
    }
}

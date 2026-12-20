#include "App/app_motor_debug.h"
#include "App/app_diagnostics.h"
#include "App/app_control.h"
#include "App/app_yaw.h"
#include "App/app_board_reset.h"
#include "App/app_steer_update.h"
#include "App/app_power_update.h"
#include "App/app_upper_input.h"
#include "Board/board_gpio.h"
#include "Board/board_debug_rtt.h"
#include "Board/board_time.h"
#include "Device/user_switch.h"
#include "Device/power_board.h"
#include "Protocol/atlas_motor_packet.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    WHEEL_COUNT = 4, ALL_WHEEL_MASK = (1U << WHEEL_COUNT) - 1U, DEBUG_MODE_CODE = 3,
    DEBOUNCE_MS = 30, ATLAS_PERIOD_MS = 2, STATE_PERIOD_MS = 100, STOP_PERIOD_MS = 10, BENCH_LOG_PERIOD_MS = 10,
    ATLAS_TIMEOUT_MS = 150, CALIBRATION_TIMEOUT_MS = 2500, DRIVE_TIMEOUT_MS = 50,
    LOOP_TIMEOUT_MS = 100, INITIALIZE_TIMEOUT_MS = 30000,
    RANGE_READ_MS = 50, RANGE_FIELD_COUNT = 3, RANGE_READ_COUNT = 2 * RANGE_FIELD_COUNT,
    RTT_DRIVE_MS = 2200, RTT_INIT_KEEPALIVE_MS = 500, BENCH_KEEP_MS = 350, BENCH_COAST_MS = 800,
    BENCH_MAX_RPM = 900, BENCH_OTHER_MOVING_MS = 30,
    SCUT_BENCH_PROFILE = 8,
    TARGET_ROTOR_RPM = 300, STOPPED_RPM = 40, MAX_ROTOR_RPM = 18000,
    MANUAL_MODE_CODE = 2, MANUAL_LEASE_MS = 100
};

typedef struct {
    c610_feedback_t feedback;
    uint32_t rotor_counts;
    uint32_t received_ms, interval_ms;
    uint8_t samples;
    bool rpm_unconfirmed;
    float filtered_rpm;
    float integral;
    float prev_rpm, prev_derivative;
    float amp_lo, amp_hi;
    float manual_rpm, manual_ff, manual_peak_ff;
    bool derivative_ready;
    int16_t command_ma;
} wheel_t;

typedef struct {
    int16_t lower_mrad, upper_mrad;
    float target_mrad;
} steer_range_t;

typedef struct {
    atlas_axis_feedback_t axes[2];
    atlas_axis_calibration_t calibration[2];
    steer_range_t range[2];
    int32_t axis_read[RANGE_FIELD_COUNT];
    uint32_t feedback_ms, feedback_interval_ms, calibration_ms;
    float peak_rate;
    uint32_t range_request_ms;
    uint8_t range_step, range_sequence, rpc_offset;
    bool seen, calibrated_message, range_pending;
} steering_t;

static wheel_t wheels[WHEEL_COUNT];
static uint8_t encoder_epoch;
static steering_t steering[BOARD_CAN_COUNT];
static motor_debug_state_t motion;
static user_switch_t raw_key, running_key;
static bool raw_mode, mode_active, neutral_seen;
static bool network_init, network_latched;
static bool fault, fault_handled, interrupted, rtt_motion, remote_button_motion;
static bool agile_active;
static bool polar_active;
static float plan_gate, plan_linear;
static struct {
    float last_direction, rate, elapsed, steer_rate[4];
    uint32_t accepted;
    uint8_t turns;
    bool valid;
} arc;
static bool manual_armed, manual_active;
static upper_source_t manual_source;
static uint8_t manual_mode;
static float manual_yaw;
static bool field_active;
static yaw_gyro_t manual_origin;
static float manual_vx, manual_vy, manual_omega;
/* 反転完了時に残った最大偏差から再加速の初期制限を決める。 */
static float edge_reduction;
static uint32_t edge_release_ms;
static enum { TRACKING, BRAKING_EDGE, TURNING_EDGE } edge_phase;
static float edge_target[4];
static bool unwind_active, edge_stalled;
static struct {
    uint8_t turning, pending;
    int16_t origin[4];
    uint32_t since, last_turn;
    bool recent;
} rolling;
static int32_t unwind_heading;
static int32_t last_heading_mrad;
static uint32_t heading_change_ms;
static bool heading_moving;
static const char *manual_reason = "NONE";
static uint8_t init_waiting, init_observed;
static uint8_t stop_repeats[BOARD_CAN_COUNT];
static uint32_t mode_at, input_at, motion_at, last_process, last_state, last_angle, last_drive_cycle, last_stop;
static uint32_t rtt_keep_at;
static uint8_t init_mode;
static const char *rtt_calibration = "IDLE";
static float ramped_rpm;
typedef struct {
    float kp, ki, ff_static, ff_speed, ramp, current_limit;
} drive_tuning_t;

#define DRIVE_BASE {0.00105f, 0.002f, 0.13f, 0.0000273f, 300.0f, 0.5f}
/* SCUTのM2006例の指令カウントをAへ換算する。ランプと電流上限はMain側の試験条件。 */
static const drive_tuning_t drive_default = {.kp = 0.030f, .ki = 0.00030f, .ramp = 300.0f, .current_limit = 0.5f};
static const float manual_current_limit = 10.0f;
/* 旧PI＋FFの比較条件は同じ番号で再現する。 */
static const drive_tuning_t bench_profiles[] = {
    DRIVE_BASE,
    {0.00105f, 0.0f,   0.13f, 0.0000273f, 300.0f, 0.5f},
    {0.00105f, 0.002f, 0.0f,  0.0f,       300.0f, 0.5f},
    {0.00105f, 0.0f,   0.0f,  0.0f,       300.0f, 0.5f},
    {0.00210f, 0.0f,   0.0f,  0.0f,       300.0f, 0.5f},
    {0.00105f, 0.0f,   0.0f,  0.0f,       900.0f, 0.5f},
    {0.00105f, 0.002f, 0.0f,  0.0000273f, 300.0f, 0.5f},
    {0.00105f, 0.0f,   0.0f,  0.0f,       300.0f, 0.25f},
};
#undef DRIVE_BASE

typedef struct { float p, i, ff, d; } drive_terms_t;
static const drive_tuning_t *bench_tuning;
static bool bench_trace;
static uint32_t bench_stop_ms, bench_log_ms;
static struct {
    uint32_t count, skipped, last_ms, min_ms, max_ms;
} bench_tx;
static const char *bench_stop_cause;
static unsigned int bench_interrupt_axis;
static int16_t bench_interrupt_rpm;
static uint8_t bench_other_motion;
static uint32_t bench_other_motion_at[WHEEL_COUNT];
static struct {
    int16_t value[2];
    uint32_t at;
    bool seen;
    uint16_t mv;
} steering_temperature[BOARD_CAN_COUNT];

static bool fresh(uint32_t now, uint32_t at, uint32_t timeout)
{
    return now - at < timeout;
}

static void invalidate_range(steering_t *board)
{
    board->range_step = 0;
    board->range_pending = false;
}

static float limit_target(float target, const steer_range_t *range)
{
    return fmaxf(range->lower_mrad, fminf(range->upper_mrad, target));
}

static void accept_range(steering_t *board, const board_can_frame_t *frame)
{
    if (!board->range_pending || frame->id != 0x5D1U + board->rpc_offset ||
        frame->length != 8U || !fresh(frame->received_ms, board->range_request_ms, RANGE_READ_MS)) { return; }
    unsigned int axis = board->range_step / RANGE_FIELD_COUNT;
    unsigned int field = board->range_step % RANGE_FIELD_COUNT;
    if (!atlas_decode_axis_read(frame->data, (uint8_t)axis, board->range_sequence, &board->axis_read[field])) {
        return;
    }
    board->range_pending = false;
    if (field == RANGE_FIELD_COUNT - 1U) {
        const float mrad_per_mdeg = 0.01745329252f;
        /* 校正端から50度を除き、RPCのmdeg切捨て分も内向きに丸める。 */
        const float margin_mdeg = 50000.0f + 1.0f;
        int32_t lower = (int32_t)ceilf(((float)board->axis_read[0] + margin_mdeg) * mrad_per_mdeg);
        int32_t upper = (int32_t)floorf(((float)board->axis_read[1] - margin_mdeg) * mrad_per_mdeg);
        if (lower < -INT16_MAX || upper > INT16_MAX || lower >= 0 || upper <= 0) { invalidate_range(board); return; }
        steer_range_t *range = &board->range[axis];
        range->lower_mrad = (int16_t)lower;
        range->upper_mrad = (int16_t)upper;
        range->target_mrad = limit_target((float)board->axis_read[2] * mrad_per_mdeg, range);
    }
    board->range_step++;
}

static bool steering_fresh(const steering_t *board, uint32_t now)
{
    return board->seen && fresh(now, board->feedback_ms, ATLAS_TIMEOUT_MS) &&
        board->calibrated_message && fresh(now, board->calibration_ms, CALIBRATION_TIMEOUT_MS);
}

static void read_ranges(uint32_t now)
{
    static const uint8_t fields[] = {7, 8, 3};
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        steering_t *board = &steering[bus];
        if (!steering_fresh(board, now) || !board->calibration[0].initialized ||
            !board->calibration[1].initialized) { invalidate_range(board); continue; }
        if (board->range_step == RANGE_READ_COUNT) { continue; }
        if (board->range_pending && fresh(now, board->range_request_ms, RANGE_READ_MS)) { continue; }
        if (board->range_pending) {
            /* 保守offsetは基板IDと独立しており、既存FWの0/16を非同期に照会する。 */
            board->rpc_offset ^= 16U;
            board->range_pending = false;
        }
        uint8_t data[8];
        atlas_encode_axis_read(data, board->range_step / RANGE_FIELD_COUNT,
                              ++board->range_sequence, fields[board->range_step % RANGE_FIELD_COUNT]);
        if (board_can_send_immediate((board_can_bus_t)bus, (uint16_t)(0x5D0U + board->rpc_offset), data, 8)) {
            board->range_request_ms = now;
            board->range_pending = true;
        }
    }
}

bool app_motor_debug_accept(board_can_bus_t bus, const board_can_frame_t *frame)
{
    if (frame->id == 0x000U && frame->length == 8U) {
        /* 共通エラーは両バスの出力を止める。既存の電源・ステア契約に従い反射送信しない。 */
        fault = true;
        return true;
    }
    const unsigned int first = 2U * bus;
    const uint32_t at = frame->received_ms;
    steering_t *board = &steering[bus];
    if (frame->id == 0x5D1U || frame->id == 0x5E1U) {
        accept_range(board, frame);
        return true;
    }
    if (frame->id == 0x230U + first) {
        if (frame->length != 8U) { return true; }
        if (board->seen && !fresh(at, board->feedback_ms, ATLAS_TIMEOUT_MS)) {
            board->calibrated_message = false;
            invalidate_range(board);
            interrupted = true;
        }
        int prior[2] = {board->axes[0].angle_mrad, board->axes[1].angle_mrad};
        atlas_decode_feedback(frame->data, board->axes);
        uint32_t elapsed = at - board->feedback_ms;
        if (elapsed && elapsed <= 20U && board->seen) {
            int change0 = abs(board->axes[0].angle_mrad - prior[0]);
            int change1 = abs(board->axes[1].angle_mrad - prior[1]);
            float peak = (float)(change0 > change1 ? change0 : change1) / elapsed;
            board->peak_rate += elapsed/(20.0f+elapsed)*(fminf(peak,30)-board->peak_rate);
        } else if (elapsed) { board->peak_rate = 0; }
        board->feedback_interval_ms = board->seen ? at - board->feedback_ms : UINT32_MAX;
        board->feedback_ms = at;
        board->seen = true;
        if (motion == MOTOR_DEBUG_INIT) {
            for (unsigned int axis = 0; axis < 2U; ++axis) {
                if (board->axes[axis].angle_mrad == INT16_MIN) {
                    init_observed |= (uint8_t)(1U << (first + axis));
                }
            }
        }
        return true;
    }
    if (frame->id == 0x510U + first) {
        if (frame->length != 8U || !atlas_decode_calibration(frame->data, board->calibration)) { return true; }
        board->calibration_ms = at;
        board->calibrated_message = true;
        for (unsigned int axis = 0; axis < 2U; ++axis) {
            const atlas_axis_calibration_t *cal = &board->calibration[axis];
            uint8_t bit = (uint8_t)(1U << (first + axis));
            if (cal->state == 6U) { fault = true; }
            if (!cal->initialized || cal->state == 2U) { invalidate_range(board); }
            if (motion != MOTOR_DEBUG_INIT || (init_waiting & bit) == 0U) { continue; }
            if (cal->state == 2U) { init_observed |= bit; }
            if ((init_observed & bit) != 0U && cal->initialized && cal->state == 3U) {
                init_waiting &= (uint8_t)~bit;
                last_state = at - STATE_PERIOD_MS;
            }
        }
        return true;
    }
    if (frame->id >= 0x201U && frame->id <= 0x204U) {
        const unsigned int index = frame->id - 0x201U;
        c610_feedback_t feedback;
        if (index / 2U != bus || frame->length != 8U || !c610_decode_feedback(frame->data, &feedback)) {
            return true;
        }
        wheel_t *wheel = &wheels[index];
        bool continuous = wheel->samples != 0U && fresh(at, wheel->received_ms, DRIVE_TIMEOUT_MS);
        int speed_ceiling = bench_tuning == NULL ? MAX_ROTOR_RPM : BENCH_MAX_RPM;
        bool other_moving = false;
        if (bench_tuning != NULL && index != 0U) {
            uint8_t bit = (uint8_t)(1U << index);
            if (abs(feedback.rpm) <= STOPPED_RPM) { bench_other_motion &= (uint8_t)~bit; }
            else if (!(bench_other_motion & bit)) {
                bench_other_motion_at[index] = at;
                bench_other_motion |= bit;
                char line[64];
                (void)snprintf(line, sizeof(line), "BENCH WATCH %lu %u %d\n", (unsigned long)(at - motion_at), index, feedback.rpm);
                board_debug_rtt_write(line);
            } else { other_moving = !fresh(at, bench_other_motion_at[index], BENCH_OTHER_MOVING_MS); }
        }
        if (motion == MOTOR_DEBUG_DRIVE &&
            (!continuous || feedback.rpm > speed_ceiling || feedback.rpm < -speed_ceiling || other_moving)) {
            if (bench_tuning != NULL && !interrupted) {
                bench_stop_cause = continuous ? "rpm" : "feedback-gap";
                bench_interrupt_axis = index;
                bench_interrupt_rpm = feedback.rpm;
            }
            interrupted = true;
        }
        /* ゼロ交差で上位バイトだけがずれた形の単発値を保留する。
         * 256 rpmなら1 msで約35カウント動く。停止判定と受信時刻は更新しない。 */
        int delta = abs((int)feedback.angle - wheel->feedback.angle);
        bool suspect = continuous && !wheel->rpm_unconfirmed && at - wheel->received_ms <= 2U &&
            abs(wheel->feedback.rpm) <= 16 && abs(abs(feedback.rpm) - 256) <= 16 &&
            (delta <= 8 || delta >= 8192 - 8);
        wheel->rpm_unconfirmed = suspect;
        if (suspect) { return true; }
        /* 1回転8192。半回転を超え得る欠測では積算をつながず、SBCに世代変更を通知する。 */
        if (wheel->samples) {
            int diff = (int)feedback.angle - (int)wheel->feedback.angle;
            if (diff > 4096) { diff -= 8192; }
            if (diff < -4096) { diff += 8192; }
            uint32_t gap = at - wheel->received_ms;
            int peak = abs(feedback.rpm) > abs(wheel->feedback.rpm) ? abs(feedback.rpm) : abs(wheel->feedback.rpm);
            if (!continuous || gap > 8U || gap * (uint32_t)peak >= 30000U || abs(diff) == 4096) {
                ++encoder_epoch;
            } else {
                app_diag_encoder(index, diff, feedback.rpm, gap);
                wheel->rotor_counts += (uint32_t)diff;
            }
        }
        wheel->feedback = feedback;
        wheel->interval_ms = continuous ? at - wheel->received_ms : UINT32_MAX;
        wheel->received_ms = at;
        if (!continuous) {
            wheel->samples = 1U;
            wheel->filtered_rpm = feedback.rpm;
        } else {
            if (wheel->samples < 3U) { wheel->samples++; }
            wheel->filtered_rpm += 0.5f * (feedback.rpm - wheel->filtered_rpm);
        }
        return true;
    }
    /* 反対側用のAtlas IDもOrionのfloatとして解釈しない。 */
    return frame->id == 0x230U || frame->id == 0x232U ||
           frame->id == 0x510U || frame->id == 0x512U ||
           frame->id == 0x290U || frame->id == 0x292U || frame->id == 0x200U;
}

enum { STEER_HOT_DECIC = 500, DRIVE_HOT_DECIC = 600 };
static motor_heat_t heat;

bool app_motor_overheat(int16_t steer_decic, int16_t drive_decic)
{
    return steer_decic >= STEER_HOT_DECIC || drive_decic >= DRIVE_HOT_DECIC;
}

motor_heat_t app_motor_heat(void) { return heat; }

bool app_motor_debug_accept_temperature(board_can_bus_t bus, const board_can_frame_t *frame)
{
    if (frame->id != 0x290U && frame->id != 0x292U) { return false; }
    if (frame->id == 0x290U + 2U * bus && (frame->length == 4U || frame->length == 6U)) {
        steering_temperature[bus].mv =
            atlas_decode_temperature(frame->data, frame->length, steering_temperature[bus].value);
        steering_temperature[bus].at = frame->received_ms;
        steering_temperature[bus].seen = true;
        if (fresh(board_millis(), frame->received_ms, CALIBRATION_TIMEOUT_MS)) {
            for (unsigned i = 0; i < 2; ++i) {
                int16_t t = steering_temperature[bus].value[i];
                /* M2006に温度センサーはなく、駆動側は0℃として扱う。 */
                const int16_t drive = 0;
                if (!app_motor_overheat(t, drive)) { continue; }
                unsigned axis = 2U * bus + i;
                if (!heat.mask) {
                    heat.first_axis = axis;
                    heat.first_decic = t >= STEER_HOT_DECIC ? t : drive;
                }
                heat.mask |= 1U << axis;
                fault = true;
            }
        }
    }
    return true;
}

static uint16_t state_id(unsigned int bus)
{
    return (uint16_t)(0x350U + 2U * bus);
}

static bool any_stop_pending(void)
{
    return stop_repeats[BOARD_CAN_1] || stop_repeats[BOARD_CAN_2];
}

static void begin_stop(uint32_t now)
{
    if (rtt_motion && motion == MOTOR_DEBUG_INIT && strcmp(rtt_calibration, "RUNNING") == 0) {
        rtt_calibration = "STOPPED";
    }
    if (bench_tuning != NULL) {
        char line[100];
        (void)snprintf(line, sizeof(line), "BENCH STOP %s %u %d\n",
            bench_stop_cause != NULL ? bench_stop_cause : "requested", bench_interrupt_axis, bench_interrupt_rpm);
        board_debug_rtt_write(line);
        (void)snprintf(line, sizeof(line), "BENCH TX %lu %lu %lu %lu\n", (unsigned long)bench_tx.count,
            (unsigned long)bench_tx.skipped, (unsigned long)bench_tx.min_ms, (unsigned long)bench_tx.max_ms);
        board_debug_rtt_write(line);
        bench_tuning = NULL;
        bench_stop_ms = now;
    }
    motion = MOTOR_DEBUG_OFF;
    neutral_seen = false;
    network_init = false;
    rtt_motion = false;
    remote_button_motion = false;
    manual_armed = manual_active = false;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) { wheels[i].command_ma = 0; wheels[i].manual_ff = 0.0f; }
    last_stop = now - STOP_PERIOD_MS;
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        board_can_cancel_immediate((board_can_bus_t)bus);
        stop_repeats[bus] = 3U;
    }
}

static void send_stops(uint32_t now)
{
    if (!any_stop_pending() || fresh(now, last_stop, STOP_PERIOD_MS)) { return; }
    last_stop = now;
    const uint8_t zeros[8] = {0};
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        if (stop_repeats[bus] == 0U) { continue; }
        bool drive = board_can_send_immediate((board_can_bus_t)bus, 0x200U, zeros, 8);
        bool steer = board_can_send_immediate((board_can_bus_t)bus, state_id(bus), zeros, 2);
        if (drive && steer) { stop_repeats[bus]--; }
    }
}

static bool wheel_stopped(const wheel_t *wheel, uint32_t now)
{
    return !wheel->rpm_unconfirmed && wheel->samples >= 3U && fresh(now, wheel->received_ms, DRIVE_TIMEOUT_MS) &&
        abs(wheel->feedback.rpm) <= STOPPED_RPM && fabsf(wheel->filtered_rpm) <= STOPPED_RPM;
}

static bool motion_ready(motor_debug_state_t action, uint32_t now, bool starting)
{
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        const steering_t *board = &steering[i / 2U];
        const atlas_axis_calibration_t *cal = &board->calibration[i % 2U];
        /* 駆動開始は校正通知も確認する。駆動中は校正済みを含意する実舵角を監視する。
         * 低優先度の校正通知が遅れても、実舵角が連続して有効なら駆動を維持する。 */
        if (action == MOTOR_DEBUG_DRIVE && !starting && bench_tuning == NULL) {
            if (!board->seen || !fresh(now, board->feedback_ms, ATLAS_TIMEOUT_MS)) { return false; }
        } else if (!steering_fresh(board, now)) { return false; }
        if ((action != MOTOR_DEBUG_INIT || starting) && cal->state == 2U) { return false; }
        if ((action == MOTOR_DEBUG_STEER || (action == MOTOR_DEBUG_DRIVE && bench_tuning == NULL)) &&
            (!cal->initialized || board->axes[i % 2U].angle_mrad == INT16_MIN)) { return false; }
        if (action == MOTOR_DEBUG_STEER && board->range_step != RANGE_READ_COUNT) { return false; }
        if (action == MOTOR_DEBUG_DRIVE) {
            const wheel_t *wheel = &wheels[i];
            int rpm = wheel->feedback.rpm;
            if (wheel->samples < 3U || !fresh(now, wheel->received_ms, DRIVE_TIMEOUT_MS) ||
                rpm > MAX_ROTOR_RPM || rpm < -MAX_ROTOR_RPM ||
                (bench_tuning != NULL && abs(rpm) > BENCH_MAX_RPM) ||
                (starting && !wheel_stopped(wheel, now))) { return false; }
        }
    }
    return true;
}

static void begin_motion(motor_debug_state_t action, user_switch_t key, uint32_t now)
{
    motion = action;
    running_key = key;
    motion_at = now;
    last_state = now - STATE_PERIOD_MS;
    last_angle = now;
    last_drive_cycle = app_control_cycle();
    interrupted = false;
    init_waiting = ALL_WHEEL_MASK;
    init_observed = 0;
    ramped_rpm = 0.0f;
    if (action == MOTOR_DEBUG_INIT) {
        for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) { invalidate_range(&steering[bus]); }
    }
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        wheels[i].integral = 0.0f;
        wheels[i].manual_rpm = 0.0f;
        wheels[i].manual_ff = 0.0f;
        wheels[i].manual_peak_ff = 0.0f;
        wheels[i].derivative_ready = false;
        wheels[i].prev_derivative = 0.0f;
        if (!steering[i / 2U].calibration[i % 2U].initialized) {
            init_observed |= (uint8_t)(1U << i);
        }
    }
}

static float clamp(float value, float limit)
{
    return fmaxf(-limit, fminf(limit, value));
}

static int16_t legacy_drive_current(wheel_t *wheel, float dt, const drive_tuning_t *tuning, drive_terms_t *terms)
{
    /* PCと同じ回転数PI・フィードフォワード。積分が飽和を深めるときだけ更新を止める。 */
    float error = ramped_rpm - wheel->filtered_rpm;
    float candidate = clamp(wheel->integral + tuning->ki * error * dt, 0.25f);
    float ff = copysignf(tuning->ff_static + tuning->ff_speed * fabsf(ramped_rpm), ramped_rpm);
    float p = tuning->kp * error;
    float unsaturated = ff + p + candidate;
    float output = clamp(unsaturated, tuning->current_limit);
    if (output == unsaturated || output * error <= 0.0f) { wheel->integral = candidate; }
    if (terms != NULL) { *terms = (drive_terms_t){.p = p, .i = candidate, .ff = ff}; }
    return (int16_t)lroundf(output * 1000.0f);
}

static int16_t scut_drive_current(wheel_t *wheel, float target_rpm, float dt, drive_terms_t *terms)
{
    const float measured = wheel->feedback.rpm;
    float error = target_rpm - measured;
    if (fabsf(error) < 5.0f) {
        error = 0.0f;
        wheel->integral = 0.0f;
    }
    /* 手動走行では回転数の短周期変動を抑える。ボタン試験の設定は独立させる。 */
    bool polar = manual_active && polar_active;
    float kp = polar ? (agile_active ? 0.011f : 0.015f) : drive_default.kp;
    float proportional = kp * error;
    float candidate = wheel->integral + drive_default.ki * error * dt;
    /* 荷重FFを含む出力で積分飽和を判定する。測定値微分はその後に加える。 */
    float ff = manual_active ? wheel->manual_ff : 0.0f;
    float predicted = proportional + candidate + ff;
    float limit = manual_active ? manual_current_limit : drive_default.current_limit;
    float hi = manual_active && agile_active ? wheel->amp_hi : limit;
    float lo = manual_active && agile_active ? wheel->amp_lo : -limit;
    if ((predicted <= hi || error < 0.0f) && (predicted >= lo || error > 0.0f)) {
        wheel->integral = candidate;
    }
    float derivative = 0.0f;
    if (wheel->derivative_ready) {
        float kd = polar ? (agile_active ? 0.000012f : 0.000018f) : 0.00005f;
        float weight = polar ? (agile_active ? 0.70f : 0.60f) : 0.09f;
        float old_weight = dt == 0.002f ? weight : powf(weight, dt * 500.0f);
        float raw_derivative = -kd * (measured - wheel->prev_rpm) / dt;
        derivative = old_weight * wheel->prev_derivative + (1.0f - old_weight) * raw_derivative;
    }
    wheel->derivative_ready = true;
    wheel->prev_rpm = measured;
    wheel->prev_derivative = derivative;
    if (terms != NULL) { *terms = (drive_terms_t){.p = proportional, .i = wheel->integral, .ff = ff, .d = derivative}; }
    return (int16_t)(fminf(hi, fmaxf(lo, proportional + wheel->integral + derivative + ff)) * 1000.0f);
}

static void bench_log(uint32_t now, bool driving, drive_terms_t terms)
{
    char line[140];
    const wheel_t *wheel = &wheels[0];
    int length = snprintf(line, sizeof(line), "BENCH %lu,%u,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
        (unsigned long)(now - motion_at), (unsigned)driving, driving ? (int)lroundf(ramped_rpm) : 0,
        wheel->feedback.rpm, (int)lroundf(wheel->filtered_rpm), wheel->feedback.raw_current,
        (int)lroundf(terms.p * 1000.0f), (int)lroundf(terms.i * 1000.0f),
        (int)lroundf(terms.ff * 1000.0f), wheel->command_ma,
        wheels[1].feedback.rpm, wheels[2].feedback.rpm, wheels[3].feedback.rpm, (int)lroundf(terms.d * 1000.0f));
    if (length > 0 && (size_t)length < sizeof(line)) { board_debug_rtt_write(line); }
    bench_log_ms = now;
}

static bool send_drive(uint32_t now, uint32_t cycles)
{
    /* 遅れて処理した場合は最新帰還で1回だけ計算し、経過周期を積分とランプに反映する。 */
    const float dt = (float)cycles / (float)APP_CONTROL_FREQUENCY_HZ;
    const drive_tuning_t *tuning = bench_tuning == NULL ? &drive_default : bench_tuning;
    if (!manual_active) {
        const float target = running_key == USER_SWITCH_FORWARD ? TARGET_ROTOR_RPM : -TARGET_ROTOR_RPM;
        ramped_rpm += clamp(target - ramped_rpm, tuning->ramp * dt);
    }
    drive_terms_t terms = {0};
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        uint8_t data[8] = {0};
        for (unsigned int i = 2U * bus; i < 2U * bus + 2U; ++i) {
            if (bench_tuning != NULL && i != 0U) { wheels[i].command_ma = 0; }
            else {
                drive_terms_t *log_terms = bench_tuning != NULL ? &terms : NULL;
                float target_rpm = manual_active ? wheels[i].manual_rpm : ramped_rpm;
                wheels[i].command_ma = tuning == &drive_default ? scut_drive_current(&wheels[i], target_rpm, dt, log_terms) :
                    legacy_drive_current(&wheels[i], dt, tuning, log_terms);
            }
            c610_encode_current(data, i, wheels[i].command_ma);
        }
        bool ok = board_can_send_immediate((board_can_bus_t)bus, 0x200U, data, 8);
        app_diag_tx(bus, ok, board_cycles());
        if (!ok) { return false; }
    }
    if (bench_tuning != NULL) {
        if (bench_tx.count != 0U) {
            uint32_t gap = now - bench_tx.last_ms;
            if (bench_tx.count == 1U || gap < bench_tx.min_ms) { bench_tx.min_ms = gap; }
            if (gap > bench_tx.max_ms) { bench_tx.max_ms = gap; }
        }
        bench_tx.count++;
        bench_tx.skipped += cycles - 1U;
        bench_tx.last_ms = now;
        if (!fresh(now, bench_log_ms, BENCH_LOG_PERIOD_MS)) { bench_log(now, true, terms); }
    }
    return true;
}

static bool send_steering(uint32_t now)
{
    bool control_due = !fresh(now, last_state, STATE_PERIOD_MS);
    bool angle_due = (motion == MOTOR_DEBUG_STEER || manual_active) && !fresh(now, last_angle, ATLAS_PERIOD_MS);
    /* 90度/秒を実経過msで積分し、軸別の許容範囲で目標を止める。 */
    float delta_mrad = (running_key == USER_SWITCH_LEFT ? -1.570796327f : 1.570796327f) *
        (float)(now - last_angle);
    if (control_due) { last_state = now; }
    if (angle_due) { last_angle = now; }
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        unsigned int first = 2U * bus;
        if (control_due) {
            uint8_t data[8] = {0};
            unsigned int active = motion == MOTOR_DEBUG_INIT ? init_waiting : ALL_WHEEL_MASK;
            for (unsigned int axis = 0; axis < 2U; ++axis) {
                if ((active & (1U << (first + axis))) != 0U) {
                    data[axis] = motion == MOTOR_DEBUG_INIT ? ATLAS_INITIALIZE : ATLAS_ANGLE;
                }
            }
            if (!board_can_send_immediate((board_can_bus_t)bus, state_id(bus), data, 2)) { return false; }
        }
        if (angle_due) {
            uint8_t data[8] = {0};
            for (unsigned int axis = 0; axis < 2U; ++axis) {
                steer_range_t *range = &steering[bus].range[axis];
                if (!manual_active) { range->target_mrad = limit_target(range->target_mrad + delta_mrad, range); }
                atlas_encode_angle(data, axis, (int16_t)lroundf(range->target_mrad));
            }
            if (!board_can_send_immediate((board_can_bus_t)bus, (uint16_t)(0x120U + first), data, 8)) {
                return false;
            }
        }
    }
    return true;
}

/* G0～G3の接地点、前を+x、左を+y。機体の反時計回りとステアCANの時計回りを変換する。 */
static const float manual_x[WHEEL_COUNT] = {0.042f, -0.050f, -0.050f, 0.042f};
static const float manual_y[WHEEL_COUNT] = {-0.052f, -0.044f, 0.044f, 0.052f};
static const float manual_mass_kg = 2.0f;
static const float manual_cg_height_m = 0.030f;
static const float rpm_per_mps = 60.0f * 3.3f / (6.283185307f * 0.009f);
static const float manual_heading_accel = 10.0f, manual_rate_accel = 50.26548f;
static const float manual_force_per_amp = 0.005f * 3.3f / 0.009f;
static const float manual_torque_efficiency = 0.8f;
static const float manual_traction_efficiency = 0.8f;
static const float manual_floor_friction = 2.0f;
static const float manual_brake_ratio = 1.2f;
/* DJIのP36出力軸の速度定数と、C610使用時の24 V無負荷点を同じ電圧定義で使う。 */
static const float manual_rotor_rpm_per_volt = 32.96f * 36.0f;
static const float manual_c610_voltage_ratio = 500.0f / (32.96f * 24.0f);
static const float manual_winding_resistance = 0.461f;

typedef struct { float x, y; } manual_vec_t;

static motor_wheel_motion_t measured_wheel_motion(const manual_vec_t headings[WHEEL_COUNT])
{
    motor_wheel_motion_t motion = {0};
    float yaw_numerator = 0.0f, yaw_denominator = 0.0f;
    const float mean_x = -0.004f;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        float speed = wheels[i].feedback.rpm / rpm_per_mps;
        float x = manual_x[i] - mean_x, y = manual_y[i];
        motion.vx_mps += speed * headings[i].x;
        motion.vy_mps += speed * headings[i].y;
        yaw_numerator += speed * (-y * headings[i].x + x * headings[i].y);
        yaw_denominator += x * x + y * y;
    }
    motion.yaw_rad_s = yaw_numerator / yaw_denominator;
    motion.vx_mps /= WHEEL_COUNT;
    motion.vy_mps = motion.vy_mps / WHEEL_COUNT - motion.yaw_rad_s * mean_x;
    return motion;
}

bool app_motor_wheel_motion(uint32_t now, motor_wheel_motion_t *out)
{
    manual_vec_t headings[WHEEL_COUNT];
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        const steering_t *board = &steering[i / 2U];
        unsigned int axis = i % 2U;
        int16_t angle = board->axes[axis].angle_mrad;
        if (!board->seen || !fresh(now, board->feedback_ms, ATLAS_TIMEOUT_MS) ||
            !board->calibration[axis].initialized || board->calibration[axis].state == 2U || angle == INT16_MIN ||
            wheels[i].samples == 0U || !fresh(now, wheels[i].received_ms, DRIVE_TIMEOUT_MS)) { return false; }
        headings[i] = (manual_vec_t){cosf(angle * 0.001f), -sinf(angle * 0.001f)};
    }
    *out = measured_wheel_motion(headings);
    return true;
}

static float manual_wheel_force_per_amp(bool braking)
{
    /* 駆動力の暫定推定。滑り損失は接地力に適用し、車輪速度の換算には使わない。 */
    return braking ? manual_force_per_amp :
        manual_force_per_amp * manual_torque_efficiency * manual_traction_efficiency;
}

static manual_vec_t manual_wheel_velocity(float vx, float vy, float omega, unsigned int i)
{
    return (manual_vec_t){vx - omega * manual_y[i], vy + omega * manual_x[i]};
}

static float manual_speed_scale(float vx, float vy, float omega, float limit)
{
    float peak = limit;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        manual_vec_t velocity = manual_wheel_velocity(vx, vy, omega, i);
        peak = fmaxf(peak, hypotf(velocity.x, velocity.y));
    }
    return limit / peak;
}

static bool distribute_load(float ax, float ay, float normal[WHEEL_COUNT], bool four_only)
{
    const float weight = manual_mass_kg * 9.80665f;
    const float load_transfer = manual_mass_kg * manual_cg_height_m;
    unsigned int mask = ALL_WHEEL_MASK;
    /* 支持点ごとの荷重の総和と前後・左右モーメントを一致させる最小ノルム解。 */
    for (unsigned int count = WHEEL_COUNT; count >= 3U; --count) {
        float cx = 0.0f, cy = 0.0f;
        for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
            if ((mask & (1U << i)) == 0U) { continue; }
            cx += manual_x[i]; cy += manual_y[i];
        }
        cx /= (float)count;
        cy /= (float)count;
        float xx = 0.0f, xy = 0.0f, yy = 0.0f;
        for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
            if ((mask & (1U << i)) == 0U) { continue; }
            float x = manual_x[i] - cx, y = manual_y[i] - cy;
            xx += x * x; xy += x * y; yy += y * y;
        }
        float mx = -load_transfer * ax - weight * cx, my = -load_transfer * ay - weight * cy;
        float determinant = xx * yy - xy * xy;
        float a = (mx * yy - my * xy) / determinant, b = (my * xx - mx * xy) / determinant;
        float minimum = -1e-5f;
        unsigned int lowest = WHEEL_COUNT;
        for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
            normal[i] = 0.0f;
            if ((mask & (1U << i)) == 0U) { continue; }
            float value = weight / (float)count + a * (manual_x[i] - cx) + b * (manual_y[i] - cy);
            normal[i] = four_only ? value : fmaxf(0.0f, value);
            if (value < minimum) { minimum = value; lowest = i; }
        }
        if (four_only || lowest == WHEEL_COUNT) { return true; }
        mask &= ~(1U << lowest);
    }
    return false;
}

static bool manual_loads(float ax, float ay, float normal[WHEEL_COUNT])
{
    return distribute_load(ax, ay, normal, false);
}

static bool manual_forces(float ax, float ay, float alpha, const manual_vec_t directions[WHEEL_COUNT],
                          const float motoring_current[WHEEL_COUNT], manual_vec_t force[WHEEL_COUNT])
{
    float load[WHEEL_COUNT];
    if (!manual_loads(ax, ay, load)) { return false; }
    float total = 0.0f, cx = 0.0f, cy = 0.0f;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        total += load[i]; cx += load[i] * manual_x[i]; cy += load[i] * manual_y[i];
    }
    cx /= total; cy /= total;
    float spread = 0.0f;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        float x = manual_x[i] - cx, y = manual_y[i] - cy;
        spread += load[i] * (x * x + y * y);
    }
    if (spread < 1e-8f) { return false; }
    /* 荷重を重みにした最小二乗配分。荷重重心まわりに合力とヨーモーメントを分ける。 */
    float fx = manual_mass_kg * ax, fy = manual_mass_kg * ay;
    float moment = (0.0081f * alpha - (cx * fy - cy * fx)) / spread;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        force[i].x = load[i] * (fx / total - moment * (manual_y[i] - cy));
        force[i].y = load[i] * (fy / total + moment * (manual_x[i] - cx));
        float friction = manual_floor_friction * load[i];
        if (force[i].x * force[i].x + force[i].y * force[i].y > friction * friction + 1e-6f) { return false; }
        float longitudinal = force[i].x * directions[i].x + force[i].y * directions[i].y;
        /* 回転と逆向きの力は制動。電圧モデルと損失の暫定推定は駆動側に適用する。 */
        bool braking = wheels[i].feedback.rpm * longitudinal < 0.0f;
        float current = braking ? manual_current_limit : motoring_current[i];
        float capacity = current * manual_wheel_force_per_amp(braking);
        if (fabsf(longitudinal) > capacity + 1e-5f) { return false; }
    }
    return true;
}

/* 実舵角で発生可能な合力・ヨーを、各輪の制約内で近似する。
 * モーメントは代表半径50 mmで割り、力と同じ単位で評価する。 */
/* ワールド座標の指令更新ごとに角速度を推定。単発の切り返しや停止では先読みしない。 */
static void arc_observe(const upper_input_t *in, float dt)
{
    if (in->strategy != 1 || in->speed_mm_s < 100) {
        arc.turns = 0;
        arc.valid = false;
        arc.rate = 0;
        return;
    }
    arc.elapsed += dt;
    if (arc.valid && arc.accepted == in->cm4.accepted) { return; }
    float direction = atan2f(in->manual_vy_mm_s, in->manual_vx_mm_s);
    float delta = remainderf(direction - arc.last_direction, 6.28318531f);
    if (!arc.valid || arc.elapsed < 0.005f || arc.elapsed > 0.080f ||
        fabsf(delta) > 0.4f || fabsf(delta) > 12*arc.elapsed) {
        arc.turns = 0;
        arc.rate = 0;
    } else {
        if (delta*arc.rate <= 0 || fabsf(delta) < 0.2f*arc.elapsed) { arc.turns = 0; }
        else if (arc.turns < 2) { arc.turns++; }
        float blend = arc.elapsed/(0.06f+arc.elapsed);
        arc.rate += blend*(clamp(delta/arc.elapsed, 7.0f)-arc.rate);
    }
    arc.last_direction = direction;
    arc.elapsed = 0;
    arc.accepted = in->cm4.accepted;
    arc.valid = true;
}

/* 角度差は連続回転の絶対座標で計算し、制動距離に応じて目標角速度を下げる。 */
static float arc_steer(unsigned i, float from, float to, float g, float speed, float dt)
{
    float delta = to-from;
    float limit = 10000 + 4000*g/(1+speed);
    float accel = 120000 + 40000*g;
    float desired = clamp(delta/dt, fminf(limit,sqrtf(2*accel*fabsf(delta))));
    arc.steer_rate[i] += clamp(desired-arc.steer_rate[i],accel*dt);
    float step = arc.steer_rate[i]*dt;
    if (step*delta >= 0 && fabsf(step)>=fabsf(delta)) {
        arc.steer_rate[i] = 0;
        return to;
    }
    return from+step;
}

static manual_vec_t limited_acceleration(float ax, float ay, float accel_limit, float dt)
{
    float norm = hypotf(ax, ay);
    float along = ax * manual_vx + ay * manual_vy;
    if (norm > accel_limit && along < 0.0f) {
        float speed = hypotf(manual_vx, manual_vy);
        float lateral = (ay * manual_vx - ax * manual_vy) / speed;
        /* 進行方向と逆向きの成分だけ拡張する。周期途中で反転する場合は停止までの時間に応じて拡張を縮める。 */
        float brake_limit = fminf(manual_brake_ratio * accel_limit,
            accel_limit + (1.0f - 1.0f / manual_brake_ratio) * speed / dt);
        norm = hypotf(along / speed * (accel_limit / brake_limit), lateral);
    }
    if (norm > accel_limit) { ax *= accel_limit / norm; ay *= accel_limit / norm; }
    return (manual_vec_t){ax, ay};
}

/* Mode 3とA1の高機動側で、制限後の輪速度から操舵候補と駆動回転数を求める。 */
static bool reference_wheel(steer_range_t *range, manual_vec_t ref, float actual, float previous,
                            float response, float *rpm, float *alignment)
{
    float speed = hypotf(ref.x, ref.y);
    *rpm = *alignment = 0;
    if (speed < 0.001f) {
        range->target_mrad = previous + (1-response)*(range->target_mrad-previous);
        return true;
    }
    /* 候補選択と範囲検査は、ステア基板から取得したCAN角度系で行う。 */
    float angle = -1000.0f * atan2f(ref.y, ref.x);
    /* 逆転で等価な軸を同一視し、180度離れた候補の中間を指令しない。 */
    if (response < 1) {
        angle += (1-response)*remainderf(range->target_mrad-angle, 3141.592654f);
    }
    float best = INFINITY, selected = range->target_mrad;
    float sign = 1.0f;
    /* 180度刻みの候補を実舵角と比較する。奇数回の反転では駆動も反転する。 */
    int first = (int)ceilf((range->lower_mrad - angle) / 3141.592654f);
    int last = (int)floorf((range->upper_mrad - angle) / 3141.592654f);
    /* 端から5度までの超過は現在の枝だけ端に丸める。実舵が離れた後は戻さない。 */
    for (int turn = first-1; turn <= last+1; ++turn) {
        float candidate = angle + turn * 3141.592654f;
        if (turn < first || turn > last) {
            float edge = limit_target(candidate, range);
            if (fabsf(candidate-edge) > 87.2665f || fabsf(edge-previous) > 174.533f ||
                fabsf(edge-actual*1000) > 349.066f) { continue; }
            candidate = edge;
        }
        float cost = fabsf(candidate - actual * 1000.0f);
        if (fabsf(candidate - previous) > 87.2665f) { cost += 87.2665f; }
        if (response < 1) {
            cost = response*cost + (1-response)*fabsf(candidate-range->target_mrad);
        }
        if (cost >= best) { continue; }
        best = cost;
        selected = candidate;
        sign = turn % 2 == 0 ? 1.0f : -1.0f;
    }
    if (!isfinite(best)) { return false; }
    range->target_mrad = limit_target(selected, range);
    *alignment = fmaxf(0.0f, cosf(range->target_mrad * 0.001f - actual));
    *rpm = sign * speed * rpm_per_mps * (*alignment);
    return true;
}

/* 端から20度未満で、同じ基準角から90度を超えて動く場合を反転とする。 */
static bool edge_crossing(const steer_range_t *range, float from, float target)
{
    return fminf(from-range->lower_mrad, range->upper_mrad-from) < 349.066f &&
           fabsf(target-from) > 1570.797f;
}

/* 直前目標で判定できた反転は、追従遅れや実舵の揺れで取り消さない。 */
static bool rolling_crossing(const steer_range_t *range, float previous, float actual, float target)
{
    return edge_crossing(range, previous, target) || edge_crossing(range, actual, target);
}

static bool agile_targets(const upper_input_t *in, const manual_vec_t h[4], const float motor[4],
                          float ax, float ay, float alpha, float rx, float ry, float dt, float limit,
                          float vx, float vy, float goal_x, float goal_y, bool braking, float curve, float response)
{
    float previous[4];
    float load[4], lo[4], hi[4], arm[4], f[4] = {0};
    /* 静止判定は開始時だけ。継続中の受動回転には駆動電流を出さない。 */
    bool unwind = in->unwind && in->strategy == 1 && in->speed_mm_s == 0;
    if (unwind && !unwind_active) {
        unwind = hypotf(manual_vx, manual_vy) < 0.01f && fabsf(manual_omega) < 0.05f &&
            fabsf(manual_omega + alpha*dt) < 0.05f;
        for (unsigned i = 0; i < 4; ++i) {
            if (wheels[i].rpm_unconfirmed || abs(wheels[i].feedback.rpm) > 175) { unwind = false; }
        }
        unwind_heading = in->heading_mrad;
    }
    unwind_active = unwind = unwind && unwind_heading == in->heading_mrad;
    if (unwind) {
        response = 0;
        manual_vx = manual_vy = manual_omega = 0;
        rx = ry = 0;
    }
    bool distribute = in->strategy == 1 && !unwind && (rolling.turning || rolling.pending);
    float penalty[4] = {0};
    float g = in->agility / 255.0f, yaw = 1.0f + in->yaw_priority / 255.0f;
    float omega = manual_omega + alpha * dt;
    float speed = hypotf(vx, vy);
    float skid = g / (1.0f + 4.0f * speed * speed);
    float align = 1.0f;
    if (!manual_loads(ax, ay, load)) { return false; }
    for (unsigned i = 0; i < 4; ++i) {
        steering_t *board = &steering[i/2];
        steer_range_t *range = &board->range[i%2];
        float actual = board->axes[i%2].angle_mrad;
        float anchor = in->strategy == 1 && !in->unwind ? in->steer_mrad[i] : actual;
        manual_vec_t v = manual_wheel_velocity(vx, vy, omega * (1.0f - skid), i);
        float target = range->target_mrad;
        previous[i] = target;
        if (unwind || in->strategy >= 2) {
            target = in->steer_mrad[i];
            if (target < range->lower_mrad || target > range->upper_mrad) { return false; }
        } else if (response < 1 && hypotf(v.x, v.y) > 0.0001f) {
            float base = -1000.0f * atan2f(v.y, v.x);
            float best = INFINITY;
            int first = (int)ceilf((range->lower_mrad-base)/3141.59265f);
            int last = (int)floorf((range->upper_mrad-base)/3141.59265f);
            for (int k = first; k <= last; ++k) {
                float t = base + k * 3141.59265f;
                float cost = fabsf(t-anchor) + 0.1f * fabsf(t-range->target_mrad);
                if (cost < best) { best = cost; target = t; }
            }
            if (!isfinite(best)) { return false; }
            /* 純旋回でも操舵量を連続的に減らす。 */
            float turn_speed = fabsf(omega)*0.05f;
            target += (actual-target) * skid * turn_speed / (turn_speed + speed + 0.00001f);
        }
        /* 端で180度違う候補を途中角へ補間すると、反転を検知する前に横向きになる。 */
        bool crossing = in->strategy == 1 && !unwind &&
            ((rolling.turning|rolling.pending) & (1U<<i) ||
             rolling_crossing(range, previous[i], actual, target));
        if (response < 1 && in->strategy == 1 && !unwind && in->speed_mm_s>0 && !crossing) {
            target = arc_steer(i,range->target_mrad,target,g,hypotf(manual_vx,manual_vy),dt);
        } else { arc.steer_rate[i] = 0; }
        range->target_mrad = limit_target(target, range);
        float err = fabsf(actual-range->target_mrad) * 0.001f;
        align = fminf(align, fmaxf(0.0f, (0.35f-err)/0.26f));
        arm[i] = (manual_x[i]*h[i].y - manual_y[i]*h[i].x) / 0.05f;
        float rpm = wheels[i].feedback.rpm;
        float friction = manual_floor_friction * load[i];
        float pos = manual_wheel_force_per_amp(rpm < 0);
        float neg = manual_wheel_force_per_amp(rpm > 0);
        if (distribute) {
            /* 各輪の要求加速度に直交する成分が大きいほど他輪へ配分する。 */
            float dx = ax - alpha*manual_y[i], dy = ay + alpha*manual_x[i];
            float side = dx*h[i].y - dy*h[i].x;
            penalty[i] = 3.0f*side*side/(dx*dx+dy*dy+0.0001f);
        }
        hi[i] = fminf(friction, pos * (rpm < 0 ? manual_current_limit : motor[i]));
        lo[i] = -fminf(friction, neg * (rpm > 0 ? manual_current_limit : motor[i]));
        /* 荷重による配分上限に速度補正用の余裕を加える。駆動時の電圧上限は維持する。 */
        const float correction = 2.0f;
        wheels[i].amp_hi = fminf(rpm < 0 ? manual_current_limit : motor[i], hi[i]/pos + correction);
        wheels[i].amp_lo = fmaxf(-(rpm > 0 ? manual_current_limit : motor[i]), lo[i]/neg - correction);
    }
    /* 固定回数の射影勾配法。軽荷重ほど電流のペナルティを増す。 */
    float tx = manual_mass_kg*ax, ty = manual_mass_kg*ay, tz = 0.0081f*alpha/0.05f;
    float ex = 0, ey = 0, ez = 0;
    for (unsigned pass = 0; pass <= 24; ++pass) {
        ex = -tx; ey = -ty; ez = -tz;
        for (unsigned i = 0; i < 4; ++i) {
            ex += f[i]*h[i].x; ey += f[i]*h[i].y; ez += f[i]*arm[i];
        }
        if (pass == 24) { break; }
        for (unsigned i = 0; i < 4; ++i) {
            float loss = (0.025f + 0.3f*(1-g)) / fmaxf(load[i], 0.25f) + penalty[i];
            float grad = ex*h[i].x + ey*h[i].y + yaw*ez*arm[i] + loss*f[i];
            f[i] = fminf(hi[i], fmaxf(lo[i], f[i]-0.047f*grad));
        }
    }
    /* 目標の直交方向に力が漏れるときは、速度積分とFFを一緒に抑える。 */
    float norm2 = tx*tx + ty*ty;
    /* 要求した向心成分の不足分だけを横漏れ評価から部分的に除く。
     * 逆向きの力や過大な横力は許容せず、進捗は実際の配分結果で評価する。 */
    float goal_speed = hypotf(goal_x,goal_y);
    float residual = tx*ey-ty*ex;
    if (curve != 0 && goal_speed > 0.001f) {
        float nx = -goal_y/goal_speed, ny = goal_x/goal_speed;
        float required = manual_mass_kg*curve;
        float actual = nx*(tx+ex)+ny*(ty+ey);
        if (actual*required >= 0 && fabsf(actual)<fabsf(required)) {
            float correction = (tx*ny-ty*nx)*(required-actual)*g;
            if (correction*residual<0) { residual += clamp(correction,fabsf(residual)); }
        }
    }
    float side = fabsf(residual)/(norm2+0.0001f);
    /* 高機動時は横力を一部許容する。前進力が小さい場合は横力の許容量も絞る。 */
    float progress = 1 + (tx*ex+ty*ey)/(norm2+0.0001f);
    /* 反転中も実際に出せる合力を使い、全輪の整列を積分の条件にしない。 */
    float leak = side/(0.12f + g*(0.28f + 0.20f*g)*fminf(1, fmaxf(0, progress/0.65f)));
    float gate = fmaxf(0, 1-leak*leak);
    if (ax*manual_vx + ay*manual_vy >= 0) { gate *= align + g*(1-align); }
    float linear = gate * fminf(1, fmaxf(0, progress));
    float angular = fminf(1, fmaxf(0, 1 + tz*ez/(tz*tz+0.0001f)));
    /* 減速は実舵の整列を待たない。旋回補正の積分も並進の許可率から分離する。 */
    if (braking) { linear = gate = 1; }
    /* 実舵での力配分はFFに残し、高機動側では参照速度の積分を待たせない。 */
    linear += response*(1-linear);
    angular += response*(1-angular);
    if (unwind || in->strategy == 2) { gate = linear = angular = 0; }
    /* 新しい進行軸に直交する旧速度は、加速保留中も減らす。
     * 要求加速度の直交成分のうち、残速を打ち消す向きだけを戻す。 */
    float ux = ax*linear, uy = ay*linear;
    if (!unwind && !braking && goal_speed > 0.001f && in->strategy != 2) {
        float nx = -goal_y/goal_speed, ny = goal_x/goal_speed;
        float cross = nx*manual_vx + ny*manual_vy;
        float decel = (nx*ax + ny*ay)*(1-linear);
        if (cross*decel < 0) {
            decel = clamp(decel, fabsf(cross)/dt);
            ux += nx*decel;
            uy += ny*decel;
        }
    }
    plan_gate = gate;
    plan_linear = norm2 > 0.0001f ? fminf(1, hypotf(ux,uy)/hypotf(ax,ay)) : 0;
    manual_vx += (ux-rx)*dt;
    manual_vy += (uy-ry)*dt;
    manual_omega += alpha*angular*dt;
    float scale = manual_speed_scale(manual_vx, manual_vy, manual_omega, limit);
    manual_vx *= scale; manual_vy *= scale; manual_omega *= scale;
    for (unsigned i = 0; i < 4; ++i) {
        wheel_t *w = &wheels[i];
        manual_vec_t v = manual_wheel_velocity(manual_vx, manual_vy, manual_omega, i);
        w->manual_rpm = (v.x*h[i].x + v.y*h[i].y) * rpm_per_mps;
        float projected = w->manual_rpm;
        if (response > 0) {
            float rpm, alignment;
            steer_range_t *range = &steering[i/2].range[i%2];
            float actual = steering[i/2].axes[i%2].angle_mrad * 0.001f;
            if (!reference_wheel(range, v, actual, previous[i], response, &rpm, &alignment)) { return false; }
            /* 補間した操舵軸に合わせて逆向きの駆動力を出さない。 */
            if (response < 1) {
                rpm = rpm*w->manual_rpm > 0 ? copysignf(fminf(fabsf(rpm),fabsf(w->manual_rpm)),rpm) : 0;
            }
            w->manual_rpm = response*rpm + (1-response)*w->manual_rpm;
            if (distribute) { w->manual_rpm = projected; }
        }
        w->manual_ff = gate*f[i]/manual_wheel_force_per_amp(w->feedback.rpm*f[i] < 0);
        if (w->manual_rpm*w->feedback.rpm < 0 &&
            fabsf((float)w->feedback.rpm) > in->reverse_mm_s*0.001f*rpm_per_mps) {
            w->manual_rpm = w->manual_ff = w->integral = 0;
        }
        if (unwind || in->strategy == 2) {
            w->manual_rpm = w->manual_ff = w->amp_hi = w->amp_lo = w->integral = 0;
        }
    }
    return true;
}

/* 連続した円弧でだけ、接線の駆動力と転動方向に直交する横力を別に制限する。 */
static manual_vec_t arc_acceleration(manual_vec_t base, const manual_vec_t h[4],
                                     const float motor[4], float vx, float vy, float limit,
                                     float response, float dt, uint32_t now)
{
    float speed = hypotf(manual_vx, manual_vy);
    float goal = hypotf(vx, vy);
    if (!arc.valid || arc.turns < 2 || arc.elapsed > 0.04f || fabsf(arc.rate) < 0.6f ||
        speed < 0.15f || goal < 0.9f || response <= 0 || limit <= 0 || limit >= 12) { return base; }
    float peak = fmaxf(steering[0].peak_rate,steering[1].peak_rate);
    if (peak > 7 && speed < 1.5f && goal > speed && limit > 3 &&
        base.x*manual_vx+base.y*manual_vy > 0) {
        float gain = fminf(1,(peak-7)/3)*fminf(1,(1.5f-speed)/.5f);
        float scale = 1-gain*(1-3.0f/limit);
        return (manual_vec_t){base.x*scale,base.y*scale};
    }
    float x = manual_vx/speed, y = manual_vy/speed;
    float forward = x*vx + y*vy, cross = x*vy - y*vx;
    /* 可動端で反転する前に制動する。舵軸は時計回り正。 */
    float rate = fabsf(arc.rate);
    float remaining = 100;
    for (unsigned i=0; i<4; ++i) {
        steering_t *board = &steering[i/2];
        steer_range_t *range = &board->range[i%2];
        float angle = board->axes[i%2].angle_mrad;
        float distance = arc.rate > 0 ? angle-range->lower_mrad : range->upper_mrad-angle;
        remaining = fminf(remaining,distance*.001f);
    }
    float brake = manual_brake_ratio*limit;
    float safe = fmaxf(0.12f,(remaining/rate-.18f)*fminf(brake,6.0f));
    if (speed > safe && goal > 0.9f) {
        float tangent = fmaxf(-fminf(brake,6.0f), (safe-speed)/dt);
        float normal = clamp(cross/dt,limit*.5f);
        return (manual_vec_t){x*tangent-y*normal,y*tangent+x*normal};
    }
    if (speed < 0.6f || forward < 0.5f*goal || cross*arc.rate <= 0) { return base; }
    float margin = 1;
    for (unsigned i=0; i<4; ++i) {
        if (!fresh(now,steering[i/2].feedback_ms,20) || !fresh(now,wheels[i].received_ms,10)) { return base; }
        /* 逆転で等価な舵角にも同じ評価を使う。 */
        float error = fabsf(x*h[i].y - y*h[i].x);
        float amps = abs(wheels[i].command_ma)*0.001f;
        float room = (motor[i]-amps)/3.0f;
        margin = fminf(margin, fminf((0.48f-error)/0.30f,room));
        margin = fminf(margin,(12-steering[i/2].peak_rate)/5);
    }
    float blend = response * fmaxf(0,margin) * fminf(1, (goal-0.9f)/0.5f)
                  * fminf(1, (fabsf(arc.rate)-0.6f)/0.8f);
    blend *= fminf(1, fmaxf(0,(goal*fabsf(arc.rate)/limit-1.0f)*4));
    if (blend <= 0) { return base; }
    float normal_limit = fminf(2*limit,12);
    float normal = clamp(cross/dt,normal_limit);
    float tangent = clamp((forward-speed)/0.08f,forward < speed ? brake : limit);
    float ax = x*tangent-y*normal, ay = y*tangent+x*normal;
    /* 追加する成分だけを、全輪に残す静荷重の余裕に応じて縮める。
     * 4点支持時の荷重は加速度の一次式。支持点が減る前の解で補間する。 */
    float load[4], trial[4];
    distribute_load(base.x,base.y,load,true);
    distribute_load(ax,ay,trial,true);
    for (unsigned i=0; i<4; ++i) {
        if (load[i] <= 0.6f) { return base; }
        if (trial[i] < load[i]) { blend = fminf(blend,(load[i]-0.6f)/(load[i]-trial[i])); }
    }
    if (blend <= 0) { return base; }
    return (manual_vec_t){base.x+blend*(ax-base.x),base.y+blend*(ay-base.y)};
}

static bool plan_targets(const upper_input_t *input, float dt, float battery_voltage, float measured_omega, uint32_t now)
{
    float angles[WHEEL_COUNT];
    manual_vec_t headings[WHEEL_COUNT], directions[WHEEL_COUNT], force[WHEEL_COUNT];
    float motoring_current[WHEEL_COUNT];
    float effective_voltage = battery_voltage * manual_c610_voltage_ratio;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        angles[i] = steering[i / 2U].axes[i % 2U].angle_mrad * 0.001f;
        headings[i] = (manual_vec_t){cosf(angles[i]), -sinf(angles[i])};
        float rpm = wheels[i].feedback.rpm;
        float back_emf = fabsf(rpm) / manual_rotor_rpm_per_volt;
        float voltage_limited_current = (effective_voltage - back_emf) / manual_winding_resistance;
        motoring_current[i] = fminf(manual_current_limit, fmaxf(0.0f, voltage_limited_current));
    }
    /* 相対角の帰還は維持し、座標変換と方位PDのP項だけを切り替える。 */
    float control_yaw = input->field_yaw ? app_yaw_deg(now) * 0.01745329252f : manual_yaw;
    float vx = input->manual_vx_mm_s * 0.001f, vy = input->manual_vy_mm_s * 0.001f;
    float limit = input->manual_limit_mm_s * 0.001f;
    float translation = hypotf(vx, vy);
    float demand_limit = limit;
    if (agile_active && input->strategy == 1 && (rolling.turning || rolling.pending)) {
        /* 操舵端で横向きになる輪の負担を抑える。停止要求には速度を足さない。 */
        demand_limit = fminf(limit, 0.09f + 0.05f*input->agility/255.0f);
    }
    if (translation > demand_limit) {
        vx *= demand_limit / translation;
        vy *= demand_limit / translation;
    }
    if (input->manual_world) {
        float c = cosf(control_yaw), s = sinf(control_yaw);
        float forward = c * vx + s * vy;
        vy = -s * vx + c * vy;
        vx = forward;
    }
    float omega = input->manual_omega_mrad_s * 0.001f;
    if (input->manual_heading) {
        float max_omega = input->pad_polar ? input->manual_omega_limit_mrad_s * 0.001f : 1.0f;
        /* 右スティックで目標が動く間だけ指定上限を使い、定方位の外乱補正は1 rad/sに抑える。 */
        if (input->heading_mrad != last_heading_mrad) {
            last_heading_mrad = input->heading_mrad;
            heading_change_ms = now;
            heading_moving = true;
        }
        if (now-heading_change_ms >= 100U) { heading_moving = false; }
        if (!heading_moving) { max_omega = fminf(1, max_omega); }
        omega = app_yaw_heading_rate(input->heading_mrad * 0.001f, control_yaw, measured_omega, max_omega);
    }

    float speed_scale = manual_speed_scale(vx, vy, omega, limit);
    vx *= speed_scale; vy *= speed_scale; omega *= speed_scale;
    /* ボディ座標が回ると、速度一定の旋回でも重心に横加速度が生じる。 */
    float ref_scale = manual_speed_scale(manual_vx, manual_vy, manual_omega, limit);
    manual_vx *= ref_scale; manual_vy *= ref_scale; manual_omega *= ref_scale;
    float rotation_x = -measured_omega * manual_vy, rotation_y = measured_omega * manual_vx;
    float steer_x = vx, steer_y = vy;
    /* 自動操舵だけ、機動性0.6～1でMode 3の応答へ滑らかに移る。 */
    float r = agile_active && input->strategy <= 1 ? fmaxf(0, (input->agility-153)/102.0f) : 0;
    float response = r*r*(3-2*r);
    bool braking = agile_active && hypotf(vx,vy) < 0.001f;
    if (agile_active) { arc_observe(input,dt); }
    if (agile_active && input->strategy == 1 && arc.turns >= 2 && arc.elapsed < .04f &&
        response > 0 && input->manual_accel_mm_s2 < 12000 && !braking) {
        /* 持続する向心加速度には過渡補正の余裕を残す。 */
        float cap = fmaxf(8.0f,input->manual_accel_mm_s2*.0011f);
        float demand = hypotf(vx,vy)*fabsf(arc.rate);
        if (demand > cap) {
            float factor = 1+response*(cap/demand-1);
            vx *= factor;
            vy *= factor;
            steer_x = vx;
            steer_y = vy;
        }
    }
    const float requested_x = vx, requested_y = vy;
    if (agile_active && response < 1) {
        float old = hypotf(manual_vx, manual_vy);
        float goal = hypotf(vx,vy);
        if (goal>=0.001f && input->strategy==1) {
            float g = input->agility/255.0f;
            float lead = input->lead_ms*0.001f*(1+2*g/(1+old));
            float ahead = clamp(arc.rate*lead,0.35f);
            float c = cosf(ahead), s = sinf(ahead);
            steer_x = c*vx-s*vy;
            steer_y = s*vx+c*vy;
        }
        float dot = vx*manual_vx + vy*manual_vy;
        bool sharp = old > 0.001f && dot < 0.7071f*old*goal;
        if (sharp && goal >= 0.001f && input->agility && dot > -0.7071f*old*goal) {
            /* 新方向に力を出せる輪が増えるほど、制動中から次の加速を重ねる。 */
            float support = 0;
            for (unsigned i = 0; i < WHEEL_COUNT; ++i) {
                float projection = (vx*headings[i].x + vy*headings[i].y)/goal;
                support += 0.25f*projection*projection;
            }
            float overlap = (input->agility/255.0f)*support;
            if (overlap > 0.001f) {
                float next = fminf(goal, fmaxf(0, dot/goal) + overlap*old);
                vx *= next/goal;
                vy *= next/goal;
                sharp = false;
            }
        }
        if (goal < 0.001f || sharp) {
            vx = vy = 0;
            braking = true;
            if (goal < 0.001f) {
                /* 停止要求では残った操舵計画を破棄し、制動中の向きを保つ。 */
                steer_x = manual_vx;
                steer_y = manual_vy;
            }
        }
    }
    float ax = (vx - manual_vx) / dt, ay = (vy - manual_vy) / dt;
    if (!input->manual_world) { ax += rotation_x; ay += rotation_y; }
    float accel_limit = input->manual_accel_mm_s2 * 0.001f;
    /* 操舵端での減速・再加速時に荷重が抜けないよう、並進の変化だけを抑える。 */
    if (agile_active && input->strategy==1 && input->speed_mm_s>0) {
        if (rolling.recent && now-rolling.last_turn>=200U) { rolling.recent=false; }
        if (rolling.pending || rolling.turning || rolling.recent) {
            accel_limit = fminf(accel_limit,5.0f);
        }
    }
    if (agile_active && input->strategy==1 && !braking && arc.turns >= 2 &&
        arc.elapsed < .04f && response > 0 && accel_limit < 12) {
        /* 反転前後は実測範囲に対する余裕が少なく、再加速で荷重が抜けやすい。 */
        for (unsigned i=0; i<4; ++i) {
            const steer_range_t *range = &steering[i/2].range[i%2];
            float edge = fminf(angles[i]-range->lower_mrad*.001f,range->upper_mrad*.001f-angles[i]);
            accel_limit = fminf(accel_limit,5+fmaxf(0,edge-3)*5);
        }
    }
    float curve = 0;
    if (agile_active && response < 1 && !braking && arc.valid && fabsf(arc.rate)>0.2f) {
        float goal = hypotf(vx,vy);
        if (goal>0.05f) {
            float ux = vx/goal, uy = vy/goal;
            float forward = ux*manual_vx+uy*manual_vy;
            float cross = ux*manual_vy-uy*manual_vx;
            if (forward>0 && fabsf(cross)<forward) {
                /* 向心加速度を先に確保し、残りを接線加速に使う。 */
                float rate = arc.rate;
                float cap = 0.90f*accel_limit;
                curve = clamp(forward*rate,cap);
                float lateral = clamp(curve-cross/0.12f,cap);
                float tangent = clamp((fminf(goal,cap/fabsf(rate))-forward)/0.12f,
                    sqrtf(fmaxf(0,accel_limit*accel_limit-lateral*lateral)));
                ax = ux*tangent-uy*lateral;
                ay = uy*tangent+ux*lateral;
            }
        }
    }
    manual_vec_t limited = limited_acceleration(ax, ay, accel_limit, dt);
    ax = limited.x;
    ay = limited.y;
    if (response > 0 && response < 1) {
        manual_vec_t direct = limited_acceleration(
            (requested_x-manual_vx)/dt + (input->manual_world ? 0 : rotation_x),
            (requested_y-manual_vy)/dt + (input->manual_world ? 0 : rotation_y), accel_limit, dt);
        /* 生の速度偏差を混ぜると小さな重みでも加速度が飽和するため、制限後に補間する。 */
        ax += response*(direct.x-ax);
        ay += response*(direct.y-ay);
        curve *= 1-response;
    }
    if (agile_active && input->strategy == 1 && !braking) {
        manual_vec_t planned = arc_acceleration((manual_vec_t){ax,ay},headings,motoring_current,
                                                requested_x,requested_y,accel_limit,response,dt,now);
        ax = planned.x;
        ay = planned.y;
    }
    float alpha = clamp((omega - manual_omega) / dt, input->manual_heading ? manual_heading_accel : manual_rate_accel);
    /* 現在の指令から求めた加速だけを100 msで戻す。制動と停止は弱めない。 */
    if (edge_reduction > 0) {
        uint32_t elapsed = now - edge_release_ms;
        if (elapsed >= 100U) { edge_reduction = 0; }
        else {
            float gain = 1 - edge_reduction*(1 - elapsed*.01f);
            if (!braking && ax*manual_vx + ay*manual_vy >= 0) {
                ax *= gain;
                ay *= gain;
                curve *= gain;
            }
            if (alpha*manual_omega >= 0) { alpha *= gain; }
        }
    }
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        manual_vec_t trial = manual_wheel_velocity(manual_vx + (ax - rotation_x) * dt,
            manual_vy + (ay - rotation_y) * dt, manual_omega + alpha * dt, i);
        float speed = hypotf(trial.x, trial.y);
        directions[i] = headings[i];
        if (speed >= 0.001f) {
            float sign = trial.x * headings[i].x + trial.y * headings[i].y < 0.0f ? -1.0f : 1.0f;
            directions[i] = (manual_vec_t){sign * trial.x / speed, sign * trial.y / speed};
        }
    }
    float acceleration_scale = 1.0f;
    if (!manual_forces(ax, ay, alpha, directions, motoring_current, force)) {
        float lo = 0.0f, hi = 1.0f;
        for (unsigned int i = 0; i < 12U; ++i) {
            float middle = (lo + hi) * 0.5f;
            if (manual_forces(ax * middle, ay * middle, alpha * middle, directions, motoring_current, force)) { lo = middle; }
            else { hi = middle; }
        }
        acceleration_scale = lo;
        if (!manual_forces(ax * lo, ay * lo, alpha * lo, directions, motoring_current, force)) { return false; }
    }
    if (agile_active) {
        return agile_targets(input, headings, motoring_current, ax*acceleration_scale, ay*acceleration_scale,
                             alpha*acceleration_scale, rotation_x, rotation_y, dt, limit, steer_x, steer_y, vx, vy, braking, curve*acceleration_scale, response);
    }
    manual_vx += (ax * acceleration_scale - rotation_x) * dt;
    manual_vy += (ay * acceleration_scale - rotation_y) * dt;
    manual_omega += alpha * acceleration_scale * dt;
    speed_scale = manual_speed_scale(manual_vx, manual_vy, manual_omega, limit);
    manual_vx *= speed_scale; manual_vy *= speed_scale; manual_omega *= speed_scale;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        steer_range_t *range = &steering[i / 2U].range[i % 2U];
        manual_vec_t ref = manual_wheel_velocity(manual_vx, manual_vy, manual_omega, i);
        float alignment;
        wheels[i].manual_ff = 0.0f;
        if (!reference_wheel(range, ref, angles[i], range->target_mrad, 1, &wheels[i].manual_rpm, &alignment)) {
            return false;
        }
        if (!input->manual_no_ff) {
            float longitudinal = force[i].x * headings[i].x + force[i].y * headings[i].y;
            bool braking = wheels[i].feedback.rpm * longitudinal < 0.0f;
            wheels[i].manual_ff = clamp(longitudinal * alignment / manual_wheel_force_per_amp(braking), manual_current_limit);
            if (fabsf(wheels[i].manual_ff) > fabsf(wheels[i].manual_peak_ff)) {
                wheels[i].manual_peak_ff = wheels[i].manual_ff;
            }
        }
    }
    return true;
}

/* Mode 5方式1は最新の輪速度に対する等価角を毎周期選び直す。
 * 操舵端から離れる輪は対角の組に分け、もう一組で転がりを維持する。 */
static bool rolling_targets(const float previous[4], uint32_t now)
{
    uint8_t pending = 0, turning = 0;
    float peak = 0;
    for (unsigned i=0; i<4; ++i) {
        steering_t *board = &steering[i/2];
        steer_range_t *r = &board->range[i%2];
        float actual = board->axes[i%2].angle_mrad;
        float error = fabsf(r->target_mrad-actual);
        uint8_t bit = 1U << i;
        if ((rolling.turning & bit) && error > 436.332f) {
            turning |= bit;
        } else if (rolling_crossing(r, previous[i], actual, r->target_mrad)) {
            pending |= bit;
        }
        peak = fmaxf(peak, abs(wheels[i].feedback.rpm));
        if (wheels[i].rpm_unconfirmed) { peak = INFINITY; }
    }
    /* 高速では端で転がしながら通常の加減速制限で減速する。 */
    if (pending && peak <= .23f*rpm_per_mps) {
        uint8_t group = turning ? turning : pending;
        uint8_t diagonal = group & 5U ? 5U : 10U;
        turning |= pending & diagonal;
        pending &= ~diagonal;
    }
    for (unsigned i=0; i<4; ++i) {
        if (!(pending & (1U<<i))) { continue; }
        steer_range_t *r = &steering[i/2].range[i%2];
        /* 次の組も固定せず、最新の等価角を現在側の端まで追う。 */
        float near = previous[i]+remainderf(r->target_mrad-previous[i],3141.59265f);
        r->target_mrad = limit_target(near,r);
    }
    /* 反転対象の全軸が静止し続ける場合の保護。待機側の動きは除く。 */
    if (turning) {
        bool moved = false;
        for (unsigned i=0; i<4; ++i) {
            if ((turning & (1U<<i)) &&
                abs(steering[i/2].axes[i%2].angle_mrad-rolling.origin[i]) > 17) { moved = true; }
        }
        if (turning != rolling.turning || moved) {
            rolling.since = now;
            for (unsigned i=0; i<4; ++i) {
                rolling.origin[i] = steering[i/2].axes[i%2].angle_mrad;
            }
        } else if (now-rolling.since >= 100U) {
            edge_stalled = true;
            return false;
        }
    }
    rolling.pending = pending;
    rolling.turning = turning;
    if (turning) { rolling.last_turn = now; rolling.recent = true; }
    return true;
}

/* Mode 3と方式0の反転では全輪を同じ比率で減速してから操舵する。 */
static bool manual_targets(const upper_input_t *in, float dt, float voltage, float measured, uint32_t now)
{
    bool adaptive = agile_active && in->strategy == 1;
    bool automatic = in->pad_polar && (!agile_active || in->strategy == 0);
    if (!automatic) { edge_phase = TRACKING; edge_reduction = 0; }
    if (!adaptive || in->unwind) { rolling.turning = rolling.pending = 0; }
    edge_stalled = false;
    float previous[4], rpm[4];
    float vx = manual_vx, vy = manual_vy, omega = manual_omega;
    for (unsigned i=0; i<4; ++i) {
        previous[i] = steering[i/2].range[i%2].target_mrad;
        rpm[i] = wheels[i].manual_rpm;
    }
    if (!plan_targets(in, dt, voltage, measured, now)) { return false; }
    if (adaptive && !unwind_active) { return rolling_targets(previous, now); }
    if (!automatic) { return true; }
    float peak = 0;
    bool slow = true;
    float max_error = 0;
    for (unsigned i=0; i<4; ++i) {
        steer_range_t *r = &steering[i/2].range[i%2];
        if (edge_phase == TRACKING && edge_crossing(r, previous[i], r->target_mrad)) {
            /* 再開判定はCANで送る整数mradの目標と同じ値を使う。 */
            for (unsigned j=0; j<4; ++j) { edge_target[j] = roundf(steering[j/2].range[j%2].target_mrad); }
            edge_phase = BRAKING_EDGE;
        }
        peak = fmaxf(peak, fabsf(rpm[i]));
        if (wheels[i].rpm_unconfirmed || abs(wheels[i].feedback.rpm) > 175) { slow = false; }
    }
    if (edge_phase == TRACKING) { return true; }
    float brake = fminf(6, manual_brake_ratio*in->manual_accel_mm_s2*.001f);
    float scale = peak > 0 ? fmaxf(0, 1-brake*dt*rpm_per_mps/peak) : 0;
    if (scale == 0 && slow) { edge_phase = TURNING_EDGE; }
    manual_vx = vx*scale;
    manual_vy = vy*scale;
    manual_omega = omega*scale;
    plan_gate = plan_linear = 0;
    for (unsigned i=0; i<4; ++i) {
        steering_t *board = &steering[i/2];
        board->range[i%2].target_mrad = edge_phase == TURNING_EDGE ? edge_target[i] : previous[i];
        float error = edge_target[i]-board->axes[i%2].angle_mrad;
        max_error = fmaxf(max_error, fabsf(error));
        wheels[i].manual_rpm = rpm[i]*scale;
        wheels[i].manual_ff = wheels[i].integral = 0;
    }
    const float full_mrad = 174.532925f, resume_mrad = 261.799388f;
    if (edge_phase == TURNING_EDGE && max_error <= resume_mrad) {
        edge_reduction = .7f*fmaxf(0, max_error-full_mrad)/(resume_mrad-full_mrad);
        edge_release_ms = now;
        edge_phase = TRACKING;
    }
    return true;
}

motor_debug_status_t app_motor_debug_snapshot(uint32_t now)
{
    motor_debug_status_t result = {
        .encoder_epoch = encoder_epoch,
        .ff_gate = manual_active && agile_active ? plan_gate : 0,
        .accel_ratio = manual_active && agile_active ? plan_linear : 0,
        .vx = manual_active ? manual_vx : 0, .vy = manual_active ? manual_vy : 0,
        .state = app_motor_debug_status(), .mode_active = mode_active,
        .target_rpm = motion == MOTOR_DEBUG_DRIVE ? (int16_t)lroundf(ramped_rpm) : 0,
    };
    if (result.state == MOTOR_DEBUG_READY && power_board_battery_fresh(now) &&
        !app_steer_update_locked() && !app_power_update_locked()) {
        result.can_init = motion_ready(MOTOR_DEBUG_INIT, now, true);
        result.can_steer = motion_ready(MOTOR_DEBUG_STEER, now, true);
        result.can_drive = motion_ready(MOTOR_DEBUG_DRIVE, now, true);
    }
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        const wheel_t *wheel = &wheels[i];
        const steering_t *board = &steering[i / 2U];
        unsigned int axis = i % 2U;
        result.axes[i] = (motor_debug_axis_status_t){
            .drive_age_ms = wheel->samples != 0U ? now - wheel->received_ms : UINT32_MAX,
            .steer_age_ms = board->seen ? now - board->feedback_ms : UINT32_MAX,
            .cal_age_ms = board->calibrated_message ? now - board->calibration_ms : UINT32_MAX,
            .drive_interval_ms = wheel->samples >= 2U ? wheel->interval_ms : UINT32_MAX,
            .steer_interval_ms = board->seen ? board->feedback_interval_ms : UINT32_MAX,
            .rotor_counts = wheel->rotor_counts,
            .rotor_angle = wheel->feedback.angle, .drive_rpm = wheel->feedback.rpm, .drive_raw_current = wheel->feedback.raw_current,
            .drive_command_ma = wheel->command_ma,
            .drive_target_rpm = motion == MOTOR_DEBUG_DRIVE ?
                (int16_t)lroundf(manual_active ? wheel->manual_rpm : ramped_rpm) : 0,
            .drive_ff_ma = (int16_t)lroundf(wheel->manual_ff * 1000.0f),
            .steer_angle_mrad = board->axes[axis].angle_mrad, .steer_current_ma = board->axes[axis].current_ma,
            .steer_target_mrad = (int16_t)lroundf(board->range[axis].target_mrad),
            .steer_initial_mrad = board->calibration[axis].initial_phase_mrad,
            .steer_lower_mrad = board->range[axis].lower_mrad, .steer_upper_mrad = board->range[axis].upper_mrad,
            .steer_state = board->calibration[axis].state, .steer_initialized = board->calibration[axis].initialized,
            .drive_fresh = wheel->samples != 0U && fresh(now, wheel->received_ms, DRIVE_TIMEOUT_MS),
            .steer_fresh = board->seen && fresh(now, board->feedback_ms, ATLAS_TIMEOUT_MS),
            .cal_seen = board->calibrated_message,
            .cal_fresh = board->calibrated_message && fresh(now, board->calibration_ms, CALIBRATION_TIMEOUT_MS),
            .steer_target_valid = board->range_step == RANGE_READ_COUNT && board->seen &&
                fresh(now, board->feedback_ms, ATLAS_TIMEOUT_MS) && board->calibrated_message &&
                board->calibration[axis].initialized && board->axes[axis].angle_mrad != INT16_MIN,
        };
    }
    return result;
}

static void rtt_status(uint32_t now)
{
    unsigned int cal = 0, esc = 0, ranges = 0;
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        const steering_t *board = &steering[i / 2U];
        const wheel_t *wheel = &wheels[i];
        if (steering_fresh(board, now) && board->calibration[i % 2U].initialized &&
            board->axes[i % 2U].angle_mrad != INT16_MIN) { cal |= 1U << i; }
        if (wheel->samples >= 3U && fresh(now, wheel->received_ms, DRIVE_TIMEOUT_MS)) { esc |= 1U << i; }
        if (board->range_step == RANGE_READ_COUNT) { ranges |= 1U << i; }
    }
    char line[192];
    int length = snprintf(line, sizeof(line),
        "MAIN ms=%lu mode=%u state=%u cal=%X esc=%X range=%X target=%d rpm=%d,%d,%d,%d ma=%d,%d,%d,%d boot=%u\n",
        (unsigned long)now, (unsigned int)mode_active, (unsigned int)app_motor_debug_status(), cal, esc, ranges,
        motion == MOTOR_DEBUG_DRIVE ? (int)lroundf(ramped_rpm) : 0,
        wheels[0].feedback.rpm, wheels[1].feedback.rpm, wheels[2].feedback.rpm, wheels[3].feedback.rpm,
        wheels[0].command_ma, wheels[1].command_ma, wheels[2].command_ma, wheels[3].command_ma,
        (unsigned int)app_board_reset_status());
    if (length > 0 && (size_t)length < sizeof(line)) { board_debug_rtt_write(line); }
}

steer_temperature_t app_motor_debug_temperature(uint32_t now)
{
    steer_temperature_t result = {0};
    for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
        unsigned int bus = i / 2U;
        bool current = steering_temperature[bus].seen &&
            fresh(now, steering_temperature[bus].at, CALIBRATION_TIMEOUT_MS);
        result.mv[bus] = current ? steering_temperature[bus].mv : UINT16_MAX;
        result.decic[i] = current ? steering_temperature[bus].value[i % 2U] : INT16_MIN;
        if (current) { result.seen_mask |= 1U << i; }
        if (result.decic[i] != INT16_MIN) { result.valid_mask |= 1U << i; }
    }
    return result;
}

bool app_motor_steer_needs_init(uint32_t now)
{
    if (motion == MOTOR_DEBUG_INIT) { return false; }
    bool needed = false;
    for (unsigned int b = 0; b < BOARD_CAN_COUNT; ++b) {
        const steering_t *board = &steering[b];
        if (!steering_fresh(board, now)) { continue; }
        for (unsigned int i = 0; i < 2U; ++i) {
            if (board->calibration[i].state == 2U) { return false; }
            if (!board->calibration[i].initialized) { needed = true; }
        }
    }
    return needed;
}

bool app_motor_links_fresh(uint32_t now)
{
    for (unsigned b = 0; b < BOARD_CAN_COUNT; ++b) {
        if (!steering[b].seen || !fresh(now, steering[b].feedback_ms, ATLAS_TIMEOUT_MS)) { return false; }
    }
    for (unsigned i = 0; i < WHEEL_COUNT; ++i) {
        if (!wheels[i].samples || !fresh(now, wheels[i].received_ms, DRIVE_TIMEOUT_MS)) { return false; }
    }
    return true;
}

float app_battery_voltage(uint32_t now)
{
    steer_temperature_t t = app_motor_debug_temperature(now);
    uint32_t sum_mv = 0;
    unsigned count = 0;
    for (unsigned b = 0; b < 2; ++b) {
        if (t.mv[b] != UINT16_MAX) {
            sum_mv += t.mv[b];
            ++count;
        }
    }
    return count ? (float)sum_mv / (1000U * count) : NAN;
}

bool app_motor_debug_idle(void)
{
    return motion == MOTOR_DEBUG_OFF && user_switch_read() == USER_SWITCH_NONE;
}

void app_motor_debug_latch_fault(void)
{
    fault = true;
}

static void start_bench(const char *argument, uint32_t now)
{
    if (strlen(argument) != 1U || argument[0] < '0' || argument[0] > '0' + SCUT_BENCH_PROFILE || bench_trace ||
        app_board_reset_status() != BOARD_RESET_READY || app_steer_update_locked() || app_power_update_locked() ||
        !power_board_battery_fresh(now) || !power_board_supply_on() || user_mode_code() != DEBUG_MODE_CODE ||
        !app_motor_debug_idle() || !neutral_seen || !mode_active || fault || any_stop_pending()) {
        board_debug_rtt_write("REJECT bench\n");
        return;
    }
    /* 浮かせたG0の試験では操舵指令を送らず、校正値に依存しない。帰還と故障監視は継続する。 */
    unsigned int profile = (unsigned int)(argument[0] - '0');
    bench_tuning = profile == SCUT_BENCH_PROFILE ? &drive_default : &bench_profiles[profile];
    if (!motion_ready(MOTOR_DEBUG_DRIVE, now, true)) {
        bench_tuning = NULL;
        board_debug_rtt_write("REJECT bench\n");
        return;
    }
    begin_motion(MOTOR_DEBUG_DRIVE, USER_SWITCH_FORWARD, now);
    rtt_motion = true;
    rtt_keep_at = now;
    neutral_seen = false;
    bench_trace = true;
    bench_log_ms = now;
    memset(&bench_tx, 0, sizeof(bench_tx));
    bench_stop_cause = NULL;
    bench_interrupt_axis = 0U;
    bench_interrupt_rpm = 0;
    bench_other_motion = 0;
    board_debug_rtt_write("OK bench\n");
}

const char *app_motor_rtt_calibration(void) { return rtt_calibration; }

/* RTTとUARTで同じ開始条件を使い、校正の継続元だけを分ける。 */
static bool start_allowed(motor_debug_state_t action, uint32_t now, uint8_t selected)
{
    bool upper_calibration = action == MOTOR_DEBUG_INIT && selected <= 2U;
    bool allowed = upper_calibration || (selected == DEBUG_MODE_CODE && neutral_seen && mode_active);
    if (upper_calibration) {
        for (unsigned int i = 0; i < WHEEL_COUNT; ++i) { allowed &= wheel_stopped(&wheels[i], now); }
    }
    return app_board_reset_status() == BOARD_RESET_READY && !app_steer_update_locked() &&
        !app_power_update_locked() && power_board_battery_fresh(now) && app_motor_debug_idle() &&
        allowed && !fault && !any_stop_pending() && !bench_trace && motion_ready(action, now, true);
}

void app_motor_debug_rtt_command(const char *command, uint32_t now, uint8_t selected)
{
    if (strcmp(command, "status") == 0) { rtt_status(now); return; }
    if (strcmp(command, "manual_ff") == 0) {
        char line[104];
        (void)snprintf(line, sizeof(line), "MANUAL FF_PEAK_MA %d,%d,%d,%d\n",
            (int)lroundf(wheels[0].manual_peak_ff * 1000.0f), (int)lroundf(wheels[1].manual_peak_ff * 1000.0f),
            (int)lroundf(wheels[2].manual_peak_ff * 1000.0f), (int)lroundf(wheels[3].manual_peak_ff * 1000.0f));
        board_debug_rtt_write(line);
        return;
    }
    if (strncmp(command, "bench ", 6) == 0) { start_bench(command + 6, now); return; }
    bool init_keep = strcmp(command, "init_keep") == 0;
    if (init_keep || strcmp(command, "keep") == 0) {
        if (rtt_motion && (motion == MOTOR_DEBUG_INIT || (!init_keep && bench_tuning != NULL))) { rtt_keep_at = now; }
        if (init_keep) { board_debug_rtt_write("OK init_keep\n"); }
        return;
    }
    if (strcmp(command, "stop") == 0) {
        if (manual_active || manual_armed) { manual_reason = "STOP"; }
        if (motion != MOTOR_DEBUG_OFF) { begin_stop(now); }
        manual_armed = false;
        board_debug_rtt_write("OK stop\n");
        return;
    }
    bool initialize = strcmp(command, "init") == 0;
    bool positive = strcmp(command, "drive+") == 0;
    if (!initialize && !positive && strcmp(command, "drive-") != 0) { return; }
    motor_debug_state_t action = initialize ? MOTOR_DEBUG_INIT : MOTOR_DEBUG_DRIVE;
    if (!start_allowed(action, now, selected)) {
        board_debug_rtt_write(initialize ? "REJECT init\n" : "REJECT drive\n");
        return;
    }
    user_switch_t command_key = initialize ? USER_SWITCH_CENTER :
        (positive ? USER_SWITCH_FORWARD : USER_SWITCH_BACK);
    begin_motion(action, command_key, now);
    rtt_motion = true;
    rtt_keep_at = now;
    if (initialize) {
        init_mode = selected;
        rtt_calibration = "RUNNING";
        manual_armed = false;
    }
    neutral_seen = false;
    board_debug_rtt_write(initialize ? "OK init\n" : "OK drive\n");
}

static bool motion_released(user_switch_t key, uint32_t now)
{
    if (network_init) { return key != USER_SWITCH_NONE; }
    if (rtt_motion) {
        /* 通信が途絶した校正を継続しない。速度試験は最長2.2秒の単発。 */
        bool timed_out = motion == MOTOR_DEBUG_INIT ?
            !fresh(now, rtt_keep_at, RTT_INIT_KEEPALIVE_MS) :
            !fresh(now, motion_at, RTT_DRIVE_MS);
        if (bench_tuning != NULL && !fresh(now, rtt_keep_at, BENCH_KEEP_MS)) { timed_out = true; }
        return key != USER_SWITCH_NONE || timed_out;
    }
    return key != running_key && (motion != MOTOR_DEBUG_INIT || key != USER_SWITCH_NONE);
}

static void process_manual(uint32_t now, const upper_input_t *input, const yaw_gyro_t *gyro, float battery)
{
    if (input->stop) {
        if (manual_active) { manual_reason = "STOP"; begin_stop(now); send_stops(now); }
        else if (motion_ready(MOTOR_DEBUG_DRIVE, now, true)) {
            manual_armed = true;
            manual_source = input->source;
            field_active = input->field_yaw;
        }
        return;
    }
    bool agile = input->mode == 5U && input->pad_polar;
    if (manual_active && (agile != agile_active || (agile && input->strategy == 2 &&
        (hypotf(manual_vx, manual_vy) > 0.001f || fabsf(manual_omega) > 0.001f)))) {
        begin_stop(now);
        send_stops(now);
        return;
    }
    if (!manual_active) {
        if (!manual_armed) { return; }
        if (!motion_ready(MOTOR_DEBUG_DRIVE, now, true)) { manual_reason = "MOVING"; manual_armed = false; return; }
        begin_motion(MOTOR_DEBUG_DRIVE, USER_SWITCH_NONE, now);
        polar_active = input->pad_polar;
        agile_active = agile;
        manual_active = true;
        manual_reason = "NONE";
        manual_origin = *gyro;
        manual_yaw = 0.0f;
        edge_phase = TRACKING;
        edge_reduction = 0;
        rolling.turning = rolling.pending = 0;
        rolling.recent = false;
        unwind_active = false;
        heading_moving = false;
        last_heading_mrad = 0;
        memset(&arc,0,sizeof arc);
        plan_gate = plan_linear = 0;
        manual_vx = manual_vy = manual_omega = 0.0f;
        for (unsigned int i = 0; i < WHEEL_COUNT; ++i) {
            steering_t *board = &steering[i / 2U];
            unsigned int axis = i % 2U;
            board->range[axis].target_mrad = limit_target(board->axes[axis].angle_mrad, &board->range[axis]);
        }
    }
    manual_yaw = remainderf(gyro->angle_rad - manual_origin.angle_rad, 6.283185307f);
    uint32_t cycle = app_control_cycle();
    uint32_t elapsed = cycle - last_drive_cycle;
    if (elapsed == 0U) { return; }
    last_drive_cycle = cycle;
    float dt = (float)elapsed / (float)APP_CONTROL_FREQUENCY_HZ;
    const char *reason = NULL;
    if (!manual_targets(input, dt, battery, gyro->rate_rad_s, now)) {
        reason = edge_stalled ? "STEER_STALL" : "ANGLE";
    }
    else if (!send_steering(now) || !send_drive(now, elapsed)) { reason = "CAN_TX"; }
    if (reason != NULL) {
        manual_reason = reason;
        begin_stop(now);
        send_stops(now);
    }
}

/* 直前の制御判定を報告する。RTTやボタン操作をJ13の許可と混同しない。 */
j13_drive_state_t app_motor_j13_state(void)
{
    if (app_board_reset_status() == BOARD_RESET_FAILED) { return J13_BOOT_FAILED; }
    if (app_board_reset_status() != BOARD_RESET_READY) { return J13_BOOTING; }
    motor_debug_state_t state = app_motor_debug_status();
    if (state == MOTOR_DEBUG_FAULT) { return J13_FAULT; }
    if (state == MOTOR_DEBUG_INIT) { return J13_CALIBRATING; }
    if (state == MOTOR_DEBUG_STOP) { return J13_WAIT; }
    if (manual_active || manual_armed) {
        if (manual_source != UPPER_CM4) { return J13_OTHER; }
        return manual_active ? J13_ACTIVE : J13_READY;
    }
    return state == MOTOR_DEBUG_DRIVE || state == MOTOR_DEBUG_STEER ? J13_OTHER : J13_WAIT;
}

const char *app_motor_manual_status(void)
{
    return manual_active ? "ACTIVE" : manual_armed ? "READY" : "WAIT";
}

const char *app_motor_manual_reason(void) { return manual_reason; }

int app_motor_manual_yaw_mrad(void)
{
    return manual_active ? (int)lroundf(manual_yaw * 1000.0f) : 0;
}

void app_motor_debug_process(uint32_t now, uint8_t selected, user_switch_t key, bool remote_button)
{
    upper_input_t upper = app_upper_input_read(now);
    bool requested = upper.source == UPPER_CM4 && upper.steer_init && !upper.stop;
    bool rising = requested && !network_latched;
    /* 途絶、完了、開始拒否の後も、明示的な解除を受けるまで再開しない。 */
    if (upper.source == UPPER_CM4) { network_latched = upper.steer_init; }
    if (network_init && (!requested || selected != init_mode || app_steer_update_locked() ||
        app_power_update_locked() || app_board_reset_status() != BOARD_RESET_READY)) {
        begin_stop(now);
        send_stops(now);
    }
    if (remote_button_motion && !remote_button) { begin_stop(now); }
    if (app_steer_update_locked() || app_power_update_locked()) {
        if (manual_active || manual_armed) { manual_reason = "FW_UPDATE"; }
        if (manual_active) { begin_stop(now); send_stops(now); }
        manual_armed = false;
        neutral_seen = false;
        for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) { invalidate_range(&steering[bus]); }
        return;
    }
    if (app_board_reset_status() != BOARD_RESET_READY) {
        if (manual_active || manual_armed) { manual_reason = "BOARD_RESET"; }
        if (manual_active) { begin_stop(now); send_stops(now); }
        manual_armed = false;
        return;
    }
    bool expired = !fresh(now, last_process, LOOP_TIMEOUT_MS);
    last_process = now;
    bool mode = selected == DEBUG_MODE_CODE;
    if (mode != raw_mode) { raw_mode = mode; mode_at = now; }
    if (!mode && mode_active) { mode_active = false; begin_stop(now); }
    if (mode && !mode_active && !fresh(now, mode_at, DEBOUNCE_MS)) {
        mode_active = true;
        begin_stop(now);
    }

    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        board_can_stats_t stats;
        if (board_can_get_stats((board_can_bus_t)bus, &stats) && stats.bus_off_events != 0U) { fault = true; }
    }
    if (fault && !fault_handled) {
        if (manual_active || manual_armed) { manual_reason = "FAULT"; }
        fault_handled = true;
        begin_stop(now);
    }

    if (key != raw_key) { raw_key = key; input_at = now; }
    if (rtt_motion && motion == MOTOR_DEBUG_INIT && selected != init_mode) { begin_stop(now); }

    if (rising && !expired && key == USER_SWITCH_NONE && !remote_button &&
        start_allowed(MOTOR_DEBUG_INIT, now, selected)) {
        begin_motion(MOTOR_DEBUG_INIT, USER_SWITCH_CENTER, now);
        network_init = true;
        init_mode = selected;
        manual_armed = neutral_seen = false;
    }
    yaw_gyro_t gyro;
    float battery = app_battery_voltage(now);
    const char *manual_block = NULL;
    bool polar = upper.source == UPPER_CM4 && upper.pad_polar;
    if ((polar ? selected > 2U : selected != MANUAL_MODE_CODE) ||
        ((manual_active || manual_armed) && selected != manual_mode)) { manual_block = "SW7"; }
    else if (expired) { manual_block = "LOOP"; }
    else if (fault) { manual_block = "FAULT"; }
    else if (key != USER_SWITCH_NONE || fresh(now, input_at, DEBOUNCE_MS)) { manual_block = "BUTTON"; }
    else if ((manual_active || manual_armed) && upper.source != manual_source) {
        manual_block = manual_source == UPPER_CM4 ? "CM4" : "RTT";
    } else if (upper.source == UPPER_CM4 ? (!upper.pad_polar || upper.cm4.age_ms >= MANUAL_LEASE_MS) :
               (upper.source != UPPER_RTT || upper.mode != UPPER_RTT_MANUAL || upper.rtt.age_ms >= MANUAL_LEASE_MS)) {
        manual_block = upper.source == UPPER_CM4 ? "CM4" : "RTT";
    } else if (!power_board_battery_fresh(now) || !power_board_supply_on() ||
               !(battery > 0.0f)) { manual_block = "POWER"; }
    else if (steering[0].range_step != RANGE_READ_COUNT || steering[1].range_step != RANGE_READ_COUNT ||
             (manual_active && interrupted) || !motion_ready(MOTOR_DEBUG_DRIVE, now, false)) { manual_block = "FEEDBACK"; }
    else if (!app_yaw_gyro(now, &gyro) || (manual_active && gyro.epoch != manual_origin.epoch)) {
        manual_block = "IMU";
    }
    if (!manual_block && !upper.stop && (manual_active || manual_armed) &&
        field_active != upper.field_yaw) { manual_block = "FRAME"; }
    if (!manual_block && upper.field_yaw &&
        (!app_yaw_field_ready(now) || (!manual_active && !upper.vision))) { manual_block = "VISION"; }
    if (manual_block != NULL) {
        if (manual_active || manual_armed) { manual_reason = manual_block; }
        if (manual_active) { begin_stop(now); }
        manual_armed = false;
    }

    if (motion != MOTOR_DEBUG_OFF) {
        bool init_finished = motion == MOTOR_DEBUG_INIT &&
            (init_waiting == 0U || !fresh(now, motion_at, INITIALIZE_TIMEOUT_MS));
        const char *cause = NULL;
        if (expired) { cause = "loop-timeout"; }
        else if (interrupted) { cause = bench_stop_cause != NULL ? bench_stop_cause : "interrupted"; }
        else if (!power_board_battery_fresh(now)) { cause = "power-stale"; }
        else if (motion_released(key, now)) {
            cause = key != USER_SWITCH_NONE ? "button" : fresh(now, motion_at, RTT_DRIVE_MS) ? "keep-timeout" : "complete";
        }
        else if (init_finished) { cause = "init-finished"; }
        else if (!motion_ready(motion, now, false)) { cause = "feedback-stale"; }
        if (cause != NULL) {
            if (rtt_motion && motion == MOTOR_DEBUG_INIT && init_finished &&
                strcmp(cause, "init-finished") == 0) {
                rtt_calibration = init_waiting == 0U ? "DONE" : "TIMEOUT";
            }
            bench_stop_cause = cause;
            begin_stop(now);
        }
    }
    send_stops(now);
    if (bench_trace && bench_tuning == NULL && !fresh(now, bench_log_ms, BENCH_LOG_PERIOD_MS)) {
        if (!fresh(now, bench_stop_ms, BENCH_COAST_MS)) {
            board_debug_rtt_write("BENCH END\n");
            bench_trace = false;
        } else { bench_log(now, false, (drive_terms_t){0}); }
    }
    if (bench_trace && bench_tuning == NULL) { return; }
    if (!power_board_battery_fresh(now)) { neutral_seen = false; return; }
    if (fault || any_stop_pending()) { return; }
    if (motion == MOTOR_DEBUG_OFF && (mode_active || selected <= 2U || selected == 8U)) {
        read_ranges(now);
    }
    if (manual_block == NULL && (manual_active || motion == MOTOR_DEBUG_OFF)) {
        manual_mode = selected;
        process_manual(now, &upper, &gyro, battery);
        return;
    }
    if (!mode_active && !network_init && !(rtt_motion && motion == MOTOR_DEBUG_INIT)) { return; }
    if (motion == MOTOR_DEBUG_OFF && !fresh(now, input_at, DEBOUNCE_MS)) {
        if (key == USER_SWITCH_NONE) {
            neutral_seen = true;
        } else if (neutral_seen) {
            motor_debug_state_t action = MOTOR_DEBUG_INIT;
            if (key == USER_SWITCH_LEFT || key == USER_SWITCH_RIGHT) { action = MOTOR_DEBUG_STEER; }
            if (key == USER_SWITCH_FORWARD || key == USER_SWITCH_BACK) { action = MOTOR_DEBUG_DRIVE; }
            neutral_seen = false;
            if (key != USER_SWITCH_INVALID && motion_ready(action, now, true)) {
                begin_motion(action, key, now);
                remote_button_motion = remote_button;
            }
        }
    }
    bool sent = true;
    if (motion == MOTOR_DEBUG_DRIVE) {
        uint32_t cycle = app_control_cycle();
        uint32_t elapsed_cycles = cycle - last_drive_cycle;
        if (elapsed_cycles != 0U) {
            last_drive_cycle = cycle;
            sent = send_drive(now, elapsed_cycles);
        }
    } else if (motion == MOTOR_DEBUG_STEER || motion == MOTOR_DEBUG_INIT) {
        sent = send_steering(now);
    }
    if (!sent) { bench_stop_cause = "can-tx"; begin_stop(now); send_stops(now); }
}

motor_debug_state_t app_motor_debug_status(void)
{
    if (app_board_reset_status() == BOARD_RESET_FAILED) { return MOTOR_DEBUG_FAULT; }
    if (app_board_reset_status() == BOARD_RESET_PENDING) { return MOTOR_DEBUG_WAIT; }
    motor_debug_state_t state = motion;
    if (fault) { state = MOTOR_DEBUG_FAULT; }
    else if (any_stop_pending()) { state = MOTOR_DEBUG_STOP; }
    else if (mode_active && state == MOTOR_DEBUG_OFF) {
        state = neutral_seen ? MOTOR_DEBUG_READY : MOTOR_DEBUG_WAIT;
    }
    return state;
}

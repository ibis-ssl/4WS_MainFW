/* J13またはJ15の受信指令を上位入力へ渡し、取得済みの基板状態を共通feedbackへ格納する。 */
#include "App/app_cm4_uart.h"
#ifdef ATLAS_SLOT
#include "App/app_atlas_update.h"
#endif
#include "App/app_yaw.h"
#include "App/app_motor_debug.h"
#include "App/app_power_features.h"
#include "App/app_upper_input.h"
#include "Board/board_cm4_uart.h"
#include "Board/board_spi_probe.h"
#include "App/app_sub_update.h"
#include "Device/power_board.h"
#include "Protocol/cm4_uart_packet.h"
#include <math.h>
#include <string.h>

enum { FEEDBACK_PERIOD_MS = 8, POWER_TELEMETRY_MAX_AGE_MS = 200 };
_Static_assert((int)CM4_UART_COMMAND_BODY_SIZE == (int)UPPER_PACKET_SIZE, "command payload sizes differ");
static cm4_uart_rx_t rx;
static uint8_t check_counter, tx_sequence;
static uint32_t feedback_at, last_rx;
static bool received;
static struct {
    uint32_t frame_at, accepted_at, changed_at, repeats, lost_at;
    bool seen, accepted, changed, lost;
} link;

app_cm4_link_t app_cm4_link(uint32_t now)
{
    return (app_cm4_link_t){
        .frame_age = link.seen ? now - link.frame_at : UINT32_MAX,
        .accepted_age = link.accepted ? now - link.accepted_at : UINT32_MAX,
        .change_age = link.changed ? now - link.changed_at : UINT32_MAX,
        .checksum_errors = rx.checksum_errors, .repeats = link.repeats, .counter = check_counter
    };
}

bool app_cm4_reset_due(uint32_t now, uint8_t mode, bool inhibited)
{
    /* Orionの通信判定は500 ms、切断継続は500 Hzで3000回超。 */
    if (!link.changed || mode == 2U || inhibited || now - link.frame_at < 500U) {
        link.lost = false;
        return false;
    }
    if (!link.lost) {
        link.lost = true;
        link.lost_at = now;
    }
    return now - link.lost_at >= 6000U;
}

bool app_cm4_uart_recent_rx(uint32_t now)
{
    return received && now - last_rx < UPPER_SOURCE_TIMEOUT_MS;
}

bool app_cm4_uart_init(uint32_t now)
{
    received = false;
    memset(&link, 0, sizeof(link));
    rx.checksum_errors = 0;
    rx.used = check_counter = tx_sequence = 0;
    feedback_at = now;
    return board_cm4_uart_init();
}

static void accept_command(const uint8_t *data, uint32_t now)
{
    link.frame_at = now;
    link.seen = true;
    link.lost = false;
    if (link.accepted && check_counter == data[1]) { ++link.repeats; }
    if (app_upper_input_accept(UPPER_CM4, data, CM4_UART_COMMAND_BODY_SIZE, now)) {
        if (check_counter != data[1]) {
            link.changed_at = now;
            link.changed = true;
        }
        link.accepted = true;
        link.accepted_at = now;
        check_counter = data[1];
    }
}

void app_cm4_uart_receive(uint32_t now)
{
    /* 連続入力でも他のメインループ処理へ戻れるよう、1回のデコード量に上限を設ける。 */
    uint8_t bytes[256];
    bool discontinuity;
    size_t count = board_cm4_uart_read(bytes, sizeof(bytes), &discontinuity);
#ifdef ATLAS_SPI
    if (app_sub_update_locked()) { rx.used = 0; return; }
    /* J13は保守専用。SPIはCSごとに独立して検査し、別転送の断片を連結しない。 */
    for (size_t i = 0; i < count; ++i) {
        if (discontinuity && i == 0) rx.used = 0;
        (void)cm4_uart_rx_byte(&rx, bytes[i]);
#ifdef ATLAS_SLOT
        if (rx.maintenance && app_atlas_request(rx.data, now)) link.lost = false;
#endif
    }
    static cm4_uart_rx_t spi_rx;
    _Static_assert((int)SPI_COMMAND == (int)CM4_UART_COMMAND_SIZE, "SPI command");
    if (!board_spi_read(bytes)) return;
    spi_rx.used = 0;
    for (unsigned i = 0; i < SPI_COMMAND; ++i) {
        if (cm4_uart_rx_byte(&spi_rx, bytes[i])) {
            accept_command(spi_rx.data, now);
            received = true;
            last_rx = now;
        }
    }
    rx.checksum_errors += spi_rx.checksum_errors;
    spi_rx.checksum_errors = 0;
#else
    if (count != 0U) { received = true; last_rx = now; }
    if (discontinuity) { rx.used = 0; }
    for (size_t i = 0; i < count; ++i) {
        if (cm4_uart_rx_byte(&rx, bytes[i])) {
            accept_command(rx.data, now);
        }
#ifdef ATLAS_SLOT
        /* 保守中の照会も切断継続を解除する。走行用の受信時刻は更新しない。 */
        if (rx.maintenance && app_atlas_request(rx.data, now)) link.lost = false;
#endif
    }
#endif
}

static void diag_word(uint8_t *dst, int32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)((uint32_t)value >> 8);
}

static void control_diag(uint8_t *d, const motor_debug_status_t *motor, uint8_t cycle)
{
    d[6] = (uint8_t)lroundf(255 * motor->ff_gate);
    d[7] = (uint8_t)lroundf(255 * motor->accel_ratio);
    for (unsigned i = 0; i < 4; ++i) {
        const motor_debug_axis_status_t *axis = &motor->axes[i];
        diag_word(d+8+2*i, axis->steer_target_valid ? axis->steer_target_mrad : INT16_MIN);
        diag_word(d+16+2*i, axis->drive_ff_ma);
        diag_word(d+24+2*i, axis->drive_command_ma - axis->drive_ff_ma);
        diag_word(d+40+2*i, axis->drive_target_rpm);
        if (i%2 == 0) {
            diag_word(d+32+i, axis->cal_age_ms < 65535 ? axis->cal_age_ms : 65535);
            diag_word(d+36+i, axis->steer_age_ms < 65535 ? axis->steer_age_ms : 65535);
        }
    }
    cm4_uart_finish_diag(d, cycle, check_counter);
}

void app_cm4_uart_feedback(uint32_t now, bool maintenance)
{
#ifdef ATLAS_SLOT
    if (app_atlas_reply()) return;
#endif
    uint32_t elapsed = now - feedback_at;
    if (elapsed < FEEDBACK_PERIOD_MS) { return; }
    feedback_at += elapsed - elapsed % FEEDBACK_PERIOD_MS;
    if (maintenance) { return; }

    cm4_uart_feedback_t feedback = {.battery_v = app_battery_voltage(now), .capacitor_v = NAN, .mouse_quality = NAN};
    power_board_status_t power;
    feedback.imu_yaw_deg = app_yaw_deg(now);
    if (power_board_get_status(POWER_BOARD_CAN_BUS, &power)) {
        if (power.capacitor_valid && now - power.capacitor_ms < POWER_TELEMETRY_MAX_AGE_MS) {
            feedback.capacitor_v = power.capacitor_voltage;
        }
        if (power.temperature_valid && now - power.temperature_ms < POWER_TELEMETRY_MAX_AGE_MS) {
            feedback.fet_c = power.fet_temp;
            feedback.coil_c[0] = power.coil_temp[0];
            feedback.coil_c[1] = power.coil_temp[1];
        }
        if (power.fault_seen && power_board_supply_fault()) {
            feedback.error_id = power.fault_code;
            feedback.error_value = power.fault_value;
        }
    }
    app_power_test_status_t test = app_power_features_status(now);
    feedback.ball_present = test.ball_fresh && test.ball_present;
    app_mouse_status_t mouse;
    for (unsigned i=0; i<4; ++i) { feedback.mouse[i] = NAN; }
    if (app_power_features_mouse(now, &mouse)) {
        feedback.mouse_quality = (float)mouse.quality;
        if (mouse.odom_valid) {
            memcpy(feedback.mouse, mouse.odom, sizeof mouse.odom);
            memcpy(feedback.mouse+2, mouse.step, sizeof mouse.step);
        }
    }

    motor_debug_status_t motor = app_motor_debug_snapshot(now);
    feedback.relative_deg = app_motor_manual_yaw_mrad() * 0.05729578f;
    feedback.vx = motor.vx;
    feedback.vy = motor.vy;
    steer_temperature_t temperature = app_motor_debug_temperature(now);
    for (unsigned int i = 0; i < 4U; ++i) {
        const motor_debug_axis_status_t *axis = &motor.axes[i];
        feedback.current[i] = (uint8_t)lroundf(fabsf(axis->drive_command_ma * 0.01f));
        feedback.motor_rps[i] = axis->drive_fresh ? axis->drive_rpm / 60.0f : NAN;
        /* 連続した高速帰還の有効角は校正済みを含意する。再接続時は校正通知を再要求する。 */
        feedback.steer_mrad[i] = axis->steer_fresh && axis->cal_seen && axis->steer_initialized &&
            axis->steer_state != 2U && axis->steer_state != 6U ?
            axis->steer_angle_mrad : INT16_MIN;
        if ((temperature.valid_mask & (1U << i)) != 0U && temperature.decic[i] > 0) {
            feedback.steer_c[i] = (uint8_t)fminf(255.0f, temperature.decic[i] / 10.0f);
        }
    }
    uint8_t batch[CM4_UART_MOTION_SIZE + CM4_UART_FEEDBACK_SIZE + CM4_UART_STATUS_SIZE +
                  CM4_UART_DIAG_SIZE + CM4_UART_RANGE_SIZE] = {0};
    uint8_t *frame = batch + CM4_UART_MOTION_SIZE;
    uint8_t next_sequence = (uint8_t)(tx_sequence + 1U);
    cm4_uart_encode_feedback(frame, &feedback, check_counter, next_sequence);
    cm4_uart_encode_status(frame + CM4_UART_FEEDBACK_SIZE, next_sequence, (uint8_t)app_motor_j13_state(), check_counter);
    control_diag(frame + CM4_UART_FEEDBACK_SIZE + CM4_UART_STATUS_SIZE, &motor, next_sequence);
    uint8_t *bounds = batch + sizeof(batch) - CM4_UART_RANGE_SIZE;
    bounds[6] = bounds[7] = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const motor_debug_axis_status_t *axis = &motor.axes[i];
        bool valid = axis->steer_target_valid && feedback.steer_mrad[i] != INT16_MIN;
        if (valid) { bounds[6] |= 1U << i; }
        diag_word(bounds+8+4*i, valid ? axis->steer_lower_mrad : INT16_MIN);
        diag_word(bounds+10+4*i, valid ? axis->steer_upper_mrad : INT16_MIN);
    }
    cm4_uart_finish_range(bounds, next_sequence, check_counter);
    /* 計測を先に送り、直後の共通帰還をSBCで補完する。G474は下位バイト先行。 */
    batch[7] = motor.encoder_epoch;
    memcpy(batch+8, &now, 4);
    for (unsigned i=0; i<4; ++i) {
        if (motor.axes[i].drive_fresh && motor.axes[i].drive_age_ms <= 8) { batch[6] |= 1U<<i; }
        memcpy(batch+12+4*i, &motor.axes[i].rotor_counts, 4);
    }
    upper_input_t upper = app_upper_input_read(now);
    uint32_t age = upper.cm4.age_ms + upper.latency_ms + upper.vision_age_ms;
    float diff = NAN;
    diag_word(batch+32, UINT16_MAX);
    if (upper.source == UPPER_CM4 && upper.vision && age <= 500U) {
        batch[6] |= 16U;
        diag_word(batch+28, upper.vision_x_mm);
        diag_word(batch+30, upper.vision_y_mm);
        diag_word(batch+32, age);
        diff = feedback.imu_yaw_deg - upper.vision_yaw_raw * (180.0f/32767.0f);
    }
    yaw_gyro_t gyro;
    diag_word(batch+34, INT16_MIN);
    if (app_yaw_gyro(now, &gyro)) {
        batch[6] |= 32U;
        diag_word(batch+34, lroundf(gyro.rate_rad_s*1000));
    }
    memcpy(batch+36, &diff, 4);
    cm4_uart_finish_motion(batch, next_sequence, check_counter);
#ifdef ATLAS_SPI
    _Static_assert(sizeof(batch) == SPI_BATCH, "SPI feedback");
    board_spi_publish(batch);
    tx_sequence = next_sequence;
#else
    if (board_cm4_uart_write(batch, sizeof(batch))) { tx_sequence = next_sequence; }
#endif
}

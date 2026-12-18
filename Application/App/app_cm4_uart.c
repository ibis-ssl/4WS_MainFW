/* J13の受信指令を上位入力へ渡し、取得済みの基板状態を共通feedbackへ格納する。 */
#include "App/app_cm4_uart.h"
#ifdef ATLAS_SLOT
#include "App/app_atlas_update.h"
#endif
#include "App/app_yaw.h"
#include "App/app_motor_debug.h"
#include "App/app_power_features.h"
#include "App/app_upper_input.h"
#include "Board/board_cm4_uart.h"
#include "Device/power_board.h"
#include "Protocol/cm4_uart_packet.h"
#include <math.h>

enum { FEEDBACK_PERIOD_MS = 8, POWER_TELEMETRY_MAX_AGE_MS = 200 };
_Static_assert((int)CM4_UART_COMMAND_BODY_SIZE == (int)UPPER_PACKET_SIZE, "command payload sizes differ");
static cm4_uart_rx_t rx;
static uint8_t check_counter, tx_sequence;
static uint32_t feedback_at;

bool app_cm4_uart_init(uint32_t now)
{
    rx.used = check_counter = tx_sequence = 0;
    feedback_at = now;
    return board_cm4_uart_init();
}

void app_cm4_uart_receive(uint32_t now)
{
    /* 連続入力でも他のメインループ処理へ戻れるよう、1回のデコード量に上限を設ける。 */
    uint8_t bytes[256];
    bool discontinuity;
    size_t count = board_cm4_uart_read(bytes, sizeof(bytes), &discontinuity);
    if (discontinuity) { rx.used = 0; }
    for (size_t i = 0; i < count; ++i) {
        if (cm4_uart_rx_byte(&rx, bytes[i]) &&
            app_upper_input_accept(UPPER_CM4, rx.data, CM4_UART_COMMAND_BODY_SIZE, now)) {
            check_counter = rx.data[1];
        }
#ifdef ATLAS_SLOT
        if (rx.maintenance) app_atlas_request(rx.data, now);
#endif
    }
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

    cm4_uart_feedback_t feedback = {.battery_v = NAN, .capacitor_v = NAN, .mouse_quality = NAN};
    power_board_status_t power;
    feedback.imu_yaw_deg = app_yaw_deg(now);
    if (power_board_get_status(POWER_BOARD_CAN_BUS, &power)) {
        if (power_board_battery_fresh(now)) { feedback.battery_v = power.battery_voltage; }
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
    if (app_power_features_mouse(now, &mouse)) { feedback.mouse_quality = (float)mouse.quality; }

    motor_debug_status_t motor = app_motor_debug_snapshot(now);
    feedback.relative_deg = app_motor_manual_yaw_mrad() * 0.05729578f;
    feedback.vx = motor.vx;
    feedback.vy = motor.vy;
    steer_temperature_t temperature = app_motor_debug_temperature(now);
    for (unsigned int i = 0; i < 4U; ++i) {
        const motor_debug_axis_status_t *axis = &motor.axes[i];
        feedback.current[i] = (uint8_t)lroundf(fabsf(axis->drive_command_ma * 0.01f));
        feedback.motor_rps[i] = axis->drive_fresh ? axis->drive_rpm / 60.0f : NAN;
        feedback.steer_mrad[i] = axis->steer_fresh && axis->cal_fresh && axis->steer_initialized ?
            axis->steer_angle_mrad : INT16_MIN;
        if ((temperature.valid_mask & (1U << i)) != 0U && temperature.decic[i] > 0) {
            feedback.steer_c[i] = (uint8_t)fminf(255.0f, temperature.decic[i] / 10.0f);
        }
    }
    uint8_t frame[CM4_UART_FEEDBACK_SIZE + CM4_UART_STATUS_SIZE];
    uint8_t next_sequence = (uint8_t)(tx_sequence + 1U);
    cm4_uart_encode_feedback(frame, &feedback, check_counter, next_sequence);
    cm4_uart_encode_status(frame + CM4_UART_FEEDBACK_SIZE, next_sequence, (uint8_t)app_motor_j13_state(), check_counter);
    if (board_cm4_uart_write(frame, sizeof(frame))) { tx_sequence = next_sequence; }
}

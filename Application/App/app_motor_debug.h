#ifndef APP_MOTOR_DEBUG_H
#define APP_MOTOR_DEBUG_H

#include "Board/board_can.h"
#include "Device/user_switch.h"

typedef enum {
    MOTOR_DEBUG_OFF, MOTOR_DEBUG_WAIT, MOTOR_DEBUG_READY, MOTOR_DEBUG_STEER,
    MOTOR_DEBUG_DRIVE, MOTOR_DEBUG_INIT, MOTOR_DEBUG_STOP, MOTOR_DEBUG_FAULT
} motor_debug_state_t;

/* MainのCAN受信振分けと周期送信から呼ぶ。 */
bool app_motor_debug_accept(board_can_bus_t bus, const board_can_frame_t *frame);
bool app_motor_debug_accept_temperature(board_can_bus_t bus, const board_can_frame_t *frame);
typedef struct {
    int16_t decic[4];
    uint16_t mv[2]; /* 基板順。無効、旧形式、期限切れはUINT16_MAX。 */
    uint8_t seen_mask, valid_mask;
} steer_temperature_t;
steer_temperature_t app_motor_debug_temperature(uint32_t now);
/* 有効なステア基板の平均電圧（V）。両方とも無効ならNAN。 */
float app_battery_voltage(uint32_t now);
bool app_motor_links_fresh(uint32_t now);
/* 校正中を除き、有効な通知で未校正の軸がある場合だけtrue。 */
bool app_motor_steer_needs_init(uint32_t now);
bool app_motor_overheat(int16_t steer_decic, int16_t drive_decic);
typedef struct { uint8_t mask; int16_t first_decic; uint8_t first_axis; } motor_heat_t;
motor_heat_t app_motor_heat(void);
void app_motor_debug_rtt_command(const char *command, uint32_t now, uint8_t selected);
const char *app_motor_rtt_calibration(void);
bool app_motor_debug_idle(void);
void app_motor_debug_latch_fault(void);
void app_motor_debug_process(uint32_t now, uint8_t selected, user_switch_t key, bool remote_button);
motor_debug_state_t app_motor_debug_status(void);
typedef enum {
    J13_WAIT = 0, J13_READY = 1, J13_ACTIVE = 2, J13_CALIBRATING = 3,
    J13_FAULT = 4, J13_BOOTING = 5, J13_BOOT_FAILED = 6, J13_OTHER = 7
} j13_drive_state_t;
j13_drive_state_t app_motor_j13_state(void);
const char *app_motor_manual_status(void);
const char *app_motor_manual_reason(void);
int app_motor_manual_yaw_mrad(void);

/* すべりなしを仮定した機体中心の速度。前・左・反時計回りが正。 */
typedef struct { float vx_mps, vy_mps, yaw_rad_s; } motor_wheel_motion_t;
bool app_motor_wheel_motion(uint32_t now, motor_wheel_motion_t *out);

/* UART診断用の最新値。受信済み、鮮度、軸状態で数値の有効性を判定する。 */
typedef struct {
    uint32_t drive_age_ms, steer_age_ms, cal_age_ms;
    uint32_t drive_interval_ms, steer_interval_ms;
    uint16_t rotor_angle;
    uint32_t rotor_counts;
    int16_t drive_rpm, drive_raw_current, drive_command_ma, drive_target_rpm, drive_ff_ma;
    int16_t steer_angle_mrad, steer_target_mrad;
    int16_t steer_initial_mrad, steer_lower_mrad, steer_upper_mrad;
    uint16_t steer_current_ma;
    uint8_t steer_state;
    bool drive_fresh, steer_fresh, cal_seen, cal_fresh, steer_initialized, steer_target_valid;
} motor_debug_axis_status_t;
typedef struct {
    motor_debug_axis_status_t axes[4];
    uint8_t encoder_epoch;
    motor_debug_state_t state;
    float vx, vy, ff_gate, accel_ratio;
    int16_t target_rpm;
    bool mode_active;
    bool can_init, can_steer, can_drive;
} motor_debug_status_t;
motor_debug_status_t app_motor_debug_snapshot(uint32_t now);

#endif

/* 機器取得・表示はmainで行い、500 Hz制御IRQへ待機を持ち込まない。 */
#include "App/app_monitor.h"
#include "App/app_yaw.h"
#include "App/app_motor_debug.h"
#include "App/app_oled_pages.h"
#include "App/app_power_features.h"
#include "Board/board_time.h"
#include "Board/board_debug_rtt.h"
#include "Board/board_user_adc.h"
#include "Board/board_control_timer.h"
#include "Device/imu.h"
#include "Device/oled.h"
#include "Device/orion_can.h"
#include <stddef.h>
volatile app_monitor_status_t app_monitor_status = {.magic = 0x34575331U};
static uint32_t report_ms, retry_ms;
static uint32_t mouse_report_ms, mouse_seen, mouse_sequence, wheel_report_ms;

static void record_mouse(uint32_t now)
{
    if (!board_debug_rtt_mouse_requested(now) || now - mouse_report_ms < 10U) { return; }
    app_mouse_status_t mouse;
    if (!app_power_features_mouse(now, &mouse) || mouse.samples == mouse_seen) { return; }
    /* CAN通知は全件積算し、最新の受信時刻と累積値を最大100 Hzでスナップショットにする。 */
    struct {
        char signature[4];
        uint32_t sequence;
        int64_t x, y;
        uint32_t received_ms;
        uint16_t quality, reserved;
    } frame = {"MOU1", ++mouse_sequence, mouse.x_counts, mouse.y_counts, mouse.received_ms, mouse.quality, 0};
    _Static_assert(sizeof(frame) == 32U, "マウスRTTレコードのサイズ");
    mouse_report_ms = now;
    mouse_seen = mouse.samples;
    board_debug_rtt_write_mouse(&frame, sizeof(frame));
}

static void record_wheel(uint32_t now)
{
    if (!board_debug_rtt_wheel_requested(now) || now - wheel_report_ms < 10U) { return; }
    wheel_report_ms = now;
    struct {
        char signature[4];
        uint32_t timestamp_ms, valid;
        motor_wheel_motion_t motion;
    } frame = {.signature = "WHL1", .timestamp_ms = now};
    _Static_assert(sizeof(frame) == 24U, "車輪RTTレコードのサイズ");
    frame.valid = app_motor_wheel_motion(now, &frame.motion);
    board_debug_rtt_write_wheel(&frame, sizeof(frame));
}

static void record_imu(const imu_status_t *imu)
{
    uint32_t now = board_millis();
    app_yaw_sample(imu, now);
    if (!board_debug_rtt_imu_requested(now)) { return; }
    /* ch1の固定長レコード。時刻はFIFO内の順番から2 ms刻みで割り当てた近似値。 */
    struct {
        char signature[4];
        uint32_t sequence, sampled_ms, errors;
        int16_t accel[3], gyro[3], temperature;
        uint16_t gyro_z_calibrated;
    } frame = {"IMU1", imu->samples, imu->sampled_ms, imu->errors,
               {imu->raw_accel[0], imu->raw_accel[1], imu->raw_accel[2]},
               {imu->raw_gyro[0], imu->raw_gyro[1], imu->raw_gyro[2]},
               imu->raw_temperature, imu->gyro_z_calibrated};
    _Static_assert(sizeof(frame) == 32U, "IMU RTTレコードのサイズ");
    board_debug_rtt_write_imu(&frame, sizeof(frame));
}
void app_monitor_init(void)
{
    imu_init();
    app_yaw_init();
    (void)oled_init();
    report_ms = retry_ms = board_millis();
    mouse_report_ms = wheel_report_ms = report_ms;
    mouse_seen = mouse_sequence = 0U;
}
void app_monitor_accept(board_can_bus_t bus, const board_can_frame_t *frame, bool decode_orion)
{
    if ((unsigned int)bus >= BOARD_CAN_COUNT || frame == NULL) { return; }
    app_oled_pages_observe(bus, frame);
    app_monitor_status.last_id[bus] = frame->id;
    if (decode_orion) { (void)orion_can_accept(bus, frame); }
}
void app_monitor_process(void)
{
    imu_process(record_imu);
    imu_status_t imu;
    if (!imu_get_status(&imu)) { app_yaw_init(); }
    uint32_t now = board_millis();
    record_mouse(now);
    record_wheel(now);
    oled_process();
    now = board_millis();
    oled_status_t display;
    oled_get_status(&display);
    if (!display.ready && (uint32_t)(now - retry_ms) >= 1000U) {
        retry_ms = now; (void)oled_init(); oled_get_status(&display);
    }
    if ((uint32_t)(now - report_ms) < 100U) { return; }
    report_ms = now;
    (void)imu_get_status(&imu);
    /* 奇数は更新中、偶数は完成。SWD読取りでは停止または前後のsequence一致を確認する。 */
    app_monitor_status.sequence++;
    app_monitor_status.uptime_ms = now;
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        board_can_stats_t can;
        (void)board_can_get_stats((board_can_bus_t)bus, &can);
        app_monitor_status.can_rx[bus] = can.rx_received;
        app_monitor_status.can_drop[bus] = can.rx_dropped;
        app_monitor_status.can_lost[bus] = can.rx_lost;
        app_monitor_status.can_busoff[bus] = can.bus_off_events;
        app_monitor_status.orion_rx[bus] = orion_can_received((board_can_bus_t)bus);
    }
    app_monitor_status.imu_who = imu.who_am_i; app_monitor_status.imu_ready = imu.ready;
    app_monitor_status.imu_valid = imu.valid; app_monitor_status.imu_samples = imu.samples;
    app_monitor_status.imu_errors = imu.errors; app_monitor_status.temperature_raw = imu.raw_temperature;
    for (unsigned int i = 0; i < 3U; ++i) {
        app_monitor_status.accel_raw[i] = imu.raw_accel[i]; app_monitor_status.gyro_raw[i] = imu.raw_gyro[i];
    }
    app_monitor_status.oled_address = display.address; app_monitor_status.oled_ready = display.ready;
    app_monitor_status.oled_frames = display.frames; app_monitor_status.oled_errors = display.errors;
    board_user_adc_sample_t sw = {0};
    app_monitor_status.sw_valid = board_user_adc_read(&sw); app_monitor_status.sw_raw = sw.raw;
    board_control_timer_stats_t timer;
    board_control_timer_get_stats(&timer);
    app_monitor_status.control_calls = timer.calls; app_monitor_status.control_overruns = timer.overruns;
    app_monitor_status.control_max_cycles = timer.max_execution_cycles;
    app_monitor_status.sequence++;
    if (!oled_begin()) { return; }
    app_oled_pages_draw(now, &imu);
    (void)oled_commit();
}

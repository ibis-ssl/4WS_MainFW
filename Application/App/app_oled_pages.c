/* SH1106の8行×21桁を使う。上位制御だけ画面を送り、試験操作とは兼用しない。 */
#include "App/app_oled_pages.h"
#include "App/app_yaw.h"
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "App/app_power_features.h"
#include "App/app_power_update.h"
#include "App/app_steer_update.h"
#include "App/app_upper_input.h"
#include "Board/board_gpio.h"
#include "Device/oled.h"
#include "Device/power_board.h"
#include "Device/user_switch.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

typedef enum { HOME, LINKS, REQUEST, VISION, DRIVE, STEER, CAL, LIMITS, POWER, AUX,
               IMU, MOUSE, INPUTS, CAN1, CAN2, SYSTEM, STEER_FW, FW, PAGE_COUNT } page_t;
enum { DEBOUNCE_MS = 30, FW_REPLY_MS = 250, FW_REFRESH_MS = 5000 };
static page_t page;
static uint8_t mode, raw_mode;
static user_switch_t key;
static bool neutral;
static uint32_t key_at, mode_at, fw_poll_at;
static struct { uint32_t crc, requested_at, received_at; uint16_t reply_id; bool pending, seen, valid; } steer_version[2];

static void row(unsigned int index, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void row(unsigned int index, const char *format, ...)
{
    char line[22];
    va_list args;
    va_start(args, format);
    (void)vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    (void)oled_text((uint8_t)index, 0, line);
}

void app_oled_pages_init(void)
{
    mode = raw_mode = UINT8_MAX;
    key = USER_SWITCH_INVALID;
    page = HOME;
    neutral = false;
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        steer_version[bus].pending = steer_version[bus].seen = false;
    }
}

bool app_oled_pages_accept(board_can_bus_t bus, const board_can_frame_t *frame)
{
    if (!steer_version[bus].pending || frame->id != steer_version[bus].reply_id || frame->length != 8U ||
        frame->data[0] != 4U || frame->received_ms - steer_version[bus].requested_at >= FW_REPLY_MS) { return false; }
    steer_version[bus].pending = false;
    steer_version[bus].seen = true;
    steer_version[bus].received_at = frame->received_ms;
    steer_version[bus].valid = frame->data[1] == 0U;
    if (steer_version[bus].valid) {
        const uint8_t *p = frame->data + 4;
        steer_version[bus].crc = (uint32_t)p[0] | (uint32_t)p[1] << 8U | (uint32_t)p[2] << 16U | (uint32_t)p[3] << 24U;
        steer_version[bus].valid = true;
    }
    return true;
}

static void poll_fw(uint32_t now)
{
    if (app_steer_update_locked() || app_power_update_locked()) {
        for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
            steer_version[bus].pending = steer_version[bus].seen = false;
        }
        fw_poll_at = now - FW_REFRESH_MS;
        return;
    }
    if (mode != raw_mode || mode > 2U || (page != FW && page != STEER_FW) || now - fw_poll_at < FW_REFRESH_MS) { return; }
    fw_poll_at = now;
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        uint8_t offset;
        if (!app_board_reset_steer_offset((board_can_bus_t)bus, &offset)) { continue; }
        /* 既存更新プロトコルのアプリCRC読取りだけを使う。 */
        const uint8_t crc_request[8] = {4};
        if (board_can_send_immediate((board_can_bus_t)bus, 0x600U + offset, crc_request, 8)) {
            steer_version[bus].requested_at = now;
            steer_version[bus].reply_id = (uint16_t)(0x602U + offset);
            steer_version[bus].pending = true;
        }
    }
    (void)app_power_version_request();
}

void app_oled_pages_process(uint32_t now, uint8_t dip, user_switch_t pressed)
{
    if (dip != raw_mode) {
        raw_mode = dip;
        mode_at = now;
        neutral = false;
    }
    if (now - mode_at >= DEBOUNCE_MS && mode != raw_mode) { mode = raw_mode; page = HOME; }
    if (pressed != key) { key = pressed; key_at = now; }
    if (mode == raw_mode && mode <= 2U && now - key_at >= DEBOUNCE_MS) {
        if (key == USER_SWITCH_NONE) { neutral = true; }
        else if (neutral) {
            neutral = false;
            if (key == USER_SWITCH_LEFT) { page = (page + PAGE_COUNT - 1U) % PAGE_COUNT; }
            if (key == USER_SWITCH_RIGHT) { page = (page + 1U) % PAGE_COUNT; }
            if (key == USER_SWITCH_CENTER) { page = HOME; }
            if (page == FW || page == STEER_FW) { fw_poll_at = now - FW_REFRESH_MS; }
        }
    }
    poll_fw(now);
}

static const char *rx_mark(bool fresh, uint32_t age)
{
    if (fresh) { return "OK"; }
    return age == UINT32_MAX ? "NO RX" : "STALE";
}

static const char *boot(void)
{
    switch (app_board_reset_status()) {
    case BOARD_RESET_READY: return "OK";
    case BOARD_RESET_FAILED: return "FAIL";
    default: return "WAIT";
    }
}

static void battery_row(unsigned int index, const power_board_status_t *p, uint32_t now)
{
    if (power_board_battery_fresh(now)) {
        if (p->battery_voltage >= 100.0f) { row(index, "VB RANGE"); return; }
        long dv = lroundf(p->battery_voltage * 10.0f);
        row(index, "VB %ld.%ldV PWR %s", dv / 10, labs(dv % 10), power_board_supply_on() ? "ON" : "OFF");
    } else { row(index, "CAN2 POWER %s", rx_mark(false, p->battery_valid ? now - p->battery_ms : UINT32_MAX)); }
}

static void numeric_row(unsigned int index, const char *label, float value, const char *unit)
{
    if (fabsf(value) >= 100000000.0f) { row(index, "%s RANGE", label); }
    else { row(index, "%s %ld %s", label, lroundf(value), unit); }
}

static void capacitor_row(unsigned int index, const power_board_status_t *p, uint32_t now)
{
    if (p->capacitor_valid && now - p->capacitor_ms < 200U) { numeric_row(index, "CAP", p->capacitor_voltage, "V"); }
    else { row(index, "CAP %s", rx_mark(false, p->capacitor_valid ? now - p->capacitor_ms : UINT32_MAX)); }
}

static void ages(const motor_debug_status_t *motor, unsigned int first)
{
    for (unsigned int i = 0; i < 2U; ++i) {
        const motor_debug_axis_status_t *axis = &motor->axes[first + i];
        if (axis->drive_fresh) { row(4 + i, "C610 G%u %uMS", first + i, (unsigned)axis->drive_age_ms); }
        else { row(4 + i, "C610 G%u %s", first + i, rx_mark(false, axis->drive_age_ms)); }
    }
}

static const char *interval(char value[9], bool is_fresh, uint32_t interval_ms)
{
    if (!is_fresh || interval_ms > 9999U) { return "--"; }
    (void)snprintf(value, 9, "%u", (unsigned)interval_ms);
    return value;
}

/* 2軸ずつ下段に並べる。温度の有効期限はRTT・J13と共通。 */
static void steer_temperature_rows(uint32_t now)
{
    steer_temperature_t temp = app_motor_debug_temperature(now);
    for (unsigned int bus = 0; bus < 2U; ++bus) {
        char value[2][9];
        unsigned int first = 2U * bus;
        for (unsigned int i = 0; i < 2U; ++i) {
            unsigned int axis = first + i;
            unsigned int bit = 1U << axis;
            if (!(temp.valid_mask & bit)) {
                (void)snprintf(value[i], sizeof(value[i]), "%s", (temp.seen_mask & bit) ? "N/A" : "NO RX");
                continue;
            }
            int t = temp.decic[axis];
            (void)snprintf(value[i], sizeof(value[i]), "%s%d.%dC", t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10);
        }
        row(6 + bus, "G%u%8s G%u%8s", first, value[0], first + 1U, value[1]);
    }
}

static void cal_rows(const motor_debug_status_t *motor)
{
    for (unsigned int i = 0; i < 4U; ++i) {
        const motor_debug_axis_status_t *a = &motor->axes[i];
        if (a->cal_fresh && a->steer_initialized && a->steer_initial_mrad != INT16_MIN) {
            row(2 + i, "G%u %6d S%u", i, a->steer_initial_mrad, a->steer_state);
        } else if (a->cal_fresh) { row(2 + i, "G%u UNCAL S%u", i, a->steer_state); }
        else { row(2 + i, "G%u %s", i, rx_mark(false, a->cal_age_ms)); }
    }
}

static void upper_pages(uint32_t now, const imu_status_t *imu, const power_board_status_t *p,
                        const motor_debug_status_t *motor, app_power_test_status_t test)
{
    static const char *const titles[PAGE_COUNT] = {
        [HOME] = "UPPER", [LINKS] = "UPPER LINK", [REQUEST] = "UPPER REQUEST", [VISION] = "VISION",
        [DRIVE] = "DRIVE RPM/MA", [STEER] = "STEER MRAD", [CAL] = "STEER CAL MRAD", [LIMITS] = "STEER LIMITS",
        [POWER] = "CAN2 POWER", [AUX] = "DRIB - KICK", [IMU] = "IMU", [MOUSE] = "MOUSE",
        [INPUTS] = "PHYSICAL INPUTS", [CAN1] = "CAN1", [CAN2] = "CAN2", [SYSTEM] = "MAIN STATUS",
        [STEER_FW] = "STEER FIRMWARE", [FW] = "MAIN - POWER FW",
    };
    row(0, "%02u/%02u %s", (unsigned)page + 1U, (unsigned)PAGE_COUNT, titles[page]);

    upper_input_t upper = app_upper_input_read(now);
    const char *source = upper.source == UPPER_RTT ? "RTT" : upper.source == UPPER_CM4 ? "CM4" : "NONE";
    const char *vision = upper.source == UPPER_NONE ? (upper.cm4.accepted || upper.rtt.accepted ? "STALE" : "NO RX") :
        upper.vision ? "OK" : "LOST";
    switch (page) {
    case HOME:
        row(1, "M%u %s C%u R%u HZ", mode, source, upper.cm4.hz, upper.rtt.hz);
        if (upper.source != UPPER_NONE) {
            row(2, "D%u S%u R%u K%u", upper.drive, upper.steer, upper.dribble != 0U, upper.kick != 0U);
            row(3, "VIS %s %uMS", vision, upper.vision_age_ms);
        } else { row(2, "COMMAND NO ACTIVE"); row(3, "VIS %s", vision); }
        if (mode == 2U && upper.mode == UPPER_RTT_MANUAL) {
            row(4, "MANUAL %s", app_motor_manual_status());
        } else {
            const char *reason = upper.stop ? "STOP" : motor->state == MOTOR_DEBUG_FAULT ? "FAULT" : "NO CTRL";
            row(4, "OUT INHIBIT %s", reason);
        }
        battery_row(5, p, now);
        row(6, "B %s C1:%s C2:%s", boot(), app_monitor_status.can_busoff[0] ? "OFF" : "-",
            app_monitor_status.can_busoff[1] ? "OFF" : "-");
        break;
    case LINKS:
        if (upper.cm4.age_ms != UINT32_MAX) { row(1, "CM4 %uHZ %luMS", upper.cm4.hz, (unsigned long)upper.cm4.age_ms % 1000000UL); }
        else { row(1, "CM4 SPI N/A"); }
        row(2, "OK %lu BAD %lu", (unsigned long)upper.cm4.accepted % 100000U, (unsigned long)upper.cm4.rejected % 100000U);
        if (upper.rtt.age_ms != UINT32_MAX) { row(3, "RTT %uHZ %luMS", upper.rtt.hz, (unsigned long)upper.rtt.age_ms % 1000000UL); }
        else { row(3, "RTT NO RX"); }
        row(4, "OK %lu BAD %lu", (unsigned long)upper.rtt.accepted % 100000U, (unsigned long)upper.rtt.rejected % 100000U);
        if (upper.source != UPPER_NONE) {
            row(5, "CMD %u STOP %s", upper.mode, upper.stop ? "ON" : "OFF");
        }
        row(6, "SOURCE %s", source);
        break;
    case REQUEST:
        if (upper.mode == 5U) {
            row(1, "MM/S - MRAD");
            for (unsigned int i = 0; i < 4U; ++i) {
                row(2 + i, "G%u %6ld %6ld", i, (long)upper.wheel_mm_s[i], (long)upper.steer_mrad[i]);
            }
        } else if (upper.mode == 3U) {
            row(2, "SPEED %ld MM/S", (long)upper.speed_mm_s);
            row(3, "HEAD %ld MRAD", (long)upper.heading_mrad);
        } else if (upper.mode == UPPER_RTT_MANUAL) {
            row(2, "%s %s MM/S", upper.manual_world ? "WORLD" : "BODY", app_motor_manual_status());
            row(3, "X%+5ld Y%+5ld", (long)upper.manual_vx_mm_s, (long)upper.manual_vy_mm_s);
            if (upper.manual_heading) { row(4, "HEAD %+ld MRAD", (long)upper.heading_mrad); }
            else { row(4, "W %+ld MRAD/S", (long)upper.manual_omega_mrad_s); }
        } else { row(2, "NO ACTIVE COMMAND"); }
        row(6, "SOURCE %s", source);
        break;
    case VISION: {
        float yaw_deg = app_yaw_deg(now);
        if (isfinite(yaw_deg)) { row(6, "EST %ld MDEG", lroundf(yaw_deg * 1000.0f)); }
        row(1, "%s %s", source, vision);
        if (upper.source != UPPER_NONE) {
            row(2, "AGE %uMS", upper.vision_age_ms);
            row(3, "DELAY %uMS", upper.latency_ms);
            if (upper.vision) {
                row(4, "X %ld Y %ld MM", (long)upper.vision_x_mm, (long)upper.vision_y_mm);
                row(5, "YAW %ld MDEG", lroundf(upper.vision_yaw_raw * (180000.0f / 32767.0f)));
            }
        }
        break;
    }
    case DRIVE:
    case STEER:
        row(1, page == DRIVE ? "ACT RPM - CMD MA" : "ACT - REF");
        for (unsigned int i = 0; i < 4U; ++i) {
            const motor_debug_axis_status_t *a = &motor->axes[i];
            if (page == DRIVE && a->drive_fresh) { row(2 + i, "G%u %6d %6d", i, a->drive_rpm, a->drive_command_ma); }
            else if (page == STEER && a->steer_fresh && a->steer_angle_mrad != INT16_MIN) {
                if (a->steer_target_valid) { row(2 + i, "G%u %6d %6d", i, a->steer_angle_mrad, a->steer_target_mrad); }
                else { row(2 + i, "G%u %6d -", i, a->steer_angle_mrad); }
            } else if (page == STEER && a->steer_fresh) { row(2 + i, "G%u UNCAL", i); }
            else { row(2 + i, "G%u %s", i, rx_mark(false, page == DRIVE ? a->drive_age_ms : a->steer_age_ms)); }
        }
        if (page == STEER) { steer_temperature_rows(now); }
        break;
    case CAL:
        cal_rows(motor); break;
    case LIMITS:
        row(1, "LOW/HIGH MRAD");
        for (unsigned int i = 0; i < 4U; ++i) {
            const motor_debug_axis_status_t *a = &motor->axes[i];
            if (a->steer_target_valid) { row(2 + i, "G%u %6d %6d", i, a->steer_lower_mrad, a->steer_upper_mrad); }
            else { row(2 + i, "G%u WAIT CAL/RPC", i); }
        }
        break;
    case POWER:
        battery_row(2, p, now); capacitor_row(3, p, now);
        if (p->current_valid && now - p->current_ms < 2500U) { numeric_row(4, "IB", p->battery_current * 1000.0f, "MA"); }
        if (p->temperature_valid && now - p->temperature_ms < 2500U) { row(5, "T %u/%u/%u C", p->fet_temp, p->coil_temp[0], p->coil_temp[1]); }
        break;
    case AUX: {
        float rps;
        if (upper.source != UPPER_NONE) { row(2, "REQ DR%u K%u RAW", upper.dribble, upper.kick); }
        if (app_power_features_dribbler(now, &rps)) { numeric_row(3, "DRIB", rps * 60.0f, "RPM"); }
        else { row(3, "DRIB NO FRESH RX"); }
        row(4, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "NO FRESH RX");
        capacitor_row(5, p, now);
        break;
    }
    case IMU:
        row(1, "%s %02X CAL %u/1000", imu->valid ? "OK" : "WAIT", imu->who_am_i, imu->gyro_z_calibration_samples);
        if (imu->valid) {
            row(2, "A %d %d", imu->raw_accel[0], imu->raw_accel[1]);
            row(3, "AZ %d GZ %d", imu->raw_accel[2], imu->raw_gyro[2]);
            row(4, "G %d %d", imu->raw_gyro[0], imu->raw_gyro[1]);
        }
        if (imu->gyro_z_calibrated) { row(5, "Z BIAS %ld MDPS", lroundf(imu->gyro_z_bias_dps * 1000.0f)); }
        if (imu->gyro_z_calibrated && imu->valid) { row(6, "Z CORR %ld MDPS", lroundf(imu->gyro_z_corrected_dps * 1000.0f)); }
        break;
    case MOUSE: {
        app_mouse_status_t mouse;
        bool valid = app_power_features_mouse(now, &mouse);
        row(1, "RX %s", rx_mark(valid, mouse.seen ? now - mouse.received_ms : UINT32_MAX));
        if (valid) { row(2, "X %d Y %d", mouse.dx, mouse.dy); row(3, "QUALITY %u", mouse.quality); }
        if (mouse.seen) { numeric_row(4, "PX", mouse.x_mm, "MM"); numeric_row(5, "PY", mouse.y_mm, "MM"); }
        break;
    }
    case INPUTS: {
        char sw[4] = {0};
        const board_gpio_input_t pins[] = {BOARD_GPIO_INPUT_SW_90, BOARD_GPIO_INPUT_SW_1, BOARD_GPIO_INPUT_SW_2};
        for (unsigned int i = 0; i < 3U; ++i) {
            bool high;
            sw[i] = board_gpio_read_input(pins[i], &high) ? (high ? '1' : '0') : '?';
        }
        row(2, "SW7 %u SW012 %s", raw_mode, sw);
        row(3, "BTN %02X ADC %lu", key, (unsigned long)app_monitor_status.sw_raw);
        row(4, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "NO FRESH RX");
        break;
    }
    case CAN1:
    case CAN2: {
        unsigned int bus = page == CAN1 ? 0U : 1U;
        const motor_debug_axis_status_t *axis = &motor->axes[2U * bus];
        row(1, "RX %lu %s", (unsigned long)app_monitor_status.can_rx[bus], app_monitor_status.can_busoff[bus] ? "BUS OFF" : "LINK");
        row(2, "DROP %lu", (unsigned long)app_monitor_status.can_drop[bus]);
        row(3, "STEER%u %s", bus, rx_mark(axis->steer_fresh, axis->steer_age_ms));
        ages(motor, 2U * bus);
        row(6, "FIFO LOST %lu", (unsigned long)app_monitor_status.can_lost[bus]);
        break;
    }
    case SYSTEM:
        row(1, "BOOT %s", boot());
        row(2, "OVR %lu", (unsigned long)app_monitor_status.control_overruns);
        row(3, "MAX %lu CYCLES", (unsigned long)app_monitor_status.control_max_cycles);
        row(4, "OLED ERR %lu", (unsigned long)app_monitor_status.oled_errors);
        row(5, "IMU ERR %lu", (unsigned long)app_monitor_status.imu_errors);
        break;
    case STEER_FW:
        for (unsigned int i = 0; i < 2U; ++i) {
            if (!steer_version[i].seen) { row(2 + i, "S%u CRC NO RX", i); }
            else if (now - steer_version[i].received_at > FW_REFRESH_MS + FW_REPLY_MS) { row(2 + i, "S%u CRC STALE", i); }
            else if (!steer_version[i].valid) { row(2 + i, "S%u CRC N/A", i); }
            else { row(2 + i, "S%u CRC %08lX", i, (unsigned long)steer_version[i].crc); }
        }
        row(5, "C610 FW N/A");
        break;
    case FW: {
        uint32_t build, crc;
        row(2, "MAIN %s", __DATE__); row(3, "TIME %s", __TIME__);
        if (app_power_version_read(&build, &crc)) {
            row(5, "PWR ID  %08lX", (unsigned long)build); row(6, "PWR CRC %08lX", (unsigned long)crc);
        } else { row(5, "PWR NO RX"); }
        break;
    }
    default: break;
    }
}

static void local_pages(uint32_t now, const power_board_status_t *p,
                        const motor_debug_status_t *motor, app_power_test_status_t test)
{
    if (mode == 3U) {
        static const char *const states[] = {"WAIT", "WAIT", "READY", "STEER", "DRIVE", "INIT", "STOP", "FAULT"};
        row(0, "M3 MOTOR %s", states[motor->state]);
        row(1, "RPM %d PWR %s", motor->target_rpm, !power_board_battery_fresh(now) ? "NO RX" : power_board_supply_on() ? "ON" : "OFF");
        for (unsigned int i = 0; i < 4U; ++i) {
            const motor_debug_axis_status_t *a = &motor->axes[i];
            char angle[7] = "-", value[7] = "-";
            if (a->steer_fresh && a->steer_angle_mrad != INT16_MIN) { (void)snprintf(angle, sizeof(angle), "%d", a->steer_angle_mrad); }
            if (motor->state == MOTOR_DEBUG_STEER && a->steer_target_valid) { (void)snprintf(value, sizeof(value), "%d", a->steer_target_mrad); }
            else if (motor->state != MOTOR_DEBUG_STEER && a->drive_fresh) { (void)snprintf(value, sizeof(value), "%d", a->drive_rpm); }
            row(2 + i, "G%u %6s %6s %c", i, angle, value, a->steer_initialized && a->cal_fresh ? 'I' : '-');
        }
        if (motor->state == MOTOR_DEBUG_STEER) { row(6, "ACT/REF MRAD - I CAL"); }
        else if (app_board_reset_status() != BOARD_RESET_READY) { row(6, "STARTUP %s", boot()); }
        else if (motor->state == MOTOR_DEBUG_READY) {
            row(6, "OK C%u LR%u UD%u", motor->can_init, motor->can_steer, motor->can_drive);
        }
        else { row(6, "MRAD/RPM - I CAL"); }
        row(7, "C CAL L/R ANG U/D RPM");
    } else if (mode == 4U) {
        float rps;
        row(0, "M4 DRIBBLER"); battery_row(1, p, now);
        if (app_power_features_dribbler(now, &rps)) { numeric_row(2, "CAN1", rps * 60.0f, "RPM"); }
        else { row(2, "CAN1 NO FRESH RX"); }
        row(3, "DUTY %u PCT", test.dribbler_duty_percent);
        row(4, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "NO FRESH RX");
        row(5, "%s", test.ready ? "READY" : test.block); row(7, "HOLD C TO RUN");
    } else if (mode == 5U || mode == 6U) {
        row(0, "M%u KICK %s", mode, mode == 5U ? "AUTO" : "MANUAL");
        battery_row(1, p, now); capacitor_row(2, p, now);
        row(3, "CHARGE REQ %s", test.armed ? "100V" : "OFF");
        bool flags_fresh = p->flags_valid && now - p->flags_ms < 200U;
        const char *charge = flags_fresh ? ((p->flags & 0x04U) ? "ON" : "OFF") :
            rx_mark(false, p->flags_valid ? now - p->flags_ms : UINT32_MAX);
        row(4, "CHARGE FB %s", charge);
        row(5, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "NO FRESH RX");
        row(6, "%s", test.ready ? (test.armed ? "READY" : "DISARMED") : test.block);
        row(7, "U ARM L OFF C/D KICK");
    } else if (mode == 7U) {
        row(0, "M7 CAN INTERVAL MS");
        for (unsigned int bus = 0; bus < 2U; ++bus) {
            const motor_debug_axis_status_t *a = &motor->axes[bus * 2U];
            char first[9], second[9], steer[9];
            row(1 + 2U * bus, "CAN%u STEER %s", bus + 1U,
                interval(steer, a->steer_fresh, a->steer_interval_ms));
            row(2 + 2U * bus, "C610 %u/%u %s/%s", 2U*bus, 2U*bus + 1U,
                interval(first, a[0].drive_fresh, a[0].drive_interval_ms),
                interval(second, a[1].drive_fresh, a[1].drive_interval_ms));
        }
        row(5, "IRQ OVR %lu", (unsigned long)app_monitor_status.control_overruns);
        row(6, "MAX %lu CYCLES", (unsigned long)app_monitor_status.control_max_cycles);
    } else if (mode == 8U) {
        row(0, "M8 STEER CAL MRAD"); cal_rows(motor);
        row(7, "CAL START IN M3");
    } else if (mode == 9U) {
        row(0, "M9 POWER - FAULT"); battery_row(1, p, now); capacitor_row(2, p, now);
        if (p->temperature_valid && now - p->temperature_ms < 2500U) { row(3, "T %u/%u/%u C", p->fet_temp, p->coil_temp[0], p->coil_temp[1]); }
        if (p->current_valid && now - p->current_ms < 2500U) { numeric_row(4, "IB", p->battery_current * 1000.0f, "MA"); }
        if (p->fault_seen) { row(5, "POWER FAULT %04X", p->fault_code); }
        else { row(5, "BOOT %s %s", boot(), motor->state == MOTOR_DEBUG_FAULT ? "FAULT" : "-"); }
        if (test.reset_sent) { row(6, "RESET SENT - MAIN RST"); }
        row(7, "FAULT: HOLD C RESET");
    } else { row(0, "MODE %u RESERVED", mode); }
}

void app_oled_pages_draw(uint32_t now, const imu_status_t *imu)
{
    if (mode != raw_mode || mode == UINT8_MAX) { row(0, "SW7 WAIT"); return; }
    power_board_status_t power;
    (void)power_board_get_status(POWER_BOARD_CAN_BUS, &power);
    motor_debug_status_t motor = app_motor_debug_snapshot(now);
    app_power_test_status_t test = app_power_features_status(now);
    if (mode <= 2U) { upper_pages(now, imu, &power, &motor, test); }
    else { local_pages(now, &power, &motor, test); }
}

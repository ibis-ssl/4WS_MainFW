/* SH1106の8行×21桁を使う。上位制御だけ画面を送り、試験操作とは兼用しない。 */
#include "App/app_oled_pages.h"
#include "App/app_yaw.h"
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "App/app_diagnostics.h"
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

#include "App/app_oled_rx.h"
#include "Board/board_time.h"
#include "Board/board_control_timer.h"
#include "Board/board_user_adc.h"
#include "Device/orion_can.h"
#include "Protocol/atlas_motor_packet.h"
#include <string.h>

typedef enum {
    HOME,
    FAULT_LOG,
    CAN1,
    STATS1,
    CAN2,
    STATS2,
    AUX_AGE,
    RAW,
    DRIVE,
    CTRL,
    GAP,
    STEER,
    REF,
    CAL,
    LIMITS,
    POWER,
    SWITCHES,
    VOLTAGES,
    AUX,
    MOUSE,
    LINKS,
    REQUEST,
    VISION,
    SYSTEM,
    IMU,
    INPUTS,
    FW,
    RPC,
    ORION,
    PAGE_COUNT
} page_t;
static const page_t first[] = {HOME, CAN1, DRIVE, STEER, POWER, AUX, LINKS, SYSTEM, FW, PAGE_COUNT};
enum { GROUPS = sizeof(first) / sizeof(first[0]) - 1 };
static unsigned group, selection;
static bool center_pending, center_held;
static uint32_t repeat_at;
enum { DEBOUNCE_MS = 30, FW_REPLY_MS = 250, FW_REFRESH_MS = 5000 };
static page_t page;
static uint8_t mode, raw_mode;
static user_switch_t key;
static bool neutral;
static uint32_t key_at, mode_at, fw_poll_at;
static struct {
    uint32_t crc, requested_at, received_at;
    uint16_t reply_id;
    bool pending, seen, valid;
} steer_version[2];

static void row(unsigned int index, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void row(unsigned int index, const char *format, ...)
{
    char line[22];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(line, sizeof(line), format, args);
    if (length < 0 || length >= (int)sizeof(line)) {
        memcpy(line, "RANGE", 6);
    }
    va_end(args);
    (void)oled_text((uint8_t)index, 0, line);
}

void app_oled_pages_init(void)
{
    mode = raw_mode = UINT8_MAX;
    key = USER_SWITCH_INVALID;
    page = HOME;
    group = selection = 0;
    center_held = center_pending = false;
    app_oled_rx_init(board_millis());
    neutral = false;
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        steer_version[bus].pending = steer_version[bus].seen = false;
    }
}

bool app_oled_pages_accept(board_can_bus_t bus, const board_can_frame_t *frame)
{
    if (!steer_version[bus].pending || frame->id != steer_version[bus].reply_id || frame->length != 8U ||
        frame->data[0] != 4U || frame->received_ms - steer_version[bus].requested_at >= FW_REPLY_MS) {
        return false;
    }
    steer_version[bus].pending = false;
    steer_version[bus].seen = true;
    steer_version[bus].received_at = frame->received_ms;
    steer_version[bus].valid = frame->data[1] == 0U;
    if (steer_version[bus].valid) {
        const uint8_t *p = frame->data + 4;
        steer_version[bus].crc =
            (uint32_t)p[0] | (uint32_t)p[1] << 8U | (uint32_t)p[2] << 16U | (uint32_t)p[3] << 24U;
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
    if (mode != raw_mode || mode > 2U || page != FW || now - fw_poll_at < FW_REFRESH_MS) {
        return;
    }
    fw_poll_at = now;
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        uint8_t offset;
        if (!app_board_reset_steer_offset((board_can_bus_t)bus, &offset)) {
            continue;
        }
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

static void select_page(page_t next, uint32_t now)
{
    page = next;
    selection = 0;
    center_held = center_pending = false;
    if (page == FW) {
        fw_poll_at = now - FW_REFRESH_MS;
    }
}

static void next_item(void)
{
    ++selection;
    board_can_bus_t bus;
    uint16_t id;
    uint8_t length;
    if ((page == FAULT_LOG && !app_oled_fault(selection)) ||
        (page == ORION && !orion_can_select(selection, &bus, &id, &length)) ||
        (page == RAW && selection == RX_COUNT)) {
        selection = 0;
    }
}

void app_oled_pages_process(uint32_t now, uint8_t dip, user_switch_t pressed)
{
    app_oled_rx_tick(now);
    if (dip != raw_mode) {
        raw_mode = dip;
        mode_at = now;
        neutral = center_held = center_pending = false;
    }
    if (now - mode_at >= DEBOUNCE_MS && mode != raw_mode) {
        mode = raw_mode;
        group = 0;
        select_page(HOME, now);
    }
    if (pressed != key) {
        key = pressed;
        key_at = now;
    }
    if (mode == raw_mode && mode <= 2U && now - key_at >= DEBOUNCE_MS) {
        if (key == USER_SWITCH_NONE) {
            if (center_pending) {
                group = 0;
                select_page(HOME, now);
            }
            center_held = false;
            neutral = true;
        } else if (neutral) {
            neutral = false;
            if (key == USER_SWITCH_LEFT || key == USER_SWITCH_RIGHT) {
                group = (group + (key == USER_SWITCH_LEFT ? GROUPS - 1 : 1)) % GROUPS;
                select_page(first[group], now);
            } else if (key == USER_SWITCH_FORWARD || key == USER_SWITCH_BACK) {
                unsigned n = first[group + 1] - first[group];
                unsigned offset = page - first[group];
                select_page(first[group] + (offset + (key == USER_SWITCH_FORWARD ? n - 1 : 1)) % n, now);
            } else if (key == USER_SWITCH_CENTER) {
                if (page == RAW || page == FAULT_LOG || page == ORION) {
                    center_held = center_pending = true;
                    repeat_at = now;
                } else {
                    group = 0;
                    select_page(HOME, now);
                }
            }
        } else if (key == USER_SWITCH_CENTER && center_held && now - repeat_at >= 650U) {
            center_pending = false;
            repeat_at = now;
            next_item();
        }
    }
    poll_fw(now);
}

static const char *rx_mark(bool fresh, uint32_t age)
{
    if (fresh) {
        return "OK";
    }
    return age == UINT32_MAX ? "NO RX" : "STALE";
}

static const char *boot(void)
{
    switch (app_board_reset_status()) {
    case BOARD_RESET_READY:
        return "OK";
    case BOARD_RESET_FAILED:
        return "FAIL";
    default:
        return "WAIT";
    }
}

static void battery_row(unsigned int index, uint32_t now)
{
    float battery = app_battery_voltage(now);
    if (isfinite(battery)) {
        long dv = lroundf(battery * 10.0f);
        row(index, "VB %ld.%ldV PWR %s", dv / 10, dv % 10, power_board_supply_on() ? "ON" : "OFF");
    } else {
        row(index, "VB -- PWR %s", power_board_supply_on() ? "ON" : "OFF");
    }
}

static void numeric_row(unsigned int index, const char *label, float value, const char *unit)
{
    if (fabsf(value) >= 100000000.0f) {
        row(index, "%s RANGE", label);
    } else {
        row(index, "%s %ld %s", label, lroundf(value), unit);
    }
}

static void capacitor_row(unsigned int index, const power_board_status_t *p, uint32_t now)
{
    if (p->capacitor_valid && now - p->capacitor_ms < 200U) {
        numeric_row(index, "CAP", p->capacitor_voltage, "V");
    } else {
        row(index, "CAP %s", rx_mark(false, p->capacitor_valid ? now - p->capacitor_ms : UINT32_MAX));
    }
}

static const char *interval(char value[9], bool is_fresh, uint32_t interval_ms)
{
    if (!is_fresh || interval_ms > 9999U) {
        return "--";
    }
    (void)snprintf(value, 9, "%u", (unsigned)interval_ms);
    return value;
}

static void cal_rows(const motor_debug_status_t *motor)
{
    for (unsigned int i = 0; i < 4U; ++i) {
        const motor_debug_axis_status_t *a = &motor->axes[i];
        if (a->cal_fresh && a->steer_initialized && a->steer_initial_mrad != INT16_MIN) {
            row(2 + i, "G%u %6d S%u", i, a->steer_initial_mrad, a->steer_state);
        } else if (a->cal_fresh) {
            row(2 + i, "G%u UNCAL S%u", i, a->steer_state);
        } else {
            row(2 + i, "G%u %s", i, rx_mark(false, a->cal_age_ms));
        }
    }
}

static uint32_t age(unsigned id, uint32_t now) { return oled_rx[id].dlc ? now - oled_rx[id].at : UINT32_MAX; }

static const char *mark(uint32_t ms, unsigned limit)
{
    return ms == UINT32_MAX ? "--" : ms >= limit ? "STALE" : "OK";
}

static void age_row(unsigned line, unsigned slot, const char *name, uint32_t ms, unsigned limit)
{
    char text[9];
    if (ms == UINT32_MAX) {
        memcpy(text, "--", 3);
    } else if (ms > 999999U) {
        memcpy(text, "STALE", 6);
    } else {
        snprintf(text, sizeof(text), "%lu", (unsigned long)ms);
    }
    row(line, "%03X %-4s %6s %4u", oled_nodes[slot].id, name, text, limit);
    if (ms != UINT32_MAX && ms >= limit) {
        oled_invert_row(line);
    }
}

static void bus_page(unsigned b, uint32_t now, const motor_debug_status_t *motor)
{
    const motor_debug_axis_status_t *a = motor->axes + 2 * b;
    row(1, "ID  NODE AGE   LIMIT");
    age_row(2, G0_RX + 2 * b, b ? "G2" : "G0", a[0].drive_age_ms, 50);
    age_row(3, G1_RX + 2 * b, b ? "G3" : "G1", a[1].drive_age_ms, 50);
    age_row(4, STR0 + b, "STR", a->steer_age_ms, 150);
    age_row(5, CAL0 + b, "CAL", a->cal_age_ms, 2500);
    age_row(6, TMP0 + b, "TMP", age(TMP0 + b, now), 2500);
    age_row(7, b ? BAT : DRIB, b ? "BAT" : "DRB", age(b ? BAT : DRIB, now), 200);
}

static void bus_stats(unsigned b)
{
    board_can_stats_t s;
    if (!board_can_get_stats((board_can_bus_t)b, &s)) {
        return;
    }
    row(1, "RX %lu/S LAST %03X", (unsigned long)oled_bus_hz[b], (unsigned)app_monitor_status.last_id[b]);
    row(2, "TOTAL %lu", (unsigned long)s.rx_received);
    row(3, "DROP %u LOST %u", (unsigned)s.rx_dropped, (unsigned)s.rx_lost);
    row(4, "BAD %u ERR %u", (unsigned)s.rx_invalid, (unsigned)s.rx_errors);
    row(5, "TX %u Q %u", (unsigned)s.tx_submitted, (unsigned)s.tx_buffered);
    row(6, "TX DROP %u ERR %u", (unsigned)s.tx_dropped, (unsigned)s.tx_errors);
    row(7, "BUS OFF %u", (unsigned)s.bus_off_events);
    if (s.bus_off_events) {
        oled_invert_row(7);
    }
}

/* 浮動小数点printfを使わず、小数点以下2桁と負の符号を残す。 */
static void decimal(unsigned line, const char *label, float value, const char *unit)
{
    if (!isfinite(value) || fabsf(value) >= 1000000.0f) {
        row(line, "%s N/A", label);
        return;
    }
    long n = lroundf(fabsf(value) * 100);
    row(line, "%s %s%ld.%02ld %s", label, value < 0 ? "-" : "", n / 100, n % 100, unit);
}

static void orion_values(const orion_value_t *v)
{
    static const char *const names[] = {"ERROR",   "ENCODER", "VOLTAGE", "MOTOR TEMP", "POWER TEMP",
                                        "CURRENT", "BALL",    "MOUSE",   "PARAM"};
    row(3, "%s %u", names[v->kind], v->index);
    if (v->kind == ORION_ERROR) {
        row(4, "SRC %d CODE %04X", (int)v->integer[0], (unsigned)v->integer[1]);
        decimal(5, "VALUE", v->value[0], "");
    } else if (v->kind == ORION_BALL || v->kind == ORION_MOUSE || v->kind == ORION_POWER_TEMP) {
        row(4, "%d %d", (int)v->integer[0], (int)v->integer[1]);
        if (v->kind != ORION_BALL) {
            row(5, "%d", (int)v->integer[2]);
        }
    } else {
        decimal(4, "V0", v->value[0], "");
        if (v->kind == ORION_ENCODER || v->kind == ORION_MOTOR_TEMP) {
            decimal(5, "V1", v->value[1], "");
        }
    }
}

static void raw_page(uint32_t now)
{
    const oled_rx_t *r = &oled_rx[selection];
    const oled_node_t *node = &oled_nodes[selection];
    row(1, "CAN%u ID %03X DLC %u", node->bus + 1, node->id, r->dlc);
    if (!r->dlc) {
        row(2, "--");
        return;
    }
    row(2, "%luMS %uHZ", (unsigned long)(now - r->at), r->hz);
    unsigned limit = selection <= G3_RX ? 50 : selection <= STR1 ? 150 : selection <= TMP1 ? 2500 : 200;
    if (now - r->at >= limit) {
        oled_invert_row(2);
    }
    const uint8_t *d = r->data;
    for (unsigned i = 0; i < r->dlc; ++i) {
        char hex[4];
        snprintf(hex, sizeof(hex), "%02X", d[i]);
        oled_text(6 + i / 4, 3 * (i % 4), hex);
    }
    c610_feedback_t drive;
    atlas_axis_calibration_t cal[2];
    orion_value_t val;
    power_packet_value_t power;
    if (selection <= G3_RX && r->dlc == 8 && c610_decode_feedback(d, &drive)) {
        row(3, "ANGLE %u", drive.angle);
        row(4, "RPM %d", drive.rpm);
        row(5, "I RAW %d", drive.raw_current);
    } else if ((selection == STR0 || selection == STR1) && r->dlc == 8) {
        atlas_axis_feedback_t pair[2];
        atlas_decode_feedback(d, pair);
        row(3, "RAW MRAD / MA");
        for (unsigned i = 0; i < 2; ++i) {
            row(4 + i, "%d %u", pair[i].angle_mrad, pair[i].current_ma);
        }
    } else if ((selection == CAL0 || selection == CAL1) && r->dlc == 8 && atlas_decode_calibration(d, cal)) {
        row(3, "INIT OK STATE CFG");
        for (unsigned i = 0; i < 2; ++i) {
            row(4 + i, "%d %u %u %u", cal[i].initial_phase_mrad, cal[i].initialized, cal[i].state,
                d[4 * i + 2] >> 1);
        }
    } else if ((selection == TMP0 || selection == TMP1) && (r->dlc == 4 || r->dlc == 6)) {
        int16_t temp[2];
        uint16_t mv = atlas_decode_temperature(d, r->dlc, temp);
        row(3, "RAW 0.1C");
        row(4, "%d %d", temp[0], temp[1]);
        if (mv != UINT16_MAX) { row(5, "BAT %u MV", mv); }
        else { row(5, "BAT N/A"); }
    } else if (selection >= BAT && selection <= FLAGS && power_packet_decode(node->id, d, r->dlc, &power)) {
        if (selection == FLAGS) {
            row(3, "FLAGS %02X", power.flags);
        } else if (selection == FET) {
            row(3, "C %u %u %u", d[0], d[1], d[2]);
        } else {
            decimal(3, "VALUE", power.value, selection == IBAT ? "A" : "V");
        }
    } else if (selection >= DRIB && orion_telemetry_decode(node->id, d, r->dlc, &val)) {
        if (selection == DRIB) {
            decimal(3, "ESC RAW", val.value[0], "");
        } else if (selection == BALL1) {
            row(3, "DET %u POS %u", d[0], d[1]);
        } else {
            orion_values(&val);
        }
    } else {
        row(3, "INVALID FRAME");
        oled_invert_row(3);
    }
}

static const char *temperature(char text[9], unsigned i, const steer_temperature_t *t, uint32_t now)
{
    uint32_t ms = age(TMP0 + i / 2, now);
    if (ms >= 2500U) {
        return mark(ms, 2500);
    }
    if (!(t->valid_mask & (1U << i))) {
        return "N/A";
    }
    int n = t->decic[i];
    snprintf(text, 9, "%s%d.%d", n < 0 ? "-" : "", abs(n) / 10, abs(n) % 10);
    return text;
}

static void wheel_page(uint32_t now, const motor_debug_status_t *motor)
{
    steer_temperature_t t = app_motor_debug_temperature(now);
    static const char *const labels[] = {"G    RPM ANGLE    RAW", "G REF ACT RPM CMD MA", "G ID  GAP  AGE MS",
                                         "G MRAD    MA     DEGC", "G ACT REF ERR MRAD",   "G INIT OK STATE CFG",
                                         "G MIN MAX ACT MRAD"};
    row(1, "%s", labels[page - DRIVE]);
    for (unsigned i = 0; i < 4; ++i) {
        const motor_debug_axis_status_t *a = motor->axes + i;
        unsigned y = i + 2;
        bool angle = a->steer_fresh && a->steer_angle_mrad != INT16_MIN;
        if (page <= GAP && !a->drive_fresh) {
            row(y, "%u %03X %s", i, 0x201 + i, mark(a->drive_age_ms, 50));
        } else if (page == DRIVE) {
            row(y, "%u %6d %5u %6d", i, a->drive_rpm, a->rotor_angle, a->drive_raw_current);
        } else if (page == CTRL) {
            row(y, "%u %5d %6d %6d", i, a->drive_target_rpm, a->drive_rpm, a->drive_command_ma);
        } else if (page == GAP) {
            char tmp[9];
            row(y, "%u %03X %4s %4u", i, 0x201 + i, interval(tmp, true, a->drive_interval_ms),
                (unsigned)a->drive_age_ms);
        } else if (page == STEER) {
            char temp[9], act[8], ma[7];
            const char *m = mark(a->steer_age_ms, 150);
            if (angle) {
                snprintf(act, sizeof(act), "%d", a->steer_angle_mrad);
            }
            if (a->steer_fresh && a->steer_current_ma != UINT16_MAX) {
                snprintf(ma, sizeof(ma), "%u", a->steer_current_ma);
            } else {
                snprintf(ma, sizeof(ma), "%s", a->steer_fresh ? "N/A" : m);
            }
            row(y, "%u%6s %5s%7s", i, angle ? act : a->steer_fresh ? "N/A" : m, ma, temperature(temp, i, &t, now));
        } else if (page == CAL) {
            if (!a->cal_fresh) {
                row(y, "%u %s", i, mark(a->cal_age_ms, 2500));
            } else {
                const oled_rx_t *r = &oled_rx[CAL0 + i / 2];
                char cfg =
                    r->dlc == 8 && now - r->at == a->cal_age_ms ? '0' + ((r->data[2 + 4 * (i % 2)] >> 1) & 1) : '-';
                if (a->steer_initialized) {
                    row(y, "%u %6d 1   %u   %c", i, a->steer_initial_mrad, a->steer_state, cfg);
                } else {
                    row(y, "%u  UNCAL 0   %u   %c", i, a->steer_state, cfg);
                }
            }
        } else if (!a->steer_target_valid || !angle) {
            if (angle) {
                row(y, "%u %d WAIT CAL/RPC", i, a->steer_angle_mrad);
            } else {
                row(y, "%u %s", i, a->steer_fresh ? "N/A" : mark(a->steer_age_ms, 150));
            }
        } else if (page == REF) {
            row(y, "%u %d %d %d", i, a->steer_angle_mrad, a->steer_target_mrad,
                a->steer_target_mrad - a->steer_angle_mrad);
        } else {
            row(y, "%u %d %d %d", i, a->steer_lower_mrad, a->steer_upper_mrad, a->steer_angle_mrad);
        }
        if ((page <= GAP && !a->drive_fresh && a->drive_age_ms != UINT32_MAX) ||
            (page == CAL && ((!a->cal_fresh && a->cal_seen) || (a->cal_fresh && a->steer_state == 6))) ||
            (page >= STEER && page != CAL && !a->steer_fresh && a->steer_age_ms != UINT32_MAX)) {
            oled_invert_row(y);
        }
    }
    if (page == STEER || page == CAL) {
        for (unsigned b = 0; b < 2; ++b) {
            uint32_t ms = page == CAL ? motor->axes[2 * b].cal_age_ms : age(TMP0 + b, now);
            if (ms == UINT32_MAX) {
                row(6 + b, "S%u AGE --", b);
            } else if (page == STEER && t.mv[b] != UINT16_MAX) {
                row(6 + b, "S%u %u.%03uV %uMS", b, t.mv[b] / 1000U, t.mv[b] % 1000U, (unsigned)ms);
            } else {
                row(6 + b, "S%u AGE %luMS", b, (unsigned long)ms);
                if (ms >= 2500) {
                    oled_invert_row(6 + b);
                }
            }
        }
    } else if (page == DRIVE) {
        row(6, "ANGLE 0-8191 I RAW");
    } else if (page == CTRL) {
        for (unsigned b = 0; b < 2; ++b) {
            const motor_debug_axis_status_t *a = motor->axes + 2 * b;
            row(6 + b, "FF%u/%u %6d %6d", 2 * b, 2 * b + 1, a[0].drive_ff_ma, a[1].drive_ff_ma);
        }
    }
}

static void upper_pages(uint32_t now, const imu_status_t *imu, const power_board_status_t *p,
                        const motor_debug_status_t *motor, app_power_test_status_t test)
{
    static const char *const titles[PAGE_COUNT] = {
        "HOME",       "FAULT",    "CAN1 AGE MS", "CAN1 STATS",  "CAN2 AGE MS", "CAN2 STATS",   "AUX AGE MS",
        "RX DETAIL",  "C610 RX",  "C610 CTRL",   "C610 TIME",   "STEER RX",    "STEER REF",    "STEER CAL",
        "LIMIT MRAD", "POWER RX", "POWER FLAGS", "BUS VOLTAGE", "ATLAS SUB", "MOUSE",       "UPPER LINK",   "COMMAND",
        "VISION",     "SYSTEM",   "IMU",         "INPUTS",      "FW INFO",     "RPC / UPDATE", "ORION RX"};
    row(0, "%u.%u %s", group + 1, page - first[group] + 1, titles[page]);
    upper_input_t upper = app_upper_input_read(now);
    const char *source = upper.source == UPPER_RTT ? "RTT" : upper.source == UPPER_CM4 ? "SPI" : "NONE";
    const char *vision = upper.source == UPPER_NONE ? (upper.cm4.accepted || upper.rtt.accepted ? "STALE" : "--")
                         : upper.vision             ? "OK"
                                                    : "LOST";
    bool flags = p->flags_valid && now - p->flags_ms < 200;
    bool fault = motor->state == MOTOR_DEBUG_FAULT || power_board_supply_fault();
    switch (page) {
    case HOME: {
        row(1, "SW%u B:%s %s", mode, boot(),
            fault                              ? "FAULT"
            : motor->state == MOTOR_DEBUG_INIT ? "CAL"
                                               : app_motor_manual_status());
        row(2, "%s %uHZ M%u%s", source,
            upper.source == UPPER_RTT   ? upper.rtt.hz
            : upper.source == UPPER_CM4 ? upper.cm4.hz
                                        : 0,
            upper.mode, upper.mode == 5 && upper.pad_polar ? " A1" : "");
        unsigned cal = 0, temp = 0;
        steer_temperature_t t = app_motor_debug_temperature(now);
        for (unsigned i = 0; i < 4; ++i) {
            cal += motor->axes[i].cal_fresh && motor->axes[i].steer_initialized;
            temp += (t.valid_mask >> i) & 1U;
        }
        for (unsigned b = 0; b < 2; ++b) {
            const motor_debug_axis_status_t *a = motor->axes + 2 * b;
            row(3 + b, "C%u S%u %s G%u %s G%u %s", b + 1, b, a->steer_fresh ? "OK" : "--", 2 * b,
                a[0].drive_fresh ? "OK" : "--", 2 * b + 1, a[1].drive_fresh ? "OK" : "--");
            if (app_monitor_status.can_busoff[b] || (app_board_reset_status() == BOARD_RESET_READY &&
                                                     !(a->steer_fresh && a[0].drive_fresh && a[1].drive_fresh))) {
                oled_invert_row(3 + b);
            }
        }
        float battery = app_battery_voltage(now);
        if (isfinite(battery)) {
            long cv = lroundf(battery * 100);
            row(5, "PWR %ld.%02ldV EN%c OUT%c", cv / 100, cv % 100, flags ? '0' + ((p->flags >> 3) & 1) : '-',
                flags ? '0' + ((p->flags >> 4) & 1) : '-');
            if (battery < 22.5f) {
                oled_invert_row(5);
            }
        } else {
            battery_row(5, now);
        }
        row(6, "CAL %u/4 TEMP %u/4", cal, temp);
        if (app_board_reset_status() == BOARD_RESET_FAILED) {
            row(7, "S0 %s S1 %s", app_board_reset_detail(BOARD_CAN_1), app_board_reset_detail(BOARD_CAN_2));
            oled_invert_row(7);
            break;
        }
        row(7, "%s",
            fault                                                ? "FAULT"
            : upper.stop                                         ? "STOP CMD"
            : upper.source == UPPER_NONE                         ? "NO COMMAND"
            : !upper.pad_polar && upper.mode != UPPER_RTT_MANUAL ? "DISPLAY ONLY"
                                                                 : app_motor_manual_reason());
        if (fault) {
            oled_invert_row(7);
        }
        break;
    }
    case FAULT_LOG: {
        const oled_fault_t *f = app_oled_fault(selection);
        motor_heat_t heat = app_motor_heat();
        if (heat.mask) {
            row(1, "HOT G%u %u.%uC M%X", heat.first_axis, heat.first_decic/10U, heat.first_decic%10U, heat.mask);
        } else { row(1, "NOW %s", fault ? "FAULT" : "OK"); }
        if (fault) {
            oled_invert_row(1);
        }
        if (!f) {
            row(2, "HISTORY --");
            break;
        }
        row(2, "LAST C%u %s", f->bus + 1, app_fault_name(f->bus, f->data));
        orion_value_t v;
        if (orion_telemetry_decode(0, f->data, 8, &v)) {
            orion_values(&v);
        } else {
            row(3, "INVALID VALUE");
        }
        row(6, "AGE %luMS", (unsigned long)(now - f->at));
        row(7, "HISTORY %u", selection + 1);
        break;
    }
    case CAN1:
    case CAN2:
        bus_page(page == CAN2, now, motor);
        break;
    case STATS1:
    case STATS2:
        bus_stats(page == STATS2);
        break;
    case AUX_AGE: {
        static const char *const names[] = {"CAP", "IBAT", "TEMP", "FLAG", "DRB1", "BL1", "BL2", "MOUS"};
        for (unsigned i = 0; i < 4; ++i) {
            age_row(i + 1, CAP + i, names[i], age(CAP + i, now), 200);
        }
        for (unsigned i = 0; i < 3; ++i) {
            age_row(i + 5, BALL1 + i, names[5 + i], age(BALL1 + i, now), 200);
        }
        break;
    }
    case RAW:
        raw_page(now);
        break;
    case DRIVE:
    case CTRL:
    case GAP:
    case STEER:
    case REF:
    case CAL:
    case LIMITS:
        wheel_page(now, motor);
        break;
    case POWER: {
        bool hot = p->temperature_valid && now - p->temperature_ms < 200 &&
                   (p->fet_temp > 70 || p->coil_temp[0] > 70 || p->coil_temp[1] > 70);
        bool low = app_battery_voltage(now) < 22.5f;
        const bool seen[] = {p->battery_valid, p->capacitor_valid, p->current_valid, p->temperature_valid};
        const uint32_t at[] = {p->battery_ms, p->capacitor_ms, p->current_ms, p->temperature_ms};
        const float values[] = {p->battery_voltage, p->capacitor_voltage, p->battery_current};
        static const char *const labels[] = {"215 PWR", "216 CAP", "234 IB", "224 TEMP"};
        for (unsigned i = 0; i < 4; ++i) {
            if (!seen[i] || now - at[i] >= 200) {
                row(i + 1, "%s %s", labels[i], seen[i] ? "STALE" : "--");
                if (seen[i]) {
                    oled_invert_row(i + 1);
                }
            } else if (i < 3) {
                decimal(i + 1, labels[i], values[i], i == 2 ? "A" : "V");
            } else {
                row(4, "224 FET %u C", p->fet_temp);
                row(5, "COIL1 %u C", p->coil_temp[0]);
                row(6, "COIL2 %u C", p->coil_temp[1]);
            }
        }
        row(7, "WARN %s%s", low ? "LOW " : hot ? "" : "--", hot ? "HOT" : "");
        if (hot || low) {
            oled_invert_row(7);
        }
        break;
    }
    case VOLTAGES: {
        float battery = app_battery_voltage(now);
        if (isfinite(battery)) { decimal(2, "BAT REF", battery, "V"); }
        else { row(2, "BAT REF --"); }
        steer_temperature_t t = app_motor_debug_temperature(now);
        if (power_board_battery_fresh(now)) {
            decimal(1, "215 PWR", p->battery_voltage, "V");
        } else {
            row(1, "215 PWR %s", p->battery_valid ? "STALE" : "--");
        }
        for (unsigned b = 0; b < 2; ++b) {
            unsigned y = 3 + 2 * b;
            uint32_t ms = age(TMP0 + b, now);
            if (t.mv[b] != UINT16_MAX) {
                row(y, "%03X S%u %u.%03u V", 0x290 + 2 * b, b, t.mv[b] / 1000U, t.mv[b] % 1000U);
            } else {
                row(y, "%03X S%u %s", 0x290 + 2 * b, b, ms == UINT32_MAX ? "--" : ms >= 2500 ? "STALE" : "N/A");
            }
            if (ms != UINT32_MAX) { row(y + 1, "AGE %luMS", (unsigned long)ms); }
        }
        if (t.mv[0] != UINT16_MAX && t.mv[1] != UINT16_MAX) {
            row(7, "S0-S1 %d MV", (int)t.mv[0] - t.mv[1]);
        }
        break;
    }
    case SWITCHES: {
        static const char *const bits[] = {"BOOST PWM", "KICK PWM", "CHARGE EN", "POWER EN", "OUTPUT PIN"};
        row(1, "MAIN REQ %s", power_board_supply_status());
        if (flags) {
            row(2, "244 FLAGS %02X %uMS", p->flags, (unsigned)(now - p->flags_ms));
        } else {
            row(2, "244 %s", p->flags_valid ? "STALE" : "--");
            if (p->flags_valid) {
                oled_invert_row(2);
            }
        }
        for (unsigned i = 0; i < 5; ++i) {
            row(3 + i, "%-12s %c", bits[i], flags ? '0' + ((p->flags >> i) & 1) : '-');
        }
        break;
    }
    case AUX: {
        orion_value_t v;
        if (age(DRIB, now) < 200 && orion_telemetry_decode(0x204, oled_rx[DRIB].data, oled_rx[DRIB].dlc, &v)) {
            decimal(1, "ESC RAW", v.value[0], "");
        } else {
            row(1, "C1 DRIB %s", age(DRIB, now) < 200 ? "N/A" : mark(age(DRIB, now), 200));
        }
        const oled_rx_t *voltage = &oled_rx[SUB_VOLT];
        uint32_t elapsed = age(SUB_VOLT, now);
        if (elapsed < 200 && orion_telemetry_decode(0x214, voltage->data, voltage->dlc, &v)) {
            decimal(2, "214 SUB", v.value[0], "V");
        } else {
            row(2, "214 SUB %s", elapsed < 200 ? "N/A" : mark(elapsed, 200));
        }
        row(3, "DUTY %u PCT", test.dribbler_duty_percent);
        for (unsigned b = 0; b < 2; ++b) {
            const oled_rx_t *r = &oled_rx[BALL1 + b];
            uint32_t ms = age(BALL1 + b, now);
            if (ms < 200 && r->dlc == 8) {
                row(4 + b, b ? "C%u B0 %u B1 %u" : "C%u DET %u POS %u", b + 1, r->data[0], r->data[1]);
            } else {
                row(4 + b, "C%u BALL %s", b + 1, ms < 200 ? "N/A" : mark(ms, 200));
                if (ms != UINT32_MAX) {
                    oled_invert_row(4 + b);
                }
            }
        }
        if (upper.source != UPPER_NONE) {
            row(6, "REQ DR%u K%u RAW", upper.dribble, upper.kick);
        }
        row(7, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "--");
        break;
    }
    case MOUSE: {
        app_mouse_status_t m;
        bool ok = app_power_features_mouse(now, &m);
        if (ok) {
            row(1, "241 Q%u AGE %uMS", m.quality, (unsigned)(now - m.received_ms));
            row(2, "DX %d DY %d", m.dx, m.dy);
        } else {
            row(1, "241 %s", m.seen ? "STALE" : "--");
        }
        if (m.seen) {
            if (m.x_counts >= INT32_MIN && m.x_counts <= INT32_MAX) {
                row(3, "SUM X %ld", (long)m.x_counts);
            }
            if (m.y_counts >= INT32_MIN && m.y_counts <= INT32_MAX) {
                row(4, "SUM Y %ld", (long)m.y_counts);
            }
            numeric_row(5, "X", m.x_mm, "MM");
            numeric_row(6, "Y", m.y_mm, "MM");
            row(7, "N%lu 400CPI", (unsigned long)m.samples);
        }
        break;
    }
    case LINKS:
        if (upper.cm4.age_ms != UINT32_MAX) {
            row(1, "SPI %uHZ %luMS", upper.cm4.hz, (unsigned long)upper.cm4.age_ms % 1000000UL);
        } else {
            row(1, "SPI --");
        }
        row(2, "OK %lu BAD %lu", (unsigned long)upper.cm4.accepted % 100000U,
            (unsigned long)upper.cm4.rejected % 100000U);
        if (upper.rtt.age_ms != UINT32_MAX) {
            row(3, "RTT %uHZ %luMS", upper.rtt.hz, (unsigned long)upper.rtt.age_ms % 1000000UL);
        } else {
            row(3, "RTT --");
        }
        row(4, "OK %lu BAD %lu", (unsigned long)upper.rtt.accepted % 100000U,
            (unsigned long)upper.rtt.rejected % 100000U);
        if (upper.source != UPPER_NONE) {
            row(5, "CMD %u STOP %u INIT %u", upper.mode, upper.stop, upper.steer_init);
            row(7, "VISION %u", upper.vision);
        }
        row(6, "SOURCE %s", source);
        break;
    case REQUEST:
        if (upper.mode == 5U && upper.pad_polar) {
            row(1, "A1 V%ld DIR%ld", (long)upper.speed_mm_s, (long)upper.direction_mrad);
            row(2, "AGI %u YAW %u", upper.agility, upper.yaw_priority);
            row(3, "STRAT %u LEAD %uMS", upper.strategy, upper.lead_ms);
            row(4, "REV %uMM/S UNW %u", upper.reverse_mm_s, upper.unwind);
            row(5, "BASE MRAD V MM/S");
            for (unsigned i = 0; i < 4; i += 2) {
                row(6 + i / 2, "G%u %ld G%u %ld", i, (long)upper.steer_mrad[i], i + 1,
                    (long)upper.steer_mrad[i + 1]);
            }
            break;
        } else if (upper.mode == 5U) {
            row(1, "MM/S - MRAD");
            for (unsigned int i = 0; i < 4U; ++i) {
                row(2 + i, "G%u %6ld %6ld", i, (long)upper.wheel_mm_s[i], (long)upper.steer_mrad[i]);
            }
        } else if (upper.mode == 3U) {
            row(1, "DIR %ld MRAD", (long)upper.direction_mrad);
            row(2, "SPEED %ld MM/S", (long)upper.speed_mm_s);
            row(3, "HEAD %ld MRAD", (long)upper.heading_mrad);
        } else if (upper.mode == UPPER_RTT_MANUAL) {
            row(2, "%s %s MM/S", upper.manual_world ? "WORLD" : "BODY", app_motor_manual_status());
            row(3, "X%+5ld Y%+5ld", (long)upper.manual_vx_mm_s, (long)upper.manual_vy_mm_s);
            if (upper.manual_heading) {
                row(4, "HEAD %+ld MRAD", (long)upper.heading_mrad);
            } else {
                row(4, "W %+ld MRAD/S", (long)upper.manual_omega_mrad_s);
            }
        } else {
            row(2, "NO ACTIVE COMMAND");
        }
        row(6, "SOURCE %s", source);
        break;
    case VISION: {
        float yaw_deg = app_yaw_deg(now);
        if (isfinite(yaw_deg)) {
            row(6, "EST %ld MDEG", lroundf(yaw_deg * 1000.0f));
        }
        row(1, "%s %s", source, vision);
        if (app_motor_j13_state() == J13_ACTIVE) {
            row(7, "REL %d MRAD", app_motor_manual_yaw_mrad());
        }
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
    case IMU:
        row(1, "%s %02X CAL %u/1000", imu->valid ? "OK" : "WAIT", imu->who_am_i, imu->gyro_z_calibration_samples);
        if (imu->valid) {
            decimal(7, "TEMP", imu->temperature_c, "C");
            row(2, "A %d %d", imu->raw_accel[0], imu->raw_accel[1]);
            row(3, "AZ %d GZ %d", imu->raw_accel[2], imu->raw_gyro[2]);
            row(4, "G %d %d", imu->raw_gyro[0], imu->raw_gyro[1]);
        }
        if (imu->gyro_z_calibrated) {
            row(5, "Z BIAS %ld MDPS", lroundf(imu->gyro_z_bias_dps * 1000.0f));
        }
        if (imu->gyro_z_calibrated && imu->valid) {
            row(6, "Z CORR %ld MDPS", lroundf(imu->gyro_z_corrected_dps * 1000.0f));
        }
        break;
    case INPUTS: {
        char sw[4] = {0};
        const board_gpio_input_t pins[] = {BOARD_GPIO_INPUT_SW_90, BOARD_GPIO_INPUT_SW_1, BOARD_GPIO_INPUT_SW_2};
        for (unsigned int i = 0; i < 3U; ++i) {
            bool high;
            sw[i] = board_gpio_read_input(pins[i], &high) ? (high ? '1' : '0') : '?';
        }
        row(1, "DIP0123 %u%u%u%u", !(raw_mode & 1), !(raw_mode & 2), !(raw_mode & 4), !(raw_mode & 8));
        row(2, "SW7 %u SW012 %s", raw_mode, sw);
        if (app_monitor_status.sw_valid) {
            row(3, "BTN %02X ADC %lu", key, (unsigned long)app_monitor_status.sw_raw);
        } else {
            row(3, "ADC N/A");
        }
        row(4, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "NO FRESH RX");
        break;
    }
    case SYSTEM: {
        board_control_timer_stats_t timer;
        board_control_timer_get_stats(&timer);
        row(1, "BOOT %s 500HZ", boot());
        row(2, "OVR %lu", (unsigned long)timer.overruns);
        row(3, "MAX %lu CYCLES", (unsigned long)timer.max_execution_cycles);
        row(4, "LATE %lu US", (unsigned long)timer.max_entry_delay_us);
        row(5, "OLED ERR %lu", (unsigned long)app_monitor_status.oled_errors);
        row(6, "IMU ERR %lu", (unsigned long)app_monitor_status.imu_errors);
        row(7, "ADC ERR %lu", (unsigned long)board_user_adc_error_count());
        break;
    }
    case FW: {
        uint32_t build, crc;
        row(1, "MAIN %s", __DATE__);
        for (unsigned i = 0; i < 2; ++i) {
            if (!steer_version[i].seen) {
                row(2 + i, "S%u CRC --", i);
            } else if (now - steer_version[i].received_at > FW_REFRESH_MS + FW_REPLY_MS) {
                row(2 + i, "S%u CRC STALE", i);
            } else if (!steer_version[i].valid) {
                row(2 + i, "S%u CRC N/A", i);
            } else {
                row(2 + i, "S%u CRC %08lX", i, (unsigned long)steer_version[i].crc);
            }
        }
        row(4, "TIME %s", __TIME__);
        if (app_power_version_read(&build, &crc)) {
            row(5, "PWR ID  %08lX", (unsigned long)build);
            row(6, "PWR CRC %08lX", (unsigned long)crc);
        } else {
            row(5, "PWR --");
        }
        row(7, "C610 FW N/A");
        break;
    }
    case RPC: {
        for (unsigned b = 0; b < 2; ++b) {
            uint8_t offset;
            if (app_board_reset_steer_offset((board_can_bus_t)b, &offset)) {
                row(1 + b, "S%u RESET OK OFF %u", b, offset);
            } else {
                row(1 + b, "S%u RESET %s", b, boot());
            }
        }
        steer_update_status_t s = app_steer_update_status();
        power_update_status_t u = app_power_update_status();
        row(3, "S%u ST%u STEP%u ERR%u", s.board, s.state, s.step, s.error);
        row(4, "%luB CRC %08lX", (unsigned long)s.written, (unsigned long)s.image_crc);
        row(5, "PWR ST%u STEP%u ERR%u", u.state, u.step, u.error);
        row(6, "%luB CRC %08lX", (unsigned long)u.written, (unsigned long)u.crc);
        row(7, "ST 3 DONE 4 FAIL");
        if (s.error) {
            oled_invert_row(3);
        }
        if (u.error) {
            oled_invert_row(5);
        }
        break;
    }
    case ORION: {
        board_can_bus_t bus;
        uint16_t id;
        uint8_t dlc;
        if (!orion_can_select(selection, &bus, &id, &dlc)) {
            row(1, "NO COMPAT RX");
            break;
        }
        orion_can_sample_t sample;
        (void)orion_can_read(bus, id, now, UINT32_MAX, &sample);
        row(1, "CAN%u ID %03X DLC %u", bus + 1, id, dlc);
        row(2, "AGE %luMS", (unsigned long)(now - sample.received_ms));
        orion_values(&sample.value);
        row(6, "COUNT %lu", (unsigned long)sample.count);
        row(7, "LAST RX COMPAT");
        break;
    }
    default:
        break;
    }
}

static void local_pages(uint32_t now, const power_board_status_t *p, const motor_debug_status_t *motor,
                        app_power_test_status_t test)
{
    if (mode == 3U) {
        static const char *const states[] = {"WAIT", "WAIT", "READY", "STEER", "DRIVE", "INIT", "STOP", "FAULT"};
        row(0, "M3 MOTOR %s", states[motor->state]);
        row(1, "RPM %d PWR %s", motor->target_rpm,
            !power_board_battery_fresh(now) ? "NO RX"
            : power_board_supply_on()       ? "ON"
                                            : "OFF");
        for (unsigned int i = 0; i < 4U; ++i) {
            const motor_debug_axis_status_t *a = &motor->axes[i];
            char angle[7] = "-", value[7] = "-";
            if (a->steer_fresh && a->steer_angle_mrad != INT16_MIN) {
                (void)snprintf(angle, sizeof(angle), "%d", a->steer_angle_mrad);
            }
            if (motor->state == MOTOR_DEBUG_STEER && a->steer_target_valid) {
                (void)snprintf(value, sizeof(value), "%d", a->steer_target_mrad);
            } else if (motor->state != MOTOR_DEBUG_STEER && a->drive_fresh) {
                (void)snprintf(value, sizeof(value), "%d", a->drive_rpm);
            }
            row(2 + i, "G%u %6s %6s %c", i, angle, value, a->steer_initialized && a->cal_fresh ? 'I' : '-');
        }
        if (motor->state == MOTOR_DEBUG_STEER) {
            row(6, "ACT/REF MRAD - I CAL");
        } else if (app_board_reset_status() != BOARD_RESET_READY) {
            row(6, "STARTUP %s", boot());
        } else if (motor->state == MOTOR_DEBUG_READY) {
            row(6, "OK C%u LR%u UD%u", motor->can_init, motor->can_steer, motor->can_drive);
        } else {
            row(6, "MRAD/RPM - I CAL");
        }
        row(7, "C CAL L/R ANG U/D RPM");
    } else if (mode == 4U) {
        float speed_raw;
        row(0, "M4 DRIBBLER");
        battery_row(1, now);
        if (app_power_features_dribbler(now, &speed_raw)) {
            decimal(2, "ESC RAW", speed_raw, "");
        } else {
            row(2, "CAN1 NO FRESH RX");
        }
        row(3, "DUTY %u PCT", test.dribbler_duty_percent);
        row(4, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "NO FRESH RX");
        row(5, "%s", test.ready ? "READY" : test.block);
        row(7, "HOLD C TO RUN");
    } else if (mode == 5U || mode == 6U) {
        row(0, "M%u KICK %s", mode, mode == 5U ? "AUTO" : "MANUAL");
        battery_row(1, now);
        capacitor_row(2, p, now);
        row(3, "CHARGE REQ %s", test.armed ? "100V" : "OFF");
        bool flags_fresh = p->flags_valid && now - p->flags_ms < 200U;
        const char *charge = flags_fresh ? ((p->flags & 0x04U) ? "ON" : "OFF")
                                         : rx_mark(false, p->flags_valid ? now - p->flags_ms : UINT32_MAX);
        row(4, "CHARGE FB %s", charge);
        row(5, "BALL %s", test.ball_fresh ? (test.ball_present ? "YES" : "NO") : "NO FRESH RX");
        row(6, "%s", test.ready ? (test.armed ? "READY" : "DISARMED") : test.block);
        row(7, "U ARM L OFF C/D KICK");
    } else if (mode == 7U) {
        row(0, "M7 CAN INTERVAL MS");
        for (unsigned int bus = 0; bus < 2U; ++bus) {
            const motor_debug_axis_status_t *a = &motor->axes[bus * 2U];
            char first[9], second[9], steer[9];
            row(1 + 2U * bus, "CAN%u STEER %s", bus + 1U, interval(steer, a->steer_fresh, a->steer_interval_ms));
            row(2 + 2U * bus, "C610 %u/%u %s/%s", 2U * bus, 2U * bus + 1U,
                interval(first, a[0].drive_fresh, a[0].drive_interval_ms),
                interval(second, a[1].drive_fresh, a[1].drive_interval_ms));
        }
        row(5, "IRQ OVR %lu", (unsigned long)app_monitor_status.control_overruns);
        row(6, "MAX %lu CYCLES", (unsigned long)app_monitor_status.control_max_cycles);
    } else if (mode == 8U) {
        row(0, "M8 STEER CAL MRAD");
        cal_rows(motor);
        row(7, "CAL START IN M3");
    } else if (mode == 9U) {
        row(0, "M9 POWER - FAULT");
        battery_row(1, now);
        capacitor_row(2, p, now);
        if (p->temperature_valid && now - p->temperature_ms < 2500U) {
            row(3, "T %u/%u/%u C", p->fet_temp, p->coil_temp[0], p->coil_temp[1]);
        }
        if (p->current_valid && now - p->current_ms < 2500U) {
            numeric_row(4, "IB", p->battery_current * 1000.0f, "MA");
        }
        if (p->fault_seen) {
            row(5, "POWER FAULT %04X", p->fault_code);
        } else {
            row(5, "BOOT %s %s", boot(), motor->state == MOTOR_DEBUG_FAULT ? "FAULT" : "-");
        }
        if (test.reset_sent) {
            row(6, "RESET SENT - MAIN RST");
        }
        row(7, "FAULT: HOLD C RESET");
    } else {
        row(0, "MODE %u RESERVED", mode);
    }
}

void app_oled_pages_draw(uint32_t now, const imu_status_t *imu)
{
    if (mode != raw_mode || mode == UINT8_MAX) {
        row(0, "SW7 WAIT");
        return;
    }
    power_board_status_t power;
    (void)power_board_get_status(POWER_BOARD_CAN_BUS, &power);
    motor_debug_status_t motor = app_motor_debug_snapshot(now);
    app_power_test_status_t test = app_power_features_status(now);
    if (mode <= 2U) {
        upper_pages(now, imu, &power, &motor, test);
    } else {
        local_pages(now, &power, &motor, test);
    }
}

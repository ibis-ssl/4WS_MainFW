/* RTTのデバッグ用テキストを、モーター診断とCM4相当の更新APIに振り分ける。 */
#include "App/app_host_rtt.h"
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "App/app_power_update.h"
#include "App/app_steer_update.h"
#include "App/app_upper_input.h"
#include "Board/board_debug_rtt.h"
#include "Board/board_time.h"
#include <stdio.h>
#include <string.h>

enum { BUTTON_LEASE_MS = 150 };
static struct { bool active; uint32_t at, generation; uint8_t mode; user_switch_t key; } buttons;

static int hex_digit(char ch)
{
    if (ch >= '0' && ch <= '9') { return ch - '0'; }
    if (ch >= 'a' && ch <= 'f') { return ch - 'a' + 10; }
    if (ch >= 'A' && ch <= 'F') { return ch - 'A' + 10; }
    return -1;
}

static bool read_number(const char **cursor, uint32_t base, uint32_t *value, char end)
{
    const char *p = *cursor;
    uint32_t result = 0;
    int digit;
    while ((digit = hex_digit(*p)) >= 0 && (uint32_t)digit < base) {
        if (result > (UINT32_MAX - (uint32_t)digit) / base) { return false; }
        result = result * base + (uint32_t)digit;
        p++;
    }
    if (p == *cursor || *p != end) { return false; }
    *cursor = end == '\0' ? p : p + 1;
    *value = result;
    return true;
}

static bool stage_line(const char *line, uint32_t now, bool power)
{
    uint32_t at;
    if (!read_number(&line, 10, &at, ' ')) { return false; }
    size_t length = strlen(line);
    if (length == 0U || length > 2U * STEER_UPDATE_CHUNK_SIZE || length % 2U != 0U) { return false; }
    uint8_t data[STEER_UPDATE_CHUNK_SIZE];
    for (size_t i = 0; i < length / 2U; ++i) {
        int high = hex_digit(line[2U * i]), low = hex_digit(line[2U * i + 1U]);
        if (high < 0 || low < 0) { return false; }
        data[i] = (uint8_t)(high * 16 + low);
    }
    if (power) { return app_power_update_stage(at, data, (uint32_t)(length / 2U), now); }
    return app_steer_update_stage(at, data, (uint32_t)(length / 2U), now);
}

static void update_status(void)
{
    steer_update_status_t s = app_steer_update_status();
    char line[145];
    (void)snprintf(line, sizeof(line),
        "FW state=%u board=%u step=%u error=%u staged=%lu written=%lu size=%lu old=%08lX crc=%08lX\n",
        (unsigned int)s.state, (unsigned int)s.board, (unsigned int)s.step, (unsigned int)s.error,
        (unsigned long)s.staged, (unsigned long)s.written, (unsigned long)s.size,
        (unsigned long)s.old_crc, (unsigned long)s.image_crc);
    board_debug_rtt_write(line);
}

static void power_command(const char *line)
{
    if (strcmp(line, "pwr_status") == 0) {
        power_update_status_t s = app_power_update_status();
        char out[128];
        (void)snprintf(out, sizeof(out), "PWR state=%u step=%u error=%u staged=%lu written=%lu size=%lu crc=%08lX\n",
            (unsigned)s.state, (unsigned)s.step, (unsigned)s.error, (unsigned long)s.staged,
            (unsigned long)s.written, (unsigned long)s.size, (unsigned long)s.crc);
        board_debug_rtt_write(out);
        return;
    }
    if (strcmp(line, "pwr_version_status") == 0) {
        uint32_t build, crc;
        bool valid = app_power_version_read(&build, &crc);
        char out[82];
        (void)snprintf(out, sizeof(out), "PVER valid=%u build=%08lX crc=%08lX\n",
            (unsigned)valid, (unsigned long)build, (unsigned long)crc);
        board_debug_rtt_write(out);
        return;
    }
    uint32_t now = board_millis();
    bool ok = false;
    if (strncmp(line, "pwr_begin ", 10) == 0) {
        const char *cursor = line + 10;
        uint32_t size, crc, build;
        ok = read_number(&cursor, 10, &size, ' ') && read_number(&cursor, 16, &crc, ' ') &&
            read_number(&cursor, 16, &build, '\0') && app_power_update_begin(size, crc, build, now);
    } else if (strncmp(line, "pwr_data ", 9) == 0) {
        ok = stage_line(line + 9, now, true);
    } else if (strcmp(line, "pwr_commit") == 0) {
        ok = app_power_update_commit(now);
    } else if (strcmp(line, "pwr_abort") == 0) {
        ok = app_power_update_abort();
    } else if (strcmp(line, "pwr_version") == 0) {
        ok = app_power_version_request();
    }
    board_debug_rtt_write(ok ? "OK pwr\n" : "REJECT pwr\n");
}

static void dispatch(const char *line, uint32_t now, uint8_t mode, user_switch_t physical)
{
    if (strcmp(line, "btn off") == 0) {
        buttons.active = false;
        board_debug_rtt_write("OK btn\n");
        return;
    }
    if (strncmp(line, "btn ", 4) == 0) {
        const char *cursor = line + 4;
        uint32_t requested_mode, key;
        bool ok = read_number(&cursor, 10, &requested_mode, ' ') && read_number(&cursor, 16, &key, '\0') &&
            (key == 0U || key == 1U || key == 2U || key == 4U || key == 8U || key == 16U) &&
            mode <= 9U && requested_mode == mode && physical == USER_SWITCH_NONE &&
            !app_steer_update_locked() && !app_power_update_locked() && (buttons.active || key == 0U);
        if (ok) {
            if (!buttons.active) { buttons.generation++; }
            buttons.active = true; buttons.at = now; buttons.mode = mode; buttons.key = (user_switch_t)key;
        }
        board_debug_rtt_write(ok ? "OK btn\n" : "REJECT btn\n");
        return;
    }
    if (strcmp(line, "input_status") == 0) {
        upper_input_t upper = app_upper_input_read(now);
        const char *source = upper.source == UPPER_RTT ? "RTT" : upper.source == UPPER_CM4 ? "CM4" : "NONE";
        char out[193];
        (void)snprintf(out, sizeof(out), "INPUT sw=%u src=%s hz=%u cm4=%u buttons=%u key=%02X manual=%s yaw=%d reason=%s limit=%u cal=%s accel=%u ff=%u\n", (unsigned)mode,
                       source, upper.rtt.hz, upper.cm4.hz, (unsigned)buttons.active,
                       (unsigned)(buttons.active ? buttons.key : physical), app_motor_manual_status(), app_motor_manual_yaw_mrad(),
                       app_motor_manual_reason(), (unsigned)upper.manual_limit_mm_s, app_motor_rtt_calibration(),
                       (unsigned)upper.manual_accel_mm_s2, (unsigned)(upper.mode == UPPER_RTT_MANUAL && !upper.manual_no_ff));
        board_debug_rtt_write(out);
        return;
    }
    if (strncmp(line, "cmd ", 4) == 0) {
        const char *hex = line + 4;
        uint8_t data[UPPER_PACKET_SIZE];
        size_t size = 0;
        if (strlen(hex) == 2U * sizeof(data)) {
            for (; size < sizeof(data); ++size) {
                int high = hex_digit(hex[2U * size]), low = hex_digit(hex[2U * size + 1U]);
                if (high < 0 || low < 0) { break; }
                data[size] = (uint8_t)(high * 16 + low);
            }
        }
        bool ok = app_upper_input_accept(UPPER_RTT, data, size, now);
        board_debug_rtt_write(ok ? "OK cmd\n" : "REJECT cmd\n");
        return;
    }
    if (strncmp(line, "pwr_", 4) == 0) { power_command(line); return; }
    if (strcmp(line, "boot_status") == 0) {
        char text[48];
        (void)snprintf(text, sizeof(text), "BOOT state=%u S0=%s S1=%s\n", (unsigned)app_board_reset_status(),
                       app_board_reset_detail(BOARD_CAN_1), app_board_reset_detail(BOARD_CAN_2));
        board_debug_rtt_write(text);
        return;
    }
    if (strcmp(line, "temp") == 0) {
        steer_temperature_t value = app_motor_debug_temperature(board_millis());
        char text[100];
        (void)snprintf(text, sizeof(text), "TEMP seen=%X valid=%X decic=%d,%d,%d,%d mv=%u,%u\n",
                       (unsigned int)value.seen_mask, (unsigned int)value.valid_mask,
                       value.decic[0], value.decic[1], value.decic[2], value.decic[3],
                       value.mv[0], value.mv[1]);
        board_debug_rtt_write(text);
        return;
    }
    if (strncmp(line, "fw_", 3) != 0) { app_motor_debug_rtt_command(line, now, mode); return; }
    if (strcmp(line, "fw_status") == 0) { update_status(); return; }
    bool ok = false;
    if (strncmp(line, "fw_begin ", 9) == 0) {
        const char *cursor = line + 9;
        uint32_t board, size, crc;
        ok = read_number(&cursor, 10, &board, ' ') && board < BOARD_CAN_COUNT &&
            read_number(&cursor, 10, &size, ' ') && read_number(&cursor, 16, &crc, '\0') &&
            app_steer_update_begin((uint8_t)board, size, crc, now);
    } else if (strncmp(line, "fw_data ", 8) == 0) {
        ok = stage_line(line + 8, now, false);
    } else if (strcmp(line, "fw_commit") == 0) {
        ok = app_steer_update_commit(now);
    } else if (strcmp(line, "fw_abort") == 0) {
        ok = app_steer_update_abort();
    }
    board_debug_rtt_write(ok ? "OK fw\n" : "REJECT fw\n");
}

bool app_host_rtt_process(uint32_t now, uint8_t mode, user_switch_t *key)
{
    static char line[2U * STEER_UPDATE_CHUNK_SIZE + 24U];
    static size_t length;
    static bool discard;
    const user_switch_t physical = *key;
    bool was_active = buttons.active;
    uint32_t generation = buttons.generation;
    if (mode != buttons.mode || physical != USER_SWITCH_NONE || now - buttons.at >= BUTTON_LEASE_MS ||
        app_steer_update_locked() || app_power_update_locked()) { buttons.active = false; }
    uint8_t byte;
    for (unsigned int n = 0; n < 384U && board_debug_rtt_read(&byte); ++n) {
        if (byte == '\r') { continue; }
        if (byte == '\n') {
            if (discard) { board_debug_rtt_write("REJECT line\n"); }
            else { line[length] = '\0'; dispatch(line, now, mode, physical); }
            length = 0;
            discard = false;
        } else {
            if (length >= sizeof(line) - 1U || byte < 32U || byte > 126U) { discard = true; }
            if (!discard) { line[length++] = (char)byte; }
        }
    }
    if (app_steer_update_locked() || app_power_update_locked()) { buttons.active = false; }
    bool use_remote = buttons.active && (!was_active || generation == buttons.generation);
    if (use_remote) { *key = buttons.key; }
    return use_remote;
}

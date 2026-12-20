/* Orionの起動音と警報を、制御IRQを使わず経過時間で切り替える。 */
#include "App/app_buzzer.h"
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "App/app_upper_input.h"
#include "Device/buzzer.h"
#include "Device/power_board.h"

typedef enum { SILENT, STARTUP, POWER_ON, FAULT, HOT, CRITICAL_BATTERY, LOW_BATTERY, CAN_LOST,
               VISION_LOST, STEER_UNCALIBRATED } sound_t;
static sound_t sound;
static uint32_t since, last_check, ready_at, vision_at;
static uint16_t frequency;
static bool powered, ready, vision_seen;

static bool play(uint16_t hz)
{
    if (frequency == hz) { return true; }
    if (!hz || !buzzer_start(hz, 0)) {
        buzzer_stop();
        frequency = 0;
        return hz == 0;
    }
    frequency = hz;
    return true;
}

bool app_buzzer_init(uint32_t now)
{
    powered = ready = vision_seen = false;
    sound = STARTUP;
    since = last_check = now;
    frequency = 0;
    return play(1046);
}

static sound_t vision_warning(uint32_t now)
{
    upper_input_t input = app_upper_input_read(now);
    if (input.source != UPPER_CM4) { return SILENT; }
    uint32_t age = input.cm4.age_ms + input.latency_ms + input.vision_age_ms;
    if (input.vision && age < 500U) {
        vision_seen = true;
        vision_at = now - age;
        return app_motor_steer_needs_init(now) ? STEER_UNCALIBRATED : SILENT;
    }
    return vision_seen && now - vision_at >= 500U ? VISION_LOST : SILENT;
}

static sound_t select_sound(uint32_t now, uint8_t mode)
{
    app_board_reset_status_t boot = app_board_reset_status();
    if (!ready && boot == BOARD_RESET_READY) {
        ready = true;
        ready_at = now;
    }
    sound_t vision = vision_warning(now);
    if (boot == BOARD_RESET_FAILED || power_board_supply_fault() ||
        app_motor_debug_status() == MOTOR_DEBUG_FAULT) { return FAULT; }
    power_board_status_t p;
    if (power_board_get_status(POWER_BOARD_CAN_BUS, &p) && p.temperature_valid &&
        now - p.temperature_ms < 200U && (p.fet_temp > 70U || p.coil_temp[0] > 70U || p.coil_temp[1] > 70U)) {
        return HOT;
    }
    float battery = app_battery_voltage(now);
    if (battery <= 21.0f) { return CRITICAL_BATTERY; }
    if (battery < 22.5f) { return LOW_BATTERY; }
    if (mode <= 2 && ready && now - ready_at >= 200U) {
        if (!power_board_battery_fresh(now) || !app_motor_links_fresh(now)) { return CAN_LOST; }
        if (vision != SILENT) { return vision; }
    }
    /* 警報で中断された音列は再開しない。給電音は初回だけ。 */
    if (sound == STARTUP && now - since < 200U) { return STARTUP; }
    if (!powered && power_board_supply_on()) {
        powered = true;
        return POWER_ON;
    }
    if (sound == POWER_ON && now - since < 300U) { return POWER_ON; }
    return SILENT;
}

static uint16_t tone(uint32_t elapsed)
{
    static const uint16_t notes[] = {1046, 1174, 1046, 1174, 1318, 1396};
    /* 21 V以下では1秒ごとに低電圧音と異常音を発音から開始する。 */
    sound_t pattern = sound;
    if (pattern == CRITICAL_BATTERY) {
        pattern = elapsed % 2000U < 1000U ? LOW_BATTERY : FAULT;
        elapsed %= 1000U;
    }
    switch (pattern) {
    case STARTUP: return notes[2 + elapsed / 50U];
    case POWER_ON: return notes[elapsed / 50U];
    case FAULT: return elapsed % 84U < 42U ? 2200 : 0;
    case HOT: return elapsed % 2000U < 80U ? 2200 : 0;
    case LOW_BATTERY: return elapsed % 404U < 202U ? 2000 : 0;
    case CAN_LOST: return elapsed % 804U >= 402U ? 0 : elapsed % 1608U < 804U ? 500 : 561;
    case VISION_LOST: return elapsed % 84U >= 42U ? 0 : elapsed % 168U < 84U ? 2000 : 2245;
    case STEER_UNCALIBRATED: return elapsed % 336U >= 168U ? 0 : elapsed % 672U < 336U ? 2000 : 2245;
    default: return 0;
    }
}

void app_buzzer_process(uint32_t now, uint8_t mode, bool updating)
{
    if (updating) {
        powered = true;
        sound = SILENT;
        (void)play(0);
        return;
    }
    if (last_check == now) { return; }
    last_check = now;
    sound_t next = select_sound(now, mode);
    if (next != sound) {
        since = now;
        sound = next;
    }
    (void)play(tone(now - since));
}

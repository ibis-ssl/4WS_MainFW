/* 全端子High点灯。受信済みの情報だけを使用し、制御や送信の判定には使わない。 */
#include "App/app_led.h"
#include "App/app_board_reset.h"
#include "App/app_cm4_uart.h"
#include "App/app_control.h"
#include "App/app_motor_debug.h"
#include "App/app_power_update.h"
#include "App/app_steer_update.h"
#include "App/app_upper_input.h"
#include "Board/board_gpio.h"
#include "Device/power_board.h"

typedef enum { DARK, NORMAL, ERROR_BLINK } indication_t;
static uint32_t previous_ms, phase_ms, last_cycle;

static void show(board_gpio_led_t led, indication_t state)
{
    bool on = state == NORMAL ? phase_ms < 250U :
              state == ERROR_BLINK && phase_ms % 200U < 100U;
    (void)board_gpio_write_led_level(led, on);
}

void app_led_init(uint32_t now)
{
    previous_ms = now;
    phase_ms = 0;
    last_cycle = app_control_cycle();
    for (unsigned i = 0; i < BOARD_GPIO_LED_COUNT; ++i) { show((board_gpio_led_t)i, DARK); }
}

static indication_t motor_link(board_can_bus_t bus, const motor_debug_axis_status_t *pair)
{
    board_can_stats_t stats;
    if (board_can_get_stats(bus, &stats) && stats.bus_off_events) { return ERROR_BLINK; }
    /* ステアの高速帰還は2軸で1フレーム。C610の帰還は各輪別。 */
    unsigned count = pair[0].steer_fresh + pair[0].drive_fresh + pair[1].drive_fresh;
    return count == 3U ? NORMAL : count == 0U ? DARK : ERROR_BLINK;
}

void app_led_process(uint32_t now)
{
    uint32_t elapsed = now - previous_ms;
    if (elapsed < 10U) { return; }
    previous_ms = now;
    phase_ms = (phase_ms + elapsed % 1000U) % 1000U;
    uint32_t cycle = app_control_cycle();
    bool stalled = cycle == last_cycle;
    last_cycle = cycle;

    bool power_update = app_power_update_locked();
    bool updating = app_steer_update_locked() || power_update;
    motor_debug_status_t motor = app_motor_debug_snapshot(now);
    app_board_reset_status_t boot = app_board_reset_status();
    bool fault = stalled || boot == BOARD_RESET_FAILED || motor.state == MOTOR_DEBUG_FAULT ||
                 power_board_supply_fault();
    upper_link_t spi = app_upper_input_read(now).cm4;
    show(BOARD_GPIO_LED_0, spi.age_ms < UPPER_SOURCE_TIMEOUT_MS ? NORMAL :
         app_cm4_uart_recent_rx(now) ? ERROR_BLINK : DARK);
    show(BOARD_GPIO_LED_1, updating ? DARK : motor_link(BOARD_CAN_1, motor.axes));
    show(BOARD_GPIO_LED_2, updating ? DARK : motor_link(BOARD_CAN_2, motor.axes + 2));
    indication_t power = power_board_battery_fresh(now) ? NORMAL : DARK;
    if (power_board_supply_fault()) { power = ERROR_BLINK; }
    show(BOARD_GPIO_LED_3, power_update ? DARK : power);

    bool special = updating || boot == BOARD_RESET_PENDING || motor.mode_active ||
                   motor.state == MOTOR_DEBUG_INIT;
    show(BOARD_GPIO_LED_R, fault ? ERROR_BLINK : DARK);
    show(BOARD_GPIO_LED_G, !fault && !special ? NORMAL : DARK);
    show(BOARD_GPIO_LED_B, !fault && special ? NORMAL : DARK);
}

/*
 * 起動時に受信とSW取得を開始し、UART4で読取り専用の状態表示を提供する。
 * 起動時の周辺基板リセットとモーターデバッグは、それぞれ専用モジュールで管理する。
 */
#include "App/app.h"
#include "App/app_sub_update.h"
#include "App/app_diagnostics.h"
#include "Device/buzzer.h"
#include "App/app_debug_uart.h"
#include "Board/board_can.h"
#include "Board/board_debug_uart.h"
#include "Board/board_debug_rtt.h"
#include "Board/board_user_adc.h"
#include "Board/board_buzzer.h"
#include "Device/power_board.h"
#include "App/app_buzzer.h"
#include "App/app_control.h"
#include "Board/board_control_timer.h"
#include "Board/board_time.h"
#include "App/app_monitor.h"
#include "App/app_motor_debug.h"
#include "App/app_board_reset.h"
#include "App/app_host_rtt.h"
#include "App/app_steer_update.h"
#include "App/app_power_features.h"
#include "App/app_power_update.h"
#include "App/app_oled_pages.h"
#include "App/app_upper_input.h"
#include "App/app_cm4_uart.h"
#include "App/app_led.h"

bool app_init(void)
{
    bool link_reset = board_take_link_reset();
    board_debug_rtt_init();
    if (!board_debug_uart_init() || !board_user_adc_init() || !board_can_init() || !board_buzzer_init()) {
        return false;
    }
    uint32_t now = board_millis();
    app_debug_uart_init(now);
    app_board_reset_start(now, link_reset);
    power_board_supply_start(now, link_reset);
    app_power_features_start(now);
    app_oled_pages_init();
    app_upper_input_init();
    if (!app_cm4_uart_init(now)) { return false; }
    app_led_init(now);
    app_monitor_init();
    if (!board_control_timer_start(APP_CONTROL_FREQUENCY_HZ, app_control_step)) { return false; }
    return app_buzzer_init(board_millis());
}
void app_process(void)
{
    board_debug_uart_process();
    uint32_t started = board_cycles();
    board_can_process();
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        board_can_frame_t frame;
        for (unsigned int n = 0; n < 20U && board_can_receive((board_can_bus_t)bus, &frame); ++n) {
            bool ready = app_board_reset_status() == BOARD_RESET_READY;
#ifdef ATLAS_SPI
            if (bus == BOARD_CAN_1) app_sub_update_accept(&frame);
#endif
            bool power_frame = app_power_update_accept((board_can_bus_t)bus, &frame) ||
                app_power_features_accept((board_can_bus_t)bus, &frame);
            bool motor_frame = app_steer_update_accept((board_can_bus_t)bus, &frame) ||
                app_oled_pages_accept((board_can_bus_t)bus, &frame) ||
                app_motor_debug_accept_temperature((board_can_bus_t)bus, &frame) ||
                (ready && app_motor_debug_accept((board_can_bus_t)bus, &frame));
            if (!ready) { app_board_reset_accept((board_can_bus_t)bus, &frame); }
            /* 電源の共通エラーは停止経路と電源診断の両方に渡す。 */
            (void)power_board_accept((board_can_bus_t)bus, &frame);
            app_monitor_accept((board_can_bus_t)bus, &frame, ready && !motor_frame && !power_frame);
        }
    }
    app_diag_time(DIAG_CAN, board_cycles() - started);
    app_board_reset_process(board_millis());
    if (power_board_supply_fault()) { app_motor_debug_latch_fault(); }
    uint32_t now = board_millis();
    uint8_t mode = user_mode_code();
    user_switch_t pressed = user_switch_read();
    bool remote_button = app_host_rtt_process(now, mode, &pressed);
    started = board_cycles();
#ifdef ATLAS_SPI
    app_sub_update_process(now);
#endif
    app_cm4_uart_receive(now);
    uint32_t rx_cycles = board_cycles() - started;
    started = board_cycles();
    app_motor_debug_process(now, mode, pressed, remote_button);
    const bool power_update = app_power_update_locked();
    app_power_features_process(now, power_update || app_steer_update_locked(), mode, pressed, remote_button);
    /* ステア更新時は給電を維持し、電源自身の更新時は出力を切る。 */
    bool allowed = !power_update && !app_motor_heat().mask && app_board_reset_power_allowed(now) &&
                   app_motor_debug_status() != MOTOR_DEBUG_FAULT;
    if (!app_power_update_quiet() && (!allowed || power_board_configure_step())) {
        power_board_supply_process(now, allowed);
    }
    app_diag_time(DIAG_CONTROL, board_cycles() - started);
    app_power_features_publish_fault();
    app_power_update_process(now);
    app_steer_update_process(now);
    bool updating = app_steer_update_locked() || app_power_update_locked();
    started = board_cycles();
    app_cm4_uart_feedback(now, updating);
    app_diag_time(DIAG_J13, rx_cycles + (board_cycles() - started));
    /* 保守操作やFault保持を再起動で解除しない。 */
    if (app_cm4_reset_due(now, mode, updating || remote_button ||
            app_motor_debug_status() == MOTOR_DEBUG_FAULT || app_board_reset_status() != BOARD_RESET_READY ||
            !app_motor_debug_idle() || !app_power_features_bench_idle() ||
            app_upper_input_read(now).source == UPPER_RTT)) {
        buzzer_stop();
        board_reset_for_link_loss();
        return;
    }
    app_buzzer_process(now, mode, updating);
    app_led_process(now);
    started = board_cycles();
    app_oled_pages_process(now, mode, pressed);
    app_diag_time(DIAG_DISPLAY, board_cycles() - started);
    /* 更新応答の回収を優先し、同期I2C転送をFlash書込み中に挟まない。 */
    if (app_steer_update_status().state == STEER_UPDATE_RUNNING || app_power_update_quiet()) { return; }
    app_monitor_process();
    app_debug_uart_process(board_millis());
}

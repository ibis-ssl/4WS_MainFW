#ifndef APP_OLED_PAGES_H
#define APP_OLED_PAGES_H

#include "App/app_monitor.h"
#include "Device/imu.h"
#include "Device/user_switch.h"

void app_oled_pages_observe(board_can_bus_t bus, const board_can_frame_t *frame);
void app_oled_pages_init(void);
void app_oled_pages_process(uint32_t now, uint8_t dip, user_switch_t pressed);
bool app_oled_pages_accept(board_can_bus_t bus, const board_can_frame_t *frame);
/* oled_begin()で確保した画面へ描画する。 */
void app_oled_pages_draw(uint32_t now, const imu_status_t *imu);

#endif

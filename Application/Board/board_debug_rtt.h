#ifndef BOARD_DEBUG_RTT_H
#define BOARD_DEBUG_RTT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* メインループ専用。デバッガ未接続時も待たず、空きが足りなければ送信行を破棄する。 */
void board_debug_rtt_init(void);
bool board_debug_rtt_read(uint8_t *value);
void board_debug_rtt_write(const char *line);
bool board_debug_rtt_imu_requested(uint32_t now);
void board_debug_rtt_write_imu(const void *data, size_t length);
bool board_debug_rtt_mouse_requested(uint32_t now);
void board_debug_rtt_write_mouse(const void *data, size_t length);
bool board_debug_rtt_wheel_requested(uint32_t now);
void board_debug_rtt_write_wheel(const void *data, size_t length);

#endif

#ifndef APP_BOARD_RESET_H
#define APP_BOARD_RESET_H

#include "Board/board_can.h"

typedef enum { BOARD_RESET_PENDING, BOARD_RESET_READY, BOARD_RESET_FAILED } app_board_reset_status_t;

void app_board_reset_start(uint32_t now, bool link_reset);
void app_board_reset_process(uint32_t now);
void app_board_reset_accept(board_can_bus_t bus, const board_can_frame_t *frame);
app_board_reset_status_t app_board_reset_status(void);
const char *app_board_reset_detail(board_can_bus_t bus);
/* 起動時に基板IDを照合できた保守offset。 */
bool app_board_reset_steer_offset(board_can_bus_t bus, uint8_t *offset);
/* 両バスの停止投入と、通常起動時の電源リセット後の待機を終えたか。 */
bool app_board_reset_power_allowed(uint32_t now);

#endif

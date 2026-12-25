/* Atlas Subの更新中に走行と他の更新を禁止する。 */
#pragma once
#include <stdbool.h>
#include "Board/board_can.h"
bool app_sub_update_locked(void);
void app_sub_update_process(uint32_t now);
void app_sub_update_accept(const board_can_frame_t *frame);

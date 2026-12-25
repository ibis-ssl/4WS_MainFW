/* SPI版でAtlas Subの更新中に走行と他の更新を禁止する。 */
#pragma once
#include <stdbool.h>
#ifdef ATLAS_SPI
#include "Board/board_can.h"
bool app_sub_update_locked(void);
void app_sub_update_process(uint32_t now);
void app_sub_update_accept(const board_can_frame_t *frame);
#else
static inline bool app_sub_update_locked(void) { return false; }
#endif

/* 周辺FW更新の受信領域。main専用で、各beginが相手の更新ロックを確認してから使用する。 */
#pragma once
#include "App/app_power_update.h"
#include "App/app_steer_update.h"

enum { STEER_IMAGE_CAPACITY = 0x18000 };
typedef union {
    uint8_t steer[STEER_IMAGE_CAPACITY];
    uint8_t power[POWER_UPDATE_BLOCK_SIZE];
} app_update_buffer_t;

extern app_update_buffer_t app_update_buffer;

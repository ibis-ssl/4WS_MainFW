/* メインループで通信の鮮度と機体状態を表示する。 */
#pragma once
#include <stdint.h>

void app_led_init(uint32_t now);
void app_led_process(uint32_t now);

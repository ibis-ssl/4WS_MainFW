/* 起動音と警報の選択はメインループだけで扱う。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

bool app_buzzer_init(uint32_t now);
void app_buzzer_process(uint32_t now, uint8_t mode, bool updating);

/* 専用SPI2バスで駆動指令を扱わず、配線の双方向疎通を確認する。 */
#pragma once
#include <stdbool.h>
bool board_spi_probe_init(void);

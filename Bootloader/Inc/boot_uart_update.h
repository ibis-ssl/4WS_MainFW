/*
 * J13のLPUART1からOFW1で非実行側のMainスロットを更新する。
 */
#pragma once

#include "boot_config.h"

void boot_uart_update(boot_slot_t running_slot) __attribute__((noreturn));

/* 機体制御IRQの入口。取得済みSWと周期番号をメイン処理に渡す。 */
#ifndef APP_CONTROL_H
#define APP_CONTROL_H
#include "Device/user_switch.h"
#include <stdint.h>
/* ユーザー指定の500 Hz。旧世代のレジスター近似ではなく正確な2 msを設定する。 */
#define APP_CONTROL_FREQUENCY_HZ 500U
void app_control_step(void);
uint32_t app_control_cycle(void);
user_switch_t app_control_user_switch(void);
#endif

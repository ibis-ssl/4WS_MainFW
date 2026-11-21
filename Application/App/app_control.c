/*
 * TIM6 IRQからのみ実行する制御入口。mainの負荷によらず入力を取り込む。
 * 周期番号を公開し、メイン側は溜まった周期の出力をまとめて再送しない。
 */
#include "App/app_control.h"
static volatile user_switch_t sampled_switch = USER_SWITCH_INVALID;
static volatile uint32_t control_cycle;
void app_control_step(void)
{
    sampled_switch = user_switch_read();
    control_cycle++;
}
uint32_t app_control_cycle(void) { return control_cycle; }
user_switch_t app_control_user_switch(void) { return sampled_switch; }

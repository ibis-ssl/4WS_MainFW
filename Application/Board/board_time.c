/* HALの時刻依存をBoardへ集約する。SysTickの1 ms更新を前提とする。 */
#include "Board/board_time.h"
#include "stm32g4xx_hal.h"
uint32_t board_millis(void) { return HAL_GetTick(); }

/* BKP0/1はA/Bブート用。BKP2は通信断によるソフトリセットの直後だけ有効。 */
#define LINK_RESET_TAG UINT32_C(0x4A313352)

static void backup_access(void)
{
    RCC->APB1ENR1 |= RCC_APB1ENR1_PWREN | RCC_APB1ENR1_RTCAPBEN;
    (void)RCC->APB1ENR1;
    PWR->CR1 |= PWR_CR1_DBP;
    while (!(PWR->CR1 & PWR_CR1_DBP)) {}
}

void board_reset_for_link_loss(void)
{
    backup_access();
    RCC->CSR |= RCC_CSR_RMVF;
    TAMP->BKP2R = LINK_RESET_TAG;
    __DSB();
    NVIC_SystemReset();
}

bool board_take_link_reset(void)
{
    backup_access();
    uint32_t tag = TAMP->BKP2R;
    TAMP->BKP2R = 0U;
    __DSB();
    uint32_t causes = RCC->CSR;
    return tag == LINK_RESET_TAG && (causes & RCC_CSR_SFTRSTF) &&
           !(causes & (RCC_CSR_BORRSTF | RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF |
                       RCC_CSR_LPWRRSTF | RCC_CSR_OBLRSTF));
}

uint32_t board_cycles(void) { return DWT->CYCCNT; }

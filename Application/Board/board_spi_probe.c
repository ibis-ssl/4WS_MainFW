/* SPI2の疎通試験。DMA1の5/6とPC6の立ち上がり割り込みで次の応答を準備する。 */
#include "Board/board_spi_probe.h"
#include "spi.h"
#include <string.h>

enum { SIZE = 128 };
static uint8_t rx[SIZE + 1], tx[SIZE];
static uint32_t cr1, cr2;
static DMA_HandleTypeDef in, out;

static bool setup(DMA_HandleTypeDef *d, DMA_Channel_TypeDef *channel,
                  uint32_t request, uint32_t direction)
{
    d->Instance = channel;
    d->Init = (DMA_InitTypeDef){.Request = request, .Direction = direction,
        .MemInc = DMA_MINC_ENABLE, .Priority = DMA_PRIORITY_LOW,
        .PeriphDataAlignment = DMA_PDATAALIGN_BYTE, .MemDataAlignment = DMA_MDATAALIGN_BYTE,
        .PeriphInc = DMA_PINC_DISABLE, .Mode = DMA_NORMAL};
    return HAL_DMA_Init(d) == HAL_OK;
}

static void arm(void)
{
    /* 短い転送の後もFIFOとビット位置を初期化する。専用バスでのみ使用する。 */
    __HAL_RCC_SPI2_FORCE_RESET();
    __HAL_RCC_SPI2_RELEASE_RESET();
    DMA1->IFCR = DMA_IFCR_CGIF5 | DMA_IFCR_CGIF6;
    in.Instance->CNDTR = sizeof(rx);
    out.Instance->CNDTR = sizeof(tx);
    SPI2->CR1 = cr1;
    SPI2->CR2 = cr2 | SPI_CR2_FRXTH | SPI_CR2_RXDMAEN;
    __DMB();
    in.Instance->CCR |= DMA_CCR_EN;
    out.Instance->CCR |= DMA_CCR_EN;
    SPI2->CR2 |= SPI_CR2_TXDMAEN;
    SPI2->CR1 |= SPI_CR1_SPE;
}

void EXTI9_5_IRQHandler(void)
{
    if (!__HAL_GPIO_EXTI_GET_IT(CM4_CS_Pin)) { return; }
    __HAL_GPIO_EXTI_CLEAR_IT(CM4_CS_Pin);
    in.Instance->CCR &= ~DMA_CCR_EN;
    out.Instance->CCR &= ~DMA_CCR_EN;
    __DMB();
    /* 余分な1バイトも受けて長さ超過を検出する。応答は次のCS区間で返す。 */
    if (in.Instance->CNDTR == 1 && !memcmp(rx, "A7Z?", 4)) {
        memcpy(tx, "G474", 4);
        for (unsigned i = 4; i < SIZE; ++i) { tx[i] = rx[i] ^ 0xa5U; }
    } else {
        memset(tx, 0, SIZE);
    }
    arm();
}

bool board_spi_probe_init(void)
{
    __HAL_RCC_DMAMUX1_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();
    if (!setup(&in, DMA1_Channel5, DMA_REQUEST_SPI2_RX, DMA_PERIPH_TO_MEMORY) ||
        !setup(&out, DMA1_Channel6, DMA_REQUEST_SPI2_TX, DMA_MEMORY_TO_PERIPH)) { return false; }
    cr1 = SPI2->CR1;
    cr2 = SPI2->CR2;
    in.Instance->CPAR = out.Instance->CPAR = (uint32_t)&SPI2->DR;
    in.Instance->CMAR = (uint32_t)rx;
    out.Instance->CMAR = (uint32_t)tx;
    GPIO_InitTypeDef cs = {.Pin = CM4_CS_Pin, .Mode = GPIO_MODE_IT_RISING, .Pull = GPIO_PULLUP};
    HAL_GPIO_Init(CM4_CS_GPIO_Port, &cs);
    arm();
    __HAL_GPIO_EXTI_CLEAR_IT(CM4_CS_Pin);
    HAL_NVIC_SetPriority(EXTI9_5_IRQn, 9, 0);
    HAL_NVIC_EnableIRQ(EXTI9_5_IRQn);
    return true;
}

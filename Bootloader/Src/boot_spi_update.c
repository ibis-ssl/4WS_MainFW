/* J15専用SPI2スレーブ。16 MHzのHSIでDMAを使い、CSごとに要求を区切る。 */
#include "boot_update.h"
#include "atlas_spi.h"
#include "stm32g474xx.h"

static struct {
    atlas_spi_t packet;
    uint8_t extra;
} rx;
static atlas_spi_t tx;
static uint32_t last_activity;
#define CS_HIGH (GPIOC->IDR & GPIO_IDR_ID6)

static void check_timeout(void) {
    if (DWT->CYCCNT - last_activity >= 30U * 16000000U)
        NVIC_SystemReset();
}

static void configure(void) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    last_activity = DWT->CYCCNT;
    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOBEN | RCC_AHB2ENR_GPIOCEN;
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA1EN | RCC_AHB1ENR_DMAMUX1EN;
    RCC->APB1ENR1 |= RCC_APB1ENR1_SPI2EN;
    (void)RCC->APB1ENR1;
    GPIOC->PUPDR = (GPIOC->PUPDR & ~(3U << 12)) | (1U << 12);
    GPIOC->MODER &= ~(3U << 12);
    GPIOB->AFR[1] = (GPIOB->AFR[1] & 0xfffffU) | 0x55500000U;
    GPIOB->OSPEEDR |= 63U << 26;
    GPIOB->MODER = (GPIOB->MODER & ~(63U << 26)) | (42U << 26);
    DMAMUX1_Channel4->CCR = 12;
    DMAMUX1_Channel5->CCR = 13;
    DMA1_Channel5->CPAR = DMA1_Channel6->CPAR = (uint32_t)&SPI2->DR;
    DMA1_Channel5->CMAR = (uint32_t)&rx;
    DMA1_Channel6->CMAR = (uint32_t)&tx;
}

static bool exchange(void) {
    while (!CS_HIGH)
        check_timeout();
    RCC->APB1RSTR1 |= RCC_APB1RSTR1_SPI2RST;
    RCC->APB1RSTR1 &= ~RCC_APB1RSTR1_SPI2RST;
    DMA1->IFCR = DMA_IFCR_CGIF5 | DMA_IFCR_CGIF6;
    DMA1_Channel5->CNDTR = sizeof(rx);
    DMA1_Channel6->CNDTR = sizeof(tx);
    SPI2->CR1 = SPI_CR1_SSM;
    SPI2->CR2 = (7U << SPI_CR2_DS_Pos) | SPI_CR2_FRXTH | SPI_CR2_RXDMAEN;
    __DMB();
    DMA1_Channel5->CCR = DMA_CCR_MINC | DMA_CCR_EN;
    DMA1_Channel6->CCR = DMA_CCR_MINC | DMA_CCR_DIR | DMA_CCR_EN;
    SPI2->CR2 |= SPI_CR2_TXDMAEN;
    SPI2->CR1 |= SPI_CR1_SPE;
    while (CS_HIGH)
        check_timeout();
    while (!CS_HIGH)
        check_timeout();
    DMA1_Channel5->CCR = DMA1_Channel6->CCR = 0;
    __DMB();
    return sizeof(rx) - DMA1_Channel5->CNDTR == sizeof(tx);
}

void boot_spi_update(boot_slot_t running_slot) {
    boot_update_init(running_slot);
    configure();
    uint32_t last_crc = 0;
    for (;;) {
        const atlas_spi_t *q = &rx.packet;
        if (!exchange() || !atlas_valid(q) || q->target || q->op < 0x81 || q->op > 0x85)
            continue;
        last_activity = DWT->CYCCNT;
        if (tx.length && last_crc == q->crc && tx.seq == q->seq)
            continue;
        uint8_t op = q->op & 127;
        uint8_t payload[226];
        uint16_t n = q->length;
        if (op == MSG_CHUNK) {
            if (!n || n > 216 || (q->arg & 7U))
                continue;
            uint32_t crc = boot_crc32c(q->data, n);
            memcpy(payload, &q->arg, 4);
            memcpy(payload + 4, &crc, 4);
            memcpy(payload + 8, &n, 2);
            memcpy(payload + 10, q->data, n);
            n += 10;
        } else {
            if (n != (op == MSG_BEGIN ? 12 : 0) || q->arg)
                continue;
            memcpy(payload, q->data, n);
        }
        if (op == MSG_REBOOT)
            NVIC_SystemReset();
        boot_result_t r = boot_update_handle(op, payload, n);
        atlas_response(&tx, q, r.status, &r, sizeof(r));
        last_crc = q->crc;
    }
}

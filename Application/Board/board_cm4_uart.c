/* J13のLPUART1転送。DMA1 Channel3/4とLPUART1 IRQを所有し、フレームの解釈は行わない。 */
#include "Board/board_cm4_uart.h"
#include "Board/board_critical.h"
#include "usart.h"
#include <string.h>

enum { RX_SIZE = 512, TX_SIZE = 248 };
static DMA_HandleTypeDef rx_dma, tx_dma;
static volatile uint8_t rx_buffer[RX_SIZE];
static uint8_t tx_buffer[TX_SIZE];
static volatile uint32_t rx_boundary;
static uint32_t rx_consumed;
static volatile bool tx_busy, uart_error;
static volatile board_cm4_errors_t errors;

board_cm4_errors_t board_cm4_errors(void)
{
    uint32_t lock = board_critical_enter();
    board_cm4_errors_t snapshot = errors;
    board_critical_exit(lock);
    return snapshot;
}

static bool init_dma(DMA_HandleTypeDef *dma, DMA_Channel_TypeDef *channel, uint32_t request,
                     uint32_t direction, uint32_t mode)
{
    dma->Instance = channel;
    dma->Init = (DMA_InitTypeDef){.Request = request, .Direction = direction,
        .PeriphInc = DMA_PINC_DISABLE, .MemInc = DMA_MINC_ENABLE,
        .PeriphDataAlignment = DMA_PDATAALIGN_BYTE, .MemDataAlignment = DMA_MDATAALIGN_BYTE,
        .Mode = mode, .Priority = DMA_PRIORITY_LOW};
    return HAL_DMA_Init(dma) == HAL_OK;
}

bool board_cm4_uart_init(void)
{
    __HAL_RCC_DMAMUX1_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();
    if (!init_dma(&rx_dma, DMA1_Channel3, DMA_REQUEST_LPUART1_RX, DMA_PERIPH_TO_MEMORY, DMA_CIRCULAR) ||
        !init_dma(&tx_dma, DMA1_Channel4, DMA_REQUEST_LPUART1_TX, DMA_MEMORY_TO_PERIPH, DMA_NORMAL)) { return false; }
    __HAL_LINKDMA(&hlpuart1, hdmarx, rx_dma);
    __HAL_LINKDMA(&hlpuart1, hdmatx, tx_dma);
    rx_boundary = rx_consumed = 0;
    tx_busy = uart_error = false;
    HAL_NVIC_SetPriority(DMA1_Channel3_IRQn, 9, 0);
    HAL_NVIC_SetPriority(DMA1_Channel4_IRQn, 9, 0);
    HAL_NVIC_SetPriority(LPUART1_IRQn, 9, 0);
    HAL_NVIC_ClearPendingIRQ(DMA1_Channel3_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA1_Channel4_IRQn);
    HAL_NVIC_ClearPendingIRQ(LPUART1_IRQn);
    /* 先にDMAを開始し、開始直後の受信で発生したIRQも消さずに処理する。 */
    if (HAL_UART_Receive_DMA(&hlpuart1, (uint8_t *)rx_buffer, RX_SIZE) != HAL_OK) { return false; }
    HAL_NVIC_EnableIRQ(DMA1_Channel3_IRQn);
    HAL_NVIC_EnableIRQ(DMA1_Channel4_IRQn);
    HAL_NVIC_EnableIRQ(LPUART1_IRQn);
    return true;
}

static uint32_t received(void)
{
    /* 半周割り込みとDMAの残数を合わせ、境界IRQが保留中でも現在位置を読めるようにする。 */
    uint32_t lock = board_critical_enter();
    uint32_t boundary = rx_boundary;
    uint32_t position = RX_SIZE - __HAL_DMA_GET_COUNTER(&rx_dma);
    board_critical_exit(lock);
    return boundary + ((position - boundary) % RX_SIZE);
}

size_t board_cm4_uart_read(uint8_t *out, size_t capacity, bool *discontinuity)
{
    *discontinuity = false;
    if (uart_error) {
        *discontinuity = true;
        if (HAL_UART_Abort(&hlpuart1) == HAL_OK) {
            uint32_t lock = board_critical_enter();
            rx_boundary = rx_consumed = 0;
            tx_busy = false;
            uart_error = HAL_UART_Receive_DMA(&hlpuart1, (uint8_t *)rx_buffer, RX_SIZE) != HAL_OK;
            if (uart_error) { errors.failed++; }
            else { errors.recovered++; }
            board_critical_exit(lock);
        } else { errors.failed++; }
        return 0;
    }

    uint32_t end = received();
    uint32_t available = end - rx_consumed;
    if (available > RX_SIZE) {
        ++errors.overflow;
        rx_consumed = end;
        *discontinuity = true;
        return 0;
    }
    size_t count = capacity < available ? capacity : available;
    for (size_t i = 0; i < count; ++i) { out[i] = rx_buffer[(rx_consumed + i) % RX_SIZE]; }
    end = received();
    if (uart_error || end - rx_consumed > RX_SIZE) {
        if (end - rx_consumed > RX_SIZE) { ++errors.overflow; }
        rx_consumed = end;
        *discontinuity = true;
        return 0;
    }
    rx_consumed += (uint32_t)count;
    return count;
}

bool board_cm4_uart_write(const uint8_t *data, size_t length)
{
    if (tx_busy || uart_error || length == 0U || length > TX_SIZE) { return false; }
    memcpy(tx_buffer, data, length);
    tx_busy = true;
    if (HAL_UART_Transmit_DMA(&hlpuart1, tx_buffer, (uint16_t)length) == HAL_OK) { return true; }
    tx_busy = false;
    return false;
}

void board_cm4_uart_rx_boundary(void) { rx_boundary += RX_SIZE / 2U; }
void board_cm4_uart_tx_complete(void) { tx_busy = false; }
void board_cm4_uart_error(void)
{
    uint32_t code = hlpuart1.ErrorCode;
    if (code & HAL_UART_ERROR_PE) { ++errors.pe; }
    if (code & HAL_UART_ERROR_FE) { ++errors.fe; }
    if (code & HAL_UART_ERROR_NE) { ++errors.ne; }
    if (code & HAL_UART_ERROR_ORE) { ++errors.ore; }
    if (code & HAL_UART_ERROR_DMA) { ++errors.dma; }
    uart_error = true;
}
void DMA1_Channel3_IRQHandler(void) { HAL_DMA_IRQHandler(&rx_dma); }
void DMA1_Channel4_IRQHandler(void) { HAL_DMA_IRQHandler(&tx_dma); }
void LPUART1_IRQHandler(void) { HAL_UART_IRQHandler(&hlpuart1); }

#ifndef BOARD_CM4_UART_H
#define BOARD_CM4_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t pe, fe, ne, ore, dma, overflow, recovered, failed;
} board_cm4_errors_t;
board_cm4_errors_t board_cm4_errors(void);
bool board_cm4_uart_init(void);
/* メイン処理専用。受信欠落時は残りのデータを捨て、フレーム同期のやり直しを通知する。 */
size_t board_cm4_uart_read(uint8_t *out, size_t capacity, bool *discontinuity);
bool board_cm4_uart_write(const uint8_t *data, size_t length);

void board_cm4_uart_rx_boundary(void);
void board_cm4_uart_tx_complete(void);
void board_cm4_uart_error(void);

#endif

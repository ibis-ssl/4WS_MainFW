#ifndef APP_CM4_UART_H
#define APP_CM4_UART_H

#include <stdbool.h>
#include <stdint.h>

bool app_cm4_uart_init(uint32_t now);
bool app_cm4_uart_recent_rx(uint32_t now);
void app_cm4_uart_receive(uint32_t now);
void app_cm4_uart_feedback(uint32_t now, bool maintenance);

#endif

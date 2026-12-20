#ifndef APP_CM4_UART_H
#define APP_CM4_UART_H

#include <stdbool.h>
#include <stdint.h>

bool app_cm4_uart_init(uint32_t now);
typedef struct {
    uint32_t frame_age, accepted_age, change_age, checksum_errors, repeats;
    uint8_t counter;
} app_cm4_link_t;
app_cm4_link_t app_cm4_link(uint32_t now);
bool app_cm4_reset_due(uint32_t now, uint8_t mode, bool inhibited);
bool app_cm4_uart_recent_rx(uint32_t now);
void app_cm4_uart_receive(uint32_t now);
void app_cm4_uart_feedback(uint32_t now, bool maintenance);

#endif

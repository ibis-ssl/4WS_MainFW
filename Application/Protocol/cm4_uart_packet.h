#ifndef CM4_UART_PACKET_H
#define CM4_UART_PACKET_H

#include <stdbool.h>
#include <stdint.h>

enum { CM4_UART_COMMAND_BODY_SIZE = 64, CM4_UART_COMMAND_SIZE = 72, CM4_UART_FEEDBACK_SIZE = 128, CM4_UART_STATUS_SIZE = 8, CM4_UART_DIAG_SIZE = 48, CM4_UART_RANGE_SIZE = 24, CM4_UART_MOTION_SIZE = 40 };

typedef struct {
    uint8_t data[CM4_UART_COMMAND_SIZE];
    uint8_t used;
    bool maintenance;
    uint32_t checksum_errors;
} cm4_uart_rx_t;

typedef struct {
    uint16_t error_id;
    float imu_yaw_deg, error_value, battery_v, capacitor_v, mouse_quality;
    float mouse[4];
    float motor_rps[4], relative_deg, vx, vy;
    uint8_t current[4];
    int16_t steer_mrad[4];
    uint8_t fet_c, coil_c[2], steer_c[4];
    bool ball_present;
} cm4_uart_feedback_t;

/* trueのときdataの先頭64バイトに検証済みボディがある。 */
bool cm4_uart_rx_byte(cm4_uart_rx_t *rx, uint8_t byte);
void cm4_uart_encode_feedback(uint8_t out[CM4_UART_FEEDBACK_SIZE], const cm4_uart_feedback_t *feedback,
                              uint8_t check_counter, uint8_t tx_sequence);

void cm4_uart_encode_status(uint8_t out[CM4_UART_STATUS_SIZE], uint8_t cycle, uint8_t state, uint8_t echo);

void cm4_uart_finish_motion(uint8_t *out, uint8_t cycle, uint8_t echo);
void cm4_uart_finish_range(uint8_t *out, uint8_t cycle, uint8_t echo);
void cm4_uart_finish_diag(uint8_t out[CM4_UART_DIAG_SIZE], uint8_t cycle, uint8_t echo);

#endif

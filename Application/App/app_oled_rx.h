/* OLED診断専用。制御の有効性判定には使用しない。 */
#pragma once
#include "Board/board_can.h"

typedef enum {
    G0_RX,
    G1_RX,
    G2_RX,
    G3_RX,
    STR0,
    STR1,
    CAL0,
    CAL1,
    TMP0,
    TMP1,
    BAT,
    CAP,
    IBAT,
    FET,
    FLAGS,
    DRIB,
    BALL1,
    BALL2,
    OPTICAL,
    SUB_VOLT,
    RX_COUNT
} oled_rx_id_t;
typedef struct {
    uint32_t at;
    uint8_t data[8], dlc;
    uint16_t count, hz;
} oled_rx_t;
typedef struct {
    uint16_t id;
    uint8_t bus;
} oled_node_t;
typedef struct {
    uint32_t at;
    uint8_t data[8], bus;
} oled_fault_t;
extern const oled_node_t oled_nodes[RX_COUNT];
extern const oled_rx_t *const oled_rx;
extern uint32_t oled_bus_hz[BOARD_CAN_COUNT];
void app_oled_rx_init(uint32_t now);
void app_oled_rx_tick(uint32_t now);
const oled_fault_t *app_oled_fault(unsigned index);

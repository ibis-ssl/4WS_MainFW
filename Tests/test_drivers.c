/*
 * 実ソースにHALモックを接続し、転送順序・境界値・バッファ寿命・異常系を検証する。
 * IRQの実時間競合や電気的動作は実機検証の対象であり、この検証には含めない。
 */
#include "stm32g4xx_hal.h"
#include "Board/board_can.h"
#include "Board/board_gpio.h"
#include "Board/board_debug_uart.h"
#include "Board/board_debug_rtt.h"
#include "Board/board_user_adc.h"
#include "Board/board_buzzer.h"
#include "Board/board_pwm_math.h"
#include "Device/buzzer.h"
#include "Device/user_switch.h"
#include "Device/power_board.h"
#include "App/app.h"
#include "App/app_board_reset.h"
#include "Board/board_time.h"
#include "App/app_steer_update.h"
#include "App/app_control.h"
#include "App/app_motor_debug.h"
#include "App/app_power_features.h"
#include "App/app_power_update.h"
#include "App/app_upper_input.h"
#include "App/app_cm4_uart.h"
#include "App/app_diagnostics.h"
#include "Board/board_cm4_uart.h"
#include "Board/board_spi_probe.h"
#include "App/app_yaw.h"
#include "Protocol/cm4_uart_packet.h"
#include "App/app_oled_pages.h"
#include "App/app_oled_rx.h"
#include "Device/oled.h"
#include "Board/board_gpio.h"
#include "Device/orion_can.h"
#include "Board/board_control_timer.h"
#include "Board/board_critical.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t mock_primask, mock_tick;
uint32_t mock_basepri, mock_ipsr;
void (*mock_dmb_hook)(void);
TIM_TypeDef mock_tim6;
mock_core_debug_t mock_core_debug;
mock_dwt_t mock_dwt;
static unsigned reset_count;
mock_rcc_t mock_rcc;
mock_pwr_t mock_pwr;
mock_tamp_t mock_tamp;
static bool fail_cm4_dma;
void NVIC_SystemReset(void) { ++reset_count; mock_rcc.CSR = RCC_CSR_SFTRSTF; }
static uint32_t irq_priorities[MOCK_IRQ_COUNT], uart_transfers;
void TIM6_DAC_IRQHandler(void);
static FDCAN_GlobalTypeDef can_regs[2];
FDCAN_HandleTypeDef hfdcan1 = {0, &can_regs[0]}, hfdcan2 = {1, &can_regs[1]};
UART_HandleTypeDef huart4, hlpuart1;
ADC_HandleTypeDef hadc1;
static TIM_TypeDef timer;
TIM_HandleTypeDef htim1 = {.Instance=&timer};
static unsigned int can_free[2], can_sent_count[2], rx_count[2], rx_position[2];
static uint32_t latest_buffer[2], pending_buffers[2], cancelled_buffers[2];
static bool fail_can_tx, fail_uart_tx, fail_uart_rx, fail_start;
static board_can_frame_t sent[2][8192], incoming[2][64];
static FDCAN_RxHeaderTypeDef rx_header_override;
static bool override_header;
static uint8_t *uart_rx, *uart_tx;
static uint16_t uart_tx_length;
static uint8_t *cm4_rx, *cm4_tx;
static uint16_t cm4_rx_length;
static unsigned int cm4_tx_count;
static size_t uart_offset(const char *expected)
{
    size_t length = strlen(expected);
    for (size_t offset = 0; offset + length <= uart_tx_length; ++offset) {
        if (memcmp(uart_tx + offset, expected, length) == 0) { return offset; }
    }
    return SIZE_MAX;
}
static bool uart_contains(const char *expected) { return uart_offset(expected) != SIZE_MAX; }

static size_t assert_uart_lines(void)
{
    size_t start = 0, lines = 0;
    for (size_t i = 0; i < uart_tx_length; ++i) {
        if (uart_tx[i] == '\n') {
            assert(i > start && uart_tx[i - 1] == '\r' && i - start + 1 <= 200);
            start = i + 1;
            lines++;
        }
    }
    assert(start == uart_tx_length);
    return lines;
}
static uint16_t *adc_values;
static uint32_t apb_divider = 1, pclk2 = 170000000;
static const char *rtt_input = "";
static char rtt_output[192];

void board_debug_rtt_init(void) {}
bool board_debug_rtt_imu_requested(uint32_t now) { (void)now; return false; }
void board_debug_rtt_write_imu(const void *data, size_t length) { (void)data; (void)length; }
bool board_debug_rtt_mouse_requested(uint32_t now) { (void)now; return false; }
void board_debug_rtt_write_mouse(const void *data, size_t length) { (void)data; (void)length; }
bool board_debug_rtt_wheel_requested(uint32_t now) { (void)now; return false; }
void board_debug_rtt_write_wheel(const void *data, size_t length) { (void)data; (void)length; }
bool board_debug_rtt_read(uint8_t *value)
{
    if (*rtt_input == '\0') { return false; }
    *value = (uint8_t)*rtt_input++;
    return true;
}
void board_debug_rtt_write(const char *line)
{
    (void)snprintf(rtt_output, sizeof(rtt_output), "%s", line);
}
uint32_t HAL_GetTick(void) { return mock_tick; }
void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t a, uint32_t b) { irq_priorities[irq]=a; (void)b; }
void HAL_NVIC_EnableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_NVIC_DisableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq) { (void)irq; }
HAL_StatusTypeDef HAL_FDCAN_ConfigFilter(FDCAN_HandleTypeDef *h, FDCAN_FilterTypeDef *f)
{ (void)h; assert(f->FilterID1 == 0 && f->FilterID2 == 0); return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef *h, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{ (void)h; assert(a == FDCAN_REJECT && b == FDCAN_REJECT && c == FDCAN_REJECT_REMOTE && d == FDCAN_REJECT_REMOTE); return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_ConfigInterruptLines(FDCAN_HandleTypeDef *h, uint32_t a, uint32_t b)
{ (void)h; (void)a; (void)b; return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_Start(FDCAN_HandleTypeDef *h) { return fail_start && h->index == 1 ? HAL_ERROR : HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_Stop(FDCAN_HandleTypeDef *h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_ActivateNotification(FDCAN_HandleTypeDef *h, uint32_t a, uint32_t b)
{ (void)h; (void)a; (void)b; return HAL_OK; }
uint32_t HAL_FDCAN_GetTxFifoFreeLevel(FDCAN_HandleTypeDef *h) { return can_free[h->index]; }
HAL_StatusTypeDef HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef *h, const FDCAN_TxHeaderTypeDef *header, const uint8_t *data)
{
    if (fail_can_tx) { return HAL_ERROR; }
    assert(can_free[h->index] > 0);
    assert(header->DataLength <= 8 && header->FDFormat == FDCAN_CLASSIC_CAN && header->IdType == FDCAN_STANDARD_ID);
    assert(can_sent_count[h->index] < sizeof(sent[0])/sizeof(sent[0][0]));
    board_can_frame_t *f = &sent[h->index][can_sent_count[h->index]++];
    f->id = (uint16_t)header->Identifier;
    f->length = (uint8_t)header->DataLength;
    memcpy(f->data, data, f->length);
    latest_buffer[h->index] = 1U << (can_sent_count[h->index] % 3U);
    can_free[h->index]--;
    return HAL_OK;
}
uint32_t HAL_FDCAN_GetLatestTxFifoQRequestBuffer(const FDCAN_HandleTypeDef *h)
{ return latest_buffer[h->index]; }
uint32_t HAL_FDCAN_IsTxBufferMessagePending(const FDCAN_HandleTypeDef *h, uint32_t mask)
{ return pending_buffers[h->index] & mask; }
HAL_StatusTypeDef HAL_FDCAN_AbortTxRequest(FDCAN_HandleTypeDef *h, uint32_t mask)
{
    cancelled_buffers[h->index] |= pending_buffers[h->index] & mask;
    pending_buffers[h->index] &= ~mask;
    return HAL_OK;
}
uint32_t HAL_FDCAN_GetRxFifoFillLevel(FDCAN_HandleTypeDef *h, uint32_t fifo) { (void)fifo; return rx_count[h->index]; }
HAL_StatusTypeDef HAL_FDCAN_GetRxMessage(FDCAN_HandleTypeDef *h, uint32_t fifo, FDCAN_RxHeaderTypeDef *header, uint8_t *data)
{
    (void)fifo;
    board_can_frame_t *f = &incoming[h->index][rx_position[h->index]++];
    *header = (FDCAN_RxHeaderTypeDef){.Identifier=f->id, .DataLength=f->length};
    if (override_header) { *header = rx_header_override; }
    memcpy(data, f->data, 8); rx_count[h->index]--; return HAL_OK;
}
void HAL_FDCAN_IRQHandler(FDCAN_HandleTypeDef *h) { (void)h; }
HAL_StatusTypeDef HAL_DMA_Init(DMA_HandleTypeDef *h) { (void)h; return HAL_OK; }
void HAL_DMA_IRQHandler(DMA_HandleTypeDef *h) { (void)h; }
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *h, uint8_t *data, uint16_t length)
{ assert(h == &huart4 && length == 1); uart_rx=data; h->ErrorCode=0; return fail_uart_rx ? HAL_ERROR : HAL_OK; }
HAL_StatusTypeDef HAL_UART_Receive_DMA(UART_HandleTypeDef *h, uint8_t *data, uint16_t length)
{
    assert(h == &hlpuart1 && h->hdmarx->Init.Mode == DMA_CIRCULAR);
    if (fail_cm4_dma) { return HAL_ERROR; }
    cm4_rx = data;
    cm4_rx_length = length;
    h->hdmarx->remaining = length;
    return HAL_OK;
}
static uint8_t spi_command[SPI_COMMAND], spi_batch[SPI_BATCH];
static bool spi_pending;

bool board_spi_read(uint8_t *data)
{
    if (!spi_pending) return false;
    memcpy(data, spi_command, SPI_COMMAND);
    spi_pending = false;
    return true;
}
bool board_spi_sub_read(uint8_t *data) { (void)data; return false; }
void board_spi_sub_reply(const uint8_t *data) { (void)data; assert(false); }
void board_spi_publish(const uint8_t *data)
{
    memcpy(spi_batch, data, SPI_BATCH);
    cm4_tx = spi_batch + CM4_UART_MOTION_SIZE;
    assert(data[0]==0xab && data[1]==0xef && data[3]==1 && data[4]==cm4_tx[4] && data[5]==cm4_tx[3]);
    cm4_tx_count++;
}
HAL_StatusTypeDef HAL_UART_Transmit_DMA(UART_HandleTypeDef *h, uint8_t *data, uint16_t length)
{
    assert(h == &huart4); uart_tx=data; uart_tx_length=length; if (!fail_uart_tx) { uart_transfers++; } return fail_uart_tx ? HAL_ERROR : HAL_OK;
}
HAL_StatusTypeDef HAL_UART_Abort(UART_HandleTypeDef *h) { assert(h == &hlpuart1); h->ErrorCode=0; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_AbortTransmit(UART_HandleTypeDef *h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_AbortReceive(UART_HandleTypeDef *h) { h->ErrorCode=0; return HAL_OK; }
void HAL_UART_IRQHandler(UART_HandleTypeDef *h) { (void)h; }
HAL_StatusTypeDef HAL_ADCEx_Calibration_Start(ADC_HandleTypeDef *h, uint32_t mode) { (void)h; (void)mode; return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_Start_DMA(ADC_HandleTypeDef *h, uint32_t *data, uint32_t size)
{ (void)h; assert(size == 32); adc_values=(uint16_t *)data; return HAL_OK; }
void HAL_ADC_IRQHandler(ADC_HandleTypeDef *h) { (void)h; }
HAL_StatusTypeDef HAL_TIM_PWM_Start(TIM_HandleTypeDef *h, uint32_t channel) { (void)h; (void)channel; return HAL_OK; }
HAL_StatusTypeDef HAL_TIM_PWM_Stop(TIM_HandleTypeDef *h, uint32_t channel) { (void)h; (void)channel; return HAL_OK; }
void HAL_RCC_GetClockConfig(RCC_ClkInitTypeDef *c, uint32_t *latency) { c->APB2CLKDivider=apb_divider; c->APB1CLKDivider=1; *latency=4; }
uint32_t HAL_RCC_GetPCLK2Freq(void) { return pclk2; }
uint32_t HAL_RCC_GetPCLK1Freq(void) { return 170000000; }
uint32_t HAL_RCC_GetHCLKFreq(void) { return 170000000; }
HAL_StatusTypeDef HAL_TIM_Base_Init(TIM_HandleTypeDef *h)
{ h->Instance->PSC=h->Init.Prescaler; h->Instance->ARR=h->Init.Period; h->Instance->SR=TIM_FLAG_UPDATE; return HAL_OK; }
HAL_StatusTypeDef HAL_TIM_Base_Start_IT(TIM_HandleTypeDef *h) { h->Instance->DIER=TIM_IT_UPDATE; return HAL_OK; }

static void test_can(void)
{
    uint8_t data[8] = {0}; board_can_stats_t stats;
    assert(!board_can_send(BOARD_CAN_1, 1, data));
    fail_start=true; assert(!board_can_init()); assert(!board_can_send(BOARD_CAN_1, 1, data));
    fail_start=false; assert(board_can_init()); assert(!board_can_init());
    assert(!board_can_send((board_can_bus_t)-1, 1, data));
    assert(!board_can_send(BOARD_CAN_1, 0x800, data));
    assert(!board_can_send(BOARD_CAN_1, 1, NULL));
    for (unsigned int i=0; i<20; ++i) { data[0]=(uint8_t)i; assert(board_can_send(BOARD_CAN_1, (uint16_t)i, data)); }
    assert(!board_can_send(BOARD_CAN_1, 99, data));
    can_free[1]=3; assert(board_can_send(BOARD_CAN_2, 123, data)); assert(can_sent_count[1]==1);
    mock_primask=1; can_free[0]=3; HAL_FDCAN_TxFifoEmptyCallback(&hfdcan1); assert(mock_primask==1); mock_primask=0;
    assert(can_sent_count[0]==3);
    data[0]=20; assert(board_can_send(BOARD_CAN_1, 20, data));
    for (int i=0; i<6; ++i) { can_free[0]=3; board_can_process(); }
    assert(can_sent_count[0]==21);
    for (unsigned int i=0; i<21; ++i) { assert(sent[0][i].id==i && sent[0][i].data[0]==i); }
    can_free[0]=3; fail_can_tx=true; assert(board_can_send(BOARD_CAN_1, 100, data));
    fail_can_tx=false; board_can_process(); assert(sent[0][21].id==100);
    for (unsigned int i=0; i<22; ++i) { incoming[0][i]=(board_can_frame_t){.id=(uint16_t)i,.length=8,.data={0xA5}}; }
    rx_position[0]=0; rx_count[0]=22; mock_tick=123;
    for (int i=0; i<8; ++i) { HAL_FDCAN_RxFifo0Callback(&hfdcan1, 0); }
    board_can_frame_t f;
    for (unsigned int i=0; i<20; ++i) { assert(board_can_receive(BOARD_CAN_1, &f)); assert(f.id==i && f.length==8 && f.data[0]==0xA5 && f.received_ms==123); }
    assert(!board_can_receive(BOARD_CAN_1, &f));
    override_header=true;
    FDCAN_RxHeaderTypeDef invalid[]={{.IdType=1,.DataLength=8},{.RxFrameType=1,.DataLength=8},{.FDFormat=1,.DataLength=8},{.DataLength=9}};
    for (unsigned int i=0; i<4; ++i) { rx_position[0]=0; rx_count[0]=1; rx_header_override=invalid[i]; HAL_FDCAN_RxFifo0Callback(&hfdcan1,0); assert(!board_can_receive(BOARD_CAN_1,&f)); }
    override_header=false;
    HAL_FDCAN_RxFifo0Callback(&hfdcan1,FDCAN_IT_RX_FIFO0_MESSAGE_LOST);
    HAL_FDCAN_ErrorStatusCallback(&hfdcan1,FDCAN_IT_BUS_OFF);
    board_can_get_stats(BOARD_CAN_1,&stats);
    assert(stats.tx_dropped==1 && stats.rx_dropped==2 && stats.rx_invalid==4 && stats.rx_lost==1 && stats.bus_off_events==1);
    assert(stats.tx_errors>0);
}
static void test_uart(void)
{
    assert(board_debug_uart_init());
    uint8_t text[]={1,2,3};
    assert(board_debug_uart_write(text,3)); text[0]=9;
    assert(uart_tx[0]==1 && uart_tx_length==3);
    assert(!p("overwrite")); assert(uart_tx[0]==1);
    HAL_UART_TxCpltCallback(&huart4);
    char huge[2002]; memset(huge,'x',sizeof(huge)); huge[2001]=0;
    assert(!p("%s",huge));
    assert(!board_debug_uart_write(huge,2001)); assert(!board_debug_uart_write(NULL,1));
    assert(p("%s:%u","ok",42)); assert(uart_tx_length==5 && memcmp(uart_tx,"ok:42",5)==0);
    huart4.ErrorCode=HAL_UART_ERROR_DMA; HAL_UART_ErrorCallback(&huart4);
    assert(!board_debug_uart_write(text,3)); board_debug_uart_process();
    fail_uart_tx=true; assert(!board_debug_uart_write(text,3)); fail_uart_tx=false;
    assert(board_debug_uart_write(text,3)); HAL_UART_TxCpltCallback(&huart4);
    huart4.ErrorCode=0;
    for (unsigned int i=0; i<257; ++i) { *uart_rx=(uint8_t)i; HAL_UART_RxCpltCallback(&huart4); }
    uint8_t value;
    for (unsigned int i=0; i<256; ++i) { assert(board_debug_uart_read(&value) && value==(uint8_t)i); }
    assert(!board_debug_uart_read(&value));
    huart4.ErrorCode=1; *uart_rx='q'; HAL_UART_RxCpltCallback(&huart4);
    assert(huart4.ErrorCode==1); HAL_UART_ErrorCallback(&huart4);
    assert(!board_debug_uart_read(&value)); board_debug_uart_process();
    board_debug_uart_stats_t stats; board_debug_uart_get_stats(&stats);
    assert(stats.rx_dropped==1 && stats.rx_errors==1 && stats.tx_errors==2);
}
static void test_adc_switch(void)
{
    assert(user_switch_read()==USER_SWITCH_INVALID); assert(board_user_adc_init());
    assert(user_switch_read()==USER_SWITCH_INVALID);
    const uint16_t raw[]={0,100,101,500,501,2000,2001,3000,3001,3900,3901,4095};
    const user_switch_t expect[]={USER_SWITCH_CENTER,USER_SWITCH_CENTER,USER_SWITCH_BACK,USER_SWITCH_BACK,
        USER_SWITCH_RIGHT,USER_SWITCH_RIGHT,USER_SWITCH_FORWARD,USER_SWITCH_FORWARD,USER_SWITCH_LEFT,
        USER_SWITCH_LEFT,USER_SWITCH_NONE,USER_SWITCH_NONE};
    for (unsigned int i=0; i<12; ++i) { assert(user_switch_decode(raw[i],true)==expect[i]); }
    assert(user_switch_decode(4096,true)==USER_SWITCH_INVALID);
    assert(user_switch_decode(0,false)==USER_SWITCH_INVALID);
    assert(user_switch_decode(50, true) == 0x01);
    assert(user_switch_decode(110, true) == 0x02);
    assert(user_switch_decode(501, true) == 0x04);
    assert(user_switch_decode(2400, true) == 0x08);
    assert(user_switch_decode(3001, true) == 0x10);
    assert(user_switch_decode(4095, true) == 0x00);
    mock_tick=UINT32_MAX-20; adc_values[15]=501; HAL_ADC_ConvHalfCpltCallback(&hadc1);
    mock_tick=20; assert(user_switch_read()==USER_SWITCH_RIGHT);
    mock_tick=200; assert(user_switch_read()==USER_SWITCH_INVALID);
    adc_values[31]=3001; HAL_ADC_ConvCpltCallback(&hadc1); assert(user_switch_read()==USER_SWITCH_LEFT);
    HAL_ADC_ErrorCallback(&hadc1); HAL_ADC_ConvCpltCallback(&hadc1);
    assert(user_switch_read()==USER_SWITCH_INVALID && board_user_adc_error_count()==1);
}
static void test_buzzer(void)
{
    board_pwm_plan_t plan;
    assert(!board_pwm_calculate(170000000,0,&plan)); assert(!board_pwm_calculate(170000000,20001,&plan));
    assert(!board_pwm_calculate(0,2000,&plan)); assert(!board_pwm_calculate(170000000,2000,NULL));
    for (uint32_t hz=1; hz<=20000; ++hz) {
        assert(board_pwm_calculate(170000000,hz,&plan));
        double actual=170000000.0/((plan.prescaler+1.0)*(plan.period+1.0));
        assert(fabs(actual-hz)/hz < 0.00006);
        assert(plan.pulse>0 && plan.pulse<=plan.period);
    }
    assert(board_buzzer_init() && timer.CCR1==0);
    uint32_t actual;
    assert(board_buzzer_set_hz(2000,&actual) && actual==2000000);
    assert((timer.PSC+1U)*(timer.ARR+1U)==85000U);
    apb_divider=2; pclk2=85000000; assert(board_buzzer_set_hz(2000,&actual) && actual==2000000);
    mock_tick=UINT32_MAX-10; assert(buzzer_start(1046,20));
    mock_tick=8; buzzer_process(); assert(timer.CCR1!=0);
    mock_tick=9; buzzer_process(); assert(timer.CCR1==0);
    assert(buzzer_start(2000,0)); mock_tick+=100000; buzzer_process(); assert(timer.CCR1!=0); buzzer_stop(); assert(timer.CCR1==0);
}
static void test_power(void)
{
    uint8_t data[8];
    assert(power_packet_on(true,data)); const uint8_t on[8]={0,1}; assert(memcmp(on,data,8)==0);
    assert(power_packet_param(POWER_PARAM_MAX_VOLTAGE,24.0f,data));
    const uint8_t param[8]={2,0,0,0xC0,0x41,0,0,0}; assert(memcmp(param,data,8)==0);
    assert(!power_packet_param((power_param_t)0,24,data));
    assert(!power_packet_param(POWER_PARAM_MAX_VOLTAGE,NAN,data));
    assert(!power_packet_param(POWER_PARAM_MAX_VOLTAGE,-1,data));
    assert(power_packet_reset(data) && data[0]==0x5A && data[1]==0xA5);
    board_can_frame_t f={.id=0x215,.length=8,.data={0,0,0xC0,0x41},.received_ms=100};
    assert(power_board_accept(BOARD_CAN_2,&f)); power_board_status_t s;
    assert(power_board_get_status(BOARD_CAN_2,&s) && s.battery_valid && s.battery_voltage==24.0f && s.battery_ms==100);
    assert(power_board_get_status(BOARD_CAN_1,&s) && !s.battery_valid);
    f.length=4; assert(power_board_accept(BOARD_CAN_2,&f));
    assert(!power_board_accept(BOARD_CAN_1,&f));
    f.length=3; assert(!power_board_accept(BOARD_CAN_2,&f)); f.length=8;
    f.id=0x200; assert(!power_board_accept(BOARD_CAN_2,&f));
    f.id=0x224; f.data[0]=40; f.data[1]=41; f.data[2]=42; assert(power_board_accept(BOARD_CAN_2,&f));
    assert(power_board_get_status(BOARD_CAN_2,&s) && s.fet_temp==40 && s.coil_temp[1]==42);
    f = (board_can_frame_t){.id=0x234,.length=4,.data={0,0,0x50,0xC0},.received_ms=101};
    assert(!power_board_accept(BOARD_CAN_1,&f) && power_board_accept(BOARD_CAN_2,&f));
    f.data[2]=0x80; f.data[3]=0x7F; assert(!power_board_accept(BOARD_CAN_2,&f));
    f = (board_can_frame_t){.id=0x244,.length=8,.data={0x15},.received_ms=102};
    assert(power_board_accept(BOARD_CAN_2,&f));
    f.length=1; assert(!power_board_accept(BOARD_CAN_2,&f));
    f = (board_can_frame_t){.id=0,.length=8,.data={100,0,0,0x20,0,0,0xA0,0x41}};
    assert(!power_board_accept(BOARD_CAN_1,&f) && power_board_accept(BOARD_CAN_2,&f));
    f.data[0]=0; assert(!power_board_accept(BOARD_CAN_2,&f));
    assert(power_board_get_status(BOARD_CAN_2,&s) && s.current_valid && s.battery_current == -3.25f && s.current_ms==101);
    assert(s.flags_valid && s.flags==0x15 && s.flags_ms==102 && s.fault_seen && s.fault_code==0x2000 && s.fault_value==20.0f);
    can_free[1]=0; can_free[0]=3;
    for (unsigned int i=0; i<20; ++i) { assert(board_can_send(BOARD_CAN_2,1,data)); }
    assert(power_board_set_on(true)==0);
    for (int i=0; i<7; ++i) { can_free[1]=3; board_can_process(); }
    unsigned int other_count=can_sent_count[0];
    assert(power_board_set_on(true)==1);
    unsigned int count=can_sent_count[1];
    assert(sent[1][count-1].id==0x010 && memcmp(sent[1][count-1].data,on,8)==0);
    assert(can_sent_count[0]==other_count);
}

static void test_power_supply(void)
{
    assert(board_can_init());
    const uint8_t off[8] = {0}, on[8] = {0,1}, standby[8] = {1,0,200};
    const uint32_t start = UINT32_MAX - 30U;
    power_board_supply_start(start, false);
    can_free[1] = 3;
    power_board_supply_process(start, false);
    assert(sent[1][0].id == 0x010U && memcmp(sent[1][0].data, off, 8) == 0);
    power_board_supply_process(start + 1U, true);
    assert(sent[1][1].id == 0x110U && memcmp(sent[1][1].data, standby, 8) == 0);
    power_board_supply_process(start + 20U, true);
    assert(can_sent_count[1] == 2U);
    can_free[1] = 0;
    power_board_supply_process(start + 21U, true);
    assert(can_sent_count[1] == 2U);
    can_free[1] = 3;
    power_board_supply_process(start + 22U, true);
    assert(sent[1][2].id == 0x010U && memcmp(sent[1][2].data, on, 8) == 0);
    power_board_supply_process(start + 41U, true);
    assert(can_sent_count[1] == 3U);
    power_board_supply_process(start + 42U, true);
    assert(sent[1][3].id == 0x010U && memcmp(sent[1][3].data, on, 8) == 0);
    uint32_t power_buffer = latest_buffer[1];
    assert(board_can_send_immediate(BOARD_CAN_2, 0x352U, off, 2));
    uint32_t steer_buffer = latest_buffer[1];
    pending_buffers[1] = power_buffer | steer_buffer;
    board_can_frame_t flags = {.id=0x244U,.length=8,.data={0x18},.received_ms=start+43U};
    assert(power_board_accept(BOARD_CAN_2, &flags) && !power_board_supply_fault());
    flags.data[0] |= 4U;
    assert(power_board_accept(BOARD_CAN_2, &flags) && power_board_supply_fault());
    can_free[1] = 3;
    power_board_supply_process(start + 43U, true);
    assert(sent[1][5].id == 0x010U && memcmp(sent[1][5].data, off, 8) == 0);
    assert(cancelled_buffers[1] == power_buffer && pending_buffers[1] == steer_buffer);
    flags.data[0] = 0;
    assert(power_board_accept(BOARD_CAN_2, &flags));
    power_board_supply_process(start + 63U, true);
    assert(sent[1][6].id == 0x010U && memcmp(sent[1][6].data, off, 8) == 0);
    assert(strcmp(power_board_supply_status(), "FLT") == 0 && can_sent_count[0] == 0);
}
static void test_control_callback(void) { mock_dwt.CYCCNT += 340001U; mock_tim6.SR |= TIM_FLAG_UPDATE; }
static void test_control_timer(void)
{
    assert(!board_control_timer_start(0,test_control_callback));
    assert(!board_control_timer_start(333,test_control_callback));
    assert(board_control_timer_start(500,test_control_callback));
    assert(mock_tim6.PSC==169 && mock_tim6.ARR==1999 && mock_tim6.SR==0);
    assert(irq_priorities[TIM6_DAC_IRQn] < irq_priorities[UART4_IRQn]);
    uint32_t lock=board_critical_enter();
    assert(mock_primask==0 && mock_basepri==(5U << 4));
    uint32_t nested=board_critical_enter(); board_critical_exit(nested); assert(mock_basepri==(5U << 4));
    /* 制御優先度2はBASEPRIの禁止対象に入らない。 */
    assert((irq_priorities[TIM6_DAC_IRQn] << 4) < mock_basepri);
    mock_tim6.SR=TIM_FLAG_UPDATE; mock_tim6.CNT=3;
    TIM6_DAC_IRQHandler(); board_critical_exit(lock);
    board_control_timer_stats_t s; board_control_timer_get_stats(&s);
    assert(s.calls==1 && s.overruns==1 && s.max_execution_cycles==340001 && s.max_entry_delay_us==3);
    assert(mock_basepri==0 && mock_tim6.SR==0);
}
static void interrupt_adc_publish(void)
{
    app_control_step();
    assert(app_control_user_switch()==USER_SWITCH_RIGHT);
}
static void assert_tone(unsigned hz)
{
    if (!hz) { assert(timer.CCR1 == 0); return; }
    board_pwm_plan_t plan;
    assert(board_pwm_calculate(170000000, hz, &plan));
    if (timer.PSC != plan.prescaler || timer.ARR != plan.period || timer.CCR1 != plan.pulse) {
        fprintf(stderr, "tick %u expected %u Hz, PSC=%u ARR=%u CCR=%u\n",
                mock_tick, hz, timer.PSC, timer.ARR, timer.CCR1);
        assert(false);
    }
}

static void test_app_periodic(void)
{
    assert(app_init());
    assert_tone(1046);
    assert(uart_transfers==0);
    adc_values[15]=501; HAL_ADC_ConvHalfCpltCallback(&hadc1);
    mock_dmb_hook=interrupt_adc_publish;
    adc_values[15]=3001; HAL_ADC_ConvHalfCpltCallback(&hadc1);
    app_control_step(); assert(app_control_user_switch()==USER_SWITCH_LEFT);
    for (uint32_t t=1;t<=1000;++t) {
        mock_tick=t;
        if (t%2U==0) { mock_ipsr=1; mock_tim6.SR=TIM_FLAG_UPDATE; TIM6_DAC_IRQHandler(); mock_ipsr=0; }
        app_process();
        static const unsigned start[] = {1046,1174,1318,1396};
        if (t < 200U) { assert_tone(start[t/50]); }
        else if (t < 300U) { assert_tone(0); }
        if (t%100U==0) {
            assert(uart_transfers==t/100U && uart_contains("SYSTEM") && uart_contains("Ad="));
            assert(assert_uart_lines() == (t == 100U ? 4U : 1U));
            assert(uart_contains("4ws main start") == (t == 100U));
            HAL_UART_TxCpltCallback(&huart4);
        }
    }
    board_control_timer_stats_t s; board_control_timer_get_stats(&s); assert(s.calls==500);
    /* mainを停止しても制御IRQの入力取込みと実行回数は進む。 */
    adc_values[15]=3001; HAL_ADC_ConvHalfCpltCallback(&hadc1);
    mock_tim6.SR=TIM_FLAG_UPDATE; TIM6_DAC_IRQHandler();
    assert(app_control_user_switch()==USER_SWITCH_LEFT);
    assert(uart_transfers==10);
    mock_ipsr=1; assert(!p("IRQ forbidden")); mock_ipsr=0; assert(uart_transfers==10);
    mock_tick=1450; app_process(); assert(uart_transfers==11);
    app_process(); assert(uart_transfers==11); HAL_UART_TxCpltCallback(&huart4);
    mock_tick=1499; app_process(); assert(uart_transfers==11);
    mock_tick=1500; app_process(); assert(uart_transfers==12);
    mock_tick=1600; app_process(); assert(uart_transfers==12);
    HAL_UART_TxCpltCallback(&huart4); mock_tick=1699; app_process(); assert(uart_transfers==12);
    mock_tick=1700; app_process(); assert(uart_transfers==13);
    HAL_UART_TxCpltCallback(&huart4);
    mock_tick=UINT32_MAX-50U; app_process(); assert(uart_transfers==14);
    HAL_UART_TxCpltCallback(&huart4);
    mock_tick=3; app_process(); assert(uart_transfers==14);
    mock_tick=4; app_process(); assert(uart_transfers==15);
    HAL_UART_TxCpltCallback(&huart4);
    mock_tick=103; app_process(); assert(uart_transfers==15);
    mock_tick=104; app_process(); assert(uart_transfers==16);
    HAL_UART_TxCpltCallback(&huart4);
    /* CRLFは1ページだけ送り、接続なしの値を0として表示しない。 */
    *uart_rx = '\r'; HAL_UART_RxCpltCallback(&huart4);
    *uart_rx = '\n'; HAL_UART_RxCpltCallback(&huart4);
    mock_tick=204; app_process(); assert(uart_contains("UART RAW") && uart_contains("SPI=n/a U4="));
    HAL_UART_TxCpltCallback(&huart4);
    *uart_rx = '1'; HAL_UART_RxCpltCallback(&huart4);
    *uart_rx = 'q'; HAL_UART_RxCpltCallback(&huart4);
    mock_tick=304; app_process(); assert(uart_contains("MOTOR") && uart_contains("R[rpm]=    --,    --,    --,    --"));
    assert(assert_uart_lines() == 2U);
    HAL_UART_TxCpltCallback(&huart4);
    *uart_rx = '3'; HAL_UART_RxCpltCallback(&huart4);
    mock_tick=404; app_process();
    HAL_UART_TxCpltCallback(&huart4);
    mock_tick=504; app_process(); assert(uart_contains("IB=    --"));
    size_t temp_column = uart_offset("FET=");
    assert(temp_column != SIZE_MAX);
    assert(assert_uart_lines() == 1U);
    HAL_UART_TxCpltCallback(&huart4);
    board_can_frame_t power = {.id=0x234,.length=4,.data={0,0,0x50,0xC0},.received_ms=504};
    assert(power_board_accept(BOARD_CAN_2,&power));
    mock_tick=604; app_process(); assert(uart_contains("IB=  -3.3") && uart_offset("FET=")==temp_column);
    assert(assert_uart_lines() == 1U);
    HAL_UART_TxCpltCallback(&huart4);
    mock_tick=3004; app_process(); assert(uart_contains("IB= stale") && uart_offset("FET=")==temp_column);
    assert(assert_uart_lines() == 1U);
    HAL_UART_TxCpltCallback(&huart4);
    *uart_rx = '6'; HAL_UART_RxCpltCallback(&huart4);
    mock_tick=3104; app_process(); assert(uart_contains("T[mrad]=    --,    --,    --,    --"));
    assert(assert_uart_lines() == 2U);
    HAL_UART_TxCpltCallback(&huart4);
    mock_tick=3204; app_process(); assert(assert_uart_lines() == 1U);
    HAL_UART_TxCpltCallback(&huart4);
    *uart_rx = '5'; HAL_UART_RxCpltCallback(&huart4);
    mock_tick=3304; app_process(); assert(uart_contains("Cal=0/   0 Bz=") && assert_uart_lines() == 2U);
    HAL_UART_TxCpltCallback(&huart4);
    *uart_rx = '4'; HAL_UART_RxCpltCallback(&huart4);
    mock_tick=3404; app_process(); assert(uart_contains("CAN V=0 X=    --") && assert_uart_lines() == 2U);
    HAL_UART_TxCpltCallback(&huart4);
    incoming[1][0] = (board_can_frame_t){.id=0x241,.length=6,.data={136,255,50,0,20,0}};
    rx_position[1] = 0; rx_count[1] = 1;
    mock_tick=3504; HAL_FDCAN_RxFifo0Callback(&hfdcan2,0); app_process();
    assert(uart_contains("CAN V=1 X=  -120 Y=   +50 Q=   20"));
    assert(uart_contains("PX[mm]=   +7.6 PY[mm]=   -3.2") && assert_uart_lines() == 1U);
    HAL_UART_TxCpltCallback(&huart4);
    mock_tick=3704; app_process(); assert(uart_contains("CAN V=0 X= stale") && assert_uart_lines() == 1U);
    assert(uart_contains("PX[mm]=   +7.6 PY[mm]=   -3.2"));
}

extern uint32_t mock_gpio_low;

static void inject(unsigned int bus, uint16_t id, const uint8_t data[8])
{
    board_can_frame_t *frame = &incoming[bus][rx_count[bus]++];
    *frame = (board_can_frame_t){.id = id, .length = 8};
    memcpy(frame->data, data, 8);
}

static const board_can_frame_t *latest_tx(unsigned int bus, uint16_t id);
static bool skip_first_reset_ack, use_second_bus_alternate_offset;
static bool retry_reset_reply, startup_fault, lose_reset_tx;
static uint32_t first_ack_at;

static bool inject_startup_reply(unsigned int bus)
{
    static unsigned int last_sequence[2];
    const uint16_t id = bus == 0U || use_second_bus_alternate_offset ? 0x5E0U : 0x5D0U;
    const board_can_frame_t *request = latest_tx(bus, id);
    if (!request || request->data[2] != 0xF6U || request->data[3] == last_sequence[bus]) { return false; }
    /* CAN2で初回の応答が届かず、同じ連番の応答だけが後から届く。 */
    if (retry_reset_reply && bus == 1U && request->data[1] == 31U) {
        if (!first_ack_at) { first_ack_at = mock_tick; }
        if (mock_tick - first_ack_at < 5U) { return false; }
    }
    if (lose_reset_tx && bus == 0U && request->data[1] == 31U) {
        if (!first_ack_at) {
            first_ack_at = mock_tick;
            can_regs[0].TXBCF=latest_buffer[0];
        }
        if (latest_buffer[0] == can_regs[0].TXBCF) { return false; }
        can_regs[0].TXBTO=latest_buffer[0];
    }
    last_sequence[bus] = request->data[3];
    if (skip_first_reset_ack && bus == 0U && request->data[1] == 31U) { return false; }
    uint8_t data[8] = {0xD4U, request->data[1] | 0x80U, request->data[2], request->data[3]};
    if (startup_fault && bus == 1U && request->data[1] == 11U && request->data[4] == 1U) { data[4] = 7; }
    if (request->data[1] == 11U && request->data[4] == 20U) { data[4] = (uint8_t)bus; }
    inject(bus, id + 1U, data);
    return true;
}

static bool wide_range;
static int32_t plant_edge[4];
static bool inject_range_reply(unsigned int bus)
{
    static unsigned int last_sequence[2];
    const uint16_t id = bus == 0U ? 0x5E0U : 0x5D0U;
    const board_can_frame_t *request = latest_tx(bus, id);
    if (!request || request->data[3] == last_sequence[bus]) { return false; }
    last_sequence[bus] = request->data[3];
    uint8_t data[8] = {0xD4, 0x8A, request->data[2], request->data[3]};
    unsigned index = 2U*bus + (data[2] & 1U);
    const int32_t edge = plant_edge[index] ? plant_edge[index] : wide_range ? 540000 : (bus == 0U && (data[2] & 1U) == 0U) ? 60000 : 80000;
    int32_t value = request->data[4] == 7U ? -edge : request->data[4] == 8U ? edge : 0;
    for (unsigned int i = 0; i < 4U; ++i) { data[4U + i] = (uint8_t)((uint32_t)value >> (8U * i)); }
    inject(bus, id + 1U, data);
    return true;
}

static bool mock_power_silent;
static bool mock_slow_steer_can2_silent, mock_steer_can2_invalid;
static bool mock_g3_uncalibrated;
static int16_t mock_angle[4];
static uint8_t mock_initial_angle;
static uint8_t mock_g0_rpm;
static uint16_t mock_all_rpm;
static bool plant_enabled;
static int16_t plant_rpm[4];
static bool mock_steer_voltage;
static float mock_battery_voltage = 24.0f;
static void motor_ticks(unsigned int ms, uint16_t key_adc, bool c610_can2, uint8_t calibration_state)
{
    while (ms-- != 0U) {
        mock_tick++;
        adc_values[15] = key_adc;
        HAL_ADC_ConvHalfCpltCallback(&hadc1);
        for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
            uint8_t zeros[8] = {0};
            memcpy(zeros, &mock_angle[2*bus], 2);
            memcpy(zeros+4, &mock_angle[2*bus+1], 2);
            can_free[bus] = 3;
            const uint16_t first = (uint16_t)(2U * bus);
            if (mock_tick % 10U == 0U) {
                uint8_t cal[8] = {mock_initial_angle,0,1,3,0,0,1,3};
                if (bus == 1U && mock_g3_uncalibrated) {
                    cal[5] = 0x80;
                    cal[6] = cal[7] = 0;
                }
                if (calibration_state == 2U) {
                    cal[1] = 0x80;
                    cal[2] = 0;
                    cal[3] = 2;
                    cal[5] = 0x80;
                    cal[6] = 0;
                    cal[7] = 2;
                }
                if (bus == 0U || !mock_slow_steer_can2_silent) { inject(bus, (uint16_t)(0x510U + first), cal); }
            } else {
                const uint8_t invalid[8] = {0, 0x80, 0, 0, 0, 0x80, 0, 0};
                inject(bus, (uint16_t)(0x230U + first), bus == 1U && mock_steer_can2_invalid ? invalid : zeros);
                bool has_reply = inject_startup_reply(bus) || inject_range_reply(bus);
                if (bus == 0 || c610_can2) {
                    uint8_t feedback[8] = {0, 0, (uint8_t)(mock_all_rpm >> 8U), (uint8_t)mock_all_rpm};
                    if (bus == 0 && mock_all_rpm == 0U) { feedback[3] = mock_g0_rpm; }
                    if (plant_enabled) {
                        feedback[2] = (uint16_t)plant_rpm[first] >> 8;
                        feedback[3] = (uint8_t)plant_rpm[first];
                    }
                    inject(bus, (uint16_t)(0x201U + first), feedback);
                    feedback[3] = (uint8_t)mock_all_rpm;
                    if (plant_enabled) {
                        feedback[2] = (uint16_t)plant_rpm[first+1] >> 8;
                        feedback[3] = (uint8_t)plant_rpm[first+1];
                    }
                    if (!has_reply) { inject(bus, (uint16_t)(0x202U + first), feedback); }
                }
            }
        }
        if (mock_steer_voltage && mock_tick % 20U == 0U) {
            /* 電源基板と異なる電圧を与え、走行モデルの入力を切り分ける。 */
            uint16_t mv = (uint16_t)lroundf(mock_battery_voltage * 1000.0f);
            for (unsigned b = 0; b < 2; ++b) {
                inject(b, 0x290U + 2U*b, (const uint8_t[8]){0,0,0,0,mv,mv >> 8});
                incoming[b][rx_count[b]-1].length = 6;
            }
        }
        if (!mock_power_silent && mock_tick % 20U == 0U) {
            uint8_t battery[8] = {0};
            float power_voltage = 21.0f;
            memcpy(battery, &power_voltage, sizeof(power_voltage));
            inject(POWER_BOARD_CAN_BUS, 0x215U, battery);
        }
        if (mock_tick % 2U == 0U) { app_control_step(); }
        app_process();
        for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
            assert(rx_count[bus] == 0);
            rx_position[bus] = 0;
        }
    }
}

static const board_can_frame_t *latest_tx(unsigned int bus, uint16_t id)
{
    for (unsigned int n = can_sent_count[bus]; n != 0U; --n) {
        if (sent[bus][n - 1U].id == id) { return &sent[bus][n - 1U]; }
    }
    return NULL;
}

static void assert_stop(unsigned int bus)
{
    const uint8_t zero[8] = {0};
    const board_can_frame_t *current = latest_tx(bus, 0x200);
    const board_can_frame_t *steer = latest_tx(bus, (uint16_t)(0x350U + 2U * bus));
    assert(current && current->length == 8 && memcmp(current->data, zero, 8) == 0);
    assert(steer && steer->length == 2 && memcmp(steer->data, zero, 2) == 0);
}

static void assert_all_drive(int direction)
{
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        const board_can_frame_t *current = latest_tx(bus, 0x200);
        assert(current && current->length == 8);
        for (unsigned int slot = 0; slot < 4U; ++slot) {
            const uint8_t *data = &current->data[2U * slot];
            int16_t ma = (int16_t)((uint16_t)data[0] << 8 | data[1]);
            if (slot / 2U == bus) {
                assert(ma * direction >= 130 && ma * direction <= 500);
            } else {
                assert(ma == 0);
            }
        }
    }
}

static int16_t angle_mrad(unsigned int bus, unsigned int axis)
{
    const board_can_frame_t *angle = latest_tx(bus, (uint16_t)(0x120U + 2U * bus));
    assert(angle && angle->length == 8);
    const uint8_t *field = &angle->data[4U * axis];
    assert(field[2] == 200U && field[3] == 100U);
    return (int16_t)((uint16_t)field[0] | (uint16_t)field[1] << 8);
}

static unsigned int count_reset_tx(unsigned int bus, uint16_t id)
{
    unsigned int resets = 0;
    for (unsigned int n = 0; n < can_sent_count[bus]; ++n) {
        const board_can_frame_t *frame = &sent[bus][n];
        if (frame->id == id && frame->data[1] == 31U) { resets++; }
    }
    return resets;
}

static void test_startup_reset_failure(void)
{
    skip_first_reset_ack = use_second_bus_alternate_offset = true;
    assert(app_init());
    mock_gpio_low = 3;
    motor_ticks(50, 4095, true, 3);
    const uint8_t pre_reset_error[8] = {1, 0, 4};
    inject(0, 0x000U, pre_reset_error);
    can_free[0] = can_free[1] = 3;
    app_process();
    rtt_input = "init\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "REJECT init\n") == 0);
    motor_ticks(1000, 4095, true, 3);
    assert(count_reset_tx(0, 0x5E0U) == 1U);
    assert(count_reset_tx(1, 0x5D0U) == 0U);
    assert(count_reset_tx(1, 0x5E0U) == 1U);
    assert(app_board_reset_status() == BOARD_RESET_FAILED);
    rtt_input = "boot_status\n";
    app_process();
    assert(strcmp(rtt_output, "BOOT state=2 S0=ACK S1=OK\n") == 0);
    assert(app_motor_debug_status() == MOTOR_DEBUG_FAULT);
    assert_stop(0); assert_stop(1);
}

static void test_reset_arbitration(void)
{
    lose_reset_tx=true;
    assert(app_init());
    motor_ticks(1000,4095,true,3);
    assert(app_board_reset_status()==BOARD_RESET_READY);
    assert(count_reset_tx(0,0x5E0U)==2 && count_reset_tx(1,0x5D0U)==1);
    uint8_t data[8]={0};
    can_free[0]=3;
    assert(board_can_send_tracked(0,0x5E0U,data));
    uint32_t mask=latest_buffer[0];
    can_regs[0]=(FDCAN_GlobalTypeDef){.TXBRP=mask,.TXBCF=mask};
    assert(!board_can_tracked_unsent(0));
    can_regs[0].TXBRP=0;
    assert(board_can_tracked_unsent(0));
    can_regs[0].TXBTO=mask;
    assert(!board_can_tracked_unsent(0));
}

static void test_startup_reply(bool fault)
{
    retry_reset_reply = true;
    startup_fault = fault;
    assert(app_init());
    motor_ticks(1000, 4095, true, 3);
    assert(first_ack_at && count_reset_tx(0, 0x5E0U) == 1U && count_reset_tx(1, 0x5D0U) == 1U);
    assert(app_board_reset_status() == (fault ? BOARD_RESET_FAILED : BOARD_RESET_READY));
    assert(!strcmp(app_board_reset_detail(BOARD_CAN_2), fault ? "FLT" : "OK"));
    assert(power_board_supply_on() == !fault);
}

static void test_motor_debug(void)
{
    assert(app_init());
    motor_ticks(50, 501, true, 3);
    const uint8_t pre_reset_error[8] = {1, 0, 4};
    inject(0, 0x000U, pre_reset_error);
    app_process();
    motor_ticks(650, 501, true, 3);
    assert(app_board_reset_status() == BOARD_RESET_READY);
    assert_stop(0); assert_stop(1);
    const board_can_frame_t *power_reset = latest_tx(1, 0x001);
    const uint8_t reset[8] = {0x5A, 0xA5};
    assert(power_reset && power_reset->length == 8 && memcmp(power_reset->data, reset, 8) == 0);
    assert(latest_tx(1, 0x010U)->data[1] == 1U && latest_tx(0, 0x010U) == NULL);
    assert(latest_tx(0, 0x001) == NULL);
    assert(count_reset_tx(0, 0x5E0U) == 1U);
    assert(count_reset_tx(1, 0x5D0U) == 1U);
    mock_gpio_low = 3;
    motor_ticks(80, 501, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_WAIT);
    assert(latest_tx(0, 0x120) == NULL);
    assert_stop(0); assert_stop(1);
    orion_can_sample_t sample;
    assert(!orion_can_read(BOARD_CAN_1, 0x230, mock_tick, 50, &sample));

    motor_ticks(35, 4095, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_READY);
    motor_ticks(131, 501, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_STEER);
    assert(angle_mrad(0, 0) == 157 && angle_mrad(1, 1) == 157);
    motor_ticks(300, 501, true, 3);
    assert(angle_mrad(0, 0) == 174 && angle_mrad(0, 1) == 523);
    assert(angle_mrad(1, 0) == 523 && angle_mrad(1, 1) == 523);
    pending_buffers[0] = latest_buffer[0];
    motor_ticks(1, 4095, true, 3);
    assert(cancelled_buffers[0] != 0);
    assert_stop(0); assert_stop(1);

    /* 全輪の校正・帰還がそろうまで駆動を開始しない。 */
    motor_ticks(35, 4095, true, 2);
    motor_ticks(45, 2400, true, 2);
    assert(app_motor_debug_status() == MOTOR_DEBUG_WAIT);
    assert_stop(0); assert_stop(1);

    motor_ticks(60, 4095, false, 3);
    rtt_input = "drive+\n";
    motor_ticks(1, 4095, false, 3);
    assert(strcmp(rtt_output, "REJECT drive\n") == 0);
    assert_stop(0); assert_stop(1);

    motor_ticks(4, 4095, true, 3);
    rtt_input = "drive+\n";
    motor_ticks(22, 4095, true, 3);
    assert(strcmp(rtt_output, "OK drive\n") == 0);
    assert_all_drive(1);
    motor_ticks(2200, 4095, true, 3);
    assert_stop(0); assert_stop(1);

    motor_ticks(35, 4095, true, 3);
    motor_ticks(75, 110, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_DRIVE);
    assert_all_drive(-1);
    motor_ticks(80, 110, false, 3);
    assert_stop(0); assert_stop(1);
    motor_ticks(60, 110, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_WAIT);
    assert_stop(1);

    motor_ticks(35, 4095, true, 3);
    motor_ticks(32, 50, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_INIT);
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        const board_can_frame_t *control = latest_tx(bus, (uint16_t)(0x350U + 2U * bus));
        assert(control && control->length == 2 && control->data[0] == 3 && control->data[1] == 3);
    }
    motor_ticks(10, 4095, true, 2);
    assert(app_motor_debug_status() == MOTOR_DEBUG_INIT);
    motor_ticks(35, 4095, true, 3);
    assert_stop(1);

    motor_ticks(35, 4095, true, 3);
    rtt_input = "init\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "OK init\n") == 0);
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        const board_can_frame_t *control = latest_tx(bus, (uint16_t)(0x350U + 2U * bus));
        assert(control && control->data[0] == 3 && control->data[1] == 3);
    }
    motor_ticks(400, 4095, true, 2);
    rtt_input = "keep\n";
    motor_ticks(200, 4095, true, 2);
    assert(app_motor_debug_status() == MOTOR_DEBUG_INIT);
    motor_ticks(302, 4095, true, 2);
    assert_stop(0); assert_stop(1);

    motor_ticks(35, 4095, true, 3);
    motor_ticks(55, 2400, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_DRIVE);
    assert_all_drive(1);
    mock_gpio_low = 0;
    motor_ticks(35, 2400, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_OFF);
    assert_stop(0); assert_stop(1);
    mock_gpio_low = 3;
    motor_ticks(80, 2400, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_WAIT);
    assert_stop(0); assert_stop(1);

    motor_ticks(35, 4095, true, 3);
    motor_ticks(131, 3001, true, 3);
    assert(angle_mrad(0, 0) == -157 && angle_mrad(1, 1) == -157);
    motor_ticks(300, 3001, true, 3);
    assert(angle_mrad(0, 0) == -174 && angle_mrad(1, 1) == -523);
    const uint8_t error[8] = {2,0,1};
    inject(1, 0x000, error);
    can_free[0] = can_free[1] = 3;
    app_process();
    assert(app_motor_debug_status() == MOTOR_DEBUG_FAULT);
    assert(latest_tx(1, 0x010U)->data[1] == 0U);
    assert_stop(0); assert_stop(1);
    assert(latest_tx(0, 0x000) == NULL && latest_tx(1, 0x000) == NULL);
}

/* 容量照会・OFW書込み・先頭ブロックの応答欠落・再起動後の版照合を模擬する。 */
static void test_steer_ofw(void)
{
    const uint32_t crc = 0x93439b8U;
    uint8_t bin[1033] = {
        [1]=0x10, [3]=0x20, [4]=9, [5]=0x40, [7]=8, [512]='D','C','D','4',3,
        [1024]='F','W','V','R',1,0,0,0,0xAB
    };
    board_can_frame_t version = {.id=0x681, .length=8, .data={1}};
    memcpy(version.data+4,&crc,4);
    app_steer_version_request(1,mock_tick);
    for (unsigned part=0; part<2; ++part) {
        can_free[1] = 3;
        mock_tick += 40;
        app_steer_update_process(mock_tick);
        const board_can_frame_t *tx = &sent[1][can_sent_count[1]-1];
        assert(tx->id==0x611 && tx->data[0]==33 && tx->data[1]==part);
        board_can_frame_t meta = {.id=0x6c1, .length=8, .data={9,4,0,0,1}};
        assert(!app_steer_update_accept(0,part ? &meta : &version));
        assert(app_steer_update_accept(1,part ? &meta : &version));
    }
    steer_version_t v = app_steer_version_read();
    assert(v.valid && v.ofw && v.build==1 && v.size==sizeof bin && v.crc==crc);
    motor_ticks(1, 4095, true, 3);
    assert(!app_steer_update_ofw(1,sizeof bin,crc,0,mock_tick));
    assert(app_steer_update_ofw(1,sizeof bin,crc,1,mock_tick));
    for (unsigned pos=0;pos<sizeof bin;pos+=48) {
        unsigned count = sizeof bin-pos;
        assert(app_steer_update_stage(pos,bin+pos,count>48 ? 48 : count,mock_tick));
    }
    assert(app_steer_update_commit(mock_tick));
    assert(!app_power_version_request());
    unsigned idx=can_sent_count[1], written=0, bytes=0, hellos=0;
    bool entered=false, rebooted=false;
    unsigned dropped=0, incomplete=0, entries=0, erases=0, finishes=0;
    for (unsigned n=0; n<6000 && app_steer_update_locked(); ++n) {
        can_free[0]=can_free[1]=3;
        app_steer_update_process(++mock_tick);
        while (idx < can_sent_count[1]) {
            const board_can_frame_t *tx = &sent[1][idx++];
            const uint8_t *p=tx->data;
            if (tx->id==0x600) {
                assert(!memcmp(p,"OFWUP",5) && p[5]==33);
                /* 初回は調停負け、次は送信完了しても相手がブートへ移行しない。 */
                if (++entries==1) {
                    can_regs[1].TXBTO=0;
                    can_regs[1].TXBCF=latest_buffer[1];
                    continue;
                }
                can_regs[1].TXBCF=0;
                can_regs[1].TXBTO=latest_buffer[1];
                entered=true;
            } else if (tx->id>=0x480 && tx->id<=0x4ff) {
                assert(entered && tx->id==0x480+(bytes-written)/7);
                /* 連続する調停負けと同一位置での再送を確認する。 */
                if (bytes == 38*7 && dropped < 6) {
                    ++dropped;
                    can_regs[1].TXBTO=0;
                    can_regs[1].TXBCF=latest_buffer[1];
                    continue;
                }
                can_regs[1].TXBCF=0;
                can_regs[1].TXBTO=latest_buffer[1];
                for (unsigned j=1;j<8 && bytes<sizeof bin;j++) assert(p[j]==bin[bytes++]);
            } else if (tx->id==0x611) {
                assert(rebooted && p[0]==33);
                assert(app_steer_update_accept(1,&version));
            } else if (tx->id==0x610) {
                assert(entered && p[1]==33);
                /* 消去と確定は初回だけ調停負け。送信済みの要求は繰り返さない。 */
                if ((p[0]==2 && ++erases==1) || (p[0]==6 && ++finishes==1)) {
                    can_regs[1].TXBTO=0;
                    can_regs[1].TXBCF=latest_buffer[1];
                    continue;
                }
                can_regs[1].TXBCF=0;
                can_regs[1].TXBTO=latest_buffer[1];
                uint32_t arg;
                memcpy(&arg,p+4,4);
                board_can_frame_t ack = {.id=0x671,.length=8,.data={p[0]|0x80U,0,33,p[2]}};
                switch (p[0]) {
                case 1: if (entries==2) continue; ++hellos; break;
                case 2: assert(arg==sizeof bin && !written); break;
                case 3: assert(arg==crc); break;
                case 4: assert(arg==written); break;
                case 5:
                    assert(arg==(written ? 0x6dd303aeU : 0xe27e6a9aU));
                    if (!written && incomplete < 5) {
                        ++incomplete;
                        bytes=0;
                        ack.data[1]=3;
                        break;
                    }
                    written=bytes;
                    if (written==896) continue;
                    break;
                case 6: assert(written==sizeof bin); break;
                case 7: rebooted=true; break;
                default: assert(false);
                }
                memcpy(ack.data+4,&written,4);
                if (p[0]==2 || p[0]==6) {
                    /* 消去は送信済み、確定は結果不明。遅延応答を待つ間は再投入しない。 */
                    if (p[0]==6) can_regs[1].TXBTO=0;
                    mock_tick += 450;
                    app_steer_update_process(mock_tick);
                    assert(idx==can_sent_count[1]);
                }
                assert(app_steer_update_accept(1,&ack));
            }
        }
    }
    assert(erases==2 && finishes==2);
    assert(entries==3 && incomplete==5 && dropped==6 && hellos==2 && app_steer_update_status().state==STEER_UPDATE_DONE);
}

static void test_steer_update(void)
{
    assert(app_init());
    motor_ticks(700, 4095, true, 3);
    assert(app_board_reset_status() == BOARD_RESET_READY);

    /* ID 3の静止中の符号境界、連続回転、角度変化と欠測後の再開。 */
    board_can_frame_t rpm = {.id = 0x203, .length = 8, .received_ms = mock_tick};
    const int values[] = {0, 248, -4, -256, -256, 0, 252, 0, 256};
    const int angles[] = {8191, 0, 1, 0, 0, 0, 35, 35, 35};
    const int expected[] = {0, 0, -4, -4, -256, 0, 252, 0, 256};
    for (unsigned i=0; i<sizeof(values)/sizeof(values[0]); ++i) {
        rpm.received_ms += i == 8 ? 51U : 1U;
        rpm.data[0] = angles[i] >> 8; rpm.data[1] = angles[i];
        rpm.data[2] = (uint16_t)values[i] >> 8; rpm.data[3] = values[i];
        assert(app_motor_debug_accept(BOARD_CAN_2, &rpm));
        motor_debug_axis_status_t a = app_motor_debug_snapshot(rpm.received_ms).axes[2];
        static uint32_t initial;
        if (!i) { initial = a.rotor_counts; }
        if (i==2) { assert(a.rotor_counts-initial==2); }
        if (i==4) { assert(a.rotor_counts-initial==1); }
        if (i==8) { assert(a.rotor_counts-initial==36); }
        assert(a.drive_rpm == expected[i] && a.drive_age_ms == (i == 1 || i == 3));
    }
    mock_tick = rpm.received_ms;
    /* g0は正温、g1は負温、g2は無効、g3は0℃。 */
    inject(0, 0x290U, (const uint8_t[8]){125, 0, 0xF1, 0xFF, 0xa0, 0x5b});
    incoming[0][0].length = 6;
    inject(0, 0x292U, (const uint8_t[8]){99, 0, 99, 0});
    incoming[0][1].length = 4;
    inject(1, 0x292U, (const uint8_t[8]){0, 0x80, 0, 0});
    incoming[1][0].length = 4;
    rtt_input = "temp\n";
    app_process();
    assert(strcmp(rtt_output, "TEMP seen=F valid=B decic=125,-15,-32768,0 mv=23456,65535\n") == 0);
    rx_position[0] = rx_position[1] = 0;
    mock_tick += 2500;
    rtt_input = "temp\n";
    app_process();
    assert(strcmp(rtt_output, "TEMP seen=0 valid=0 decic=-32768,-32768,-32768,-32768 mv=65535,65535\n") == 0);

    test_steer_ofw();
    uint8_t image_bytes[521] = {
        [1] = 0x10, [3] = 0x20, [4] = 0x09, [5] = 0x40, [7] = 0x08,
        [512] = 0x44, [513] = 0x43, [514] = 0x44, [515] = 0x34,
        [516] = 3, [520] = 0xAB
    };
    const uint32_t expected_crc = 0x1269ABD7U;
    motor_ticks(1, 4095, true, 3);
    unsigned int can2_before = can_sent_count[1];
    /* 同じRAMを両方向に再利用し、別対象の開始・書込み拒否後も受信済みデータが残る。 */
    const uint8_t marker[4] = {0xDE,0xAD,0xBE,0xEF};
    assert(!app_steer_update_begin(1, 0x18001U, 0, mock_tick));
    assert(app_steer_update_begin(1, 0x18000U, 0, mock_tick));
    assert(app_steer_update_stage(0, image_bytes, 4, mock_tick));
    assert(!app_power_update_begin(0x408U, 0, 1, mock_tick));
    assert(!app_power_update_stage(0, marker, 4, mock_tick));
    assert(app_steer_update_stage(0, image_bytes, 4, mock_tick));
    assert(app_steer_update_abort());
    assert(app_power_update_begin(0x408U, 0, 1, mock_tick));
    assert(app_power_update_stage(0, marker, 4, mock_tick));
    assert(!app_steer_update_begin(1, sizeof(image_bytes), 0, mock_tick));
    assert(!app_steer_update_stage(0, image_bytes, 4, mock_tick));
    assert(app_power_update_stage(0, marker, 4, mock_tick));
    assert(app_power_update_abort());
    assert(app_steer_update_begin(1, sizeof(image_bytes), 0, mock_tick));
    for (unsigned int at = 0; at < sizeof(image_bytes); at += 256U) {
        unsigned int count = at == 512U ? 9U : 256U;
        assert(app_steer_update_stage(at, image_bytes + at, count, mock_tick));
    }
    assert(!app_steer_update_commit(mock_tick));
    assert(can_sent_count[1] == can2_before);

    rtt_input = "fw_begin 1 521 1269abd7\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "OK fw\n") == 0);
    assert(!app_steer_update_stage(2, image_bytes + 2, 256, mock_tick));
    char chunk[530] = "fw_data 0 ";
    for (unsigned int i = 0; i < 256U; ++i) {
        (void)snprintf(chunk + 10U + 2U * i, 3, "%02x", image_bytes[i]);
    }
    chunk[522] = '\n';
    chunk[523] = '\0';
    rtt_input = chunk;
    motor_ticks(6, 4095, true, 3);
    assert(strcmp(rtt_output, "OK fw\n") == 0);
    assert(app_steer_update_stage(0, image_bytes, 256, mock_tick));
    assert(app_steer_update_stage(256, image_bytes + 256, 256, mock_tick));
    assert(app_steer_update_stage(512, image_bytes + 512, 9, mock_tick));
    rtt_input = "fw_commit\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "OK fw\n") == 0);
    assert(app_steer_update_locked() && !app_steer_update_abort());
    assert(!app_power_update_begin(0x408U, 0, 1, mock_tick));
    unsigned int received = 0, frame_index = 0, blocks = 0;
    const unsigned int power_before = can_sent_count[1];
    unsigned int lost_open_replies = 5U;
    bool erased = false, finished = false, rebooted = false;
    for (unsigned int t = 0; t < 1200U && app_steer_update_locked(); ++t) {
        mock_tick++;
        can_free[0] = can_free[1] = 3;
        while (can2_before < can_sent_count[1]) {
            const board_can_frame_t *tx = &sent[1][can2_before++];
            uint8_t reply[8] = {0};
            uint32_t value = 0;
            if (tx->id == 0x5D0U) {
                const uint8_t id[8] = {0xD4, 0x8B, tx->data[2], tx->data[3], 1};
                inject(1, 0x5D1, id);
                continue;
            }
            if (tx->id == 0x601U) {
                assert(erased && tx->data[0] == frame_index && tx->data[1] == 0U);
                for (unsigned int i = 0; i < 6U; ++i) {
                    unsigned int at = received + frame_index * 6U + i;
                    uint8_t byte = frame_index * 6U + i >= 256U || at >= sizeof(image_bytes) ?
                        0xFFU : image_bytes[at];
                    assert(tx->data[2U + i] == byte);
                }
                reply[0] = 0x20;
                reply[2] = (uint8_t)frame_index++;
            } else if (tx->id == 0x600U) {
                reply[0] = tx->data[0];
                switch (reply[0]) {
                case 2: value = 0x18000; break;
                case 3: assert(finished); value = sizeof(image_bytes); break;
                case 4: value = finished ? expected_crc : 0x11223344U; break;
                case 5: value = 0x34444344U; break;
                case 0x10: erased = true; break;
                case 0x11:
                    frame_index = 0;
                    if (blocks == 1U && lost_open_replies != 0U) {
                        lost_open_replies--;
                        continue;
                    }
                    break;
                case 0x12:
                    assert(frame_index == 43U);
                    blocks++;
                    received = blocks < 3U ? blocks * 256U : sizeof(image_bytes);
                    value = received;
                    break;
                case 0x13: assert(received == sizeof(image_bytes)); finished = true; break;
                case 0x14: assert(finished); rebooted = true; break;
                default: break;
                }
            } else { continue; }
            for (unsigned int n = 0; n < 4U; ++n) { reply[4U + n] = (uint8_t)(value >> (8U * n)); }
            inject(1, 0x602, reply);
        }
        app_process();
        rx_position[1] = 0;
    }
    steer_update_status_t update = app_steer_update_status();
    assert(update.state == STEER_UPDATE_DONE && update.written == sizeof(image_bytes));
    assert(update.old_crc == 0x11223344U && update.image_crc == expected_crc && rebooted);
    assert(lost_open_replies == 0U);
    assert(!app_steer_update_locked() && latest_tx(0, 0x600U) == NULL);
    unsigned int keepalives = 0;
    for (unsigned int i = power_before; i < can_sent_count[1]; ++i) {
        if (sent[1][i].id == 0x010U) {
            assert(sent[1][i].data[1] == 1U);
            keepalives++;
        }
    }
    assert(keepalives > 1U);
}

static void test_power_bench(void)
{
    assert(app_init());
    motor_ticks(700, 4095, true, 3);
    assert(power_board_supply_on());
    unsigned int params = 0;
    for (unsigned int i = 0; i < can_sent_count[1]; ++i) {
        if (sent[1][i].id == 0x010 && sent[1][i].data[0] != 0U) {
            assert(sent[1][i].data[0] == ++params);
        }
    }
    assert(params == 5);
    board_can_frame_t mouse = {.id = 0x241, .length = 6, .data = {0xfe,0xff,0x34,0x12,0x23,0x01}, .received_ms = mock_tick};
    app_mouse_status_t odom;
    assert(!app_power_features_mouse(mock_tick, &odom) && !odom.seen);
    assert(!app_power_features_accept(BOARD_CAN_1, &mouse));
    assert(app_power_features_accept(BOARD_CAN_2, &mouse));
    assert(app_power_features_mouse(mock_tick, &odom) && odom.dx == -2 && odom.dy == 0x1234 && odom.quality == 0x123);
    assert(odom.x_counts == 2 && odom.y_counts == -0x1234);
    mouse.length = 7;
    assert(app_power_features_accept(BOARD_CAN_2, &mouse));
    assert(app_power_features_mouse(mock_tick, &odom) && odom.x_counts == 2 && odom.y_counts == -0x1234);
    mouse.length = 8;
    assert(app_power_features_accept(BOARD_CAN_2, &mouse));
    assert(app_power_features_mouse(mock_tick + 199U, &odom) && odom.x_counts == 4 && odom.y_counts == -2 * 0x1234);
    assert(!app_power_features_mouse(mock_tick + 200U, &odom) && odom.x_counts == 4 && odom.y_counts == -2 * 0x1234);
    board_can_frame_t flags = {.id=0x244,.length=8,.data={0x18},.received_ms=mock_tick};
    board_can_frame_t cap = {.id=0x216,.length=4,.data={0,0,0xc8,0x42},.received_ms=mock_tick};
    assert(power_board_accept(BOARD_CAN_2, &flags) && power_board_accept(BOARD_CAN_2, &cap));
    mock_gpio_low = 6;
    motor_ticks(35, 4095, true, 3);
    motor_ticks(35, 0, true, 3);
    assert(app_power_features_bench_idle());
    motor_ticks(35, 4095, true, 3);
    motor_ticks(35, 2400, true, 3);
    assert(!app_power_features_bench_idle());
    assert(latest_tx(1, 0x110)->data[0] == 1U && latest_tx(1, 0x110)->data[1] == 1U);
    bool target_100v = false;
    for (unsigned int i = 0; i < can_sent_count[1]; ++i) {
        const board_can_frame_t *tx = &sent[1][i];
        if (tx->id == 0x110 && tx->data[0] == 0U && tx->data[6] == 0xc8 && tx->data[7] == 0x42) { target_100v = true; }
    }
    assert(target_100v);
    flags.received_ms = cap.received_ms = mock_tick;
    assert(power_board_accept(BOARD_CAN_2, &flags) && power_board_accept(BOARD_CAN_2, &cap));
    motor_ticks(35, 4095, true, 3);
    motor_ticks(35, 0, true, 3);
    assert(latest_tx(1, 0x110)->data[0] == 3U && latest_tx(1, 0x110)->data[1] == 127U);
    unsigned int shot_count = can_sent_count[1];
    motor_ticks(35, 0, true, 3);
    for (unsigned int i = shot_count; i < can_sent_count[1]; ++i) { assert(sent[1][i].id != 0x110); }
    motor_ticks(2, 3500, true, 3);
    assert(app_power_features_bench_idle());
    assert(latest_tx(1, 0x110)->data[0] == 1U && latest_tx(1, 0x110)->data[1] == 0U);
    mock_gpio_low = 0;
    motor_ticks(30, 4095, true, 3);
    assert(latest_tx(1, 0x110)->data[0] == 1U && latest_tx(1, 0x110)->data[1] == 0U);
    assert(app_power_features_bench_idle());

    mock_gpio_low = 4;
    motor_ticks(35, 4095, true, 3);
    board_can_frame_t esc = {.id=0x204,.length=8,.received_ms=mock_tick};
    assert(app_power_features_accept(BOARD_CAN_1, &esc) && !app_power_features_accept(BOARD_CAN_2, &esc));
    motor_ticks(35, 0, true, 3);
    assert(latest_tx(0, 0x104) && latest_tx(0, 0x104)->data[3] != 0U);
    mock_power_silent = true;
    motor_ticks(100, 0, true, 3);
    esc.received_ms = mock_tick;
    assert(app_power_features_accept(BOARD_CAN_1, &esc));
    motor_ticks(105, 0, true, 3);
    assert(latest_tx(0, 0x104)->data[3] == 0U);
    assert(power_board_supply_on());

    board_can_frame_t fault_frame = {.id=0,.length=8,.data={100,0,4},.received_ms=mock_tick};
    assert(power_board_accept(BOARD_CAN_2, &fault_frame));
    motor_ticks(3, 4095, true, 3);
    assert(latest_tx(0, 0x000) && latest_tx(1, 0x000));
    assert(latest_tx(1, 0x010)->data[1] == 0U);
    const unsigned int reset_at = can_sent_count[1];
    motor_ticks(510, 0, true, 3);
    assert(can_sent_count[1] >= reset_at && latest_tx(1, 0x001) < &sent[1][reset_at]);
    mock_gpio_low = 9;
    motor_ticks(70, 4095, true, 3);
    motor_ticks(510, 0, true, 3);
    assert(latest_tx(1, 0x001) >= &sent[1][reset_at]);
}

/* ページ操作は実際のADCラダーとSH1106転送を通す。 */
static void oled_key(uint16_t adc)
{
    motor_ticks(45, adc, true, 3);
    motor_ticks(300, 4095, true, 3);
}

static void test_oled_groups(void)
{
    void mock_oled_enable(void);
    void assert_oled_row(unsigned index, const char *expected);
    static const char *const titles[][6] = {
        {"1.1 HOME","1.2 FAULT"},
        {"2.1 CAN1 AGE MS","2.2 CAN1 STATS","2.3 CAN2 AGE MS","2.4 CAN2 STATS","2.5 AUX AGE MS","2.6 RX DETAIL"},
        {"3.1 C610 RX","3.2 C610 CTRL","3.3 C610 TIME"},
        {"4.1 STEER RX","4.2 STEER REF","4.3 STEER CAL","4.4 LIMIT MRAD"},
        {"5.1 POWER RX","5.2 POWER FLAGS","5.3 BUS VOLTAGE"},
        {"6.1 ATLAS SUB","6.2 MOUSE"},
        {"7.1 UPPER LINK","7.2 COMMAND","7.3 VISION"},
        {"8.1 SYSTEM","8.2 IMU","8.3 INPUTS"},
        {"9.1 FW INFO","9.2 RPC / UPDATE","9.3 ORION RX"}
    };
    mock_oled_enable();
    assert(app_init());
    motor_ticks(900,4095,true,3);
    for (unsigned g=0;g<9;++g) {
        for (unsigned p=0;p<6 && titles[g][p];++p) {
            if (p) { oled_key(300); }
            else if (g) { oled_key(1500); }
            assert_oled_row(0,titles[g][p]);
            if (g==1 && p==5) {
                motor_ticks(200,4095,true,3);
                assert_oled_row(1,"CAN1 ID 201 DLC 8");
                motor_ticks(710,0,true,3);
                motor_ticks(190,4095,true,3);
                assert_oled_row(1,"CAN1 ID 202 DLC 8");
            }
            if (g==5 && p==0) {
                board_can_frame_t f = {.length=8};
                for (int i=0;i<10;++i) {
                    f.received_ms=mock_tick;
                    f.id=0x214;
                    memcpy(f.data,&(float){24.75f},4);
                    app_oled_pages_observe(BOARD_CAN_1,&f);
                    f.id=0x204;
                    memcpy(f.data,&(float){-123},4);
                    app_oled_pages_observe(BOARD_CAN_1,&f);
                    f.id=0x240;
                    f.data[0]=1; f.data[1]=5;
                    app_oled_pages_observe(BOARD_CAN_1,&f);
                    motor_ticks(60,4095,true,3);
                    if (i==3) assert_oled_row(1,"ESC RAW -123.00");
                    if (i==6) assert_oled_row(2,"214 SUB 24.75 V");
                }
                assert_oled_row(4,"C1 DET 1 POS 5");
                motor_ticks(400,4095,true,3);
                assert_oled_row(2,"214 SUB STALE");
            }
            if (g==6 && p==0) {
                motor_ticks(180,4095,true,3);
                assert_oled_row(1,"SPI --");
            }
            if (g==4 && p==2) {
                board_can_frame_t f = {.id=0x290,.length=6,.received_ms=mock_tick,.data={0,128,0,0,160,91}};
                for (unsigned b=0;b<2;++b) {
                    f.id=0x290+2*b;
                    f.data[4]+=b;
                    app_oled_pages_observe(b,&f);
                    assert(app_motor_debug_accept_temperature(b,&f));
                }
                motor_ticks(300,4095,true,3);
                assert_oled_row(2,"BAT REF 23.46 V");
                motor_ticks(180,4095,true,3);
                assert(fabsf(app_battery_voltage(mock_tick) - 23.4565f) < 0.00001f);
                assert_oled_row(3,"290 S0 23.456 V");
                motor_ticks(180,4095,true,3);
                assert_oled_row(5,"292 S1 23.457 V");
                motor_ticks(180,4095,true,3);
                assert_oled_row(7,"S0-S1 -1 MV");
                f.length=5;
                assert(app_motor_debug_accept_temperature(1,&f));
                assert(app_motor_debug_temperature(mock_tick).mv[1]==23457);
                f.length=4;
                assert(app_motor_debug_accept_temperature(1,&f));
                assert(app_motor_debug_temperature(mock_tick).mv[1]==UINT16_MAX);
                assert(app_battery_voltage(mock_tick)==23.456f);
                f.length=6;
                f.received_ms=mock_tick;
                assert(app_motor_debug_accept_temperature(1,&f));
                assert(app_battery_voltage(mock_tick+2499)==23.457f);
                assert(isnan(app_battery_voltage(mock_tick+2500)));
                f.length=4;
                assert(app_motor_debug_accept_temperature(1,&f));
                f.id=0x290; f.length=6; f.data[4]=f.data[5]=255;
                assert(app_motor_debug_accept_temperature(0,&f));
                assert(app_motor_debug_temperature(mock_tick).mv[0]==UINT16_MAX);
                assert(isnan(app_battery_voltage(mock_tick)));
                motor_ticks(180,4095,true,3);
                assert_oled_row(3,"290 S0 N/A");
                mock_tick += 2500;
                motor_ticks(180,4095,true,3);
                assert_oled_row(5,"292 S1 STALE");
            }
            if (g==6 && p==1) {
                uint8_t a1[64] = {[0]=254,[1]=1,[8]=127,[9]=255,[12]=0x93,[13]=0x87,
                    [14]=0x8b,[15]=0xb7,[16]=0x87,[17]=0xcf,[22]=40,[23]=5,[24]=127,[25]=255,
                    [26]=128,[27]=4,[28]='A',[29]='1',[30]=255,[31]=153,[40]=1,[42]=150,[43]=20};
                assert(app_upper_input_accept(UPPER_CM4,a1,64,mock_tick));
                motor_ticks(195,4095,true,3);
                assert_oled_row(1,"A1 V0 DIR5");
            }
        }
    }
    oled_key(0);
    assert_oled_row(0,"1.1 HOME");
    board_can_frame_t error = {.id=0,.length=8,.received_ms=mock_tick};
    for (unsigned i=0;i<5;++i) {
        error.data[2] = i;
        app_oled_pages_observe(BOARD_CAN_2,&error);
    }
    assert(app_oled_fault(0)->data[2]==4 && app_oled_fault(3)->data[2]==1 && !app_oled_fault(4));
    oled_key(2500);
    assert_oled_row(0,"1.2 FAULT");
    motor_ticks(710,0,true,3);
    motor_ticks(300,4095,true,3);
    assert_oled_row(4,"SRC 0 CODE 0003");
    oled_key(0);
    assert_oled_row(0,"1.1 HOME");
}

static void test_upper_oled(void)
{
    void mock_oled_enable(void);
    void assert_oled_row(unsigned int index, const char *expected);
    mock_oled_enable();
    assert(app_init());
    motor_ticks(720, 4095, true, 3);
    assert(app_board_reset_status() == BOARD_RESET_READY);
    assert_oled_row(0, "1.1 HOME");
    motor_ticks(180, 4095, true, 3);
    assert_oled_row(7, "NO COMMAND");
    uint8_t data[UPPER_PACKET_SIZE] = {[0] = 0xFE, [10] = 20, [11] = 5, [20] = 0, [21] = 12,
                                      [22] = 1, [23] = 3, [24] = 0x80, [25] = 0};
    assert(app_upper_input_accept(UPPER_CM4, data, sizeof(data), mock_tick));
    assert(app_upper_input_read(mock_tick).source == UPPER_CM4);
    char command[134] = "cmd ";
    for (unsigned int i = 0; i < sizeof(data); ++i) { (void)snprintf(command + 4 + 2*i, 3, "%02x", data[i]); }
    command[132] = '\n';
    rtt_input = command;
    motor_ticks(200, 4095, true, 3);
    assert(strcmp(rtt_output, "OK cmd\n") == 0);
    assert_oled_row(2, "RTT 1HZ M3");
    /* RTT保持中に着いたCM4指令は、RTT期限切れ後に流用しない。 */
    assert(app_upper_input_accept(UPPER_CM4, data, sizeof(data), mock_tick));
    motor_ticks(70, 4095, true, 3);
    assert(app_upper_input_read(mock_tick).source == UPPER_NONE);
    assert(app_upper_input_accept(UPPER_CM4, data, sizeof(data), mock_tick));
    upper_input_t upper = app_upper_input_read(mock_tick);
    assert(upper.source == UPPER_CM4 && upper.cm4.hz == 3U && upper.rtt.hz == 1U);
    assert(upper.vision && upper.vision_age_ms == 12U && upper.speed_mm_s == 1 && upper.kick == 20U);
    rtt_input = "cmd 0\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "REJECT cmd\n") == 0 && app_upper_input_read(mock_tick).rtt.rejected == 1U);
    data[24] = 0x93U; data[25] = 0x88U;
    assert(!app_upper_input_accept(UPPER_RTT, data, sizeof(data), mock_tick));
    data[25] = 0x87U;
    assert(app_upper_input_accept(UPPER_RTT, data, sizeof(data), mock_tick));
    assert(app_upper_input_read(mock_tick).speed_mm_s == 5000);

    motor_ticks(40, 3500, true, 3); /* 概要から左へ、FWページへ直接移動 */
    assert(latest_tx(0, 0x610U)->data[0] == 4U && latest_tx(1, 0x600U)->data[0] == 4U);
    assert(latest_tx(1, 0x611U)->data[0] == 100U);
    const uint8_t steer0[] = {4,0,0,0,0x78,0x56,0x34,0x12};
    const uint8_t steer1[] = {4,0,0,0,0x12,0x34,0x56,0x78};
    const uint8_t power[] = {0x10,0,0,0,0xF0,0,0,0};
    inject(0, 0x612U, steer0);
    inject(1, 0x602U, steer1);
    inject(1, 0x6C4U, power);
    HAL_FDCAN_RxFifo0Callback(&hfdcan1, 0);
    HAL_FDCAN_RxFifo0Callback(&hfdcan2, 0);
    rx_position[0] = rx_position[1] = 0;
    motor_ticks(190, 4095, true, 3);
    assert_oled_row(5, "PWR ID  00000010");
    motor_ticks(190, 4095, true, 3);
    assert_oled_row(2, "S0 CRC 12345678");

    mock_gpio_low = 8U;
    mock_initial_angle = 123;
    motor_ticks(220, 3500, true, 3);
    assert_oled_row(0, "M8 STEER CAL MRAD");
    /* ページ送りのボタンを押したままモードを変えても、固定画面を維持する。 */
    motor_ticks(160, 3500, true, 3);
    assert_oled_row(2, "G0    123 S3");

    mock_gpio_low = 0U;
    motor_ticks(100, 4095, true, 3);
    /* 中央で概要、右3回で操舵。未校正でも温度を表示し、失効後に古い値を消す。 */
    motor_ticks(40, 0, true, 3);
    motor_ticks(40, 4095, true, 3);
    for (unsigned int i = 0; i < 3U; ++i) {
        motor_ticks(40, 1500, true, 3);
        motor_ticks(40, 4095, true, 3);
    }
    motor_ticks(180, 4095, true, 3);
    assert_oled_row(0, "4.1 STEER RX");
    motor_ticks(180, 4095, true, 3);
    assert_oled_row(6, "S0 AGE --");
    mock_steer_can2_invalid = true;
    motor_ticks(180, 4095, true, 2);
    assert_oled_row(4, "2   N/A     0     --");
    inject(0, 0x290U, (const uint8_t[8]){0x31, 1, 0xFF, 0xFF});
    inject(1, 0x292U, (const uint8_t[8]){0, 0x80, 0, 0});
    incoming[0][0].length = incoming[1][0].length = 4;
    app_process();
    rx_position[0] = rx_position[1] = 0;
    motor_ticks(180, 4095, true, 3);
    assert_oled_row(3, "1     0     0   -0.1");
    motor_ticks(180, 4095, true, 3);
    assert_oled_row(4, "2   N/A     0    N/A");
    mock_tick += 2500;
    motor_ticks(180, 4095, true, 3);
    assert_oled_row(5, "3   N/A     0  STALE");
    mock_steer_can2_invalid = false;
}

static uint16_t manual_limit_mm_s;
static uint16_t manual_accel_mm_s2;
static bool manual_ff_disabled;

static void rtt_manual_command(int vx, int vy, int omega, uint8_t options, bool stop)
{
    uint8_t data[64] = {[0] = 0xFE, [8] = 0x7F, [9] = 0xFF, [22] = stop ? 8U : 0U,
                        [23] = UPPER_RTT_MANUAL, [30] = options};
    const int fields[] = {vx, vy, omega};
    data[38] = (uint8_t)(manual_limit_mm_s >> 8U);
    data[39] = (uint8_t)manual_limit_mm_s;
    data[40] = (uint8_t)(manual_accel_mm_s2 >> 8U);
    data[41] = (uint8_t)manual_accel_mm_s2;
    data[42] = manual_ff_disabled ? 1U : 0U;
    for (unsigned int i = 0; i < 3U; ++i) {
        unsigned int value = (unsigned int)(fields[i] + 32767);
        data[24U + 2U * i] = (uint8_t)(value >> 8U);
        data[25U + 2U * i] = (uint8_t)value;
    }
    assert(!app_upper_input_accept(UPPER_CM4, data, sizeof(data), mock_tick));
    char line[134] = "cmd ";
    for (unsigned int i = 0; i < sizeof(data); ++i) { (void)snprintf(line + 4 + 2 * i, 3, "%02x", data[i]); }
    line[132] = '\n';
    rtt_input = line;
    motor_ticks(2, 4095, true, 3);
    rtt_input = "";
}

extern bool mock_gyro_stream;
extern int16_t mock_gyro_z;
void mock_gyro_enable(void);
static void manual_warmup(void)
{
    mock_steer_voltage = true;
    mock_gyro_enable();
    motor_ticks(2400, 4095, true, 3);
    yaw_gyro_t sample;
    assert(app_yaw_gyro(mock_tick, &sample));
}

/* 車輪の左右差と実際のヨーを独立に入力し、補正方向とIMU途絶時の停止を確認する。 */
static void test_gyro_hold(void)
{
    assert(app_init());
    mock_gpio_low = 2;
    mock_steer_voltage = true;
    mock_gyro_enable();
    motor_ticks(800, 4095, true, 3);
    rtt_manual_command(0, 0, 0, 3, true);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    motor_ticks(1600, 4095, true, 3);
    mock_gyro_z = 328;
    motor_ticks(80, 4095, true, 3);
    mock_gyro_z = 0;
    motor_ticks(6, 4095, true, 3);
    rtt_manual_command(0, 0, 0, 3, true);
    rtt_manual_command(100, 0, 0, 3, false);
    mock_g0_rpm = 200;
    motor_ticks(60, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    assert(app_motor_manual_yaw_mrad() == 0 && angle_mrad(0, 0) == 0);
    mock_g0_rpm = 0;
    mock_gyro_z = 328;
    rtt_manual_command(100, 0, 0, 3, false);
    motor_ticks(60, 4095, true, 3);
    assert(app_motor_manual_yaw_mrad() >= 9 && app_motor_manual_yaw_mrad() <= 12);
    assert(angle_mrad(0, 0) > 0 && angle_mrad(0, 1) < 0);
    mock_gyro_stream = false;
    for (int i = 0; i < 3; ++i) {
        rtt_manual_command(100, 0, 0, 3, false);
        motor_ticks(40, 4095, true, 3);
    }
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    assert(strcmp(app_motor_manual_reason(), "IMU") == 0);
    assert_stop(0); assert_stop(1);
    mock_gyro_stream = true;
    mock_gyro_z = 0;
    motor_ticks(8, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    rtt_manual_command(0, 0, 0, 3, true);
    rtt_manual_command(100, 0, 0, 3, false);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    assert(app_motor_manual_yaw_mrad() == 0);
    app_yaw_init();
    motor_ticks(4, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    assert_stop(0); assert_stop(1);
}

static void test_rtt_manual(void)
{
    assert(app_init());
    mock_gpio_low = 2;
    manual_warmup();
    assert(app_board_reset_status() == BOARD_RESET_READY && power_board_supply_on());
    rtt_manual_command(4000, 4000, 0, 0, false);
    assert(strcmp(rtt_output, "REJECT cmd\n") == 0);
    rtt_manual_command(300, 0, 0, 0, false);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    assert_stop(0); assert_stop(1);
    manual_limit_mm_s = 9;
    rtt_manual_command(0, 0, 0, 0, true);
    assert(strcmp(rtt_output, "REJECT cmd\n") == 0);
    manual_limit_mm_s = 0;

    manual_accel_mm_s2 = 20001U;
    rtt_manual_command(0, 0, 0, 0, true);
    assert(strcmp(rtt_output, "REJECT cmd\n") == 0);
    manual_accel_mm_s2 = 20000U;
    rtt_manual_command(0, 0, 0, 0, true);
    assert(app_upper_input_read(mock_tick).manual_accel_mm_s2 == 20000U);
    manual_accel_mm_s2 = 0;
    rtt_manual_command(0, 0, 0, 0, true);
    assert(app_upper_input_read(mock_tick).manual_limit_mm_s == 100U);
    assert(app_upper_input_read(mock_tick).manual_accel_mm_s2 == 5000U);
    assert(strcmp(app_motor_manual_status(), "READY") == 0);
    rtt_manual_command(300, 0, 0, 0, false);
    motor_ticks(2, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    motor_debug_status_t straight = app_motor_debug_snapshot(mock_tick);
    assert(straight.axes[0].drive_target_rpm >= 35 && straight.axes[0].drive_target_rpm <= 70);
    assert(abs(straight.axes[0].drive_ff_ma - 1607) < 5);
    assert(abs(straight.axes[1].drive_ff_ma - 2654) < 5);
    assert(straight.axes[0].drive_ff_ma == straight.axes[3].drive_ff_ma);
    assert(straight.axes[1].drive_ff_ma == straight.axes[2].drive_ff_ma);
    motor_ticks(35, 4095, true, 3);
    straight = app_motor_debug_snapshot(mock_tick);
    for (unsigned int i = 0; i < 4U; ++i) { assert(straight.axes[i].drive_command_ma == 10000); }
    assert(angle_mrad(0, 0) == 0 && angle_mrad(1, 1) == 0);
    rtt_manual_command(300, 0, 500, 0, false);
    motor_ticks(60, 4095, true, 3);
    assert(angle_mrad(0, 0) == -165 && angle_mrad(0, 1) == 202);
    /* G0の模擬可動範囲は±10°。旋回と横移動が重ならないように角速度を先に戻す。 */
    rtt_manual_command(300, 0, 0, 3, false);
    motor_ticks(60, 4095, true, 3);
    assert(angle_mrad(0, 0) == 0 && angle_mrad(1, 1) == 0);
    rtt_manual_command(300, 30, 0, 3, false);
    upper_input_t upper = app_upper_input_read(mock_tick);
    assert(upper.manual_world && upper.manual_heading && upper.manual_vy_mm_s == 30);
    motor_ticks(50, 4095, true, 3);
    assert(angle_mrad(0, 0) == -100 && angle_mrad(1, 1) == -100);
    rtt_manual_command(300, -30, 0, 0, false);
    motor_ticks(50, 4095, true, 3);
    assert(angle_mrad(0, 0) == 100 && angle_mrad(1, 1) == 100);
    assert(app_motor_debug_snapshot(mock_tick).axes[0].drive_target_rpm > 35);
    manual_limit_mm_s = 10U;
    manual_accel_mm_s2 = 300U;
    manual_ff_disabled = true;
    rtt_manual_command(300, 0, 0, 0, false);
    motor_debug_status_t limited = app_motor_debug_snapshot(mock_tick);
    assert(app_upper_input_read(mock_tick).manual_accel_mm_s2 == 300U);
    for (unsigned int i = 0; i < 4U; ++i) {
        assert(limited.axes[i].drive_target_rpm > 0 && limited.axes[i].drive_target_rpm <= 35);
        assert(limited.axes[i].drive_ff_ma == 0);
    }
    manual_limit_mm_s = 0;
    manual_accel_mm_s2 = 0;
    manual_ff_disabled = false;

    motor_ticks(101, 4095, true, 3);
    assert(strcmp(app_motor_manual_reason(), "RTT") == 0);
    assert_stop(0); assert_stop(1);
    rtt_manual_command(300, 0, 0, 0, false);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    motor_ticks(30, 4095, true, 3);
    rtt_manual_command(0, 0, 0, 0, true);
    assert(strcmp(app_motor_manual_status(), "READY") == 0);
    rtt_manual_command(300, 0, 0, 0, false);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    rtt_manual_command(0, 0, 0, 0, true);
    assert_stop(0); assert_stop(1);
    motor_ticks(40, 4095, true, 3);
    rtt_manual_command(300, 0, 0, 0, false);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    mock_gpio_low = 1;
    motor_ticks(2, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    assert(strcmp(app_motor_manual_reason(), "SW7") == 0);
    assert_stop(0); assert_stop(1);
}

static void test_rtt_manual_braking(void)
{
    assert(app_init());
    mock_gpio_low = 2;
    manual_warmup();
    manual_limit_mm_s = 1000U;
    rtt_manual_command(0, 0, 0, 0, true);
    rtt_manual_command(1000, 0, 0, 0, false);
    motor_ticks(8, 4095, true, 3);

    /* 直進5 m/s²と減速6 m/s²に対応するローター速度の1周期差分を比較する。 */
    int before = app_motor_debug_snapshot(mock_tick).axes[0].drive_target_rpm;
    motor_ticks(2, 4095, true, 3);
    int accelerating = app_motor_debug_snapshot(mock_tick).axes[0].drive_target_rpm;
    assert(abs(accelerating - before - 35) <= 1);
    rtt_manual_command(0, 0, 0, 0, false);
    int braking = app_motor_debug_snapshot(mock_tick).axes[0].drive_target_rpm;
    assert(abs(accelerating - braking - 42) <= 1);
    motor_ticks(20, 4095, true, 3);
    assert(app_motor_debug_snapshot(mock_tick).axes[0].drive_target_rpm == 0);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    rtt_manual_command(-1000, 0, 0, 0, false);
    assert(abs(app_motor_debug_snapshot(mock_tick).axes[0].drive_target_rpm + 35) <= 1);
}

static void test_rtt_manual_voltage(void)
{
    assert(app_init());
    mock_gpio_low = 2;
    manual_warmup();
    manual_limit_mm_s = 1000U;
    rtt_manual_command(0, 0, 0, 0, true);
    rtt_manual_command(1000, 0, 0, 0, false);

    /* 16000 rpmでも24 Vでは、損失を含めて5 m/s²に必要な後輪の約2.65 Aを供給できる。 */
    mock_all_rpm = 16000U;
    motor_ticks(24, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    motor_debug_status_t status = app_motor_debug_snapshot(mock_tick);
    assert(status.axes[1].drive_rpm == 16000);
    assert(abs(status.axes[1].drive_ff_ma - 2654) < 5);
    motor_wheel_motion_t wheel_motion;
    assert(app_motor_wheel_motion(mock_tick, &wheel_motion));
    assert(fabsf(wheel_motion.vx_mps - 4.57f) < 0.01f);
    assert(fabsf(wheel_motion.vy_mps) < 0.001f && fabsf(wheel_motion.yaw_rad_s) < 0.001f);

    /* 回転数が同じでも22.2 Vでは電圧余裕が約1.19 Aになり、参照加速度とFFが下がる。 */
    mock_battery_voltage = 22.2f;
    motor_ticks(24, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    status = app_motor_debug_snapshot(mock_tick);
    assert(status.axes[1].drive_rpm == 16000);
    assert(status.axes[1].drive_ff_ma >= 1180 && status.axes[1].drive_ff_ma <= 1190);
    mock_steer_voltage = false;
    for (unsigned b = 0; b < 2; ++b) {
        board_can_frame_t frame = {.id=0x290+2*b, .length=6, .received_ms=mock_tick-2499U,
                                   .data={0,0,0,0,0xb8,0x56}};
        assert(app_motor_debug_accept_temperature(b, &frame));
    }
    motor_ticks(2, 4095, true, 3);
    assert(power_board_battery_fresh(mock_tick) && isnan(app_battery_voltage(mock_tick)));
    assert(strcmp(app_motor_manual_reason(), "POWER") == 0);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") != 0);
    mock_steer_can2_invalid = true;
    motor_ticks(3, 4095, true, 3);
    assert(!app_motor_wheel_motion(mock_tick, &wheel_motion));
}

static void test_idle_angle(void)
{
    assert(app_init());
    mock_gpio_low=0;
    manual_warmup();
    mock_slow_steer_can2_silent=true;
    motor_ticks(3010,4095,true,3);
    mock_angle[2]=300;
    motor_ticks(10,4095,true,3);
    assert(cm4_tx[104]==0x81 && cm4_tx[105]==0x38);
    assert(!app_motor_debug_snapshot(mock_tick).can_drive);
    mock_slow_steer_can2_silent=false;
    motor_ticks(10,4095,true,2);
    motor_ticks(10,4095,true,2);
    assert(cm4_tx[104]==0xff && cm4_tx[105]==0xff);
}

static void test_rtt_manual_slow_feedback(void)
{
    assert(app_init());
    mock_gpio_low = 2;
    manual_warmup();
    rtt_manual_command(0, 0, 0, 0, true);
    mock_slow_steer_can2_silent = true;
    for (unsigned int i = 0; i < 90U; ++i) {
        rtt_manual_command(50, 0, 0, 0, false);
        motor_ticks(35, 4095, true, 3);
        assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    }
    motor_ticks(10,4095,true,3);
    assert(!app_motor_debug_snapshot(mock_tick).axes[2].cal_fresh);
    assert(cm4_tx[185]==0xee && cm4_tx[188]==cm4_tx[4] && cm4_tx[189]==cm4_tx[3]);
    assert(cm4_tx[190]==15 && (int16_t)(cm4_tx[192]+256*cm4_tx[193])==-174);
    assert(cm4_tx[194]+256*cm4_tx[195]==174);
    assert(cm4_tx[137]==0xed && cm4_tx[140]==cm4_tx[4]);
    assert((cm4_tx[170] + 256*cm4_tx[171]) >= 2500);
    assert(cm4_tx[104]==0x7f && cm4_tx[105]==0xff && cm4_tx[106]==0x7f && cm4_tx[107]==0xff);
    mock_steer_can2_invalid = true;
    motor_ticks(10, 4095, true, 3);
    assert(cm4_tx[104]==0xff && cm4_tx[105]==0xff);
    assert(strcmp(app_motor_manual_reason(), "FEEDBACK") == 0);
    assert_stop(0); assert_stop(1);
    rtt_manual_command(0, 0, 0, 0, true);
    motor_ticks(40, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
}

/* 右移動中に前進へ切り替え、操舵が遅れても以前の速度を引きずらないことを確認する。 */
static void test_corner(unsigned agility, bool turning)
{
    wide_range=true;
    assert(app_init());
    mock_gpio_low = 0;
    manual_warmup();
    uint8_t data[64] = {[0]=254, [1]=1, [8]=127, [9]=255, [12]=0x93, [13]=0x87,
        [14]=0x8b, [15]=0xb7, [16]=0x87, [17]=0xcf, [22]=0x28, [23]=5,
        [24]=0x8b, [25]=0xb7, [26]=0x79, [27]=0xdc, [28]='A', [29]='1',
        [30]=agility, [31]=153, [40]=1, [42]=150, [43]=20};
    for (int i=0; i<4; ++i) {
        mock_angle[i] = 1571;
        data[32+i*2]=0x86; data[33+i*2]=0x22;
    }
    assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
    motor_ticks(8,4095,true,3);
    data[22]=32;
    for (int j=0; j<11; ++j) {
        data[1]++;
        assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
        motor_ticks(20,4095,true,3);
    }
    motor_debug_status_t s = app_motor_debug_snapshot(mock_tick);
    assert(s.vy < -0.9f && s.vy > -1.2f);
    data[26]=127; data[27]=255;
    for (int i=0; i<4; ++i) { data[32+i*2]=127; data[33+i*2]=255; }
    for (int j=0; j<32; ++j) {
        data[1]++;
        assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
        motor_ticks(20,4095,true,3);
        s=app_motor_debug_snapshot(mock_tick);
        assert(app_motor_j13_state()==J13_ACTIVE);
        if (turning && j==0) {
            for (int i=0; i<4; ++i) { mock_angle[i] = (i==0 || i==2) ? 0 : 1571; }
        }
        if (turning && j==5) {
            fprintf(stderr,"corner %.3f %.3f\n",s.vx,s.vy);
            assert(s.vy < -0.2f);
            if (agility==255) { assert(s.vx>0.54f && s.vx<0.59f); }
            else if (agility==102) { assert(s.vx>0.05f && s.vx<0.15f); }
            else { assert(fabsf(s.vx)<0.01f); }
            return;
        }
        if (j==14) {
            if (agility==255) {
                assert(s.vx>1.3f && s.vx<1.5f && s.vy < -0.4f && s.vy > -0.7f);
            } else {
                assert(fabsf(s.vy)<0.08f && fabsf(s.vx)<0.1f);
                assert(abs(s.axes[0].steer_target_mrad)<100);
            }
            memset(mock_angle,0,sizeof mock_angle);
        }
    }
    assert(s.vx>1.4f && fabsf(s.vy)<0.08f);
    /* 一定速付近での速度偏差に対するPIDとFFの和を確認する。 */
    mock_all_rpm = 10504;
    for (int j=0; j<24; ++j) {
        data[1]++;
        assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
        motor_ticks(20,4095,true,3);
    }
    s=app_motor_debug_snapshot(mock_tick);
    assert(s.vx>2.98f);
    mock_all_rpm = 10404;
    motor_ticks(4,4095,true,3);
    s=app_motor_debug_snapshot(mock_tick);
    assert(s.axes[0].drive_command_ma>1000 && s.axes[0].drive_command_ma<1500);
    assert(abs(s.axes[0].drive_ff_ma)<50);

    /* A1でも低速通知だけが欠落したときは現在角を送信し、無効角なら停止する。 */
    mock_slow_steer_can2_silent=true;
    for (int j=0; j<150; ++j) {
        data[1]=(data[1]+1U)%201U;
        assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
        motor_ticks(20,4095,true,3);
    }
    motor_ticks(10,4095,true,3);
    assert(app_motor_j13_state()==J13_ACTIVE && cm4_tx[104]==127 && cm4_tx[105]==255);
    assert(cm4_tx[137]==0xed && cm4_tx[170]+256*cm4_tx[171]>=3000);
    mock_steer_can2_invalid=true;
    motor_ticks(4,4095,true,3);
    assert(app_motor_j13_state()==J13_WAIT);
    assert_stop(0); assert_stop(1);
}

/* 横力の相殺、同方向30度の部分加速、60度の抑止を確認する。 */
static void test_allocation(char scenario)
{
    wide_range = scenario=='u' || scenario=='c';
    assert(app_init());
    mock_gpio_low = 0;
    manual_warmup();
    for (int i=0; i<4; i++) { mock_angle[i] = scenario == 'l' ? 1047 : (scenario != 's' && i>=2 ? -524 : 524); }
    uint8_t data[64] = {[0]=254, [1]=1, [8]=127, [9]=255, [12]=0x93, [13]=0x87,
        [14]=0x81, [15]=0xf3, [16]=0x87, [17]=0xcf, [22]=0x28, [23]=5,
        [24]=0x81, [25]=0x2b, [26]=127, [27]=255, [28]='A', [29]='1',
        [30]=scenario=='e'?0:(scenario=='l'?153:255), [31]=180, [40]=scenario=='p'?2:0};
    for (int i=32; i<40; i+=2) { data[i]=127; data[i+1]=255; }
    assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
    motor_ticks(8,4095,true,3);
    data[22]=32; data[1]++;
    if (scenario=='u') {
        data[40]=1; data[44]=1;
        assert(!app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
        data[24]=127; data[25]=255;
        data[33]=55;
        for (int i=0; i<4; ++i) { mock_angle[i]=6283; }
    }
    if (scenario=='r') {
        memset(mock_angle,0,sizeof mock_angle);

        data[42]=150;
        data[26]=0x8c; data[27]=0x44; /* 3141 mrad */
    }
    if (scenario=='c') {
        memset(mock_angle,0,sizeof mock_angle);
        data[12]=0xa7; data[13]=0x0f;
    }
    assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
    if (scenario=='r') {
        motor_ticks(8,4095,true,3);
        mock_all_rpm=1500;
    }
    motor_ticks(25,4095,true,3);
    assert(app_motor_j13_state()==J13_ACTIVE);
    motor_debug_status_t state=app_motor_debug_snapshot(mock_tick);
    for (int i=0; i<4; i++) {
        if (scenario=='u') {
            assert(state.axes[i].steer_target_mrad==(i==0?-200:0));
            assert(state.axes[i].drive_command_ma==0 && state.axes[i].drive_ff_ma==0);
        } else if (scenario=='r') {
            assert(state.vx < -0.1f && state.axes[i].drive_target_rpm==0);
            assert(state.axes[i].drive_ff_ma==0 && state.axes[i].drive_command_ma<0);
        } else if (scenario=='c') {
            assert(state.axes[i].drive_command_ma>state.axes[i].drive_ff_ma);
            assert(state.axes[i].drive_command_ma<=10000);
        } else if (scenario=='a') {
            assert(state.axes[i].drive_target_rpm > 100 && state.axes[i].drive_ff_ma > 0);
        } else if (scenario=='s') {
            assert(state.axes[i].drive_target_rpm>350 && state.axes[i].drive_target_rpm<400);
            assert(state.axes[i].drive_ff_ma>0);
        } else {
            assert(state.axes[i].drive_target_rpm==0 && state.axes[i].drive_command_ma==0);
        }
    }
}

/* Visionが90°のとき、フィールド+Yは機体前方。相対角は0のまま。 */
static void test_field_yaw(bool agile, bool change_frame)
{
    assert(app_init());
    mock_gpio_low = 0;
    manual_warmup();
    uint8_t p[64] = {[0]=0xfe, [6]=0xbf,[7]=0xff,[8]=0xbf,[9]=0xff,
        [12]=0x8b,[13]=0xb7,[14]=0x81,[15]=0xf3,[16]=0x87,[17]=0xcf,
        [22]=0x2c,[23]=agile ? 5 : 3,[24]=0x81,[25]=0x2b,[26]=0x86,[27]=0x22,
        [28]='A',[29]='1',[30]=255,[31]=153,[40]=1};
    for (int i=0; i<4; ++i) { p[32+i*2]=127; p[33+i*2]=255; }
    assert(app_upper_input_accept(UPPER_CM4,p,64,mock_tick));
    motor_ticks(10,4095,true,3);
    assert(app_motor_j13_state()==J13_WAIT);
    p[22]=0x2d;
    for (int i=0; i<30; ++i) {
        ++p[1]; assert(app_upper_input_accept(UPPER_CM4,p,64,mock_tick));
        motor_ticks(20,4095,true,3);
    }
    assert(app_motor_j13_state()==J13_READY && fabsf(app_yaw_deg(mock_tick)-90)<0.1f);
    p[22]=0x25;
    ++p[1]; assert(app_upper_input_accept(UPPER_CM4,p,64,mock_tick));
    motor_ticks(30,4095,true,3);
    assert(app_motor_j13_state()==J13_ACTIVE && app_motor_manual_yaw_mrad()==0);
    for (int i=0; i<4; ++i) {
        assert(app_motor_debug_snapshot(mock_tick).axes[i].drive_target_rpm>0);
        assert(abs(angle_mrad(i/2,i%2))<10);
    }
    p[22]=change_frame ? 0x21 : 0x24;
    for (int i=0;i<26;++i) {
        ++p[1]; assert(app_upper_input_accept(UPPER_CM4,p,64,mock_tick));
        motor_ticks(20,4095,true,3);
        if (i==0) assert((app_motor_j13_state()==J13_ACTIVE)==!change_frame);
    }
    assert(app_motor_j13_state()==J13_WAIT);
    assert_stop(0); assert_stop(1);
}

/* モックのCAN送信記録で充電・一押し一発・通信断時の解除を検査する。 */
static void test_pad_ball(bool chip)
{
    assert(app_init());
    mock_gpio_low = 2;
    manual_warmup();
    uint8_t data[64] = {[0]=0xfe, [8]=0x7f, [9]=0xff, [12]=0x8b, [13]=0xb7,
        [14]=0x81, [15]=0xf3, [16]=0x87, [17]=0xcf, [22]=0x28, [23]=3,
        [24]=0x7f, [25]=0xff, [26]=0x7f, [27]=0xff};
    board_can_frame_t flags = {.id=0x244,.length=8,.data={0x18}};
    board_can_frame_t cap = {.id=0x216,.length=4,.data={0,0,0xc8,0x42}};
    board_can_frame_t esc = {.id=0x204,.length=8};
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(10,4095,true,3);
    data[22] = 0x20;
    data[10] = 20;
    data[1]++;
    assert(!app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    data[10] = 0;
    unsigned first = can_sent_count[1];
    for (unsigned i=0; i<34; i++) {
        flags.received_ms = cap.received_ms = esc.received_ms = mock_tick;
        assert(power_board_accept(BOARD_CAN_2, &flags) && power_board_accept(BOARD_CAN_2, &cap));
        assert(app_power_features_accept(BOARD_CAN_1, &esc));
        data[1]++;
        data[11] = i < 4 ? 20 : 0;
        if (i) memcpy(data + 50, "KCK1", 4);
        data[10] = i >= 3 ? 20 : 0;
        if (chip && data[10]) data[22] |= 2;
        assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
        motor_ticks(20,4095,true,3);
        assert(app_motor_j13_state() == J13_ACTIVE);
        assert(app_power_features_status(mock_tick).armed == (i != 0));
        assert(app_power_features_status(mock_tick).dribbler_duty_percent == (i < 4 ? 20 : 0));
    }
    unsigned shots=0, types=0;
    for (unsigned i=first; i<can_sent_count[1]; i++) {
        const board_can_frame_t *tx = &sent[1][i];
        if (tx->id != 0x110) continue;
        if (tx->data[0] == 2) { assert(tx->data[1] == chip); ++types; }
        if (tx->data[0] == 3) { assert(tx->data[1] == 127); ++shots; }
    }
    assert(shots == 1 && types == 1);
    motor_ticks(105,4095,true,3);
    assert(app_power_features_bench_idle());
    assert(latest_tx(1,0x110)->data[0]==1 && latest_tx(1,0x110)->data[1]==0);
}

static void test_network_polar(unsigned int mode, bool agile)
{
    assert(app_init());
    mock_gpio_low = mode;
    manual_warmup();
    uint8_t data[64] = {[0]=0xfe, [1]=198, [8]=0x7f, [9]=0xff, [12]=0x8b, [13]=0xb7,
        [14]=0x81, [15]=0xf3, [16]=0x87, [17]=0xcf, [22]=0x21, [23]=3,
        [24]=0x81, [25]=0x2b, [26]=0x7f, [27]=0xff};
    if (agile) {
        data[23] = 5;
        assert(!app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
        data[28] = 'A'; data[29] = '1'; data[30] = data[31] = 128;
        data[40] = 1;
        for (unsigned i=32; i<40; i+=2) { data[i]=127; data[i+1]=255; }
    }
    assert(!app_upper_input_accept(UPPER_RTT, data, 64, mock_tick));
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(3, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    data[22] = 0x29;
    data[1]++;
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(3, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "READY") == 0);
    assert(app_motor_j13_state() == J13_READY);
    data[22] = 0x21;
    data[1]++;
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(25, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    assert(app_motor_j13_state() == J13_ACTIVE);
    assert(app_motor_debug_snapshot(mock_tick).axes[0].drive_target_rpm > 0);
    motor_debug_status_t tracking = app_motor_debug_snapshot(mock_tick);
    int feedback_ma = tracking.axes[0].drive_command_ma - tracking.axes[0].drive_ff_ma;
    assert(abs(feedback_ma - tracking.axes[0].drive_target_rpm*(agile ? 11 : 15)) < 25);
    /* Visionの固定値とは独立して、左回転には右旋回の操舵指令を返す。 */
    mock_gyro_z = 328;
    motor_ticks(38, 4095, true, 3);
    assert(app_motor_manual_yaw_mrad() > 5);
    if (agile) {
        motor_debug_status_t status = app_motor_debug_snapshot(mock_tick);
        assert(status.axes[0].drive_target_rpm < status.axes[3].drive_target_rpm);
        assert(angle_mrad(0,0) > angle_mrad(0,1));
    } else { assert(angle_mrad(0, 0) > 0 && angle_mrad(0, 1) < 0); }
    mock_gyro_z = 0;
    assert(!app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    data[1]=0;
    data[26]=0x86; data[27]=0x22;
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    upper_input_t polar = app_upper_input_read(mock_tick);
    assert(polar.manual_world && polar.manual_heading && polar.manual_limit_mm_s == 500);
    assert(polar.manual_vx_mm_s == 0 && polar.manual_vy_mm_s == 300);
    data[1]=200;
    assert(!app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(105, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    assert_stop(0); assert_stop(1);
    data[1]=1;
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(30, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    data[26]=0x7f; data[27]=0xff;
    data[22]=0x29;
    data[1]=2;
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(5, 4095, true, 3);
    data[22]=0x21;
    data[1]=3;
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(5, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "ACTIVE") == 0);
    mock_gpio_low = (mode + 1U) % 3U;
    motor_ticks(3, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
    assert_stop(0); assert_stop(1);
    data[1]=4;
    data[24]=0x82;
    assert(!app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    data[22]=9;
    assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    motor_ticks(30, 4095, true, 3);
    assert(strcmp(app_motor_manual_status(), "WAIT") == 0);
}

static void test_network_calibration(void)
{
    assert(app_init());
    mock_gpio_low = 3;
    motor_ticks(800, 4095, true, 3);
    uint8_t data[64] = {[0]=0xfe, [22]=0x10, [23]=3, [24]=0x7f, [25]=0xff};
    assert(!app_upper_input_accept(UPPER_RTT, data, 64, mock_tick));
    data[25] = 0;
    assert(!app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
    data[25] = 0xff;
    for (unsigned int run = 0; run < 4; ++run) {
        data[22] = 8;
        assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
        motor_ticks(50, 4095, true, 3);
        data[22] = 0x10;
        for (int i = 0; i < 4; ++i) {
            data[1]++;
            assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
            motor_ticks(80, 4095, true, 2);
            assert(app_motor_debug_status() == MOTOR_DEBUG_INIT);
        }
        if (run == 0) {
            motor_ticks(50, 4095, true, 3);
        } else if (run == 1) {
            assert(!app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
            motor_ticks(180, 4095, true, 2);
        } else {
            data[22] = run == 2 ? 0x18 : 8;
            assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
            motor_ticks(3, 4095, true, 2);
        }
        assert(app_motor_debug_idle());
        assert_stop(0); assert_stop(1);
        if (run != 3) {
            motor_ticks(60, 4095, true, 3);
            data[22] = 0x10;
            data[1]++;
            assert(app_upper_input_accept(UPPER_CM4, data, 64, mock_tick));
            motor_ticks(50, 4095, true, 2);
            assert(app_motor_debug_idle());
        }
        if (run == 1) { mock_gpio_low = 2; }
    }
}

static void test_rtt_upper_calibration(void)
{
    assert(app_init());
    motor_ticks(800, 4095, true, 3);
    for (unsigned int mode = 0; mode <= 2U; ++mode) {
        mock_gpio_low = mode;
        motor_ticks(35, 4095, true, 3);
        rtt_input = "drive+\n";
        motor_ticks(2, 4095, true, 3);
        assert(strcmp(rtt_output, "REJECT drive\n") == 0);
        rtt_input = "init\n";
        motor_ticks(2, 4095, true, 3);
        assert(strcmp(rtt_output, "OK init\n") == 0);
        assert(strcmp(app_motor_rtt_calibration(), "RUNNING") == 0);
        assert(latest_tx(0, 0x350)->data[0] == 3U && latest_tx(1, 0x352)->data[1] == 3U);
        motor_ticks(350, 4095, true, 2);
        rtt_input = "init_keep\n";
        motor_ticks(2, 4095, true, 2);
        assert(strcmp(rtt_output, "OK init_keep\n") == 0);
        motor_ticks(250, 4095, true, 2);
        assert(strcmp(app_motor_rtt_calibration(), "RUNNING") == 0);
        motor_ticks(50, 4095, true, 3);
        assert(strcmp(app_motor_rtt_calibration(), "DONE") == 0);
        assert_stop(0); assert_stop(1);
    }
    rtt_input = "init\n";
    motor_ticks(2, 4095, true, 3);
    assert(strcmp(rtt_output, "OK init\n") == 0);
    mock_gpio_low = 1;
    motor_ticks(3, 4095, true, 3);
    assert(strcmp(app_motor_rtt_calibration(), "STOPPED") == 0);
    assert_stop(0); assert_stop(1);
}

static void test_rtt_buttons(void)
{
    assert(app_init());
    mock_gpio_low = 3;
    motor_ticks(800, 4095, true, 3);
    rtt_input = "btn 3 08\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "REJECT btn\n") == 0);
    rtt_input = "btn 3 00\n";
    motor_ticks(40, 4095, true, 3);
    assert(strcmp(rtt_output, "OK btn\n") == 0);
    rtt_input = "btn 4 08\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "REJECT btn\n") == 0);
    rtt_input = "btn 3 03\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "REJECT btn\n") == 0);
    rtt_input = "btn 3 08\n";
    motor_ticks(70, 4095, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_DRIVE);
    rtt_input = "btn 3 00\n";
    motor_ticks(40, 4095, true, 3);
    assert_stop(0); assert_stop(1);
    rtt_input = "btn 3 01\n";
    motor_ticks(65, 4095, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_INIT);
    rtt_input = "btn 3 00\n";
    motor_ticks(80, 4095, true, 2);
    assert(app_motor_debug_status() == MOTOR_DEBUG_INIT);
    motor_ticks(110, 4095, true, 2);
    assert_stop(0); assert_stop(1);
    rtt_input = "btn 3 00\n";
    motor_ticks(30, 4095, true, 3);
    rtt_input = "btn 3 08\n";
    motor_ticks(70, 4095, true, 3);
    assert(app_motor_debug_status() == MOTOR_DEBUG_DRIVE);
    motor_ticks(30, 3500, true, 3);
    assert_stop(0); assert_stop(1);

    motor_ticks(70, 4095, true, 3);
    rtt_input = "bench 3\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "OK bench\n") == 0);
    unsigned int before = can_sent_count[0];
    motor_ticks(130, 4095, true, 3);
    unsigned int current_frames = 0;
    for (unsigned int i = before; i < can_sent_count[0]; ++i) {
        if (sent[0][i].id == 0x200U) { current_frames++; }
    }
    assert(current_frames == 65U);
    const board_can_frame_t *g0 = latest_tx(0, 0x200U);
    const uint8_t zeros[8] = {0};
    assert(g0 && memcmp(g0->data, zeros, 2) != 0 && memcmp(g0->data + 2, zeros, 6) == 0);
    assert(memcmp(latest_tx(1, 0x200U)->data, zeros, 8) == 0);
    assert(strncmp(rtt_output, "BENCH ", 6) == 0);
    motor_ticks(260, 4095, true, 3);
    assert_stop(0); assert_stop(1);

    motor_ticks(900, 4095, true, 3);
    rtt_input = "bench 8\n";
    motor_ticks(1, 4095, true, 3);
    assert(strcmp(rtt_output, "OK bench\n") == 0);
    motor_ticks(10, 4095, true, 3);
    assert(memcmp(latest_tx(0, 0x200U)->data, zeros, 8) == 0);
    motor_ticks(30, 4095, true, 3);
    mock_g0_rpm = 9;
    motor_ticks(4, 4095, true, 3);
    assert(latest_tx(0, 0x200U)->data[0] == 0xFFU);
    mock_g0_rpm = 0;
    motor_ticks(80, 4095, true, 3);
    g0 = latest_tx(0, 0x200U);
    assert(g0->data[0] == 0x01U && g0->data[1] == 0xF4U);
    assert(memcmp(g0->data + 2, zeros, 6) == 0);
    rtt_input = "stop\n";
    motor_ticks(1, 4095, true, 3);
    assert_stop(0); assert_stop(1);
}

static uint32_t power_word(const uint8_t *data)
{
    return (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static void test_power_firmware(void)
{
    assert(app_init());
    motor_ticks(700, 4095, true, 3);
    assert(power_board_supply_on());
    static const uint8_t image[1060] = { [1]=0x10,[3]=0x20,[4]=9,[5]=0x40,[7]=8,
        [1024]='F',[1025]='W',[1026]='V',[1027]='R',[1028]=0x78,[1029]=0x56,[1030]=0x34,[1031]=0x12,[1059]=0xab };
    const uint32_t crc = 0xf26ee873U;
    const uint8_t version[8] = {0x78,0x56,0x34,0x12,0x73,0xe8,0x6e,0xf2};
    rtt_input = "pwr_version\n";
    motor_ticks(1,4095,true,3);
    assert(strcmp(rtt_output,"OK pwr\n") == 0 && latest_tx(1,0x611)->data[0] == 100U);
    board_can_frame_t frame = {.id=0x6c4,.length=8,.received_ms=mock_tick};
    memcpy(frame.data, version, 8);
    assert(!app_power_update_accept(BOARD_CAN_1,&frame) && app_power_update_accept(BOARD_CAN_2,&frame));
    rtt_input = "pwr_version_status\n";
    motor_ticks(1,4095,true,3);
    assert(strcmp(rtt_output,"PVER valid=1 build=12345678 crc=F26EE873\n") == 0);
    uint32_t received = 0, frame_count = 0;
    bool entered = false, restart = false, missed_response = false, finalized = false;
    unsigned int off_replies = 0;
    unsigned int entry_attempts = 0, data_drops = 0, block_losses = 0;
    unsigned int cursor = can_sent_count[1];
    assert(app_power_update_begin(sizeof(image), crc, 0x12345678U, mock_tick));
    assert(app_power_update_stage(0, image, 896, mock_tick) && app_power_update_commit(mock_tick));
    assert(!app_steer_update_begin(1, 0x18000U, 0, mock_tick));
    for (unsigned int t = 0; t < 6000 && app_power_update_locked(); ++t) {
        mock_tick++;
        can_free[0] = can_free[1] = 3;
        power_update_status_t s = app_power_update_status();
        if (s.state == POWER_UP_STAGING && s.written == 896U) {
            assert(app_power_update_stage(896, image + 896, sizeof(image) - 896, mock_tick));
            assert(app_power_update_commit(mock_tick));
        }
        while (cursor < can_sent_count[1]) {
            const board_can_frame_t *tx = &sent[1][cursor++];
            uint8_t response[8] = {0};
            uint32_t value = 0;
            uint16_t reply_id = 0;
            if (tx->id == 0x010) {
                assert(tx->data[1] == 0U && !entered);
                reply_id = 0x244;
                if (++off_replies <= 2U) { response[0] = 0x18U; }
            }
            if (tx->id == 0x611) { memcpy(response, version, 8); reply_id = 0x6c4; }
            if (tx->id == 0x600) {
                assert(!entered && off_replies >= 4U && memcmp(tx->data,"OFWUP",5)==0 && tx->data[5]==100);
                if (++entry_attempts == 1) {
                    can_regs[1].TXBTO=0; can_regs[1].TXBCF=latest_buffer[1];
                    continue;
                }
                can_regs[1].TXBTO=latest_buffer[1]; can_regs[1].TXBCF=0;
                if (entry_attempts == 2) continue;
                entered = true;
            }
            if (tx->id >= 0x480 && tx->id <= 0x4ff) {
                assert(entered && tx->id == 0x480U + frame_count);
                if (frame_count == 13 && data_drops < 6) {
                    ++data_drops;
                    can_regs[1].TXBTO=0; can_regs[1].TXBCF=latest_buffer[1];
                    continue;
                }
                can_regs[1].TXBTO=latest_buffer[1]; can_regs[1].TXBCF=0;
                for (unsigned int i = 0; i < 7U; ++i) {
                    uint32_t at = received + frame_count * 7U + i;
                    assert(tx->data[1U + i] == (at < sizeof(image) ? image[at] : 0xff));
                }
                frame_count++;
            }
            if (tx->id == 0x610) {
                if (!entered && entry_attempts == 2 && tx->data[0] == 1) continue;
                assert(entered && tx->data[1] == 100);
                reply_id = 0x6b4;
                response[0] = tx->data[0] | 0x80U; response[2] = 100; response[3] = tx->data[2];
                switch (tx->data[0]) {
                case 1: value = received; break;
                case 2: assert(power_word(tx->data+4) == sizeof(image)); break;
                case 3: assert(power_word(tx->data+4) == crc); break;
                case 4: assert(power_word(tx->data+4) == received); frame_count = 0; break;
                case 5:
                    assert(frame_count == (received ? 24U : 128U));
                    assert(power_word(tx->data+4) == (received ? 0xe0b6041dU : 0x28062212U));
                    if (block_losses < 5) { ++block_losses; response[1]=3; break; }
                    received = received ? sizeof(image) : 896U;
                    if (!missed_response) { missed_response = true; reply_id = 0; }
                    value = received; break;
                case 6: assert(received == sizeof(image)); finalized = true; break;
                case 7: assert(finalized); restart = true; break;
                default: assert(false);
                }
                for (unsigned int i = 0; i < 4U; ++i) { response[4U+i] = (uint8_t)(value >> (8U*i)); }
            }
            if (reply_id) { inject(1, reply_id, response); }
        }
        if (restart && mock_tick % 20U == 0U) { inject(1, 0x215, (const uint8_t[8]){0,0,0xc0,0x41}); }
        app_process();
        rx_position[1] = 0;
    }
    assert(entered && missed_response && restart && finalized);
    assert(entry_attempts == 3 && data_drops == 6 && block_losses == 5);
    assert(app_power_update_status().state == POWER_UP_DONE && app_power_update_status().written == sizeof(image));
}

static void cm4_inject(const uint8_t *bytes, size_t size)
{
    assert(size == SPI_COMMAND);
    memcpy(spi_command, bytes, size);
    spi_pending = true;
}

static void uart_inject(const uint8_t *bytes, size_t size)
{
    DMA_HandleTypeDef *dma = hlpuart1.hdmarx;
    for (size_t i = 0; i < size; ++i) {
        cm4_rx[cm4_rx_length - dma->remaining] = bytes[i];
        if (--dma->remaining == cm4_rx_length / 2U) { HAL_UART_RxHalfCpltCallback(&hlpuart1); }
        if (dma->remaining == 0) {
            dma->remaining = cm4_rx_length;
            HAL_UART_RxCpltCallback(&hlpuart1);
        }
    }
}

static void cm4_checksum(uint8_t command[CM4_UART_COMMAND_SIZE])
{
    uint8_t sum = 0;
    for (unsigned int i = 0; i < CM4_UART_COMMAND_SIZE - 1U; ++i) { sum += command[i]; }
    command[CM4_UART_COMMAND_SIZE - 1U] = sum;
}

static void test_link_diagnostics(void)
{
    assert(app_init());
    uint8_t cmd[72] = {[0]=0xfe,[22]=8,[23]=3};
    cm4_checksum(cmd);
    cm4_inject(cmd,72);
    app_cm4_uart_receive(1);
    assert(!app_cm4_reset_due(501,0,false) && !app_cm4_reset_due(8000,0,false));
    cmd[1]=200;
    cm4_checksum(cmd);
    cm4_inject(cmd,72);
    app_cm4_uart_receive(8010);
    cm4_inject(cmd,72);
    app_cm4_uart_receive(8020);
    app_cm4_link_t s = app_cm4_link(8025);
    assert(s.frame_age==5 && s.accepted_age==5 && s.change_age==15 && s.repeats==1);
    cmd[1]=0;
    cm4_checksum(cmd);
    cm4_inject(cmd,72);
    app_cm4_uart_receive(8030);
    assert(app_cm4_link(8030).change_age==0);
    cmd[23]=0;
    cm4_checksum(cmd);
    cm4_inject(cmd,72);
    app_cm4_uart_receive(8040);
    s=app_cm4_link(8040);
    assert(s.frame_age==0 && s.accepted_age==10 && s.change_age==10);
    memcpy(cmd+1,"FWVR",4);
    cm4_checksum(cmd);
    cm4_inject(cmd,72);
    app_cm4_uart_receive(8050);
    cmd[71]^=1;
    cm4_inject(cmd,72);
    app_cm4_uart_receive(8060);
    s=app_cm4_link(8060);
    assert(s.checksum_errors==1 && s.frame_age==20);
    assert(!app_cm4_reset_due(8540,2,false) && !app_cm4_reset_due(15000,2,false));
    assert(!app_cm4_reset_due(15001,0,false) && !app_cm4_reset_due(21000,0,false));
    assert(!app_cm4_reset_due(21001,0,true));
    assert(!app_cm4_reset_due(21002,0,false) && app_cm4_reset_due(27002,0,false));
    hlpuart1.ErrorCode=HAL_UART_ERROR_PE|HAL_UART_ERROR_NE|HAL_UART_ERROR_FE|HAL_UART_ERROR_ORE|HAL_UART_ERROR_DMA;
    HAL_UART_ErrorCallback(&hlpuart1);
    fail_cm4_dma=true;
    app_cm4_uart_receive(27003);
    fail_cm4_dma=false;
    app_cm4_uart_receive(27004);
    uart_inject((const uint8_t[513]){0},513);
    app_cm4_uart_receive(27005);
    board_cm4_errors_t e=board_cm4_errors();
    assert(e.pe==1 && e.ne==1 && e.fe==1 && e.ore==1 && e.dma==1);
    assert(e.failed==1 && e.recovered==1 && e.overflow==1);
    memset(cmd+1,0,71);
    cmd[1]=10; cmd[22]=8; cmd[23]=3;
    cm4_checksum(cmd);
    cm4_inject(cmd,72);
    app_cm4_uart_receive(UINT32_MAX-250);
    assert(!app_cm4_reset_due(248,0,false));
    assert(!app_cm4_reset_due(249,0,false));
    assert(!app_cm4_reset_due(6248,0,false));
    assert(app_cm4_reset_due(6249,0,false));
}

static void test_disconnect(bool overcurrent)
{
    assert(app_init());
    motor_ticks(1000,4095,true,3);
    uint8_t cmd[72] = {[0]=0xfe,[1]=42,[22]=8,[23]=3};
    cm4_checksum(cmd);
    cm4_inject(cmd,72);
    motor_ticks(1,4095,true,3);
    motor_ticks(6499,4095,true,3);
    assert(!reset_count);
    cm4_inject(cmd,72);
    motor_ticks(1,4095,true,3);
    assert(!reset_count);
    if (overcurrent) {
        /* 次の高速帰還3件の前にFIFO割り込みで電源Faultを取り込む。 */
        inject(1,0,(const uint8_t[8]){100,0,4,0});
        HAL_FDCAN_RxFifo0Callback(&hfdcan2,0);
        rx_position[1]=0;
    }
    motor_ticks(6499,4095,true,3);
    assert(!reset_count);
    motor_ticks(1,4095,true,3);
    if (overcurrent) {
        assert(!reset_count && app_motor_debug_status()==MOTOR_DEBUG_FAULT && !power_board_supply_on());
    } else {
        assert(reset_count==1 && board_take_link_reset());
        assert(!board_take_link_reset());
    }
}

static void test_link_restart(bool fault, int flags)
{
    /* バックアップ領域に理由が残っていても電源投入・外部リセットでは再利用しない。 */
    board_reset_for_link_loss();
    mock_rcc.CSR |= RCC_CSR_BORRSTF;
    assert(!board_take_link_reset());
    board_reset_for_link_loss();
    mock_rcc.CSR = 0;
    assert(!board_take_link_reset());
    board_reset_for_link_loss();
    startup_fault = fault;
    assert(app_init());
    assert(!board_take_link_reset());
    motor_ticks(9,4095,true,3);
    if (flags >= 0) { inject(1,0x244U,(const uint8_t[8]){(uint8_t)flags}); }
    motor_ticks(991,4095,true,3);
    assert(!latest_tx(1,0x001U));
    assert(!count_reset_tx(0,0x5E0U) && !count_reset_tx(1,0x5D0U));
    assert_stop(0); assert_stop(1);
    assert(app_board_reset_status() == (fault ? BOARD_RESET_FAILED : BOARD_RESET_READY));
    assert(power_board_supply_on() == !fault);
    if (fault) {
        assert(latest_tx(1,0x010U)->data[1] == 0);
        return;
    }
    assert((latest_tx(1,0x110U) != NULL) == (flags != 0x18));
    for (unsigned int i=0; i<can_sent_count[1]; ++i) {
        const board_can_frame_t *f = &sent[1][i];
        if (f->id==0x010U && f->data[0]==0) { assert(f->data[1]==1); }
    }
    motor_debug_status_t s = app_motor_debug_snapshot(mock_tick);
    for (unsigned int i=0; i<4; ++i) {
        assert(s.axes[i].cal_fresh && s.axes[i].steer_initialized);
        assert(!s.axes[i].drive_command_ma);
    }
    /* Main側で完了扱いを固定せず、基板からの未完了通知も反映する。 */
    mock_g3_uncalibrated = true;
    motor_ticks(10,4095,true,3);
    assert(app_motor_steer_needs_init(mock_tick));
}

static void test_hot_drive_stop(void)
{
    assert(app_init());
    mock_gpio_low=2;
    manual_warmup();
    manual_limit_mm_s=1000U;
    rtt_manual_command(0,0,0,0,true);
    rtt_manual_command(1000,0,0,0,false);
    motor_ticks(24,4095,true,3);
    assert(!strcmp(app_motor_manual_status(),"ACTIVE") && app_diagnostics->pairs>0);
    inject(0,0x290,(const uint8_t[8]){0,128,244,1,0xc0,0x5d});
    incoming[0][0].length=6;
    HAL_FDCAN_RxFifo0Callback(&hfdcan1,0);
    rx_position[0]=0;
    motor_ticks(5,4095,true,3);
    assert(app_motor_debug_status()==MOTOR_DEBUG_FAULT && app_motor_heat().mask==2);
    assert(!power_board_supply_on() && !strcmp(app_motor_manual_reason(),"FAULT"));
    for (unsigned b=0;b<2;++b) {
        const board_can_frame_t *stop=latest_tx(b,0x200);
        assert(stop && stop->length==8 && !memcmp(stop->data,(uint8_t[8]){0},8));
    }
}

static void test_motor_heat(void)
{
    assert(!app_motor_overheat(499,599) && app_motor_overheat(500,0));
    assert(app_motor_overheat(INT16_MIN,600) && !app_motor_overheat(INT16_MIN,0));
    assert(app_init());
    motor_ticks(1000,4095,true,3);
    board_can_frame_t f={.id=0x292,.length=6,.received_ms=mock_tick-2500U,.data={244,1,0,128}};
    assert(app_motor_debug_accept_temperature(1,&f) && !app_motor_heat().mask);
    f.received_ms=mock_tick;
    f.data[0]=243;
    assert(app_motor_debug_accept_temperature(1,&f) && !app_motor_heat().mask);
    f.data[0]=244;
    assert(app_motor_debug_accept_temperature(0,&f) && !app_motor_heat().mask);
    f.length=5;
    assert(app_motor_debug_accept_temperature(1,&f) && !app_motor_heat().mask);
    f.length=4;
    assert(power_board_supply_on());
    f.data[0]=244;
    assert(app_motor_debug_accept_temperature(1,&f));
    f.data[0]=0; f.data[1]=0;
    assert(app_motor_debug_accept_temperature(1,&f));
    motor_ticks(5,4095,true,3);
    motor_heat_t h=app_motor_heat();
    assert(h.mask==4 && h.first_axis==2 && h.first_decic==500);
    assert(app_motor_debug_status()==MOTOR_DEBUG_FAULT && !power_board_supply_on());
    assert_tone(2200);
    *uart_rx='f'; HAL_UART_RxCpltCallback(&huart4);
    HAL_UART_TxCpltCallback(&huart4);
    motor_ticks(105,4095,true,3);
    assert(uart_contains("HOT=4 G2=500 deciC"));
}

static void test_diagnostics(void)
{
    assert(app_init());
    app_diag_time(DIAG_CAN,10);
    app_diag_time(DIAG_CAN,2);
    assert(app_diagnostics->section[DIAG_CAN].last==2 && app_diagnostics->section[DIAG_CAN].peak==10);
    app_diag_tx(0,true,UINT32_MAX-2);
    app_diag_tx(1,true,3);
    app_diag_tx(0,false,4);
    app_diag_tx(0,true,5);
    app_diag_tx(1,false,7);
    assert(app_diagnostics->skew.last==6 && app_diagnostics->pairs==1);
    assert(app_diagnostics->failed[0]==1 && app_diagnostics->failed[1]==1);
    board_can_frame_t f={.id=0x201,.length=8,.received_ms=1,.data={0x1f,0xff}};
    assert(app_motor_debug_accept(0,&f));
    f.received_ms=2; f.data[0]=0; f.data[1]=0;
    assert(app_motor_debug_accept(0,&f));
    assert(app_diagnostics->encoder[0].count==1 && app_diagnostics->encoder[0].peak==4);
    f.data[0]=0x1f; f.data[1]=255; f.received_ms=3;
    assert(app_motor_debug_accept(0,&f) && app_diagnostics->encoder[0].sum==8);
    f.received_ms=12;
    assert(app_motor_debug_accept(0,&f) && app_diagnostics->encoder[0].count==2);
    app_diag_encoder(1,-1024,-7500,1);
    assert(app_diagnostics->encoder[1].count==1 && app_diagnostics->encoder[1].peak==0);
    assert(!strcmp(app_fault_name(1,(uint8_t[8]){100,0,4}),"OVER I"));
    assert(!strcmp(app_fault_name(0,(uint8_t[8]){100,0,4}),"UNKNOWN"));
    assert(!strcmp(app_fault_name(1,(uint8_t[8]){2,0,4}),"HOME"));
    assert(!strcmp(app_fault_name(1,(uint8_t[8]){2,0,99}),"UNKNOWN"));
    const char *expect[]={"SUMERR=","ORE=","skew cyc=","ENC 0.01deg","cyc last/max","CAN=--"};
    for (unsigned i=0;i<6;++i) {
        *uart_rx="0jt78f"[i]; HAL_UART_RxCpltCallback(&huart4);
        mock_tick+=100; app_process();
        assert(uart_contains(expect[i]));
        assert(assert_uart_lines()>=1);
        HAL_UART_TxCpltCallback(&huart4);
    }
}

static void test_yaw(void)
{
    const float deg = 0.01745329252f;
    assert(app_yaw_heading_rate(0.2f*deg, 0, 0, 2) == 0);
    assert(fabsf(app_yaw_heading_rate(0, 0, 0.5f, 2) + 0.1f) < 1e-6f);
    assert(fabsf(app_yaw_heading_rate(1.1f*deg, 0, 0, 2) - 4*0.8f*deg) < 1e-5f);
    assert(fabsf(app_yaw_heading_rate(-179*deg, 179*deg, 0, 2) - 4*1.7f*deg) < 1e-5f);
    assert(app_yaw_heading_rate(1, 0, 0, 2) == 2);
    assert(app_yaw_heading_rate(-1, 0, 0, 2) == -2);
    assert(app_yaw_heading_rate(3, 0, 0, 10) == 10);
    assert(app_yaw_heading_rate(-1, 0, 0, 0.4f) == -0.4f);
    imu_status_t imu = {.valid = true, .gyro_z_calibrated = true};
    uint8_t cmd[64] = {[0] = 0xfe, [22] = 9, [23] = 3, [24] = 0x7f, [25] = 0xff};
    for (int sign = -1; sign <= 1; sign += 2) {
        app_upper_input_init();
        app_yaw_init();
        assert(isnan(app_yaw_deg(0)));
        int raw = 32767 + sign * 16384;
        cmd[6] = raw >> 8;
        cmd[7] = raw;
        cmd[18] = 0; cmd[19] = 100;
        cmd[20] = 1; cmd[21] = 0x8f; /* 399 ms */
        assert(app_upper_input_accept(UPPER_CM4, cmd, sizeof(cmd), 499));
        for (unsigned int t = 2; t <= 500; t += 2) {
            imu.sampled_ms = t;
            app_yaw_sample(&imu, t);
        }
        assert(fabsf(app_yaw_deg(500) - sign * 90.0f) < 0.01f);
        yaw_gyro_t g;
        assert(app_yaw_gyro(500, &g) && g.angle_rad == 0 && g.rate_rad_s == 0);
        assert(!app_yaw_gyro(601, &g));
        cmd[6] = 0x7f; cmd[7] = 0xff;
        assert(app_upper_input_accept(UPPER_RTT, cmd, sizeof(cmd), 500));
        imu.sampled_ms = 502;
        app_yaw_sample(&imu, 502); /* 501 msでは補正しない。 */
        assert(fabsf(app_yaw_deg(502) - sign * 90.0f) < 0.01f);
        assert(isnan(app_yaw_deg(603)));
    }

    /* 履歴不足、RTT優先、Vision無効を順に確認する。 */
    app_upper_input_init();
    app_yaw_init();
    cmd[6] = 0xbf; cmd[7] = 0xff;
    cmd[19] = cmd[20] = 0; cmd[21] = 3;
    assert(app_upper_input_accept(UPPER_CM4, cmd, sizeof(cmd), 2));
    imu.sampled_ms = 2;
    app_yaw_sample(&imu, 2);
    assert(app_yaw_deg(2) == 0.0f);
    cmd[6] = 0x3f; cmd[21] = 0;
    assert(app_upper_input_accept(UPPER_RTT, cmd, sizeof(cmd), 4));
    imu.sampled_ms = 4;
    app_yaw_sample(&imu, 4);
    assert(fabsf(app_yaw_deg(4) + 0.09f) < 0.0001f);
    cmd[22] = 8;
    assert(app_upper_input_accept(UPPER_RTT, cmd, sizeof(cmd), 6));
    imu.sampled_ms = 6;
    app_yaw_sample(&imu, 6);
    assert(fabsf(app_yaw_deg(6) + 0.09f) < 0.0001f);
    cmd[22] = 9; cmd[6] = 0x7f;

    /* 旋回中、過去の観測から現在までの101 msを補間する。 */
    app_upper_input_init();
    app_yaw_init();
    imu.gyro_z_corrected_dps = 100.0f;
    cmd[19] = 50; cmd[20] = 0; cmd[21] = 50;
    assert(app_upper_input_accept(UPPER_CM4, cmd, sizeof(cmd), 499));
    for (unsigned int t = 2; t <= 500; t += 2) {
        imu.sampled_ms = t;
        app_yaw_sample(&imu, t >= 498 ? 500 : t);
    }
    assert(fabsf(app_yaw_deg(500) - 49.9601f) < 0.0005f);

    /* +179度から-179度へは正方向に2度。 */
    app_upper_input_init();
    app_yaw_init();
    imu.gyro_z_corrected_dps = 895.0f;
    for (unsigned int t = 2; t <= 200; t += 2) {
        imu.sampled_ms = t;
        app_yaw_sample(&imu, t);
    }
    cmd[19] = cmd[21] = cmd[6] = 0; cmd[7] = 182;
    assert(app_upper_input_accept(UPPER_CM4, cmd, sizeof(cmd), 202));
    imu.gyro_z_corrected_dps = 0.0f;
    imu.sampled_ms = 202;
    app_yaw_sample(&imu, 202);
    assert(fabsf(app_yaw_deg(202) - 179.002f) < 0.0005f);
    imu.gyro_z_calibrated = false;
    app_yaw_sample(&imu, 204);
    assert(isnan(app_yaw_deg(204)));
}

static void test_alarm(void)
{
    assert(app_init());
    unsigned power_at = 0;
    for (unsigned t=1; t<=1200; ++t) {
        motor_ticks(1,4095,true,3);
        if (!power_at && power_board_supply_on()) { power_at=t; }
        if (power_at) {
            static const unsigned notes[] = {1046,1174,1046,1174,1318,1396};
            assert_tone(t-power_at < 300 ? notes[(t-power_at)/50] : 0);
        }
    }
    assert(power_at && app_board_reset_status()==BOARD_RESET_READY);
    uint8_t cmd[64] = {[0]=0xfe,[1]=42,[22]=8,[23]=3};
    assert(app_upper_input_accept(UPPER_CM4,cmd,64,mock_tick));
    motor_ticks(5,4095,true,3);
    assert_tone(0);
    cmd[22]=9;
    cmd[20]=1; cmd[21]=242; /* 観測から498 ms */
    assert(app_upper_input_accept(UPPER_CM4,cmd,64,mock_tick));
    motor_ticks(1,4095,true,3);
    assert_tone(0);
    motor_ticks(1,4095,true,3);
    assert_tone(2000);
    motor_ticks(42,4095,true,3);
    assert_tone(0);
    motor_ticks(42,4095,true,3);
    assert_tone(2245);
    motor_ticks(164,4095,true,3);
    assert_tone(0);

    /* J15の有効なVisionとG3だけの未校正。指令更新でも音列は継続する。 */
    mock_g3_uncalibrated = true;
    motor_ticks(10,4095,true,3);
    assert_tone(0);
    cmd[20]=cmd[21]=0;
    for (unsigned t=0; t<=672; ++t) {
        if (t%100 == 0) { assert(app_upper_input_accept(UPPER_CM4,cmd,64,mock_tick)); }
        motor_ticks(1,4095,true,3);
        unsigned hz = t < 168 || t == 672 ? 2000 : (t >= 336 && t < 504 ? 2245 : 0);
        assert_tone(hz);
    }
    mock_gpio_low=3;
    motor_ticks(1,4095,true,3);
    assert_tone(0);
    mock_gpio_low=0;
    motor_ticks(1,4095,true,3);
    assert_tone(2000);
    motor_ticks(10,4095,true,2);
    assert_tone(0);
    motor_ticks(10,4095,true,3);
    assert_tone(2000);
    /* Vision無効時は未校正音を停止し、500 ms到達時にロスト音へ移る。 */
    cmd[22]=8;
    assert(app_upper_input_accept(UPPER_CM4,cmd,64,mock_tick));
    motor_ticks(1,4095,true,3);
    assert_tone(0);
    cmd[22]=9; cmd[20]=1; cmd[21]=242;
    assert(app_upper_input_accept(UPPER_CM4,cmd,64,mock_tick));
    motor_ticks(2,4095,true,3);
    assert_tone(2000);
    motor_ticks(42,4095,true,3);
    assert_tone(0);
    cmd[20]=cmd[21]=0;
    assert(app_upper_input_accept(UPPER_CM4,cmd,64,mock_tick));
    motor_ticks(60,4095,false,3);
    assert_tone(500);
    motor_ticks(5,4095,true,3);
    assert_tone(2000);
    mock_g3_uncalibrated = false;
    motor_ticks(10,4095,true,3);
    assert_tone(0);
    cmd[22]=8;
    assert(app_upper_input_accept(UPPER_CM4,cmd,64,mock_tick));
    motor_ticks(250,4095,true,3);
    assert_tone(0);

    motor_ticks(60,4095,false,3);
    assert_tone(500);
    motor_ticks(5,4095,true,3);
    assert_tone(0);
    mock_power_silent=true;
    for (unsigned t=0; t<200 && power_board_battery_fresh(mock_tick); ++t) {
        motor_ticks(1,4095,true,3);
    }
    assert(!power_board_battery_fresh(mock_tick));
    assert_tone(500);
    motor_ticks(402,4095,true,3);
    assert_tone(0);
    motor_ticks(402,4095,true,3);
    assert_tone(561);
    mock_gpio_low=3;
    motor_ticks(1,4095,true,3);
    assert_tone(0);
    mock_gpio_low=0;
    motor_ticks(1,4095,true,3);
    assert_tone(500);

    board_can_frame_t frame = {.id=0x290,.length=6,.received_ms=mock_tick,.data={0,0,0,0,0xf0,0x55}};
    assert(app_motor_debug_accept_temperature(0,&frame));
    motor_ticks(1,4095,true,3);
    assert_tone(2000);
    motor_ticks(202,4095,true,3);
    assert_tone(0);
    motor_ticks(202,4095,true,3);
    assert_tone(2000);
    /* 21.000 Vで切替開始。各1秒の先頭で発音を開始し、2秒後に繰り返す。 */
    frame.received_ms=mock_tick;
    frame.data[4]=0x08; frame.data[5]=0x52;
    assert(app_motor_debug_accept_temperature(0,&frame));
    for (unsigned ms=0; ms<=2000; ++ms) {
        motor_ticks(1,4095,true,3);
        unsigned half = ms>=1000 && ms<2000 ? 42 : 202;
        unsigned hz = half==42 ? 2200 : 2000;
        assert_tone(((ms%1000)/half)%2 ? 0 : hz);
    }
    /* 21.001 Vに戻ると1秒後も通常の低電圧音が続く。 */
    frame.received_ms=mock_tick;
    frame.data[4]=0x09;
    assert(app_motor_debug_accept_temperature(0,&frame));
    motor_ticks(1001,4095,true,3);
    assert_tone(2000);
    frame.received_ms=mock_tick;
    frame.data[4]=0x07;
    assert(app_motor_debug_accept_temperature(0,&frame));
    motor_ticks(1001,4095,true,3);
    assert_tone(2200);
    frame=(board_can_frame_t){.id=0x224,.length=8,.received_ms=mock_tick,.data={71,40,40}};
    assert(power_board_accept(BOARD_CAN_2,&frame));
    motor_ticks(1,4095,true,3);
    assert_tone(2200);
    motor_ticks(80,4095,true,3);
    assert_tone(0);
    motor_ticks(119,4095,true,3);
    assert_tone(2000);
    assert(app_steer_update_begin(1,0x18000U,0,mock_tick));
    motor_ticks(1,4095,true,3);
    assert_tone(0);
    assert(app_steer_update_abort());
    motor_ticks(1,4095,true,3);
    assert_tone(2000);
    assert(app_power_update_begin(0x408U,0,1,mock_tick));
    motor_ticks(1,4095,true,3);
    assert_tone(0);
    assert(app_power_update_abort());
    app_motor_debug_latch_fault();
    motor_ticks(1,4095,true,3);
    assert_tone(2200);
    motor_ticks(42,4095,true,3);
    assert_tone(0);
    motor_ticks(42,4095,true,3);
    assert_tone(2200);
}

static void test_led(void)
{
    extern bool mock_led[BOARD_GPIO_LED_COUNT];
    assert(app_init());
    motor_ticks(10, 4095, true, 3);
    assert(mock_led[BOARD_GPIO_LED_B] && !mock_led[BOARD_GPIO_LED_G]);
    assert(!mock_led[BOARD_GPIO_LED_0] && !mock_led[BOARD_GPIO_LED_1]);
    motor_ticks(989, 4095, true, 3);
    assert(app_board_reset_status() == BOARD_RESET_READY);
    uint8_t command[CM4_UART_COMMAND_SIZE] = {[0]=0xfe, [1]=42, [22]=8, [23]=3,
        [24]=0x7f, [25]=0xff, [26]=0x7f, [27]=0xff};
    cm4_checksum(command);
    cm4_inject(command, sizeof(command));
    for (unsigned i = 0; i < 1000; ++i) {
        motor_ticks(1, 4095, true, 3);
        assert(mock_led[BOARD_GPIO_LED_0] == (i < 250));
        assert(mock_led[BOARD_GPIO_LED_1] == (i < 250));
        assert(mock_led[BOARD_GPIO_LED_2] == (i < 250));
        assert(mock_led[BOARD_GPIO_LED_3] == (i < 250));
        assert(mock_led[BOARD_GPIO_LED_G] == (i < 250));
        assert(!mock_led[BOARD_GPIO_LED_R] && !mock_led[BOARD_GPIO_LED_B]);
    }
    mock_power_silent = true;
    motor_ticks(1000, 4095, false, 3);
    assert(!mock_led[BOARD_GPIO_LED_0]);
    for (unsigned i = 0; i < 1000; ++i) {
        if (i % 100 == 0) { command[23]=0; cm4_checksum(command); cm4_inject(command, sizeof(command)); }
        motor_ticks(1, 4095, false, 3);
        assert(mock_led[BOARD_GPIO_LED_0] == (i % 200 < 100));
        assert(mock_led[BOARD_GPIO_LED_2] == (i % 200 < 100));
        assert(!mock_led[BOARD_GPIO_LED_3]);
    }
    app_motor_debug_latch_fault();
    motor_ticks(1, 4095, true, 3);
    assert(mock_led[BOARD_GPIO_LED_R] && !mock_led[BOARD_GPIO_LED_G]);
    motor_ticks(100, 4095, true, 3);
    assert(!mock_led[BOARD_GPIO_LED_R]);
}

static void test_cm4_uart(void)
{
    assert(app_init());
    assert(hlpuart1.hdmarx->Init.Request == DMA_REQUEST_LPUART1_RX);
    assert(hlpuart1.hdmatx->Init.Request == DMA_REQUEST_LPUART1_TX);
    uint8_t command[CM4_UART_COMMAND_SIZE] = {[0] = 0xfe, [1] = 42, [22] = 8, [23] = 3,
        [24] = 0x7f, [25] = 0xff, [26] = 0x7f, [27] = 0xff, [29] = 0xfe};
    cm4_checksum(command);
    /* J13で完全な指令を受けても上位入力にはならない。 */
    uart_inject(command, sizeof(command));
    mock_tick = 2;
    app_process();
    assert(app_upper_input_read(mock_tick).source == UPPER_NONE);
    cm4_inject(command, sizeof(command));
    mock_tick = 8;
    app_process();
    upper_input_t input = app_upper_input_read(mock_tick);
    assert(input.source == UPPER_CM4 && input.stop);
    assert(cm4_tx_count == 1 && cm4_tx[0] == 0xab && cm4_tx[1] == 0xeb);
    assert(cm4_tx[3] == 42 && cm4_tx[4] == 1);
    assert(cm4_tx[190]==0 && cm4_tx[192]==0 && cm4_tx[193]==128);
    assert(cm4_tx[100] == 0xff && cm4_tx[101] == 0xff);
    float position;
    memcpy(&position, cm4_tx + 13, sizeof(position));
    assert(isnan(position));
    memcpy(&position, cm4_tx + 112, sizeof(position));
    assert(isnan(position));

    /* 別実装の多項式除算で、ヘッダへのCRC格納と対象範囲を照合する。 */
    uint16_t remainder = 0;
    for (unsigned int i = 3; i <= CM4_UART_FEEDBACK_SIZE; ++i) {
        uint8_t byte = i == CM4_UART_FEEDBACK_SIZE ? 0 : cm4_tx[i];
        for (unsigned int bit = 0; bit < 8; ++bit) {
            remainder = (uint16_t)((remainder << 1U) | ((byte >> (7U - bit)) & 1U));
            if ((remainder & 0x100U) != 0U) { remainder ^= 0x107U; }
        }
    }
    assert(cm4_tx[2] == remainder);
    const uint8_t *status = cm4_tx + CM4_UART_FEEDBACK_SIZE;
    assert(status[0] == 0xab && status[1] == 0xec && status[3] == 1 && status[4] == 0xeb);
    assert(status[5] == 1 && status[6] == J13_BOOTING && status[7] == 42);
    uint8_t crc = 0;
    for (int i = 3; i < 8; ++i) {
        crc ^= status[i];
        for (int bit = 0; bit < 8; ++bit) { crc = (uint8_t)((crc << 1) ^ ((crc & 128) ? 7 : 0)); }
    }
    assert(status[2] == crc);

    /* RTTが選択されても帰還にはJ15上の最後の有効指令のカウンタを反射する。 */
    assert(app_upper_input_accept(UPPER_RTT, command, CM4_UART_COMMAND_BODY_SIZE, 9));
    command[1] = 43;
    cm4_checksum(command);
    cm4_inject(command, sizeof(command));
    app_cm4_uart_receive(10);
    assert(app_upper_input_read(10).source == UPPER_RTT);
    app_cm4_uart_feedback(16, false);
    assert(cm4_tx_count == 2 && cm4_tx[3] == 43);
    app_cm4_uart_feedback(24, true);
    assert(cm4_tx_count == 2);
    imu_status_t imu = {.valid = true, .gyro_z_calibrated = true, .sampled_ms = 32,
                        .gyro_z_corrected_dps = 500.0f};
    app_yaw_sample(&imu, 32);
    board_can_frame_t mouse = {.id=0x241, .length=6, .data={20,0,0,0,30,0}, .received_ms=31};
    assert(isnan(app_yaw_mouse_rad(29)) && isnan(app_yaw_mouse_rad(133)));
    assert(app_power_features_accept(BOARD_CAN_2, &mouse));
    app_cm4_uart_feedback(32, false);
    const float k = .066f/1.56f/3;
    float motion[4];
    memcpy(motion,cm4_tx+36,sizeof motion);
    assert(fabsf(motion[0]-k*(1-2*cosf(.017453293f)))<1e-6f);
    assert(fabsf(motion[1]+2*k*sinf(.017453293f))<1e-6f);
    assert(motion[2]==motion[0] && motion[3]==motion[1]);
    const uint8_t *prefix=cm4_tx-CM4_UART_MOTION_SIZE;
    assert((prefix[6]&32) && prefix[8]==32 && prefix[34]+prefix[35]*256==8727);
    memcpy(&position, cm4_tx + 13, sizeof(position));
    assert(fabsf(position - 1.0f) < 0.0001f);
    assert(cm4_tx_count == 3 && cm4_tx[3] == 43 && cm4_tx[4] == 3);

    command[1] = 44;
    cm4_inject(command, sizeof(command)); /* チェックサムを更新していない。 */
    app_cm4_uart_receive(40);
    assert(app_upper_input_read(40).cm4.age_ms == 30);

    /* J13のDMAリング末尾をまたぐ指令は無視し、SPIから受け付ける。 */
    const uint8_t padding[512] = {0};
    uint32_t length_to_wrap = hlpuart1.hdmarx->remaining;
    uart_inject(padding, length_to_wrap - 8U);
    app_cm4_uart_receive(41);
    app_cm4_uart_receive(41);
    cm4_checksum(command);
    uart_inject(command, sizeof(command));
    app_cm4_uart_receive(41);
    assert(app_upper_input_read(41).cm4.age_ms == 31);
    cm4_inject(command, sizeof(command));
    app_cm4_uart_receive(42);
    assert(app_upper_input_read(42).cm4.age_ms == 0);

    /* 受信欠落とUARTエラーで同期を捨て、次の完全なフレームだけを受理する。 */
    command[1] = 45;
    cm4_checksum(command);

    uart_inject((const uint8_t[513]){0}, 513);
    app_cm4_uart_receive(48);
    cm4_checksum(command);
    uart_inject(command, 22);
    app_cm4_uart_receive(49);
    HAL_UART_ErrorCallback(&hlpuart1);
    app_cm4_uart_receive(50);
    assert(app_upper_input_read(50).cm4.age_ms == 8);
    cm4_inject(command, sizeof(command));
    app_cm4_uart_receive(300);
    assert(app_upper_input_read(300).source == UPPER_CM4);
    app_cm4_uart_feedback(300, false);
    assert(cm4_tx_count == 4 && cm4_tx[3] == 45 && cm4_tx[4] == 4);
    assert(app_upper_input_read(550).source == UPPER_NONE);
}

/* 20 msごとの速度・方向・基準角を、時定数50 msの模擬操舵で追従させる。 */
static void test_arc(bool replay, int sign, int mode, int agility)
{
    wide_range=true;
    assert(app_init());
    mock_gpio_low=0;
    manual_warmup();
    uint8_t data[64] = {[0]=254,[1]=1,[8]=127,[9]=255,[12]=0x93,[13]=0x87,
        [14]=0x8b,[15]=0xb7,[16]=0x87,[17]=0xcf,[22]=40,[23]=5,[24]=127,[25]=255,
        [26]=127,[27]=255,[28]='A',[29]='1',[30]=255,[31]=153,[40]=1,[42]=150,[43]=20};
    data[23]=mode;
    data[30]=agility;
    if (mode==3) { memset(data+28,0,36); }
    assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
    motor_ticks(8,4095,true,3);
    data[22]=32;
    float min_speed=10, max_angle=0;
    int last=0;
    for (int j=0;j<500;j++) {
        int speed=3000, dir=sign*j*50, anchor=-dir;
        if (replay) {
            char line[100], *tail;
            if (!fgets(line,sizeof line,stdin)) { break; }
            speed=(int)strtol(line,&tail,10);
            dir=(int)strtol(tail,&tail,10);
            anchor=(int)strtol(tail,NULL,10);
        } else if (j>=120) { break; }
        int wrapped=(int)roundf(remainderf(dir,6283.1853f));
        int fields[6]={speed,wrapped,anchor,anchor,anchor,anchor};
        for (int i=0;i<6;i++) {
            int at=i<2 ? 24+2*i : 28+2*i;
            data[at]=(32767+fields[i])>>8; data[at+1]=(32767+fields[i])&255;
        }
        data[1]=(data[1]+1)%201;
        assert(app_upper_input_accept(UPPER_CM4,data,64,mock_tick));
        motor_debug_status_t s={0};
        for (int k=0;k<10;k++) {
            motor_ticks(2,4095,true,3);
            assert(app_motor_j13_state()==J13_ACTIVE);
            s=app_motor_debug_snapshot(mock_tick);
            int target=s.axes[0].steer_target_mrad;
            if (!replay) { assert(abs(target-last)<40); }
            last=target;
            for (int i=0;i<4;i++) {
                mock_angle[i]+=(int)roundf((s.axes[i].steer_target_mrad-mock_angle[i])*0.04f);
            }
        }
        float v=hypotf(s.vx,s.vy);
        float gap=fabsf(remainderf(last+dir,3141.59265f))*0.05729578f;
        if (replay) {
            printf("%d %.4f %.3f %.3f %d %.7f %.7f",j,v,gap,s.ff_gate,last,s.vx,s.vy);
            for (int i=0;i<4;i++) {
                printf(" %d %d",s.axes[i].steer_target_mrad,s.axes[i].drive_target_rpm);
            }
            puts("");
        }
        if (j>=30) { min_speed=fminf(min_speed,v); max_angle=fmaxf(max_angle,gap); }
    }
    if (!replay) {
        fprintf(stderr,"arc %d speed %.3f gap %.2f\n",sign,min_speed,max_angle);
        assert(min_speed>0.6f && max_angle<20);
    }
}

/* 外部モデルから2 msごとにIMU・CAN帰還を受け、実制御の目標角と電流指令を返す。
 * 初回は停止パケットを渡す。以後は指令更新周期だけ64バイトを16進で付加する。 */
static int plant_loop(int argc, char **argv)
{
    if (argc!=6) { return 2; }
    for (unsigned i=0; i<4; ++i) {
        long limit = strtol(argv[i+2],NULL,10);
        if (limit<1571 || limit>31415) { return 2; }
        /* Mainが50度の余白を引いた後で指定の指令範囲に一致させる。 */
        plant_edge[i] = 50001 + (int32_t)ceil(limit/0.01745329252);
    }
    wide_range = plant_enabled = true;
    assert(app_init());
    mock_gpio_low = 0;
    manual_warmup();
    char line[384];
    bool armed = false;
    while (fgets(line, sizeof line, stdin)) {
        char *next;
        mock_battery_voltage = strtof(line,&next);
        if (next==line || !(mock_battery_voltage>0 && mock_battery_voltage<60)) { return 2; }
        for (int i=0; i<9; ++i) {
            char *start = next;
            long value = strtol(start,&next,10);
            if (start==next || value<-32767 || value>32767) { return 2; }
            if (!i) { mock_gyro_z = (int16_t)value; }
            else if (i<=4) { mock_angle[i-1] = (int16_t)value; }
            else { plant_rpm[i-5] = (int16_t)value; }
        }
        if (*next==' ') {
            ++next;
            if (strspn(next,"0123456789abcdefABCDEF") != 128) { return 2; }
            uint8_t data[CM4_UART_COMMAND_SIZE] = {0};
            for (unsigned i=0; i<64; ++i) {
                char pair[3] = {next[2*i],next[2*i+1],0};
                data[i] = (uint8_t)strtol(pair,NULL,16);
            }
            if (!armed && !(data[22]&8)) { return 2; }
            cm4_checksum(data);
            cm4_inject(data,sizeof data);
        } else if (!armed || (*next!='\n' && *next!='\r')) { return 2; }
        can_sent_count[0] = can_sent_count[1] = 0;
        unsigned tx_before = cm4_tx_count;
        motor_ticks(armed ? 2 : 20,4095,true,3);
        if (armed && app_motor_j13_state()!=J13_ACTIVE) {
            fprintf(stderr,"J13 state=%d reason=%s\n",app_motor_j13_state(),app_motor_manual_reason());
            return 4;
        }
        armed = true;
        motor_debug_status_t s = app_motor_debug_snapshot(mock_tick);
        printf("%.6f %.6f",s.vx,s.vy);
        for (unsigned i=0; i<4; ++i) {
            printf(" %d %d %d",s.axes[i].steer_target_mrad,s.axes[i].drive_command_ma,s.axes[i].drive_target_rpm);
        }
        if (cm4_tx_count!=tx_before) {
            /* Mainの帰還と軸範囲を、診断を含む実際の送信順に渡す。 */
            putchar('|');
            for (unsigned i=0; i<CM4_UART_FEEDBACK_SIZE+CM4_UART_STATUS_SIZE+
                    CM4_UART_DIAG_SIZE+CM4_UART_RANGE_SIZE; ++i) { printf("%02x",cm4_tx[i]); }
        }
        puts("");
        fflush(stdout);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc>1 && strcmp(argv[1],"plant")==0) { return plant_loop(argc,argv); }
    if (argc>1 && strcmp(argv[1],"arc-replay")==0) {
        test_arc(true,1,argc>2?atoi(argv[2]):5,argc>3?atoi(argv[3]):255);
        return 0;
    }
    if (argc>2 && strcmp(argv[1],"arc")==0) { test_arc(false,atoi(argv[2]),5,153); puts("PASS: arc"); return 0; }
    void test_peripherals(void);
    if (argc>1 && strcmp(argv[1],"peripherals")==0) { test_peripherals(); return 0; }
    if (argc>1 && strcmp(argv[1],"alarm")==0) { test_alarm(); puts("PASS: buzzer patterns and priority"); return 0; }
    if (argc>1 && strcmp(argv[1],"led")==0) { test_led(); puts("PASS: LED"); return 0; }
    if (argc>1 && strcmp(argv[1],"app")==0) { test_app_periodic(); puts("PASS: 500 Hz ISR and 10 Hz main logging"); return 0; }
    if (argc>1 && strcmp(argv[1],"motor")==0) { test_motor_debug(); puts("PASS: Atlas/C610 motor debug, bus routing and stops"); return 0; }
    if (argc>1 && strcmp(argv[1],"boot-arbitration")==0) { test_reset_arbitration(); puts("PASS: RESET arbitration"); return 0; }
    if (argc>1 && strcmp(argv[1],"boot-reply")==0) { test_startup_reply(false); puts("PASS: RESET reply retry"); return 0; }
    if (argc>1 && strcmp(argv[1],"boot-fault")==0) { test_startup_reply(true); puts("PASS: post-reset fault"); return 0; }
    if (argc>1 && strcmp(argv[1],"boot")==0) { test_startup_reset_failure(); puts("PASS: startup reset timeout, offset fallback and interlock"); return 0; }
    if (argc>1 && strcmp(argv[1],"update")==0) { test_steer_update(); puts("PASS: steering temperatures and RTT-to-CAN firmware update"); return 0; }
    if (argc>1 && strcmp(argv[1],"power")==0) { test_power_supply(); puts("PASS: power keepalive, HV standby and shutdown"); return 0; }
    if (argc>1 && strcmp(argv[1],"pad-ball")==0) { test_pad_ball(argc>2); puts("PASS: pad ball"); return 0; }
    if (argc>1 && strcmp(argv[1],"power-bench")==0) { test_power_bench(); puts("PASS: power limits, mouse and kicker mode interlock"); return 0; }
    if (argc>1 && strcmp(argv[1],"oled-groups")==0) { test_oled_groups(); puts("PASS: OLED 29 pages"); return 0; }
    if (argc>1 && strcmp(argv[1],"upper-oled")==0) { test_upper_oled(); puts("PASS: SW7, RTT priority, firmware IDs and OLED pages"); return 0; }
    if (argc>1 && strcmp(argv[1],"link-diag")==0) { test_link_diagnostics(); puts("PASS: J13 link diagnostics"); return 0; }
    if (argc>1 && strcmp(argv[1],"disconnect")==0) { test_disconnect(false); puts("PASS: J13 reset"); return 0; }
    if (argc>1 && strcmp(argv[1],"link-restart")==0) { test_link_restart(false,0x18); puts("PASS: J13 Main-only restart"); return 0; }
    if (argc>1 && strcmp(argv[1],"link-fault")==0) { test_link_restart(true,0x18); puts("PASS: J13 restart with steering fault"); return 0; }
    if (argc>1 && strcmp(argv[1],"link-missing")==0) { test_link_restart(false,-1); puts("PASS: J13 restart without power flags"); return 0; }
    if (argc>1 && strcmp(argv[1],"link-charge")==0) { test_link_restart(false,0x1c); puts("PASS: J13 restart stops charging"); return 0; }
    if (argc>1 && strcmp(argv[1],"overcurrent")==0) { test_disconnect(true); puts("PASS: overcurrent latch"); return 0; }
    if (argc>1 && strcmp(argv[1],"hot-drive")==0) { test_hot_drive_stop(); puts("PASS: heat stops running wheels"); return 0; }
    if (argc>1 && strcmp(argv[1],"heat")==0) { test_motor_heat(); puts("PASS: motor heat latch"); return 0; }
    if (argc>1 && strcmp(argv[1],"diagnostics")==0) { test_diagnostics(); puts("PASS: control diagnostics"); return 0; }
    if (argc>1 && strcmp(argv[1],"cm4-uart")==0) { test_yaw(); test_cm4_uart(); puts("PASS: J15 SPI commands and feedback, J13 maintenance isolation"); return 0; }
    if (argc>1 && strcmp(argv[1],"rtt-buttons")==0) { test_rtt_buttons(); puts("PASS: RTT button mode, release, lease and physical takeover"); return 0; }
    if (argc>1 && strcmp(argv[1],"gyro-hold")==0) { test_gyro_hold(); puts("PASS: IMU heading hold, wheel slip and gyro loss"); return 0; }
    if (argc>1 && strcmp(argv[1],"rtt-manual")==0) { test_rtt_manual(); puts("PASS: RTT manual drive, steering, lease and mode interlocks"); return 0; }
    if (argc>1 && strcmp(argv[1],"rtt-manual-voltage")==0) { test_rtt_manual_voltage(); puts("PASS: RTT manual motoring limit uses the battery voltage"); return 0; }
    if (argc>1 && strcmp(argv[1],"rtt-manual-braking")==0) { test_rtt_manual_braking(); puts("PASS: RTT manual braking and acceleration limits"); return 0; }
    if (argc>1 && strcmp(argv[1],"rtt-manual-slow")==0) { test_rtt_manual_slow_feedback(); puts("PASS: slow calibration telemetry and fast-angle disconnect"); return 0; }
    if (argc>1 && strcmp(argv[1],"idle-angle")==0) { test_idle_angle(); puts("PASS: idle angle"); return 0; }
    if (argc>2 && strcmp(argv[1],"corner")==0) { test_corner((unsigned)atof(argv[2]),argc>3); puts("PASS: A1 corner"); return 0; }
    if (argc>2 && strcmp(argv[1],"allocation")==0) { test_allocation(argv[2][0]); puts("PASS: allocation"); return 0; }
    if (argc>2 && strcmp(argv[1],"field-yaw")==0) { test_field_yaw(argv[2][0]=='5', argc>3); puts("PASS: field yaw"); return 0; }
    if (argc>2 && strcmp(argv[1],"uart-polar")==0) { test_network_polar((unsigned int)(argv[2][0]-'0'), argc>3); puts("PASS: UART polar drive"); return 0; }
    if (argc>1 && strcmp(argv[1],"uart-cal")==0) { test_network_calibration(); puts("PASS: UART calibration"); return 0; }
    if (argc>1 && strcmp(argv[1],"rtt-upper-cal")==0) { test_rtt_upper_calibration(); puts("PASS: RTT calibration and keepalive in SW7 0-2"); return 0; }
    if (argc>1 && strcmp(argv[1],"power-fw")==0) { test_power_firmware(); puts("PASS: power firmware update, recovery after lost block ACK and boot verification"); return 0; }
    test_can(); test_uart(); test_adc_switch(); test_buzzer(); test_power();
    test_control_timer();
    assert(mock_primask==0); puts("PASS: CAN/UART/ADC/SW/PWM/power driver tests"); return 0;
}

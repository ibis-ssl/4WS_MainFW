/* 実ソースを接続し、識別失敗・転送失敗・時刻周回・SH1106のページ指定を検証する。 */
#include "stm32g4xx_hal.h"
#include "Device/imu.h"
#include "Device/oled.h"
#include "Device/orion_can.h"
#include "Board/board_imu_spi.h"
#include "Board/board_oled_i2c.h"
#include "Board/board_gpio.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
SPI_HandleTypeDef hspi1;
I2C_HandleTypeDef hi2c1;
static uint8_t registers[128], display_address, selected_page, selected_column;
static void queue_imu_sample(void);
bool mock_gyro_stream;
int16_t mock_gyro_z;
void mock_gyro_enable(void)
{
    registers[0x75] = 0x12;
    mock_gyro_stream = true;
}
static uint8_t imu_fifo[BOARD_IMU_SPI_MAX_READ + 14];
static unsigned int imu_fifo_bytes;
static uint8_t display_ram[8][132];
static bool spi_fail, i2c_fail, corrupt_config, cs_high = true;
static unsigned int spi_writes, i2c_calls;
bool mock_led[BOARD_GPIO_LED_COUNT];
bool board_gpio_write_led_level(board_gpio_led_t led, bool high)
{ assert((unsigned int)led < BOARD_GPIO_LED_COUNT); mock_led[led] = high; return true; }
uint32_t mock_gpio_low;
/* App試験では入力ごとに閉成を指定する。 */
bool board_gpio_read_input(board_gpio_input_t input, bool *high)
{
    assert((unsigned int)input < BOARD_GPIO_INPUT_COUNT && high != NULL);
    *high = (mock_gpio_low & (1UL << input)) == 0;
    return true;
}
HAL_StatusTypeDef HAL_I2C_Init(I2C_HandleTypeDef *h)
{ assert(h == &hi2c1 && h->Init.Timing == 0x60400D28U); return HAL_OK; }
HAL_StatusTypeDef HAL_I2CEx_ConfigAnalogFilter(I2C_HandleTypeDef *h, uint32_t value)
{ assert(h == &hi2c1 && value == I2C_ANALOGFILTER_ENABLE); return HAL_OK; }
HAL_StatusTypeDef HAL_I2CEx_ConfigDigitalFilter(I2C_HandleTypeDef *h, uint32_t value)
{ assert(h == &hi2c1 && value == 0U); return HAL_OK; }
void HAL_GPIO_Init(void *port, GPIO_InitTypeDef *pins)
{
    if (port == GPIOA && pins->Pin == GPIO_PIN_8) {
        assert(pins->Pull == GPIO_PULLDOWN && pins->Mode == GPIO_MODE_AF_PP && pins->Alternate == GPIO_AF6_TIM1);
        return;
    }
    assert(((port == GPIOB && pins->Pin == GPIO_PIN_7) || (port == GPIOA && pins->Pin == GPIO_PIN_15)) && pins->Pull == GPIO_PULLUP &&
    pins->Mode == GPIO_MODE_AF_OD && pins->Alternate == GPIO_AF4_I2C1); }
HAL_StatusTypeDef HAL_SPI_Init(SPI_HandleTypeDef *h)
{ assert(h == &hspi1 && h->Init.BaudRatePrescaler == 32U); return HAL_OK; }
void HAL_GPIO_WritePin(void *port, uint16_t pin, uint32_t value)
{ assert(port == (void *)1 && pin == 16U); cs_high = value != 0; }
HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *h, uint8_t *tx, uint8_t *rx, uint16_t n, uint32_t timeout)
{
    assert(h == &hspi1 && !cs_high && timeout == 2U && n <= BOARD_IMU_SPI_MAX_READ + 1U);
    if (spi_fail) { return HAL_ERROR; }
    memset(rx, 0, n);
    uint8_t reg = tx[0] & 0x7FU;
    if (tx[0] & 0x80U) {
        if (reg == 0x72U) {
            assert(n == 3U);
            if (mock_gyro_stream) {
                registers[0x47] = (uint16_t)mock_gyro_z >> 8;
                registers[0x48] = (uint8_t)mock_gyro_z;
                queue_imu_sample();
            }
            rx[1] = (uint8_t)(imu_fifo_bytes >> 8U); rx[2] = (uint8_t)imu_fifo_bytes;
        } else if (reg == 0x74U) {
            unsigned int bytes = n - 1U;
            assert(bytes <= imu_fifo_bytes);
            memcpy(rx + 1, imu_fifo, bytes);
            imu_fifo_bytes -= bytes;
            memmove(imu_fifo, imu_fifo + bytes, imu_fifo_bytes);
        } else { memcpy(rx + 1, registers + reg, n - 1U); }
        if (reg == 0x3AU) { registers[reg] = 0; }
    } else {
        assert(n == 2U); spi_writes++;
        if (reg == 0x6BU && tx[1] == 0x80U) {
            uint8_t who = registers[0x75]; memset(registers, 0, sizeof(registers)); registers[0x75] = who;
            imu_fifo_bytes = 0;
        } else { registers[reg] = corrupt_config && reg == 0x1BU ? 0 : tx[1]; }
    }
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_IsDeviceReady(I2C_HandleTypeDef *h, uint16_t addr, uint32_t tries, uint32_t timeout)
{
    assert(h == &hi2c1 && tries == 1U && timeout == 3U);
    return display_address && addr == (uint16_t)(display_address << 1U) ? HAL_OK : HAL_ERROR;
}
HAL_StatusTypeDef HAL_I2C_Master_Transmit(I2C_HandleTypeDef *h, uint16_t addr, uint8_t *p, uint16_t n, uint32_t timeout)
{
    assert(h == &hi2c1 && addr == (uint16_t)(display_address << 1U) && n <= 33U && timeout == 25U);
    i2c_calls++;
    if (i2c_fail) { return HAL_ERROR; }
    if (p[0] == 0x40U) {
        assert(selected_page < 8U && selected_column + n - 1U <= 132U);
        memcpy(display_ram[selected_page] + selected_column, p + 1, n - 1U); selected_column += (uint8_t)(n - 1U);
    } else {
        assert(p[0] == 0);
        if (n == 4U && p[1] >= 0xB0U && p[1] <= 0xB7U) {
            selected_page = p[1] - 0xB0U; assert(p[2] == 2U && p[3] == 0x10U); selected_column = 2U;
        }
    }
    return HAL_OK;
}
static void put_float(uint8_t *p, float f)
{
    uint32_t bits; memcpy(&bits, &f, 4);
    for (unsigned int i=0; i<4U; ++i) { p[i] = (uint8_t)(bits >> (8U*i)); }
}
static void test_orion(void)
{
    uint8_t data[8] = {0}; orion_value_t value;
    const uint16_t ids[] = {0,1,0x200,0x204,0x210,0x216,0x220,0x223,0x224,0x230,0x234,0x240,0x241,0x500,0x503};
    for (unsigned int i=0; i<sizeof(ids)/sizeof(ids[0]); ++i) {
        assert(orion_telemetry_decode(ids[i], data, 8, &value));
        assert(!orion_telemetry_decode(ids[i], data, 7, &value));
    }
    assert(!orion_telemetry_decode(0x205, data, 8, &value));
    put_float(data, -2.5f); put_float(data+4, 1.25f);
    assert(orion_telemetry_decode(0x200, data, 8, &value));
    assert(value.value[0] == -2.5f && value.value[1] == 1.25f);
    assert(!orion_telemetry_decode(0x210, data, 8, &value));
    put_float(data, NAN); assert(!orion_telemetry_decode(0x200, data, 8, &value));
    put_float(data, INFINITY); assert(!orion_telemetry_decode(0x230, data, 8, &value));
    uint8_t mouse[8] = {0,0x80,0xFF,0x7F,0x34,0x12,0,0};
    assert(orion_telemetry_decode(0x241, mouse, 8, &value));
    assert(value.integer[0] == -32768 && value.integer[1] == 32767 && value.integer[2] == 0x1234);
    board_can_frame_t frame = {.id=0x200,.length=8,.received_ms=UINT32_MAX-50U};
    put_float(frame.data, 2.0f); put_float(frame.data+4, -1.0f);
    assert(orion_can_accept(BOARD_CAN_1, &frame));
    orion_can_sample_t sample;
    assert(orion_can_read(BOARD_CAN_1,0x200,49,100,&sample) && sample.received && sample.count == 1);
    assert(!orion_can_read(BOARD_CAN_1,0x200,50,100,&sample) && sample.received);
    assert(!orion_can_read(BOARD_CAN_2,0x200,49,100,&sample) && !sample.received);
    frame.length=4; assert(!orion_can_accept(BOARD_CAN_1,&frame));
}
static void queue_imu_sample(void)
{
    assert(imu_fifo_bytes + 14U <= sizeof(imu_fifo));
    memcpy(imu_fifo + imu_fifo_bytes, registers + 0x3B, 14U);
    imu_fifo_bytes += 14U;
}

static unsigned int imu_delivered;
static uint32_t imu_delivered_ms;

static void assert_imu_sample(const imu_status_t *sample)
{
    if (imu_delivered != 0U) { assert(sample->sampled_ms - imu_delivered_ms == 2U); }
    imu_delivered++;
    imu_delivered_ms = sample->sampled_ms;
}

static void test_imu(void)
{
    imu_status_t s;
    mock_tick = UINT32_MAX-50U; imu_init(); imu_process(NULL);
    assert(spi_writes == 0); imu_get_status(&s); assert(!s.ready && s.errors == 1);
    registers[0x75] = 0x12;
    mock_tick += 1000U; imu_process(NULL); assert(cs_high);
    mock_tick += 100U; imu_process(NULL);
    assert(registers[0x19] == 1 && registers[0x1B] == 0x10);
    mock_tick += 100U;
    registers[0x3B] = 0x40; registers[0x3D] = 0x80; registers[0x43] = 0x40;
    queue_imu_sample();
    imu_process(NULL); assert(imu_get_status(&s) && s.ready && s.samples == 1);
    assert(registers[0x23] == 0x18 && registers[0x6A] == 0x40);
    assert(fabsf(s.accel_mps2[0]-9.80665f)<0.00001f && s.raw_accel[1] == -32768);
    assert(s.gyro_dps[0] == 500.0f && s.temperature_c == 25.0f);
    mock_tick += 2U; imu_process(NULL); imu_get_status(&s); assert(s.samples == 1);
    for (unsigned int i = 0; i < 9U; ++i) { queue_imu_sample(); }
    mock_tick += 18U; imu_process(assert_imu_sample);
    assert(imu_delivered == 8U && imu_fifo_bytes == 14U);
    queue_imu_sample();
    mock_tick += 2U; imu_process(assert_imu_sample);
    assert(imu_delivered == 10U && imu_fifo_bytes == 0U);
    mock_tick += 101U; assert(!imu_get_status(&s));
    spi_fail = true; imu_process(NULL); imu_get_status(&s); assert(!s.ready && !s.valid && cs_high);
    spi_fail = false;
    mock_tick += 1000U; imu_process(NULL);
    corrupt_config = true; mock_tick += 100U; imu_process(NULL);
    imu_get_status(&s); assert(!s.ready && !s.valid);
    corrupt_config = false;
    mock_tick += 1000U; imu_process(NULL); mock_tick += 100U; imu_process(NULL);
    mock_tick += 100U; queue_imu_sample(); imu_process(NULL); assert(imu_get_status(&s));
    mock_tick += 1001U; imu_process(NULL); imu_get_status(&s); assert(!s.ready && !s.valid);
    uint8_t byte; mock_ipsr=1; assert(!board_imu_spi_read(0x75,&byte,1)); mock_ipsr=0;
}
static void imu_gyro_sample(int16_t z, uint32_t interval_ms)
{
    mock_tick += interval_ms;
    registers[0x47] = (uint8_t)((uint16_t)z >> 8U);
    registers[0x48] = (uint8_t)z;
    queue_imu_sample();
    imu_process(NULL);
}
static void test_imu_startup_calibration(void)
{
    imu_status_t s;
    imu_init(); imu_process(NULL);
    mock_tick += 100U; imu_process(NULL);
    imu_gyro_sample(-32, 100U);
    assert(imu_get_status(&s) && s.gyro_z_calibration_samples == 1U);
    mock_tick += 2U; imu_process(NULL);
    assert(imu_get_status(&s) && s.gyro_z_calibration_samples == 1U);
    imu_gyro_sample(-32, 101U);
    assert(imu_get_status(&s) && s.gyro_z_calibration_samples == 1U);
    imu_gyro_sample(100, 2U);
    assert(imu_get_status(&s) && s.gyro_z_calibration_samples == 0U);
    imu_gyro_sample(-500, 2U);
    assert(imu_get_status(&s) && s.gyro_z_calibration_samples == 0U);
    for (unsigned int i = 0; i < 999U; ++i) { imu_gyro_sample(i % 2U ? -31 : -33, 2U); }
    assert(imu_get_status(&s) && s.gyro_z_calibration_samples == 999U && !s.gyro_z_calibrated);
    imu_gyro_sample(-31, 2U);
    assert(imu_get_status(&s) && s.gyro_z_calibrated && s.gyro_z_calibration_samples == 1000U);
    assert(s.gyro_z_bias_dps == -32 * (1000.0f / 32768.0f));
    imu_gyro_sample(500, 2U);
    assert(imu_get_status(&s) && s.raw_gyro[2] == 500 && s.gyro_z_calibrated);
    assert(s.gyro_z_corrected_dps == 532 * (1000.0f / 32768.0f));
    spi_fail = true; mock_tick += 2U; imu_process(NULL);
    assert(!imu_get_status(&s) && !s.gyro_z_calibrated && s.gyro_z_calibration_samples == 0U);
    spi_fail = false;
}
static void test_oled(void)
{
    assert(!oled_init()); display_address=0x3D; assert(oled_init());
    assert(oled_begin()); assert(oled_text(0,0,"4WS")); assert(oled_text(7,20,"XYZ"));
    assert(!oled_text(8,0,"X")); assert(oled_commit()); assert(!oled_begin());
    unsigned int before = i2c_calls;
    for (unsigned int i=0; i<137U; ++i) { unsigned int n=i2c_calls; oled_process(); assert(i2c_calls == n+1U); }
    oled_status_t s; oled_get_status(&s); assert(s.frames==1 && !s.busy && s.address==0x3D && i2c_calls==before+137U);
    assert(display_ram[0][2] != 0 && display_ram[0][0]==0 && display_ram[7][131]==0);
    assert(oled_begin() && oled_commit()); i2c_fail=true; oled_process(); oled_get_status(&s);
    assert(!s.ready && !s.busy && s.errors==2); i2c_fail=false;
    display_address=0x3C; assert(oled_init());
    mock_ipsr=1; uint8_t byte=0; assert(!board_oled_i2c_write(0x3C,false,&byte,1)); mock_ipsr=0;
}

void mock_oled_enable(void) { display_address = 0x3C; }

void assert_oled_row(unsigned int index, const char *expected)
{
    uint8_t actual[126];
    oled_status_t status;
    oled_get_status(&status);
    while (status.busy) { oled_process(); oled_get_status(&status); }
    memcpy(actual, display_ram[index] + 2, sizeof(actual));
    assert(strlen(expected) <= 21U);
    assert(oled_begin() && oled_text((uint8_t)index, 0, expected) && oled_commit());
    do { oled_process(); oled_get_status(&status); } while (status.busy);
    if (memcmp(actual, display_ram[index] + 2, sizeof(actual)) != 0) { fprintf(stderr, "OLED%u expected %s\n", index, expected); }
    assert(memcmp(actual, display_ram[index] + 2, sizeof(actual)) == 0);
}
void test_peripherals(void)
{
    test_orion(); test_imu(); test_imu_startup_calibration(); test_oled();
    puts("PASS: Orion telemetry, ICM-20602, SH1106 failure/boundary tests");
}

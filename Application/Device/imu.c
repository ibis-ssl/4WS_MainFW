/* ICM-20602を識別してから設定する。待機は時刻で管理し、再試行は1秒間隔。 */
#include "Device/imu.h"
#include "Board/board_imu_spi.h"
#include "Board/board_time.h"
#include <stddef.h>
#include <string.h>
enum { SAMPLE_FRESH_MS = 100, GYRO_CAL_SAMPLES = 1000, GYRO_CAL_ABS = 328, GYRO_CAL_SPAN = 66,
       SAMPLE_PERIOD_MS = 2, FIFO_SAMPLE_BYTES = 14, FIFO_CAPACITY_BYTES = 1008 };
static const float gyro_dps_per_count = 1000.0f / 32768.0f;
static imu_status_t status;
static uint32_t phase_ms, poll_ms;
static unsigned int phase;
static int32_t gyro_z_sum;
static int16_t gyro_z_min, gyro_z_max;
static int16_t signed_be(const uint8_t *p)
{
    uint16_t v = (uint16_t)((uint16_t)p[0] << 8U) | p[1];
    return (int16_t)(v <= 32767U ? (int32_t)v : (int32_t)v - 65536);
}
void imu_init(void)
{
    memset(&status, 0, sizeof(status));
    phase = 0; phase_ms = board_millis() - 1000U;
}
static void fail(uint32_t now)
{
    status.errors++; status.ready = false; status.valid = false;
    status.gyro_z_calibrated = false; status.gyro_z_calibration_samples = 0;
    status.gyro_z_bias_dps = 0.0f; status.gyro_z_corrected_dps = 0.0f;
    phase = 0; phase_ms = now;
}
static void calibrate_gyro_z(uint32_t now)
{
    if (status.gyro_z_calibrated) { return; }

    /* 静止時のZ軸の平均を使う。取得中断や回転をまたいで平均しない。 */
    int16_t z = status.raw_gyro[2];
    if (z < -GYRO_CAL_ABS || z > GYRO_CAL_ABS) {
        status.gyro_z_calibration_samples = 0;
        return;
    }
    if (status.gyro_z_calibration_samples == 0U || now - status.sampled_ms > SAMPLE_FRESH_MS) {
        gyro_z_min = gyro_z_max = z;
        gyro_z_sum = 0;
        status.gyro_z_calibration_samples = 0;
    }
    if (z < gyro_z_min) { gyro_z_min = z; }
    if (z > gyro_z_max) { gyro_z_max = z; }
    if (gyro_z_max - gyro_z_min > GYRO_CAL_SPAN) {
        status.gyro_z_calibration_samples = 0;
        return;
    }
    gyro_z_sum += z;
    if (++status.gyro_z_calibration_samples == GYRO_CAL_SAMPLES) {
        status.gyro_z_bias_dps = gyro_z_sum * (gyro_dps_per_count / GYRO_CAL_SAMPLES);
        status.gyro_z_calibrated = true;
    }
}
static void accept_sample(const uint8_t raw[FIFO_SAMPLE_BYTES], uint32_t sampled_ms)
{
    for (unsigned int i = 0; i < 3U; ++i) {
        status.raw_accel[i] = signed_be(raw + 2U*i);
        status.raw_gyro[i] = signed_be(raw + 8U + 2U*i);
        status.accel_mps2[i] = status.raw_accel[i] * (9.80665f / 16384.0f);
        status.gyro_dps[i] = status.raw_gyro[i] * gyro_dps_per_count;
    }
    status.raw_temperature = signed_be(raw + 6);
    status.temperature_c = status.raw_temperature / 326.8f + 25.0f;
    calibrate_gyro_z(sampled_ms);
    if (status.gyro_z_calibrated) { status.gyro_z_corrected_dps = status.gyro_dps[2] - status.gyro_z_bias_dps; }
    status.sampled_ms = sampled_ms; status.samples++; status.valid = true;
}

void imu_process(void (*on_sample)(const imu_status_t *))
{
    uint32_t now = board_millis();
    if (phase == 0U) {
        if ((uint32_t)(now - phase_ms) < 1000U) { return; }
        if (!board_imu_spi_init() || !board_imu_spi_read(0x75, &status.who_am_i, 1U) ||
            status.who_am_i != 0x12U || !board_imu_spi_write(0x6B, 0x80)) { fail(now); return; }
        phase = 1; phase_ms = now; return;
    }
    if (phase == 1U) {
        if ((uint32_t)(now - phase_ms) < 100U) { return; }
        /* PLLクロック、全軸有効、500 Hz、旧Orionと同じ±2 g・±1000 dps。 */
        const uint8_t settings[][2] = {{0x6B,0x01},{0x6C,0x00},{0x70,0x40},
            {0x19,0x01},{0x1A,0x41},{0x1B,0x10},{0x1C,0x00},{0x1D,0x01},{0x38,0x10},{0x23,0x18}};
        for (unsigned int i = 0; i < sizeof(settings)/sizeof(settings[0]); ++i) {
            if (!board_imu_spi_write(settings[i][0], settings[i][1])) { fail(now); return; }
        }
        /* 書込みACKを持たないSPIなので、設定読戻しも確認する。 */
        for (unsigned int i = 0; i < sizeof(settings)/sizeof(settings[0]); ++i) {
            uint8_t value;
            if (!board_imu_spi_read(settings[i][0], &value, 1U) || value != settings[i][1]) { fail(now); return; }
        }
        phase = 2; phase_ms = now; return;
    }
    if (phase == 2U) {
        if ((uint32_t)(now - phase_ms) < 100U) { return; }
        if (!board_imu_spi_write(0x6A, 0x40)) { fail(now); return; }
        status.ready = true; phase = 3; phase_ms = now; poll_ms = now - SAMPLE_PERIOD_MS;
    }
    if ((uint32_t)(now - poll_ms) < SAMPLE_PERIOD_MS) { return; }
    poll_ms = now;
    uint8_t flags, count[2];
    if (!board_imu_spi_read(0x3A, &flags, 1U) || !board_imu_spi_read(0x72, count, sizeof(count))) { fail(now); return; }
    unsigned int bytes = ((unsigned int)count[0] << 8U) | count[1];
    if ((flags & 0x10U) || bytes > FIFO_CAPACITY_BYTES) { fail(now); return; }
    unsigned int samples = bytes / FIFO_SAMPLE_BYTES;
    if (samples == 0U) {
        uint32_t age = now - (status.valid ? status.sampled_ms : phase_ms);
        if (age > 1000U) { fail(now); }
        else if (!status.gyro_z_calibrated && age > SAMPLE_FRESH_MS) { status.gyro_z_calibration_samples = 0; }
        return;
    }
    /* 1回のSPI転送量を制限し、溢れそうな場合もCAN処理へ戻る。 */
    uint8_t raw[BOARD_IMU_SPI_MAX_READ];
    unsigned int batch = sizeof(raw) / FIFO_SAMPLE_BYTES;
    if (batch > samples) { batch = samples; }
    if (!board_imu_spi_read(0x74, raw, batch * FIFO_SAMPLE_BYTES)) { fail(now); return; }
    for (unsigned int i = 0; i < batch; ++i) {
        uint32_t sampled_ms = now - (samples - 1U - i) * SAMPLE_PERIOD_MS;
        accept_sample(raw + i * FIFO_SAMPLE_BYTES, sampled_ms);
        if (on_sample != NULL) { on_sample(&status); }
    }
}
bool imu_get_status(imu_status_t *out)
{
    if (out == NULL) { return false; }
    *out = status;
    out->valid = status.valid && (uint32_t)(board_millis() - status.sampled_ms) <= SAMPLE_FRESH_MS;
    return out->valid;
}

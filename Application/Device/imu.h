/* センサー座標系の計測値と、起動時のジャイロZ軸校正結果を公開する。 */
#ifndef IMU_H
#define IMU_H
#include <stdbool.h>
#include <stdint.h>
typedef struct {
    bool ready, valid;
    uint8_t who_am_i;
    uint32_t samples, errors, sampled_ms;
    int16_t raw_accel[3], raw_gyro[3], raw_temperature;
    float accel_mps2[3], gyro_dps[3], temperature_c;
    bool gyro_z_calibrated;
    uint16_t gyro_z_calibration_samples;
    float gyro_z_bias_dps, gyro_z_corrected_dps;
} imu_status_t;
void imu_init(void);
void imu_process(void (*on_sample)(const imu_status_t *));
bool imu_get_status(imu_status_t *out);
#endif

/* 校正済みジャイロの積分値とVision補正後の方位を別々に管理する。main専用。 */
#ifndef APP_YAW_H
#define APP_YAW_H
#include "Device/imu.h"

typedef struct {
    float angle_rad, rate_rad_s;
    uint32_t epoch;
} yaw_gyro_t;

bool app_yaw_gyro(uint32_t now, yaw_gyro_t *out);
float app_yaw_heading_rate(float target_rad, float measured_rad, float rate_rad_s, float limit_rad_s);
void app_yaw_init(void);
void app_yaw_sample(const imu_status_t *imu, uint32_t now);
bool app_yaw_field_ready(uint32_t now);
float app_yaw_deg(uint32_t now);
float app_yaw_mouse_rad(uint32_t received_ms);
#endif

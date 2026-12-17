/* 校正済みIMUのFIFO各点から、Visionで補正した機体方位を求める。main専用。 */
#ifndef APP_YAW_H
#define APP_YAW_H
#include "Device/imu.h"

void app_yaw_init(void);
void app_yaw_sample(const imu_status_t *imu, uint32_t now);
float app_yaw_deg(uint32_t now);
#endif

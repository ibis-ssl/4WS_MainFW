#ifndef APP_UPPER_INPUT_H
#define APP_UPPER_INPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { UPPER_NONE, UPPER_CM4, UPPER_RTT } upper_source_t;
enum { UPPER_SOURCE_TIMEOUT_MS = 250, UPPER_PACKET_SIZE = 64, UPPER_RTT_MANUAL = 6,
       UPPER_MANUAL_DEFAULT_MM_S = 100, UPPER_MANUAL_MIN_MM_S = 10, UPPER_MANUAL_MAX_MM_S = 5000,
       UPPER_MANUAL_DEFAULT_MM_S2 = 5000, UPPER_MANUAL_MIN_MM_S2 = 100, UPPER_MANUAL_MAX_MM_S2 = 20000 };
typedef struct {
    uint32_t accepted, rejected, age_ms;
    unsigned int hz;
} upper_link_t;
typedef struct {
    upper_source_t source;
    upper_link_t cm4, rtt;
    uint8_t mode, drive, steer, kick, dribble;
    uint8_t agility, yaw_priority, strategy, lead_ms, unwind;
    uint16_t reverse_mm_s;
    bool stop, vision, steer_init, pad_polar, field_yaw, pad_charge, chip;
    int32_t manual_omega_limit_mrad_s;
    int32_t vision_x_mm, vision_y_mm, vision_yaw_raw;
    uint16_t vision_age_ms, latency_ms;
    int32_t speed_mm_s, direction_mrad, heading_mrad;
    int32_t wheel_mm_s[4], steer_mrad[4];
    int32_t manual_vx_mm_s, manual_vy_mm_s, manual_omega_mrad_s;
    uint16_t manual_limit_mm_s, manual_accel_mm_s2;
    bool manual_world, manual_heading, manual_no_ff;
} upper_input_t;

void app_upper_input_init(void);
/* CM4の物理転送とRTTは、復元した同じ64 byteをmainから渡す。 */
bool app_upper_input_accept(upper_source_t source, const uint8_t *data, size_t size, uint32_t now);
upper_input_t app_upper_input_read(uint32_t now);

#endif

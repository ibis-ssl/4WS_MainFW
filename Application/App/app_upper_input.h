#ifndef APP_UPPER_INPUT_H
#define APP_UPPER_INPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { UPPER_NONE, UPPER_CM4, UPPER_RTT } upper_source_t;
enum { UPPER_PACKET_SIZE = 64 };
typedef struct {
    uint32_t accepted, rejected, age_ms;
    unsigned int hz;
} upper_link_t;
typedef struct {
    upper_source_t source;
    upper_link_t cm4, rtt;
    uint8_t mode, drive, steer, kick, dribble;
    bool stop, vision;
    int32_t vision_x_mm, vision_y_mm, vision_yaw_raw;
    uint16_t vision_age_ms, latency_ms;
    int32_t speed_mm_s, heading_mrad;
    int32_t wheel_mm_s[4], steer_mrad[4];
} upper_input_t;

void app_upper_input_init(void);
/* CM4の物理転送とRTTは、復元した同じ64 byteをmainから渡す。 */
bool app_upper_input_accept(upper_source_t source, const uint8_t *data, size_t size, uint32_t now);
upper_input_t app_upper_input_read(uint32_t now);

#endif

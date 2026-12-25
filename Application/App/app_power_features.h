#ifndef APP_POWER_FEATURES_H
#define APP_POWER_FEATURES_H
#include "Board/board_can.h"
#include "Device/user_switch.h"

typedef struct {
    bool seen;
    uint32_t received_ms;
    uint32_t samples;
    int16_t dx, dy;
    uint16_t quality;
    int64_t x_counts, y_counts;
    float x_mm, y_mm;
    float floor[2], odom[2], step[2];
    bool odom_valid;
} app_mouse_status_t;
typedef struct {
    bool armed, ready, reset_sent, ball_fresh, ball_present;
    uint8_t dribbler_duty_percent;
    const char *block;
} app_power_test_status_t;

void app_power_features_start(uint32_t now);
bool app_power_features_accept(board_can_bus_t bus, const board_can_frame_t *frame);
void app_power_features_process(uint32_t now, bool update_locked, uint8_t selected, user_switch_t pressed, bool remote_button);
void app_power_features_publish_fault(void);
bool app_power_features_bench_idle(void);
bool app_power_features_mouse(uint32_t now, app_mouse_status_t *out);
bool app_power_features_dribbler(uint32_t now, float *speed_raw);
app_power_test_status_t app_power_features_status(uint32_t now);
#endif

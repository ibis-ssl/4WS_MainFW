#ifndef APP_POWER_FEATURES_H
#define APP_POWER_FEATURES_H
#include "Board/board_can.h"

typedef struct {
    bool seen;
    uint32_t received_ms;
    int16_t dx, dy;
    uint16_t quality;
    int64_t x_counts, y_counts;
    float x_mm, y_mm;
} app_mouse_status_t;

void app_power_features_start(uint32_t now);
bool app_power_features_accept(board_can_bus_t bus, const board_can_frame_t *frame);
void app_power_features_process(uint32_t now, bool update_locked);
void app_power_features_publish_fault(void);
bool app_power_features_bench_idle(void);
bool app_power_features_mouse(uint32_t now, app_mouse_status_t *out);
bool app_power_features_dribbler(uint32_t now, float *rps);
#endif

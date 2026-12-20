/* メインループ専用。周期ごとの計測値と故障表示に使う。 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef enum { DIAG_CAN, DIAG_CONTROL, DIAG_J13, DIAG_DISPLAY, DIAG_COUNT } diag_section_t;
typedef struct {
    uint32_t last, peak;
} diag_time_t;
typedef struct {
    diag_time_t section[DIAG_COUNT], skew;
    uint32_t pairs, failed[2];
    struct { uint32_t count, sum, peak; } encoder[4];
} app_diagnostics_t;

extern const app_diagnostics_t *const app_diagnostics;
void app_diag_time(diag_section_t section, uint32_t elapsed);
void app_diag_tx(unsigned bus, bool ok, uint32_t at);
void app_diag_encoder(unsigned axis, int delta, int rpm, uint32_t gap_ms);
const char *app_fault_name(unsigned bus, const uint8_t data[8]);

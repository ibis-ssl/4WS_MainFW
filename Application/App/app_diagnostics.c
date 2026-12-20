/* DWTの差分はHCLKサイクル、ローターの角度残差は0.01度で集計する。 */
#include "App/app_diagnostics.h"
#include <stdlib.h>

static app_diagnostics_t stats;
const app_diagnostics_t *const app_diagnostics = &stats;

static void measure(diag_time_t *sample, uint32_t elapsed)
{
    sample->last = elapsed;
    if (elapsed > sample->peak) { sample->peak = elapsed; }
}

void app_diag_time(diag_section_t section, uint32_t elapsed)
{
    measure(&stats.section[section], elapsed);
}

void app_diag_tx(unsigned bus, bool ok, uint32_t at)
{
    static uint32_t first;
    /* send_driveは必ずCAN1から開始し、失敗時はその場で戻る。 */
    if (!ok) { ++stats.failed[bus]; }
    else if (bus == 0) { first = at; }
    else {
        measure(&stats.skew, at - first);
        ++stats.pairs;
    }
}

void app_diag_encoder(unsigned i, int delta, int rpm, uint32_t gap_ms)
{
    if (!gap_ms) { return; }
    /* 連続性確認後の差分だけを使う。半回転未満、rpm×msは30000未満。 */
    int measured = delta * 36000 / 8192;
    int predicted = rpm * (int)gap_ms * 3 / 5;
    uint32_t error = (uint32_t)abs(measured - predicted);
    if (stats.encoder[i].count == 65535U) {
        stats.encoder[i].sum = stats.encoder[i].peak = stats.encoder[i].count = 0;
    }
    ++stats.encoder[i].count;
    stats.encoder[i].sum += error;
    if (error > stats.encoder[i].peak) { stats.encoder[i].peak = error; }
}

const char *app_fault_name(unsigned bus, const uint8_t data[8])
{
    unsigned node = data[0] | (data[1] << 8);
    unsigned code = data[2] | (data[3] << 8);
    static const char *const steer[] = {"UNKNOWN","SENSOR","CAN","DELAY","HOME","CAL","REMOTE"};
    static const char *const power[] = {"UNDER V","OVER V","OVER I","SHORT","CHG TIME","CHG PWR",
        "DISCHARGE","PARAM","COMMAND","NO CAP","DISCH ERR","GATE PWR","COIL HOT","FET HOT","PRE TEST"};
    if (node < 4 && node / 2U == bus && code < sizeof(steer)/sizeof(*steer)) { return steer[code]; }
    if (node == 100 && bus == 1 && code && code < 0x8000U) {
        for (unsigned i = 0; i < sizeof(power)/sizeof(*power); ++i) {
            if (code == (1U << i)) { return power[i]; }
        }
        return "MULTIPLE";
    }
    return "UNKNOWN";
}

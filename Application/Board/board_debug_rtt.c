/* OpenOCDからSWDで読み書きするSEGGER RTT互換のRAMリング。 */
#include "Board/board_debug_rtt.h"
#include "stm32g4xx_hal.h"
#include <string.h>

typedef struct {
    const char *name;
    uint8_t *data;
    uint32_t size;
    volatile uint32_t write_at, read_at;
    uint32_t flags;
} rtt_ring_t;

typedef struct {
    char id[16];
    uint32_t up_count, down_count;
    rtt_ring_t up[2], down[2];
} rtt_control_t;

static uint8_t up[1024], down[1024];
static uint8_t imu_up[4096], imu_down[16];
static uint32_t imu_requested_at;
static bool imu_requested;
/* 転送中の他基板FWにもRTT署名があり得るため、探索の開始側に制御ブロックを置く。 */
static volatile rtt_control_t main_rtt __attribute__((section(".data.main_rtt"))) = {0};

void board_debug_rtt_init(void)
{
    main_rtt.up_count = 2;
    main_rtt.down_count = 2;
    main_rtt.up[0] = (rtt_ring_t){"Main status", up, sizeof(up), 0, 0, 0};
    main_rtt.down[0] = (rtt_ring_t){"Main commands", down, sizeof(down), 0, 0, 0};
    main_rtt.up[1] = (rtt_ring_t){"IMU samples", imu_up, sizeof(imu_up), 0, 0, 0};
    main_rtt.down[1] = (rtt_ring_t){"IMU capture", imu_down, sizeof(imu_down), 0, 0, 0};
    imu_requested = false;
    __DMB();
    const char id[] = "SEGGER RTT";
    for (unsigned int i = 0; i < sizeof(id); ++i) { main_rtt.id[i] = id[i]; }
}

static bool read_ring(volatile rtt_ring_t *ring, uint8_t *value)
{
    uint32_t at = ring->read_at;
    if (at == ring->write_at) { return false; }
    __DMB();
    *value = ring->data[at];
    ring->read_at = (at + 1U) % ring->size;
    return true;
}

static void write_ring(volatile rtt_ring_t *ring, const uint8_t *data, size_t length)
{
    uint32_t size = ring->size, at = ring->write_at;
    uint32_t free = (ring->read_at + size - at - 1U) % size;
    if (length > free) { return; }
    for (size_t n = 0; n < length; ++n) {
        ring->data[at] = data[n];
        if (++at == size) { at = 0; }
    }
    __DMB();
    ring->write_at = at;
}

bool board_debug_rtt_read(uint8_t *value)
{
    return read_ring(&main_rtt.down[0], value);
}

void board_debug_rtt_write(const char *line)
{
    write_ring(&main_rtt.up[0], (const uint8_t *)line, strlen(line));
}

bool board_debug_rtt_imu_requested(uint32_t now)
{
    /* 記録側が離脱しても、最後の継続要求から1秒で配信を止める。 */
    uint8_t command;
    for (size_t n = 0; n < sizeof(imu_down) && read_ring(&main_rtt.down[1], &command); ++n) {
        if (command == 'S') { imu_requested = true; imu_requested_at = now; }
        else if (command == 'X') { imu_requested = false; }
    }
    if (now - imu_requested_at >= 1000U) { imu_requested = false; }
    return imu_requested;
}

void board_debug_rtt_write_imu(const void *data, size_t length)
{
    write_ring(&main_rtt.up[1], data, length);
}

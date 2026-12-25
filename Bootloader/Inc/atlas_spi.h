/* J15の保守フレーム。アプリとブートで同じ配置とCRCを使う。 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "boot_crc32c.h"

typedef struct {
    char magic[4];
    uint8_t target, op;
    uint16_t seq;
    uint32_t arg;
    uint16_t length;
    uint8_t status, reserved;
    uint8_t data[220];
    uint32_t crc;
} atlas_spi_t;
_Static_assert(sizeof(atlas_spi_t) == 240, "AFW1");

static inline bool atlas_valid(const atlas_spi_t *p) {
    return !memcmp(p->magic, "AFW1", 4) && !p->status && !p->reserved && p->length <= sizeof(p->data) &&
           boot_crc32c(p, 236) == p->crc;
}

static inline void atlas_response(atlas_spi_t *out, const atlas_spi_t *in, uint8_t status,
                                  const void *data, uint16_t n) {
    *out = (atlas_spi_t){.magic = "AFWR",
                         .target = in->target,
                         .op = in->op,
                         .seq = in->seq,
                         .arg = in->arg,
                         .length = n,
                         .status = status};
    memcpy(out->data, data, n);
    out->crc = boot_crc32c(out, 236);
}

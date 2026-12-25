/* J13保守応答を周期帰還より先に送る。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
bool app_atlas_request(const uint8_t *p, uint32_t now);
bool app_atlas_spi(uint32_t now);
bool app_atlas_reply(void);

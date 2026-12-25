/* J15の疎通試験とSPI構成の指令・帰還を扱う。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
bool board_spi_probe_init(void);
#ifdef ATLAS_SPI
enum { SPI_SUB = 32 };
bool board_spi_sub_read(uint8_t *data);
void board_spi_sub_reply(const uint8_t *data);
enum { SPI_BATCH = 248, SPI_COMMAND = 72 };
bool board_spi_read(uint8_t *data);
void board_spi_publish(const uint8_t *batch);
#endif

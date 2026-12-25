/* J15の疎通試験と指令・帰還を扱う。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
bool board_spi_probe_init(void);
enum { SPI_SUB = 32, SPI_FW = 240 };
bool board_spi_fw_read(void *data);
void board_spi_fw_reply(const void *data);
bool board_spi_sub_read(uint8_t *data);
void board_spi_sub_reply(const uint8_t *data);
enum { SPI_BATCH = 248, SPI_COMMAND = 72 };
bool board_spi_read(uint8_t *data);
void board_spi_publish(const uint8_t *batch);

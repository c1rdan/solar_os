#pragma once

#include "esp_err.h"
#include "spi_psram.h"

/* A secondary SPI PSRAM chip as the swap device for swap regions. The
 * psram-disk driver offers the chip here first, in builds with the
 * vm_swap_psram flavor group, and mounts it as a RAM disk only when the swap
 * setting declines it. */

/* ESP_OK when the chip became the swap device; ESP_ERR_NOT_SUPPORTED when the
 * swap setting chose another device or none. */
esp_err_t solar_os_psram_swap_attach(spi_psram_t *psram);
/* Brings every swapped region back to PSRAM, or refuses. */
esp_err_t solar_os_psram_swap_detach(void);

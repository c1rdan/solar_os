#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "sd_protocol_types.h"

/* Swap on the SD card, for builds with the vm_swap_sd flavor group, when the
 * swap setting is "sd". Swap lives in /sdcard/.solaros.swap, a file allocated
 * as one contiguous run, but its pages are read and written as raw sectors:
 * a memory-pressure pass may run on a task that already holds the FAT volume
 * lock, so swap I/O must never go through FatFs. The file is read-only while
 * swap uses it and is deleted when swap stops. */

/* sd_card calls these around the default volume's mount and unmount. */
void solar_os_vm_swap_sd_mounted(uint8_t logical_volume, sdmmc_card_t *card);
/* Brings swapped regions back first and refuses while it cannot, unless the
 * card no longer answers: then they are lost and their owners told. */
esp_err_t solar_os_vm_swap_sd_unmounting(void);

/* Start or stop SD swap now, for `mem swap use`. Start needs the card mounted. */
esp_err_t solar_os_vm_swap_sd_start(void);
esp_err_t solar_os_vm_swap_sd_stop(void);

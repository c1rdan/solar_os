#include "solar_os_vm_swap_sd.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sd_card.h"
#include "sdmmc_cmd.h"
#include "solar_os_memory.h"
#include "solar_os_memory_vm.h"

#define SWAP_FILE_NAME ".solaros.swap"
#define SWAP_SECTOR_BYTES 512U
/* Swap pages pass through this internal DMA buffer: region memory is PSRAM
 * behind the swap window, which the SD host cannot reach by DMA. */
#define SWAP_BOUNCE_BYTES 4096U

static const char *TAG = "vm.sd";

static struct {
    bool mounted;
    uint8_t volume;
    sdmmc_card_t *card;
    bool active;
    uint32_t first_sector;
    uint32_t sectors;
    uint8_t *bounce;
    SemaphoreHandle_t io_lock;
    StaticSemaphore_t io_lock_storage;
} swap;

static esp_err_t swap_io(bool write, uint32_t offset, uint8_t *data, size_t length)
{
    if (offset % SWAP_SECTOR_BYTES || length % SWAP_SECTOR_BYTES ||
        offset / SWAP_SECTOR_BYTES + length / SWAP_SECTOR_BYTES > swap.sectors) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ESP_OK;
    xSemaphoreTake(swap.io_lock, portMAX_DELAY);
    for (size_t done = 0; done < length && err == ESP_OK; done += SWAP_BOUNCE_BYTES) {
        const size_t chunk = length - done < SWAP_BOUNCE_BYTES ? length - done : SWAP_BOUNCE_BYTES;
        const uint32_t sector = swap.first_sector + (offset + (uint32_t)done) / SWAP_SECTOR_BYTES;
        if (write) {
            memcpy(swap.bounce, data + done, chunk);
            err = sd_card_write_sectors(sector, swap.bounce, chunk / SWAP_SECTOR_BYTES);
        } else {
            err = sd_card_read_sectors(sector, swap.bounce, chunk / SWAP_SECTOR_BYTES);
            if (err == ESP_OK) memcpy(data + done, swap.bounce, chunk);
        }
    }
    xSemaphoreGive(swap.io_lock);
    return err;
}

static esp_err_t swap_read(void *context, uint32_t offset, void *data, size_t length)
{
    (void)context;
    return swap_io(false, offset, data, length);
}

static esp_err_t swap_write(void *context, uint32_t offset, const void *data, size_t length)
{
    (void)context;
    return swap_io(true, offset, (uint8_t *)data, length);
}

static void swap_file_path(char *path, size_t size)
{
    snprintf(path, size, "%u:/%s", (unsigned)swap.volume, SWAP_FILE_NAME);
}

/* The swap file is read-only while it exists, so FatFs refuses to delete,
 * open for writing or truncate it. Otherwise its clusters could go to another
 * file while swap still writes to them. */
static void delete_swap_file(void)
{
    char path[24];
    swap_file_path(path, sizeof(path));
    if (f_chmod(path, 0, AM_RDO) == FR_OK) (void)f_unlink(path);
}

/* Make the swap file afresh as one contiguous run and find its first sector. */
static esp_err_t make_swap_file(uint32_t bytes)
{
    char path[24];
    swap_file_path(path, sizeof(path));
    FIL *file = solar_os_memory_calloc(1, sizeof(*file), SOLAR_OS_MEMORY_INTERNAL_PREFERRED, "vm.sd");
    if (!file) return ESP_ERR_NO_MEM;
    delete_swap_file();
    FRESULT result = f_open(file, path, FA_CREATE_ALWAYS | FA_READ | FA_WRITE);
    if (result == FR_OK) {
        result = f_expand(file, bytes, 1);
        if (result == FR_OK) {
            const FATFS *fs = file->obj.fs;
            if (fs->ssize != SWAP_SECTOR_BYTES) {
                result = FR_INVALID_PARAMETER;
            } else {
                swap.first_sector = (uint32_t)(fs->database + (LBA_t)(file->obj.sclust - 2U) * fs->csize);
                swap.sectors = bytes / SWAP_SECTOR_BYTES;
            }
        }
        const FRESULT closed = f_close(file);
        if (result == FR_OK) result = closed;
        if (result == FR_OK) result = f_chmod(path, AM_RDO, AM_RDO);
        if (result != FR_OK) delete_swap_file();
    }
    solar_os_memory_free(file);
    if (result == FR_OK) return ESP_OK;
    ESP_LOGW(TAG, "no contiguous %u MiB swap file on the card (FatFs %d)",
             (unsigned)(bytes / (1024U * 1024U)), (int)result);
    return result == FR_DENIED ? ESP_ERR_NO_MEM : ESP_FAIL;
}

esp_err_t solar_os_vm_swap_sd_start(void)
{
    if (swap.active) return ESP_OK;
    if (!swap.mounted || !swap.card) return ESP_ERR_INVALID_STATE;
    uint32_t megabytes = 0;
    if (solar_os_vm_swap_choice(&megabytes) != SOLAR_OS_VM_SWAP_SD) return ESP_ERR_NOT_SUPPORTED;
    if (!swap.io_lock) swap.io_lock = xSemaphoreCreateMutexStatic(&swap.io_lock_storage);
    if (!swap.bounce) {
        swap.bounce = solar_os_memory_alloc(SWAP_BOUNCE_BYTES, SOLAR_OS_MEMORY_DMA, "vm.sd");
        if (!swap.bounce) return ESP_ERR_NO_MEM;
    }
    const uint32_t bytes = megabytes * 1024U * 1024U;
    esp_err_t err = make_swap_file(bytes);
    if (err == ESP_OK) {
        const solar_os_vm_swap_device_t device = {
            .name = "sd", .size = bytes, .read = swap_read, .write = swap_write,
            .removable = true,
        };
        err = solar_os_vm_swap_attach(&device);
        if (err != ESP_OK) delete_swap_file();
    }
    if (err != ESP_OK) {
        solar_os_memory_free(swap.bounce);
        swap.bounce = NULL;
        ESP_LOGW(TAG, "SD swap not started: %s", esp_err_to_name(err));
        return err;
    }
    swap.active = true;
    ESP_LOGI(TAG, "%u MiB swap at sector %lu", (unsigned)megabytes, (unsigned long)swap.first_sector);
    return ESP_OK;
}

static esp_err_t stop(bool force)
{
    if (!swap.active) return ESP_OK;
    const esp_err_t err = solar_os_vm_swap_detach(force);
    if (err != ESP_OK) return err;
    swap.active = false;
    solar_os_memory_free(swap.bounce);
    swap.bounce = NULL;
    /* A forced stop means that the card is gone. */
    if (!force) delete_swap_file();
    return ESP_OK;
}

esp_err_t solar_os_vm_swap_sd_stop(void)
{
    return stop(false);
}

void solar_os_vm_swap_sd_mounted(uint8_t logical_volume, sdmmc_card_t *card)
{
    swap.mounted = true;
    swap.volume = logical_volume;
    swap.card = card;
    /* A reset or a pulled card leaves the file behind. */
    if (solar_os_vm_swap_sd_start() != ESP_OK) delete_swap_file();
}

esp_err_t solar_os_vm_swap_sd_unmounting(void)
{
    if (swap.active) {
        esp_err_t err = stop(false);
        if (err != ESP_OK && sdmmc_get_status(swap.card) != ESP_OK) {
            /* The card is gone, and with it the swapped pages. */
            ESP_LOGW(TAG, "card gone with swapped memory; its owners lose it");
            err = stop(true);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "swap is in use; bring swapped memory back before unmounting");
            return err;
        }
    }
    swap.mounted = false;
    swap.card = NULL;
    return ESP_OK;
}

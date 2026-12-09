#include "solar_os_psram_swap.h"

#include <string.h>

#include "solar_os_memory_vm.h"

static esp_err_t swap_read(void *context, uint32_t offset, void *data, size_t length)
{
    return spi_psram_read(context, offset, data, length);
}

static esp_err_t swap_write(void *context, uint32_t offset, const void *data, size_t length)
{
    return spi_psram_write(context, offset, data, length);
}

esp_err_t solar_os_psram_swap_attach(spi_psram_t *psram)
{
    const solar_os_vm_swap_choice_t choice = solar_os_vm_swap_choice(NULL);
    if (choice != SOLAR_OS_VM_SWAP_AUTO && choice != SOLAR_OS_VM_SWAP_PSRAM) return ESP_ERR_NOT_SUPPORTED;
    const solar_os_vm_swap_device_t device = {
        .name = "psram",
        .size = spi_psram_size(psram),
        .read = swap_read,
        .write = swap_write,
        .context = psram,
    };
    return solar_os_vm_swap_attach(&device);
}

esp_err_t solar_os_psram_swap_detach(void)
{
    /* `mem swap use` may already have moved swap to another device. */
    solar_os_vm_status_t status;
    solar_os_vm_get_status(&status);
    if (strcmp(status.device, "psram") != 0) return ESP_OK;
    return solar_os_vm_swap_detach(false);
}

#include "solar_os_memory_vm.h"

#include <string.h>

#include "nvs.h"

#define VM_NVS_NAMESPACE "vm"

static const char *const choice_names[] = {"auto", "psram", "sd", "off"};

const char *solar_os_vm_swap_choice_name(solar_os_vm_swap_choice_t choice)
{
    return (unsigned)choice < sizeof(choice_names) / sizeof(choice_names[0]) ? choice_names[choice] : "auto";
}

solar_os_vm_swap_choice_t solar_os_vm_swap_choice(uint32_t *sd_mb)
{
    uint8_t choice = SOLAR_OS_VM_SWAP_AUTO;
    uint32_t megabytes = SOLAR_OS_VM_SWAP_SD_MB_DEFAULT;
    nvs_handle_t nvs;
    if (nvs_open(VM_NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_u8(nvs, "swap", &choice) != ESP_OK || choice > SOLAR_OS_VM_SWAP_OFF)
            choice = SOLAR_OS_VM_SWAP_AUTO;
        if (nvs_get_u32(nvs, "sd_mb", &megabytes) != ESP_OK || !megabytes ||
            megabytes > SOLAR_OS_VM_SWAP_SD_MB_MAX)
            megabytes = SOLAR_OS_VM_SWAP_SD_MB_DEFAULT;
        nvs_close(nvs);
    }
    if (sd_mb) *sd_mb = megabytes;
    return (solar_os_vm_swap_choice_t)choice;
}

esp_err_t solar_os_vm_swap_set_choice(solar_os_vm_swap_choice_t choice, uint32_t sd_mb)
{
    if ((unsigned)choice > SOLAR_OS_VM_SWAP_OFF || sd_mb > SOLAR_OS_VM_SWAP_SD_MB_MAX) return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(VM_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(nvs, "swap", (uint8_t)choice);
    if (err == ESP_OK && sd_mb) err = nvs_set_u32(nvs, "sd_mb", sd_mb);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

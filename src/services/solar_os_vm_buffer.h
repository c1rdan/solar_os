#pragma once

#include <string.h>

#include "solar_os_memory.h"
#include "solar_os_memory_vm.h"

/* Smaller buffers would waste much of a region's 64 KB page. */
#define SOLAR_OS_VM_BUFFER_MIN (48U * 1024U)

/* One long-lived buffer that may be swapped out between uses. Zeroed, in its
 * own swap region when it is large and the build has swap, otherwise in
 * ordinary memory with *region set to NULL. The swap device can attach later.
 * Surround every access with
 * solar_os_vm_region_enter() and solar_os_vm_region_leave(); both accept the
 * NULL region. */
static inline void *solar_os_vm_buffer_create(size_t bytes, const char *tag,
                                              solar_os_vm_region_t **region)
{
    *region = bytes >= SOLAR_OS_VM_BUFFER_MIN ?
        solar_os_vm_region_create(bytes, tag, NULL, NULL) : NULL;
    if (*region && solar_os_vm_region_enter(*region, 0)) {
        void *buffer = solar_os_vm_region_base(*region);
        memset(buffer, 0, bytes);
        solar_os_vm_region_leave(*region);
        return buffer;
    }
    solar_os_vm_region_destroy(*region);
    *region = NULL;
    return solar_os_memory_calloc(1, bytes, SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, tag);
}

static inline void solar_os_vm_buffer_destroy(void *buffer, solar_os_vm_region_t *region)
{
    if (region) solar_os_vm_region_destroy(region);
    else solar_os_memory_free(buffer);
}

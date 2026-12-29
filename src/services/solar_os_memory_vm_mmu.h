#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "solar_os_memory_vm_platform.h"

/* ESP32-S3 MMU operations for swap regions. The MMU maps 64 KiB pages of the
 * external data bus; these calls point pages of a reserved virtual window at
 * physical PSRAM pages and take them away again. Raw pointers into the window
 * stay valid across remapping, since only the physical page changes.
 *
 * The map and unmap calls freeze the caches. They must run on a task whose
 * stack and data are in internal RAM: the VM task, never an app task. */

/* Reserve the window once, early in boot, so esp_mmu_map never hands it out. */
esp_err_t solar_os_vm_mmu_reserve(size_t bytes, uintptr_t *out_base);
/* Largest virtual block still free for PSRAM data mappings. */
size_t solar_os_vm_mmu_free_window(void);
/* Physical PSRAM address of a page-aligned PSRAM heap address. */
esp_err_t solar_os_vm_mmu_paddr(const void *heap_pointer, uint32_t *out_paddr);
/* Map pages window virtual -> physical and invalidate the window range. */
void solar_os_vm_mmu_map(uintptr_t vaddr, uint32_t paddr, size_t pages);
/* Map consecutive window pages onto scattered physical pages, under one cache
 * freeze. paddr must be in internal RAM. */
void solar_os_vm_mmu_map_pages(uintptr_t vaddr, const uint32_t *paddr, size_t pages);
/* Write back and invalidate the window range, then mark its entries invalid. */
void solar_os_vm_mmu_unmap(uintptr_t vaddr, size_t pages);
/* Write back and drop cached lines of any PSRAM range, so another alias of the
 * same physical page sees memory as it is. */
void solar_os_vm_mmu_flush(const void *pointer, size_t bytes);

/* Step 0 spike: proves mapping, remapping and cache coherence on this chip.
 * Prints to the callback; returns true when every check passed. */
typedef void (*solar_os_vm_mmu_print_fn)(void *user, const char *line);
bool solar_os_vm_mmu_selftest(unsigned iterations, solar_os_vm_mmu_print_fn print, void *user);

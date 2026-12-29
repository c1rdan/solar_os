#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Hardware and RTOS operations behind the portable swap-region core in
 * solar_os_memory_vm.c. The ESP32-S3 implementation lives in
 * solar_os_memory_vm_esp32s3.c; host tests supply a fake. */
#define SOLAR_OS_VM_PAGE_SIZE 0x10000U

typedef struct {
    /* Physical pages for a region. Returns how many it got, at most count. */
    size_t (*page_alloc)(size_t count, uint32_t *paddr);
    void (*page_free)(uint32_t paddr);
    /* Point window pages at physical pages, or take them away. Unmap writes
     * dirty lines back first, so a freed page holds the final contents. */
    void (*map)(uintptr_t vaddr, const uint32_t *paddr, size_t pages);
    void (*unmap)(uintptr_t vaddr, size_t pages);
    void (*lock)(void);
    void (*unlock)(void);
    void (*yield)(void);
    int64_t (*now_us)(void);
    /* Zeroed bookkeeping memory that stays usable while caches are frozen. */
    void *(*meta_alloc)(size_t bytes);
    void (*meta_free)(void *pointer);
    /* Ask the memory service to free about bytes of PSRAM. */
    void (*pressure)(size_t bytes, const char *owner);
} solar_os_vm_platform_t;

/* Start the core over a reserved window. pages may be at most
 * SOLAR_OS_VM_WINDOW_PAGES_MAX. */
#define SOLAR_OS_VM_WINDOW_PAGES_MAX 256U
bool solar_os_vm_core_init(const solar_os_vm_platform_t *platform, uintptr_t window_base,
                           size_t window_pages);

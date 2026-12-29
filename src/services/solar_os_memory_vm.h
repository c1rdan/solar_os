#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "solar_os_config.h"

/* Swap regions: memory with a permanent virtual address whose physical pages
 * can move to a swap device and back. Raw pointers into a region stay valid
 * for its whole life, because only the physical PSRAM behind it changes.
 *
 * The contract is cooperative. Code may touch a region only between
 * solar_os_vm_region_enter() and solar_os_vm_region_leave(); while no one is
 * inside, memory pressure may swap the region out. Touching a swapped-out
 * region is a cache/MMU fault, which panics. A task that hands a region
 * pointer to another task or to DMA keeps the region entered until that use
 * ends.
 *
 * Swap regions exist only in builds with the virtual_memory flavor group, on
 * the ESP32-S3. Elsewhere, and when the window or memory runs out,
 * solar_os_vm_region_create() returns NULL and the caller allocates as before;
 * every other call accepts NULL and does nothing. */

#define SOLAR_OS_VM_REGION_OWNER_MAX 16U

typedef struct solar_os_vm_region solar_os_vm_region_t;

/* Called when a swapped-out region's contents are gone, because its swap
 * device went away. The region must not be entered again; destroy it. A region
 * without this callback cannot be lost: it never moves to a removable device. */
typedef void (*solar_os_vm_lost_fn)(solar_os_vm_region_t *region, void *user);

typedef struct {
    const char *name;
    uint32_t size;
    esp_err_t (*read)(void *context, uint32_t offset, void *data, size_t length);
    esp_err_t (*write)(void *context, uint32_t offset, const void *data, size_t length);
    void *context;
    /* The device can disappear with swapped memory on it. */
    bool removable;
} solar_os_vm_swap_device_t;

typedef enum {
    SOLAR_OS_VM_RESIDENT,
    SOLAR_OS_VM_SWAPPING_OUT,
    SOLAR_OS_VM_UNMAPPING,
    SOLAR_OS_VM_SWAPPED,
    SOLAR_OS_VM_SWAPPING_IN,
    SOLAR_OS_VM_LOST,
} solar_os_vm_state_t;

typedef struct {
    char owner[SOLAR_OS_VM_REGION_OWNER_MAX];
    uintptr_t base;
    size_t bytes;
    solar_os_vm_state_t state;
    unsigned enters;
    uint32_t swap_outs;
    uint32_t swap_ins;
    uint32_t last_swap_out_us;
    uint32_t last_swap_in_us;
} solar_os_vm_region_info_t;

typedef struct {
    bool available;
    uintptr_t window_base;
    size_t window_bytes;
    size_t window_used;
    char device[16];
    size_t swap_bytes;
    size_t swap_used;
    size_t regions;
    size_t resident_bytes;
    size_t swapped_bytes;
    uint32_t swap_outs;
    uint32_t swap_ins;
    uint32_t failures;
} solar_os_vm_status_t;

/* Which device backs swap, kept in NVS (namespace "vm", keys "swap" and
 * "sd_mb"). AUTO uses a secondary SPI PSRAM chip when the board has one and
 * never the SD card, whose flash wears. */
typedef enum {
    SOLAR_OS_VM_SWAP_AUTO,
    SOLAR_OS_VM_SWAP_PSRAM,
    SOLAR_OS_VM_SWAP_SD,
    SOLAR_OS_VM_SWAP_OFF,
} solar_os_vm_swap_choice_t;

#define SOLAR_OS_VM_SWAP_SD_MB_DEFAULT 8U
#define SOLAR_OS_VM_SWAP_SD_MB_MAX 64U

#if SOLAR_OS_PACKAGE_SERVICE_MEMORY_VM

/* Called by solar_os_memory_init() once the PSRAM arena exists. */
void solar_os_memory_vm_init(void);

solar_os_vm_region_t *solar_os_vm_region_create(size_t bytes, const char *owner,
                                                 solar_os_vm_lost_fn lost, void *lost_user);
void *solar_os_vm_region_base(const solar_os_vm_region_t *region);
/* Nests. Blocks until the region is resident; false after wait_ms, or when
 * the region is lost. UINT32_MAX waits forever. */
bool solar_os_vm_region_enter(solar_os_vm_region_t *region, uint32_t wait_ms);
void solar_os_vm_region_leave(solar_os_vm_region_t *region);
/* True when regions without a lost callback can be swapped out: a device is
 * attached and it is not removable. */
bool solar_os_vm_swap_ready(void);
/* Never touches the region's memory, so it is safe while swapped out. */
void solar_os_vm_region_destroy(solar_os_vm_region_t *region);
bool solar_os_vm_contains(const void *pointer);
/* The addresses regions are placed in; zero bytes when there are none. */
void solar_os_vm_window(uintptr_t *start, size_t *bytes);

/* At most one swap device. Detach brings every region back first; with force,
 * regions that cannot come back are lost and their owners told. */
esp_err_t solar_os_vm_swap_attach(const solar_os_vm_swap_device_t *device);
esp_err_t solar_os_vm_swap_detach(bool force);
/* Swap out idle regions, least recently used first, until at least
 * want_bytes of PSRAM came free. Returns the bytes freed. */
size_t solar_os_vm_swap_out_idle(size_t want_bytes);
/* Swap out this region now if no one is inside it; returns the bytes freed. */
size_t solar_os_vm_region_swap_out(solar_os_vm_region_t *region);

/* The stored choice; sd_mb may be NULL. */
solar_os_vm_swap_choice_t solar_os_vm_swap_choice(uint32_t *sd_mb);
esp_err_t solar_os_vm_swap_set_choice(solar_os_vm_swap_choice_t choice, uint32_t sd_mb);
const char *solar_os_vm_swap_choice_name(solar_os_vm_swap_choice_t choice);

void solar_os_vm_get_status(solar_os_vm_status_t *status);
/* Region details by position; false past the last region. */
bool solar_os_vm_region_info(size_t index, solar_os_vm_region_info_t *info);

#else

static inline void solar_os_memory_vm_init(void) {}
static inline solar_os_vm_region_t *solar_os_vm_region_create(size_t bytes, const char *owner,
                                                               solar_os_vm_lost_fn lost, void *lost_user)
{
    (void)bytes; (void)owner; (void)lost; (void)lost_user;
    return NULL;
}
static inline void *solar_os_vm_region_base(const solar_os_vm_region_t *region)
{
    (void)region;
    return NULL;
}
static inline bool solar_os_vm_region_enter(solar_os_vm_region_t *region, uint32_t wait_ms)
{
    (void)region; (void)wait_ms;
    return true;
}
static inline void solar_os_vm_region_leave(solar_os_vm_region_t *region) { (void)region; }
static inline bool solar_os_vm_swap_ready(void) { return false; }
static inline void solar_os_vm_region_destroy(solar_os_vm_region_t *region) { (void)region; }
static inline bool solar_os_vm_contains(const void *pointer)
{
    (void)pointer;
    return false;
}
static inline void solar_os_vm_window(uintptr_t *start, size_t *bytes) { *start = 0; *bytes = 0; }
static inline solar_os_vm_swap_choice_t solar_os_vm_swap_choice(uint32_t *sd_mb)
{
    if (sd_mb) *sd_mb = 0;
    return SOLAR_OS_VM_SWAP_OFF;
}

#endif

/* Swap-region core against a fake MMU. "Physical memory" is a memfd and the
 * window is a reserved address range: map() really remaps window pages onto
 * pages of the memfd, and unmap() makes them inaccessible, so a touch of a
 * swapped-out region faults here just as it does on the ESP32-S3. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "solar_os_memory_vm.h"
#include "solar_os_memory_vm_platform.h"
#include "solar_os_vm_buffer.h"

#define PAGE SOLAR_OS_VM_PAGE_SIZE
#define PHYS_PAGES 16U
#define WINDOW_PAGES 32U

static int phys_fd;
static unsigned char *window;
static bool phys_used[PHYS_PAGES];
static size_t phys_limit = PHYS_PAGES;
static size_t phys_in_use;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned pressure_calls;
static int64_t fake_clock;

static size_t page_alloc(size_t count, uint32_t *paddr)
{
    size_t got = 0;
    for (uint32_t page = 0; page < PHYS_PAGES && got < count && phys_in_use < phys_limit; page++) {
        if (!phys_used[page]) {
            phys_used[page] = true;
            phys_in_use++;
            paddr[got++] = page * PAGE;
        }
    }
    return got;
}

static void page_free(uint32_t paddr)
{
    assert(paddr % PAGE == 0 && phys_used[paddr / PAGE]);
    phys_used[paddr / PAGE] = false;
    phys_in_use--;
}

static void map(uintptr_t vaddr, const uint32_t *paddr, size_t pages)
{
    for (size_t i = 0; i < pages; i++) {
        void *at = mmap((void *)(vaddr + i * PAGE), PAGE, PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_FIXED, phys_fd, paddr[i]);
        assert(at == (void *)(vaddr + i * PAGE));
    }
}

static void unmap(uintptr_t vaddr, size_t pages)
{
    void *at = mmap((void *)vaddr, pages * PAGE, PROT_NONE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
    assert(at == (void *)vaddr);
}

static void lock(void) { pthread_mutex_lock(&mutex); }
static void unlock(void) { pthread_mutex_unlock(&mutex); }
static void yield(void) { fake_clock += 1000; sched_yield(); }
static int64_t now_us(void) { return fake_clock += 10; }
static void *meta_alloc(size_t bytes) { return calloc(1, bytes); }

/* Like the memory service: a pressure pass runs the swap reclaimer. */
static void pressure(size_t bytes, const char *owner)
{
    (void)owner;
    pressure_calls++;
    (void)solar_os_vm_swap_out_idle(bytes);
}

static const solar_os_vm_platform_t platform = {
    .page_alloc = page_alloc, .page_free = page_free, .map = map, .unmap = unmap,
    .lock = lock, .unlock = unlock, .yield = yield, .now_us = now_us,
    .meta_alloc = meta_alloc, .meta_free = free, .pressure = pressure,
};

/* ---- RAM swap device with failure injection --------------------------------- */

static unsigned char *swap_storage;
static size_t swap_size;
static unsigned writes, reads;
static bool fail_reads;
static solar_os_vm_region_t *enter_on_first_write;

static esp_err_t swap_read(void *context, uint32_t offset, void *data, size_t length)
{
    (void)context;
    reads++;
    if (fail_reads) return ESP_FAIL;
    assert(offset + length <= swap_size);
    memcpy(data, swap_storage + offset, length);
    return ESP_OK;
}

static esp_err_t swap_write(void *context, uint32_t offset, const void *data, size_t length)
{
    (void)context;
    writes++;
    assert(offset + length <= swap_size);
    memcpy(swap_storage + offset, data, length);
    if (enter_on_first_write) {
        /* Another task enters while the swap-out is copying. */
        solar_os_vm_region_t *region = enter_on_first_write;
        enter_on_first_write = NULL;
        assert(solar_os_vm_region_enter(region, 0));
    }
    return ESP_OK;
}

static void attach(size_t slots)
{
    swap_size = slots * PAGE;
    swap_storage = realloc(swap_storage, swap_size);
    memset(swap_storage, 0xee, swap_size);
    const solar_os_vm_swap_device_t device = {
        .name = "ram", .size = (uint32_t)swap_size, .read = swap_read, .write = swap_write,
    };
    assert(solar_os_vm_swap_attach(&device) == ESP_OK);
    assert(solar_os_vm_swap_attach(&device) == ESP_ERR_INVALID_STATE);
}

/* ---- helpers ---------------------------------------------------------------- */

static void fill(solar_os_vm_region_t *region, size_t bytes, uint32_t seed)
{
    uint32_t *words = solar_os_vm_region_base(region);
    for (size_t i = 0; i < bytes / 4U; i++) words[i] = seed ^ (uint32_t)(i * 2654435761U);
}

static bool intact(solar_os_vm_region_t *region, size_t bytes, uint32_t seed)
{
    const uint32_t *words = solar_os_vm_region_base(region);
    for (size_t i = 0; i < bytes / 4U; i++) {
        if (words[i] != (seed ^ (uint32_t)(i * 2654435761U))) return false;
    }
    return true;
}

static solar_os_vm_state_t state_of(solar_os_vm_region_t *region)
{
    solar_os_vm_region_info_t info;
    for (size_t i = 0; solar_os_vm_region_info(i, &info); i++) {
        if (info.base == (uintptr_t)solar_os_vm_region_base(region)) return info.state;
    }
    assert(!"region not listed");
    return SOLAR_OS_VM_LOST;
}

static solar_os_vm_region_t *lost_region;
static unsigned lost_calls;
static void on_lost(solar_os_vm_region_t *region, void *user)
{
    assert(user == &lost_calls);
    lost_region = region;
    lost_calls++;
}

static solar_os_vm_region_t *make(size_t bytes, const char *owner, uint32_t seed)
{
    solar_os_vm_region_t *region = solar_os_vm_region_create(bytes, owner, on_lost, &lost_calls);
    assert(region);
    assert(solar_os_vm_region_enter(region, 0));
    fill(region, bytes, seed);
    solar_os_vm_region_leave(region);
    return region;
}

/* ---- tests ------------------------------------------------------------------ */

static void test_round_trip_keeps_address_and_data(void)
{
    solar_os_vm_region_t *region = make(3 * PAGE - 100, "python", 0x1234);
    void *base = solar_os_vm_region_base(region);
    assert(((uintptr_t)base % PAGE) == 0 && solar_os_vm_contains(base));
    assert(solar_os_vm_contains((unsigned char *)base + 3 * PAGE - 1));
    assert(phys_in_use == 3);

    /* No device yet: nothing swaps. */
    assert(solar_os_vm_swap_out_idle(SIZE_MAX) == 0 && state_of(region) == SOLAR_OS_VM_RESIDENT);

    attach(8);
    assert(solar_os_vm_swap_out_idle(1) == 3 * PAGE);
    assert(state_of(region) == SOLAR_OS_VM_SWAPPED && phys_in_use == 0);
    solar_os_vm_status_t status;
    solar_os_vm_get_status(&status);
    assert(status.swap_used == 3 * PAGE && status.swapped_bytes == 3 * PAGE && !strcmp(status.device, "ram"));

    /* Fill the old physical pages with junk: swap-in must not rely on them. */
    unsigned char junk[PAGE];
    memset(junk, 0x5a, sizeof(junk));
    for (unsigned i = 0; i < PHYS_PAGES; i++) assert(pwrite(phys_fd, junk, PAGE, (off_t)i * PAGE) == PAGE);

    assert(solar_os_vm_region_enter(region, 0));
    assert(solar_os_vm_region_base(region) == base && intact(region, 3 * PAGE - 100, 0x1234));
    assert(state_of(region) == SOLAR_OS_VM_RESIDENT && phys_in_use == 3);
    solar_os_vm_get_status(&status);
    assert(status.swap_used == 0 && status.swap_outs == 1 && status.swap_ins == 1);

    /* An entered region is never a victim. */
    assert(solar_os_vm_swap_out_idle(SIZE_MAX) == 0 && state_of(region) == SOLAR_OS_VM_RESIDENT);
    assert(solar_os_vm_region_swap_out(region) == 0);
    solar_os_vm_region_leave(region);
    /* A targeted swap-out moves just this region, and enter brings it back. */
    assert(solar_os_vm_region_swap_out(region) == 3 * PAGE && state_of(region) == SOLAR_OS_VM_SWAPPED);
    assert(solar_os_vm_region_swap_out(region) == 0);
    assert(solar_os_vm_region_enter(region, 0) && intact(region, 3 * PAGE - 100, 0x1234));
    solar_os_vm_region_leave(region);
    solar_os_vm_region_destroy(region);
    assert(phys_in_use == 0);
    assert(solar_os_vm_swap_detach(false) == ESP_OK);
}

static void test_enter_during_swap_out_keeps_region(void)
{
    attach(8);
    solar_os_vm_region_t *region = make(2 * PAGE, "docs", 0x77);
    enter_on_first_write = region;
    assert(solar_os_vm_swap_out_idle(SIZE_MAX) == 0);
    assert(state_of(region) == SOLAR_OS_VM_RESIDENT && intact(region, 2 * PAGE, 0x77));
    solar_os_vm_status_t status;
    solar_os_vm_get_status(&status);
    assert(status.swap_used == 0 && phys_in_use == 2);
    solar_os_vm_region_leave(region);
    solar_os_vm_region_destroy(region);
    assert(solar_os_vm_swap_detach(false) == ESP_OK);
}

static void test_lru_and_slot_limits(void)
{
    attach(4);
    solar_os_vm_region_t *a = make(PAGE, "a", 1);
    solar_os_vm_region_t *b = make(PAGE, "b", 2);
    solar_os_vm_region_t *big = make(5 * PAGE, "big", 3);
    /* Use a again: b is now the least recently used small region. */
    assert(solar_os_vm_region_enter(a, 0));
    solar_os_vm_region_leave(a);
    assert(solar_os_vm_swap_out_idle(1) == PAGE);
    assert(state_of(b) == SOLAR_OS_VM_SWAPPED && state_of(a) == SOLAR_OS_VM_RESIDENT);
    /* big needs 5 slots of the 3 left: never chosen. */
    assert(solar_os_vm_swap_out_idle(SIZE_MAX) == PAGE);
    assert(state_of(a) == SOLAR_OS_VM_SWAPPED && state_of(big) == SOLAR_OS_VM_RESIDENT);
    /* Destroying a swapped region frees its slots without touching memory. */
    solar_os_vm_region_destroy(a);
    solar_os_vm_region_destroy(b);
    solar_os_vm_status_t status;
    solar_os_vm_get_status(&status);
    assert(status.swap_used == 0 && status.regions == 1);
    solar_os_vm_region_destroy(big);
    assert(phys_in_use == 0);
    assert(solar_os_vm_swap_detach(false) == ESP_OK);
}

static void test_pressure_moves_idle_regions(void)
{
    attach(16);
    phys_limit = 4;
    solar_os_vm_region_t *idle = make(3 * PAGE, "idle", 0x10);
    /* Creating a second region needs pages that only swapping idle frees. */
    const unsigned before = pressure_calls;
    solar_os_vm_region_t *busy = make(3 * PAGE, "busy", 0x20);
    assert(pressure_calls == before + 1 && state_of(idle) == SOLAR_OS_VM_SWAPPED);
    /* Entering idle again swaps busy out to make room. */
    assert(solar_os_vm_region_enter(idle, 0) && intact(idle, 3 * PAGE, 0x10));
    assert(state_of(busy) == SOLAR_OS_VM_SWAPPED);
    /* With idle entered and busy swapped, busy cannot come back. */
    assert(!solar_os_vm_region_enter(busy, 5));
    solar_os_vm_region_leave(idle);
    assert(solar_os_vm_region_enter(busy, 0) && intact(busy, 3 * PAGE, 0x20));
    solar_os_vm_region_leave(busy);
    solar_os_vm_region_destroy(idle);
    solar_os_vm_region_destroy(busy);
    phys_limit = PHYS_PAGES;
    assert(phys_in_use == 0);
    assert(solar_os_vm_swap_detach(false) == ESP_OK);
}

static void test_read_failure_and_detach(void)
{
    attach(8);
    solar_os_vm_region_t *region = make(2 * PAGE, "sd", 0x99);
    assert(solar_os_vm_swap_out_idle(1) == 2 * PAGE);
    fail_reads = true;
    assert(!solar_os_vm_region_enter(region, 3));
    assert(state_of(region) == SOLAR_OS_VM_SWAPPED && phys_in_use == 0);
    solar_os_vm_status_t status;
    solar_os_vm_get_status(&status);
    assert(status.failures > 0);
    /* A plain detach refuses while a region cannot come back. */
    assert(solar_os_vm_swap_detach(false) == ESP_ERR_INVALID_STATE);
    solar_os_vm_get_status(&status);
    assert(status.swap_bytes == 8 * PAGE);
    fail_reads = false;
    /* With the device readable, detach brings it home. */
    assert(solar_os_vm_swap_detach(false) == ESP_OK);
    assert(state_of(region) == SOLAR_OS_VM_RESIDENT);
    assert(solar_os_vm_region_enter(region, 0) && intact(region, 2 * PAGE, 0x99));
    solar_os_vm_region_leave(region);

    /* A forced detach of an unreadable device loses the region. */
    attach(8);
    assert(solar_os_vm_swap_out_idle(1) == 2 * PAGE);
    fail_reads = true;
    lost_calls = 0;
    assert(solar_os_vm_swap_detach(true) == ESP_OK);
    fail_reads = false;
    assert(lost_calls == 1 && lost_region == region && state_of(region) == SOLAR_OS_VM_LOST);
    assert(!solar_os_vm_region_enter(region, 0));
    solar_os_vm_get_status(&status);
    assert(!status.swap_bytes && status.device[0] == '\0');
    solar_os_vm_region_destroy(region);
    assert(phys_in_use == 0);
}

static void test_limits(void)
{
    assert(!solar_os_vm_region_create(0, "zero", NULL, NULL));
    assert(!solar_os_vm_region_create((WINDOW_PAGES + 1U) * PAGE, "huge", NULL, NULL));
    /* No physical pages and nothing to swap: creation fails cleanly. */
    phys_limit = 0;
    assert(!solar_os_vm_region_create(PAGE, "none", NULL, NULL));
    phys_limit = PHYS_PAGES;
    solar_os_vm_status_t status;
    solar_os_vm_get_status(&status);
    assert(status.window_used == 0 && status.regions == 0);
    /* The whole window can be used, then it is full. */
    solar_os_vm_region_t *all = solar_os_vm_region_create(PHYS_PAGES * PAGE, "all", NULL, NULL);
    assert(all && !solar_os_vm_region_create((WINDOW_PAGES - PHYS_PAGES + 1U) * PAGE, "more", NULL, NULL));
    solar_os_vm_region_destroy(all);
    /* Enter/leave/destroy accept NULL, for callers on the fallback path. */
    assert(solar_os_vm_region_enter(NULL, 0));
    solar_os_vm_region_leave(NULL);
    solar_os_vm_region_destroy(NULL);
}

#ifndef MEMORY_VM_TEST_OWN_ALLOCATOR /* vm_heap_test.c includes this file and has its own. */
void *solar_os_memory_calloc(size_t count, size_t size, solar_os_memory_class_t memory_class,
                             const char *tag)
{
    (void)memory_class;
    (void)tag;
    return calloc(count, size);
}

void solar_os_memory_free(void *pointer)
{
    free(pointer);
}
#endif

/* `mem swap use` and board detection can attach the device later. */
static void test_buffer_made_before_the_device(void)
{
    solar_os_vm_region_t *region;
    unsigned char *buffer = solar_os_vm_buffer_create(2 * PAGE, "messages", &region);
    assert(buffer && region && solar_os_vm_region_base(region) == buffer);
    assert(solar_os_vm_region_enter(region, 0));
    assert(buffer[0] == 0 && buffer[2 * PAGE - 1] == 0);
    fill(region, 2 * PAGE, 0x77);
    solar_os_vm_region_leave(region);
    attach(4);
    assert(solar_os_vm_swap_out_idle(SIZE_MAX) == 2 * PAGE && phys_in_use == 0);
    assert(solar_os_vm_region_enter(region, 0) && intact(region, 2 * PAGE, 0x77));
    solar_os_vm_region_leave(region);
    solar_os_vm_buffer_destroy(buffer, region);
    assert(phys_in_use == 0 && solar_os_vm_swap_detach(false) == ESP_OK);

    /* A small buffer is ordinary memory. */
    buffer = solar_os_vm_buffer_create(SOLAR_OS_VM_BUFFER_MIN - 1U, "small", &region);
    assert(buffer && !region && phys_in_use == 0);
    solar_os_vm_buffer_destroy(buffer, region);
}

static void setup_core(void)
{
    phys_fd = memfd_create("physical", 0);
    assert(phys_fd >= 0 && ftruncate(phys_fd, (off_t)PHYS_PAGES * PAGE) == 0);
    /* Reserve the window with room to align it to a page. */
    unsigned char *reserve = mmap(NULL, (WINDOW_PAGES + 1U) * PAGE, PROT_NONE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    assert(reserve != MAP_FAILED);
    window = (unsigned char *)(((uintptr_t)reserve + PAGE - 1U) & ~(uintptr_t)(PAGE - 1U));
    assert(!solar_os_vm_region_create(PAGE, "early", NULL, NULL));
    assert(solar_os_vm_swap_attach(NULL) == ESP_ERR_NOT_SUPPORTED);
    assert(solar_os_vm_core_init(&platform, (uintptr_t)window, WINDOW_PAGES));
}

int main(void)
{
    setup_core();
    test_limits();
    test_round_trip_keeps_address_and_data();
    test_enter_during_swap_out_keeps_region();
    test_lru_and_slot_limits();
    test_pressure_moves_idle_regions();
    test_read_failure_and_detach();
    test_buffer_made_before_the_device();
    (void)reads;
    (void)writes;
    free(swap_storage);
    puts("swap regions: round trip, abort on enter, LRU, slots, pressure, failures and detach passed");
    return 0;
}

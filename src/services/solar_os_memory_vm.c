#include "solar_os_memory_vm.h"

#include <string.h>

#include "solar_os_memory_vm_platform.h"

/* Portable core of the swap regions: window space, region states, swap slots
 * and the swap-out policy. Hardware and RTOS calls go through the platform
 * table, so host tests run this file unchanged.
 *
 * Locking: one platform lock guards every field below and every region's
 * state. Page copies, mapping and swap I/O run without it, with the region in
 * a transitional state that only its current worker may leave. */

#define VM_NO_SLOT UINT16_MAX
#define VM_WINDOW_WORDS (SOLAR_OS_VM_WINDOW_PAGES_MAX / 32U)

struct solar_os_vm_region {
    struct solar_os_vm_region *next;
    char owner[SOLAR_OS_VM_REGION_OWNER_MAX];
    uintptr_t base;
    size_t pages;
    uint32_t *paddr;
    uint16_t *slot;
    solar_os_vm_state_t state;
    unsigned enters;
    /* Set by enter() while a swap-out copies pages: the swap-out then keeps
     * the region resident instead of unmapping it. */
    bool abort;
    int64_t last_used_us;
    uint32_t swap_outs;
    uint32_t swap_ins;
    uint32_t last_swap_out_us;
    uint32_t last_swap_in_us;
    solar_os_vm_lost_fn lost;
    void *lost_user;
};

typedef struct {
    const solar_os_vm_platform_t *platform;
    uintptr_t window_base;
    size_t window_pages;
    uint32_t window_used[VM_WINDOW_WORDS];
    solar_os_vm_region_t *regions;
    solar_os_vm_swap_device_t device;
    bool device_attached;
    bool detaching;
    uint32_t *slot_used;
    size_t slots;
    size_t slots_free;
    uint32_t swap_outs;
    uint32_t swap_ins;
    uint32_t failures;
} vm_t;

static vm_t vm;

static void lock(void) { vm.platform->lock(); }
static void unlock(void) { vm.platform->unlock(); }

static bool bit_get(const uint32_t *bits, size_t index) { return (bits[index / 32U] >> (index % 32U)) & 1U; }
static void bit_set(uint32_t *bits, size_t index, bool value)
{
    if (value) bits[index / 32U] |= 1U << (index % 32U);
    else bits[index / 32U] &= ~(1U << (index % 32U));
}

bool solar_os_vm_core_init(const solar_os_vm_platform_t *platform, uintptr_t window_base, size_t window_pages)
{
    if (!platform || !window_base || window_base % SOLAR_OS_VM_PAGE_SIZE ||
        !window_pages || window_pages > SOLAR_OS_VM_WINDOW_PAGES_MAX) return false;
    memset(&vm, 0, sizeof(vm));
    vm.platform = platform;
    vm.window_base = window_base;
    vm.window_pages = window_pages;
    return true;
}

/* ---- window space (lock held) ---------------------------------------------- */

static uintptr_t window_take(size_t pages)
{
    size_t run = 0;
    for (size_t page = 0; page < vm.window_pages; page++) {
        run = bit_get(vm.window_used, page) ? 0U : run + 1U;
        if (run == pages) {
            const size_t first = page + 1U - pages;
            for (size_t i = first; i <= page; i++) bit_set(vm.window_used, i, true);
            return vm.window_base + first * SOLAR_OS_VM_PAGE_SIZE;
        }
    }
    return 0;
}

static void window_give(uintptr_t base, size_t pages)
{
    const size_t first = (base - vm.window_base) / SOLAR_OS_VM_PAGE_SIZE;
    for (size_t i = first; i < first + pages; i++) bit_set(vm.window_used, i, false);
}

/* ---- swap slots (lock held) ------------------------------------------------ */

static uint16_t slot_take(void)
{
    for (size_t slot = 0; slot < vm.slots; slot++) {
        if (!bit_get(vm.slot_used, slot)) {
            bit_set(vm.slot_used, slot, true);
            vm.slots_free--;
            return (uint16_t)slot;
        }
    }
    return VM_NO_SLOT;
}

static void slots_give(solar_os_vm_region_t *region)
{
    for (size_t i = 0; i < region->pages; i++) {
        if (region->slot[i] != VM_NO_SLOT && vm.slot_used) {
            bit_set(vm.slot_used, region->slot[i], false);
            vm.slots_free++;
        }
        region->slot[i] = VM_NO_SLOT;
    }
}

/* ---- regions --------------------------------------------------------------- */

static uint32_t elapsed_us(int64_t start)
{
    const int64_t elapsed = vm.platform->now_us() - start;
    return elapsed > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
}

static void pages_free(solar_os_vm_region_t *region, size_t count)
{
    for (size_t i = 0; i < count; i++) vm.platform->page_free(region->paddr[i]);
}

/* Physical pages for every page of the region, asking the memory service for
 * room once when they run short. False leaves no pages taken. */
static bool pages_take(solar_os_vm_region_t *region)
{
    size_t got = vm.platform->page_alloc(region->pages, region->paddr);
    if (got < region->pages) {
        vm.platform->pressure((region->pages - got) * SOLAR_OS_VM_PAGE_SIZE, region->owner);
        got += vm.platform->page_alloc(region->pages - got, region->paddr + got);
    }
    if (got == region->pages) return true;
    pages_free(region, got);
    return false;
}

solar_os_vm_region_t *solar_os_vm_region_create(size_t bytes, const char *owner,
                                                 solar_os_vm_lost_fn lost, void *lost_user)
{
    if (!vm.platform || !bytes || bytes > vm.window_pages * SOLAR_OS_VM_PAGE_SIZE) return NULL;
    const size_t pages = (bytes + SOLAR_OS_VM_PAGE_SIZE - 1U) / SOLAR_OS_VM_PAGE_SIZE;
    solar_os_vm_region_t *region = vm.platform->meta_alloc(sizeof(*region));
    uint32_t *paddr = vm.platform->meta_alloc(pages * sizeof(*paddr));
    uint16_t *slot = vm.platform->meta_alloc(pages * sizeof(*slot));
    if (!region || !paddr || !slot) goto fail;
    strncpy(region->owner, owner ? owner : "vm", sizeof(region->owner) - 1U);
    region->pages = pages;
    region->paddr = paddr;
    region->slot = slot;
    for (size_t i = 0; i < pages; i++) slot[i] = VM_NO_SLOT;
    region->lost = lost;
    region->lost_user = lost_user;
    lock();
    region->base = window_take(pages);
    unlock();
    if (!region->base) goto fail;
    if (!pages_take(region)) {
        lock();
        window_give(region->base, pages);
        unlock();
        goto fail;
    }
    vm.platform->map(region->base, region->paddr, pages);
    lock();
    region->state = SOLAR_OS_VM_RESIDENT;
    region->last_used_us = vm.platform->now_us();
    region->next = vm.regions;
    vm.regions = region;
    unlock();
    return region;

fail:
    vm.platform->meta_free(slot);
    vm.platform->meta_free(paddr);
    vm.platform->meta_free(region);
    return NULL;
}

void *solar_os_vm_region_base(const solar_os_vm_region_t *region)
{
    return region ? (void *)region->base : NULL;
}

bool solar_os_vm_contains(const void *pointer)
{
    const uintptr_t address = (uintptr_t)pointer;
    return vm.platform && address >= vm.window_base &&
        address - vm.window_base < vm.window_pages * SOLAR_OS_VM_PAGE_SIZE;
}

void solar_os_vm_window(uintptr_t *start, size_t *bytes)
{
    *start = vm.window_base;
    *bytes = vm.window_pages * SOLAR_OS_VM_PAGE_SIZE;
}

/* Region state SWAPPING_IN, owned by the caller. */
static bool swap_in(solar_os_vm_region_t *region)
{
    const int64_t start = vm.platform->now_us();
    if (!pages_take(region)) return false;
    vm.platform->map(region->base, region->paddr, region->pages);
    for (size_t i = 0; i < region->pages; i++) {
        void *page = (void *)(region->base + i * SOLAR_OS_VM_PAGE_SIZE);
        if (vm.device.read(vm.device.context, (uint32_t)region->slot[i] * SOLAR_OS_VM_PAGE_SIZE,
                           page, SOLAR_OS_VM_PAGE_SIZE) != 0) {
            vm.platform->unmap(region->base, region->pages);
            pages_free(region, region->pages);
            lock();
            vm.failures++;
            unlock();
            return false;
        }
    }
    lock();
    slots_give(region);
    region->swap_ins++;
    region->last_swap_in_us = elapsed_us(start);
    vm.swap_ins++;
    unlock();
    return true;
}

/* After a swap-in found no pages, wait this long before asking again: each
 * attempt runs a memory-pressure pass, which drops other owners' caches. */
#define VM_SWAP_IN_RETRY_US 50000

bool solar_os_vm_region_enter(solar_os_vm_region_t *region, uint32_t wait_ms)
{
    if (!region) return true;
    const int64_t deadline = wait_ms == UINT32_MAX ? INT64_MAX :
        vm.platform->now_us() + (int64_t)wait_ms * 1000;
    for (;;) {
        bool back_off = false;
        lock();
        switch (region->state) {
        case SOLAR_OS_VM_RESIDENT:
            region->enters++;
            unlock();
            return true;
        case SOLAR_OS_VM_SWAPPING_OUT:
            /* The pages are still mapped and intact. */
            region->enters++;
            region->abort = true;
            unlock();
            return true;
        case SOLAR_OS_VM_LOST:
            unlock();
            return false;
        case SOLAR_OS_VM_SWAPPED:
            region->state = SOLAR_OS_VM_SWAPPING_IN;
            unlock();
            {
                const bool ok = swap_in(region);
                lock();
                region->state = ok ? SOLAR_OS_VM_RESIDENT : SOLAR_OS_VM_SWAPPED;
                if (ok) region->enters++;
                unlock();
                if (ok) return true;
                back_off = true;
            }
            break;
        case SOLAR_OS_VM_UNMAPPING:
        case SOLAR_OS_VM_SWAPPING_IN:
            /* Another task is moving the region; wait for it to settle. */
            unlock();
            break;
        }
        if (vm.platform->now_us() >= deadline) return false;
        const int64_t retry = back_off ? vm.platform->now_us() + VM_SWAP_IN_RETRY_US : 0;
        do {
            vm.platform->yield();
        } while (vm.platform->now_us() < retry && vm.platform->now_us() < deadline);
    }
}

void solar_os_vm_region_leave(solar_os_vm_region_t *region)
{
    if (!region) return;
    lock();
    if (region->enters && !--region->enters) region->last_used_us = vm.platform->now_us();
    unlock();
}

/* Region state SWAPPING_OUT, set by the caller. Returns the bytes freed. */
static size_t swap_out(solar_os_vm_region_t *region)
{
    const int64_t start = vm.platform->now_us();
    bool ok = true;
    lock();
    for (size_t i = 0; i < region->pages && ok; i++) {
        region->slot[i] = slot_take();
        ok = region->slot[i] != VM_NO_SLOT;
    }
    unlock();
    for (size_t i = 0; i < region->pages && ok; i++) {
        lock();
        ok = !region->abort;
        unlock();
        if (ok) {
            ok = vm.device.write(vm.device.context, (uint32_t)region->slot[i] * SOLAR_OS_VM_PAGE_SIZE,
                                 (const void *)(region->base + i * SOLAR_OS_VM_PAGE_SIZE),
                                 SOLAR_OS_VM_PAGE_SIZE) == 0;
            if (!ok) {
                lock();
                vm.failures++;
                unlock();
            }
        }
    }
    lock();
    if (!ok || region->abort || region->enters) {
        slots_give(region);
        region->abort = false;
        region->state = SOLAR_OS_VM_RESIDENT;
        /* Rotate it to the back, so a failing region is not picked forever. */
        region->last_used_us = vm.platform->now_us();
        unlock();
        return 0;
    }
    region->state = SOLAR_OS_VM_UNMAPPING;
    unlock();
    vm.platform->unmap(region->base, region->pages);
    pages_free(region, region->pages);
    lock();
    region->state = SOLAR_OS_VM_SWAPPED;
    region->swap_outs++;
    region->last_swap_out_us = elapsed_us(start);
    vm.swap_outs++;
    unlock();
    return region->pages * SOLAR_OS_VM_PAGE_SIZE;
}

/* Lock held. */
static bool may_swap_out(const solar_os_vm_region_t *region)
{
    return vm.device_attached && !vm.detaching && region->state == SOLAR_OS_VM_RESIDENT &&
        !region->enters && region->pages <= vm.slots_free && (region->lost || !vm.device.removable);
}

bool solar_os_vm_swap_ready(void)
{
    if (!vm.platform) return false;
    lock();
    const bool ready = vm.device_attached && !vm.detaching && !vm.device.removable;
    unlock();
    return ready;
}

size_t solar_os_vm_region_swap_out(solar_os_vm_region_t *region)
{
    if (!vm.platform || !region) return 0;
    lock();
    if (!may_swap_out(region)) {
        unlock();
        return 0;
    }
    region->state = SOLAR_OS_VM_SWAPPING_OUT;
    region->abort = false;
    unlock();
    return swap_out(region);
}

size_t solar_os_vm_swap_out_idle(size_t want_bytes)
{
    if (!vm.platform) return 0;
    size_t freed = 0;
    size_t attempts = 0;
    while (freed < want_bytes) {
        lock();
        solar_os_vm_region_t *victim = NULL;
        size_t regions = 0;
        for (solar_os_vm_region_t *r = vm.regions; r; r = r->next) {
            regions++;
            if (may_swap_out(r) && (!victim || r->last_used_us < victim->last_used_us)) victim = r;
        }
        if (!victim || attempts++ > regions) {
            unlock();
            break;
        }
        victim->state = SOLAR_OS_VM_SWAPPING_OUT;
        victim->abort = false;
        unlock();
        freed += swap_out(victim);
    }
    return freed;
}

void solar_os_vm_region_destroy(solar_os_vm_region_t *region)
{
    if (!region) return;
    lock();
    while (region->state != SOLAR_OS_VM_RESIDENT && region->state != SOLAR_OS_VM_SWAPPED &&
           region->state != SOLAR_OS_VM_LOST) {
        /* A swap-out of this idle region is copying or unmapping; abort it. */
        region->abort = true;
        unlock();
        vm.platform->yield();
        lock();
    }
    for (solar_os_vm_region_t **link = &vm.regions; *link; link = &(*link)->next) {
        if (*link == region) {
            *link = region->next;
            break;
        }
    }
    const solar_os_vm_state_t state = region->state;
    unlock();
    if (state == SOLAR_OS_VM_RESIDENT) {
        vm.platform->unmap(region->base, region->pages);
        pages_free(region, region->pages);
    }
    lock();
    slots_give(region);
    window_give(region->base, region->pages);
    unlock();
    vm.platform->meta_free(region->slot);
    vm.platform->meta_free(region->paddr);
    vm.platform->meta_free(region);
}

/* ---- swap device ----------------------------------------------------------- */

esp_err_t solar_os_vm_swap_attach(const solar_os_vm_swap_device_t *device)
{
    if (!vm.platform) return ESP_ERR_NOT_SUPPORTED;
    if (!device || !device->read || !device->write || device->size < SOLAR_OS_VM_PAGE_SIZE)
        return ESP_ERR_INVALID_ARG;
    size_t slots = device->size / SOLAR_OS_VM_PAGE_SIZE;
    if (slots > VM_NO_SLOT) slots = VM_NO_SLOT;
    uint32_t *used = vm.platform->meta_alloc(((slots + 31U) / 32U) * sizeof(uint32_t));
    if (!used) return ESP_ERR_NO_MEM;
    lock();
    if (vm.device_attached) {
        unlock();
        vm.platform->meta_free(used);
        return ESP_ERR_INVALID_STATE;
    }
    vm.device = *device;
    vm.slot_used = used;
    vm.slots = slots;
    vm.slots_free = slots;
    vm.device_attached = true;
    unlock();
    return ESP_OK;
}

esp_err_t solar_os_vm_swap_detach(bool force)
{
    if (!vm.platform) return ESP_ERR_NOT_SUPPORTED;
    lock();
    if (!vm.device_attached || vm.detaching) {
        unlock();
        return vm.device_attached ? ESP_ERR_INVALID_STATE : ESP_OK;
    }
    vm.detaching = true;
    unlock();

    esp_err_t result = ESP_OK;
    bool again = true;
    while (again) {
        again = false;
        solar_os_vm_region_t *lost = NULL;
        lock();
        for (solar_os_vm_region_t *r = vm.regions; r; r = r->next) {
            if (r->state == SOLAR_OS_VM_SWAPPING_OUT || r->state == SOLAR_OS_VM_UNMAPPING ||
                r->state == SOLAR_OS_VM_SWAPPING_IN) {
                again = true;
            } else if (r->state == SOLAR_OS_VM_SWAPPED) {
                r->state = SOLAR_OS_VM_SWAPPING_IN;
                unlock();
                const bool ok = swap_in(r);
                lock();
                if (ok) {
                    r->state = SOLAR_OS_VM_RESIDENT;
                } else if (force) {
                    slots_give(r);
                    r->state = SOLAR_OS_VM_LOST;
                    lost = r;
                } else {
                    r->state = SOLAR_OS_VM_SWAPPED;
                    result = ESP_ERR_INVALID_STATE;
                }
                again = true;
                break;
            }
        }
        unlock();
        if (lost && lost->lost) lost->lost(lost, lost->lost_user);
        if (result != ESP_OK) break;
        if (again) vm.platform->yield();
    }

    lock();
    uint32_t *used = NULL;
    if (result == ESP_OK) {
        used = vm.slot_used;
        vm.slot_used = NULL;
        vm.slots = vm.slots_free = 0;
        vm.device_attached = false;
        memset(&vm.device, 0, sizeof(vm.device));
    }
    vm.detaching = false;
    unlock();
    vm.platform->meta_free(used);
    return result;
}

/* ---- status ---------------------------------------------------------------- */

void solar_os_vm_get_status(solar_os_vm_status_t *status)
{
    memset(status, 0, sizeof(*status));
    if (!vm.platform) return;
    lock();
    status->available = true;
    status->window_base = vm.window_base;
    status->window_bytes = vm.window_pages * SOLAR_OS_VM_PAGE_SIZE;
    for (size_t page = 0; page < vm.window_pages; page++) {
        if (bit_get(vm.window_used, page)) status->window_used += SOLAR_OS_VM_PAGE_SIZE;
    }
    if (vm.device_attached) {
        strncpy(status->device, vm.device.name ? vm.device.name : "swap", sizeof(status->device) - 1U);
        status->swap_bytes = vm.slots * SOLAR_OS_VM_PAGE_SIZE;
        status->swap_used = (vm.slots - vm.slots_free) * SOLAR_OS_VM_PAGE_SIZE;
    }
    for (const solar_os_vm_region_t *r = vm.regions; r; r = r->next) {
        status->regions++;
        const size_t bytes = r->pages * SOLAR_OS_VM_PAGE_SIZE;
        if (r->state == SOLAR_OS_VM_SWAPPED || r->state == SOLAR_OS_VM_LOST) status->swapped_bytes += bytes;
        else status->resident_bytes += bytes;
    }
    status->swap_outs = vm.swap_outs;
    status->swap_ins = vm.swap_ins;
    status->failures = vm.failures;
    unlock();
}

bool solar_os_vm_region_info(size_t index, solar_os_vm_region_info_t *info)
{
    if (!vm.platform || !info) return false;
    lock();
    const solar_os_vm_region_t *r = vm.regions;
    while (r && index--) r = r->next;
    if (r) {
        memset(info, 0, sizeof(*info));
        memcpy(info->owner, r->owner, sizeof(info->owner));
        info->base = r->base;
        info->bytes = r->pages * SOLAR_OS_VM_PAGE_SIZE;
        info->state = r->state;
        info->enters = r->enters;
        info->swap_outs = r->swap_outs;
        info->swap_ins = r->swap_ins;
        info->last_swap_out_us = r->last_swap_out_us;
        info->last_swap_in_us = r->last_swap_in_us;
    }
    unlock();
    return r != NULL;
}

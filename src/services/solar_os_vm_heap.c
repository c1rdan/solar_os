#include "solar_os_vm_heap.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "solar_os_log.h"
#include "solar_os_memory.h"
#include "solar_os_memory_arena.h"
#include "solar_os_memory_vm.h"
#include "solar_os_memory_vm_platform.h"

/* Room for the arena's own headers in a region that starts with one block. */
#define HEAP_ARENA_OVERHEAD 128U
/* An allocation gets a region of its own, without an arena, when it nearly
 * fills it. Otherwise the arena lets later allocations use the rest. */
#define HEAP_WHOLE_REGION_WASTE_MAX (16U * 1024U)
/* Only a caller that breaks the enter/leave rule can wait this long. */
#define HEAP_STRAY_WAIT_MS 1000U

typedef struct heap_part {
    struct heap_part *next;
    solar_os_vm_heap_t *heap;
    solar_os_vm_region_t *region;
    uintptr_t start;
    size_t region_bytes;
    /* Set for a region that holds exactly one allocation; the arena is then
     * unused. */
    size_t whole_bytes;
    solar_os_memory_arena_t arena;
} heap_part_t;

struct solar_os_vm_heap {
    solar_os_vm_heap_t *next;
    char owner[SOLAR_OS_VM_REGION_OWNER_MAX];
    heap_part_t *parts;
    bool entered;
};

static const char *TAG = "vm.heap";

/* Guards the list of heaps, their part lists and the arenas. Creating a region
 * or bringing one in can run memory pressure, whose reclaimers may free memory
 * from another heap, so neither happens under this lock. */
static SemaphoreHandle_t heaps_lock;
static StaticSemaphore_t heaps_lock_storage;
static solar_os_vm_heap_t *heaps;

static void lock(void) { (void)xSemaphoreTake(heaps_lock, portMAX_DELAY); }
static void unlock(void) { (void)xSemaphoreGive(heaps_lock); }

void solar_os_vm_heap_init(void)
{
    if (!heaps_lock) heaps_lock = xSemaphoreCreateMutexStatic(&heaps_lock_storage);
}

solar_os_vm_heap_t *solar_os_vm_heap_create(const char *owner)
{
    if (!heaps_lock || !solar_os_vm_swap_ready()) return NULL;
    solar_os_vm_heap_t *heap = solar_os_memory_calloc(1, sizeof(*heap),
        SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, "vm.heap");
    if (!heap) return NULL;
    strncpy(heap->owner, owner ? owner : "heap", sizeof(heap->owner) - 1U);
    heap->entered = true;
    lock();
    heap->next = heaps;
    heaps = heap;
    unlock();
    return heap;
}

static void part_destroy(heap_part_t *part)
{
    if (!part) return;
    solar_os_vm_region_destroy(part->region);
    solar_os_memory_free(part);
}

void solar_os_vm_heap_destroy(solar_os_vm_heap_t *heap)
{
    if (!heap) return;
    lock();
    for (solar_os_vm_heap_t **link = &heaps; *link; link = &(*link)->next) {
        if (*link == heap) {
            *link = heap->next;
            break;
        }
    }
    unlock();
    while (heap->parts) {
        heap_part_t *part = heap->parts;
        heap->parts = part->next;
        part_destroy(part);
    }
    solar_os_memory_free(heap);
}

/* A new region holding an allocation of bytes, entered. */
static heap_part_t *part_create(solar_os_vm_heap_t *heap, size_t bytes, void **pointer)
{
    if (bytes > SIZE_MAX - HEAP_ARENA_OVERHEAD - SOLAR_OS_VM_PAGE_SIZE) return NULL;
    const size_t waste = (SOLAR_OS_VM_PAGE_SIZE - bytes % SOLAR_OS_VM_PAGE_SIZE) % SOLAR_OS_VM_PAGE_SIZE;
    const bool whole = waste <= HEAP_WHOLE_REGION_WASTE_MAX;
    size_t region_bytes = whole ? bytes : bytes + HEAP_ARENA_OVERHEAD;
    region_bytes = (region_bytes + SOLAR_OS_VM_PAGE_SIZE - 1U) & ~(size_t)(SOLAR_OS_VM_PAGE_SIZE - 1U);
    heap_part_t *part = solar_os_memory_calloc(1, sizeof(*part),
        SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, "vm.heap");
    if (!part) return NULL;
    part->heap = heap;
    part->region_bytes = region_bytes;
    part->region = solar_os_vm_region_create(region_bytes, heap->owner, NULL, NULL);
    if (!part->region || !solar_os_vm_region_enter(part->region, HEAP_STRAY_WAIT_MS)) {
        part_destroy(part);
        return NULL;
    }
    void *base = solar_os_vm_region_base(part->region);
    part->start = (uintptr_t)base;
    if (whole) {
        part->whole_bytes = bytes;
        *pointer = base;
        return part;
    }
    *pointer = solar_os_memory_arena_init(&part->arena, base, region_bytes) ?
        solar_os_memory_arena_alloc(&part->arena, bytes, false) : NULL;
    if (*pointer) return part;
    part_destroy(part);
    return NULL;
}

void *solar_os_vm_heap_alloc(solar_os_vm_heap_t *heap, size_t bytes)
{
    if (!heap || !bytes) return NULL;
    void *pointer = NULL;
    lock();
    const bool entered = heap->entered;
    for (heap_part_t *part = heap->parts; entered && part && !pointer; part = part->next) {
        if (!part->whole_bytes) pointer = solar_os_memory_arena_alloc(&part->arena, bytes, false);
    }
    unlock();
    /* The memory of a heap that is out may not be touched, and no one could
     * use a new allocation in it. */
    if (pointer || !entered) return pointer;
    heap_part_t *part = part_create(heap, bytes, &pointer);
    if (!part) return NULL;
    lock();
    part->next = heap->parts;
    heap->parts = part;
    unlock();
    return pointer;
}

bool solar_os_vm_heap_entered(const solar_os_vm_heap_t *heap)
{
    return !heap || heap->entered;
}

bool solar_os_vm_heap_enter(solar_os_vm_heap_t *heap, uint32_t wait_ms)
{
    if (!heap || heap->entered) return true;
    /* The part list only changes while the heap is entered. */
    for (heap_part_t *part = heap->parts; part; part = part->next) {
        if (solar_os_vm_region_enter(part->region, wait_ms)) continue;
        for (heap_part_t *undo = heap->parts; undo != part; undo = undo->next)
            solar_os_vm_region_leave(undo->region);
        return false;
    }
    lock();
    heap->entered = true;
    unlock();
    return true;
}

void solar_os_vm_heap_leave(solar_os_vm_heap_t *heap)
{
    if (!heap || !heap->entered) return;
    lock();
    heap->entered = false;
    unlock();
    for (heap_part_t *part = heap->parts; part; part = part->next) solar_os_vm_region_leave(part->region);
}

/* ---- pointers handed back by the memory service ------------------------------ */

/* The part holding pointer (lock held). Reads no region memory. */
static heap_part_t *part_find(const void *pointer)
{
    const uintptr_t address = (uintptr_t)pointer;
    for (solar_os_vm_heap_t *heap = heaps; heap; heap = heap->next) {
        for (heap_part_t *part = heap->parts; part; part = part->next) {
            if (address >= part->start && address - part->start < part->region_bytes) return part;
        }
    }
    return NULL;
}

static bool part_empty(const heap_part_t *part)
{
    return !part->whole_bytes && !part->arena.allocations;
}

/* Take part out of its heap if that is worth it (lock held): one empty page
 * stays, so a program working at a page boundary does not map and unmap a
 * region with every allocation. */
static bool part_retire(heap_part_t *part)
{
    if (!part_empty(part)) return false;
    bool retire = part->region_bytes > SOLAR_OS_VM_PAGE_SIZE;
    for (const heap_part_t *other = part->heap->parts; other && !retire; other = other->next)
        retire = other != part && part_empty(other);
    if (!retire) return false;
    for (heap_part_t **link = &part->heap->parts; *link; link = &(*link)->next) {
        if (*link == part) {
            *link = part->next;
            break;
        }
    }
    return true;
}

void solar_os_vm_heap_free(void *pointer)
{
    if (!heaps_lock) return;
    lock();
    heap_part_t *part = part_find(pointer);
    const char *problem = !part ? "no heap owns" : !part->heap->entered ? "suspended owner freed" : NULL;
    bool retired = false;
    if (!problem) {
        if (part->whole_bytes && (uintptr_t)pointer == part->start) {
            /* Without its single allocation, the region can serve small ones. */
            part->whole_bytes = 0;
            (void)solar_os_memory_arena_init(&part->arena, pointer, part->region_bytes);
        } else if (part->whole_bytes || !solar_os_memory_arena_free(&part->arena, pointer))
            problem = "not an allocation:";
        if (!problem) retired = part_retire(part);
    }
    unlock();
    if (problem) SOLAR_OS_LOGE(TAG, "%s %p; memory kept until its heap ends", problem, pointer);
    if (retired) part_destroy(part);
}

void *solar_os_vm_heap_realloc(void *pointer, size_t bytes, size_t *old_bytes)
{
    *old_bytes = 0;
    if (!heaps_lock) return NULL;
    bool resized = false;
    lock();
    heap_part_t *part = part_find(pointer);
    solar_os_vm_heap_t *heap = part && part->heap->entered ? part->heap : NULL;
    if (heap && part->whole_bytes) {
        *old_bytes = part->whole_bytes;
        resized = bytes <= part->region_bytes;
        if (resized) part->whole_bytes = bytes;
    } else if (heap) {
        *old_bytes = solar_os_memory_arena_size(&part->arena, pointer);
        resized = solar_os_memory_arena_resize(&part->arena, pointer, bytes);
    }
    unlock();
    if (resized) return pointer;
    if (!*old_bytes) return NULL;
    void *moved = solar_os_vm_heap_alloc(heap, bytes);
    if (!moved) return NULL;
    memcpy(moved, pointer, *old_bytes < bytes ? *old_bytes : bytes);
    solar_os_vm_heap_free(pointer);
    return moved;
}

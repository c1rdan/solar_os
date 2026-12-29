#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "solar_os_config.h"

/* A heap made of swap regions (see solar_os_memory_vm.h), for owners that make
 * many allocations and are idle as a whole: a suspended application, or an
 * interpreter at its prompt. The heap grows region by region, and swaps out
 * once no one is inside it.
 *
 * The owner may touch the heap's memory only between solar_os_vm_heap_enter()
 * and solar_os_vm_heap_leave(). A new heap is entered.
 *
 * solar_os_memory_free() and solar_os_memory_realloc() accept pointers from
 * these heaps, so only the code that allocates has to know about them. */

typedef struct solar_os_vm_heap solar_os_vm_heap_t;

#if SOLAR_OS_PACKAGE_SERVICE_MEMORY_VM

/* Called by solar_os_memory_init(). */
void solar_os_vm_heap_init(void);

/* NULL when nothing could swap the heap out (see solar_os_vm_swap_ready()).
 * The owner then uses ordinary memory; every call below accepts NULL. */
solar_os_vm_heap_t *solar_os_vm_heap_create(const char *owner);
/* Frees everything still allocated in the heap, resident or not. */
void solar_os_vm_heap_destroy(solar_os_vm_heap_t *heap);

/* 16-byte aligned, not zeroed. NULL when no region can be created; the caller
 * then falls back to ordinary memory. */
void *solar_os_vm_heap_alloc(solar_os_vm_heap_t *heap, size_t bytes);

/* Bring the heap's memory in. False when some of it did not come back within
 * wait_ms; the heap is then still out. Enter and leave do not nest. */
bool solar_os_vm_heap_enter(solar_os_vm_heap_t *heap, uint32_t wait_ms);
void solar_os_vm_heap_leave(solar_os_vm_heap_t *heap);
bool solar_os_vm_heap_entered(const solar_os_vm_heap_t *heap);

/* For solar_os_memory.c: pointer is inside the swap window. */
void solar_os_vm_heap_free(void *pointer);
/* Resizes in place, or moves the data to another part of the same heap. NULL
 * leaves the allocation alone, with its current size in old_bytes. */
void *solar_os_vm_heap_realloc(void *pointer, size_t bytes, size_t *old_bytes);

#else

static inline void solar_os_vm_heap_init(void) {}
static inline solar_os_vm_heap_t *solar_os_vm_heap_create(const char *owner)
{
    (void)owner;
    return NULL;
}
static inline void solar_os_vm_heap_destroy(solar_os_vm_heap_t *heap) { (void)heap; }
static inline void *solar_os_vm_heap_alloc(solar_os_vm_heap_t *heap, size_t bytes)
{
    (void)heap; (void)bytes;
    return NULL;
}
static inline bool solar_os_vm_heap_enter(solar_os_vm_heap_t *heap, uint32_t wait_ms)
{
    (void)heap; (void)wait_ms;
    return true;
}
static inline void solar_os_vm_heap_leave(solar_os_vm_heap_t *heap) { (void)heap; }
static inline bool solar_os_vm_heap_entered(const solar_os_vm_heap_t *heap)
{
    (void)heap;
    return true;
}
static inline void solar_os_vm_heap_free(void *pointer) { (void)pointer; }
static inline void *solar_os_vm_heap_realloc(void *pointer, size_t bytes, size_t *old_bytes)
{
    (void)pointer; (void)bytes;
    *old_bytes = 0;
    return NULL;
}

#endif

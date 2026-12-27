/* The swappable heap on the real swap-region core and its fake MMU: memory of a
 * heap that is out faults when touched, as on the device. */
#define main memory_vm_main
#define MEMORY_VM_TEST_OWN_ALLOCATOR 1
#include "memory_vm_test.c"
#undef main

#include "solar_os_log.h"
#include "solar_os_memory.h"
#include "solar_os_vm_heap.h"

static unsigned errors;
esp_err_t solar_os_log_write(solar_os_log_level_t level, const char *tag, const char *format, ...)
{ (void)tag; (void)format; errors += level == SOLAR_OS_LOG_LEVEL_ERROR; return ESP_OK; }
void *solar_os_memory_calloc(size_t count, size_t bytes, solar_os_memory_class_t memory_class, const char *tag)
{ (void)memory_class; (void)tag; return calloc(count, bytes); }
/* Routes like solar_os_memory.c. */
void solar_os_memory_free(void *pointer)
{ if (solar_os_vm_contains(pointer)) solar_os_vm_heap_free(pointer); else free(pointer); }

static void write_pattern(uint8_t *bytes, size_t size, uint8_t seed)
{ for (size_t i = 0; i < size; i++) bytes[i] = (uint8_t)(seed + i * 31U); }
static bool has_pattern(const uint8_t *bytes, size_t size, uint8_t seed)
{
    for (size_t i = 0; i < size; i++) if (bytes[i] != (uint8_t)(seed + i * 31U)) return false;
    return true;
}

static void test_needs_swap_that_cannot_be_pulled(void)
{
    assert(!solar_os_vm_swap_ready() && !solar_os_vm_heap_create("app"));
    swap_size = 8 * PAGE;
    swap_storage = realloc(swap_storage, swap_size);
    const solar_os_vm_swap_device_t card = {
        .name = "sd", .size = (uint32_t)swap_size, .read = swap_read, .write = swap_write,
        .removable = true,
    };
    assert(solar_os_vm_swap_attach(&card) == ESP_OK);
    assert(!solar_os_vm_swap_ready() && !solar_os_vm_heap_create("app"));
    /* Regions whose owner can cope with a loss still use the card. */
    solar_os_vm_region_t *tolerant = make(PAGE, "docs", 1);
    solar_os_vm_region_t *precious = solar_os_vm_region_create(PAGE, "messages", NULL, NULL);
    assert(precious && !solar_os_vm_region_swap_out(precious));
    assert(solar_os_vm_swap_out_idle(8 * PAGE) == PAGE);
    assert(state_of(precious) == SOLAR_OS_VM_RESIDENT && state_of(tolerant) == SOLAR_OS_VM_SWAPPED);
    solar_os_vm_region_destroy(tolerant);
    solar_os_vm_region_destroy(precious);
    assert(solar_os_vm_swap_detach(false) == ESP_OK);
}

static void test_round_trip_and_fallbacks(void)
{
    attach(16);
    solar_os_vm_heap_t *heap = solar_os_vm_heap_create("app");
    assert(heap && solar_os_vm_heap_entered(heap));
    uint8_t *small = solar_os_vm_heap_alloc(heap, 100);
    uint8_t *other = solar_os_vm_heap_alloc(heap, 5000);
    uint8_t *large = solar_os_vm_heap_alloc(heap, 2 * PAGE - 1000);
    assert(small && other && large && !((uintptr_t)small % 16) && !((uintptr_t)other % 16));
    /* Small ones share a page; the large one fills two of its own. */
    assert(phys_in_use == 3);
    write_pattern(small, 100, 1);
    write_pattern(other, 5000, 2);
    write_pattern(large, 2 * PAGE - 1000, 3);

    assert(!solar_os_vm_swap_out_idle(8 * PAGE));
    solar_os_vm_heap_leave(heap);
    assert(solar_os_vm_swap_out_idle(8 * PAGE) == 3 * PAGE && !phys_in_use);
    assert(!solar_os_vm_heap_alloc(heap, 10));

    /* No room for all of it: it stays out as a whole. */
    phys_limit = 2;
    assert(!solar_os_vm_heap_enter(heap, 0) && !solar_os_vm_heap_entered(heap));
    phys_limit = PHYS_PAGES;
    assert(solar_os_vm_heap_enter(heap, 0) && solar_os_vm_heap_enter(heap, 0));
    assert(has_pattern(small, 100, 1) && has_pattern(other, 5000, 2) &&
           has_pattern(large, 2 * PAGE - 1000, 3));

    solar_os_memory_free(large);
    assert(phys_in_use == 1);
    solar_os_memory_free(small);
    solar_os_memory_free(other);
    assert(phys_in_use == 1 && !errors);
    solar_os_vm_heap_destroy(heap);
    assert(!phys_in_use);
}

static void test_page_of_a_freed_large_allocation_serves_small_ones(void)
{
    solar_os_vm_heap_t *heap = solar_os_vm_heap_create("app");
    uint8_t *page = solar_os_vm_heap_alloc(heap, PAGE);
    memset(page, 0xff, PAGE);
    solar_os_memory_free(page);
    assert(phys_in_use == 1);
    uint8_t *small = solar_os_vm_heap_alloc(heap, 100);
    assert(small && phys_in_use == 1);
    write_pattern(small, 100, 9);
    solar_os_memory_free(small);
    assert(!errors);
    solar_os_vm_heap_destroy(heap);
}

static void test_resize(void)
{
    solar_os_vm_heap_t *heap = solar_os_vm_heap_create("app");
    size_t before;
    uint8_t *bytes = solar_os_vm_heap_alloc(heap, 1000);
    write_pattern(bytes, 1000, 4);
    assert(solar_os_vm_heap_realloc(bytes, 20000, &before) == bytes);
    uint8_t *moved = solar_os_vm_heap_realloc(bytes, 3 * PAGE - 10, &before);
    assert(moved && moved != bytes && before >= 1000 && has_pattern(moved, 1000, 4));
    write_pattern(moved, 3 * PAGE - 10, 5);
    /* Whole pages: resized in place up to the end of the last one. */
    assert(solar_os_vm_heap_realloc(moved, 3 * PAGE, &before) == moved && before == 3 * PAGE - 10);
    /* No memory for more: the caller learns the size, to move it elsewhere. */
    phys_limit = phys_in_use;
    assert(!solar_os_vm_heap_realloc(moved, 4 * PAGE, &before) && before == 3 * PAGE);
    phys_limit = PHYS_PAGES;
    assert(has_pattern(moved, 3 * PAGE - 10, 5));
    solar_os_vm_heap_destroy(heap);
    assert(!phys_in_use);
}

static void test_mistakes_are_reported_not_followed(void)
{
    solar_os_vm_heap_t *heap = solar_os_vm_heap_create("app");
    uint8_t *large = solar_os_vm_heap_alloc(heap, PAGE);
    uint8_t *small = solar_os_vm_heap_alloc(heap, 100);
    solar_os_memory_free(large + 16);
    assert(errors == 1);
    solar_os_vm_heap_leave(heap);
    assert(solar_os_vm_swap_out_idle(8 * PAGE));
    solar_os_memory_free(small);
    assert(errors == 2);
    size_t before;
    assert(!solar_os_vm_heap_realloc(small, 200, &before) && !before);
    /* Freed without being brought in, as when an owner is gone. */
    solar_os_vm_heap_destroy(heap);
    assert(!phys_in_use);
}

int main(void)
{
    setup_core();
    solar_os_vm_heap_init();
    test_needs_swap_that_cannot_be_pulled();
    test_round_trip_and_fallbacks();
    test_page_of_a_freed_large_allocation_serves_small_ones();
    test_resize();
    test_mistakes_are_reported_not_followed();
    puts("vm heap passed");
    return 0;
}

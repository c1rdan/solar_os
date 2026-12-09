#include "solar_os_memory_vm_mmu.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_mmu_map.h"
#include "esp_private/esp_cache_private.h"
#include "esp_private/esp_mmu_map_private.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/cache_hal.h"
#include "hal/cache_ll.h"
#include "hal/mmu_hal.h"
#include "hal/mmu_types.h"
#include "solar_os_memory.h"

#define VM_MMU_CAPS (MMU_MEM_CAP_READ | MMU_MEM_CAP_WRITE | MMU_MEM_CAP_8BIT | MMU_MEM_CAP_32BIT)

esp_err_t solar_os_vm_mmu_reserve(size_t bytes, uintptr_t *out_base)
{
    const void *base = NULL;
    const esp_err_t err = esp_mmu_map_reserve_block_with_caps(bytes, VM_MMU_CAPS, MMU_TARGET_PSRAM0, &base);
    if (err == ESP_OK) *out_base = (uintptr_t)base;
    return err;
}

size_t solar_os_vm_mmu_free_window(void)
{
    size_t bytes = 0;
    return esp_mmu_map_get_max_consecutive_free_block_size(VM_MMU_CAPS, MMU_TARGET_PSRAM0, &bytes) == ESP_OK
        ? bytes : 0U;
}

esp_err_t solar_os_vm_mmu_paddr(const void *heap_pointer, uint32_t *out_paddr)
{
    esp_paddr_t paddr = 0;
    mmu_target_t target = MMU_TARGET_FLASH0;
    esp_err_t err = esp_mmu_vaddr_to_paddr((void *)heap_pointer, &paddr, &target);
    if (err != ESP_OK) return err;
    if (target != MMU_TARGET_PSRAM0 || (paddr % SOLAR_OS_VM_PAGE_SIZE) != 0U) return ESP_ERR_INVALID_ARG;
    *out_paddr = paddr;
    return ESP_OK;
}

void solar_os_vm_mmu_flush(const void *pointer, size_t bytes)
{
    (void)esp_cache_msync((void *)pointer, bytes,
                          ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE |
                          ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* Mirrors s_do_mapping() in esp_mm/esp_mmu_map.c, at a virtual address of our
 * choosing. Runs with the caches frozen: code in IRAM, data in internal RAM. */
static void IRAM_ATTR NOINLINE_ATTR vm_mmu_do_map(uint32_t vaddr, uint32_t paddr, uint32_t len)
{
    uint32_t mapped = 0;
    esp_cache_freeze_caches_disable_interrupts();
    mmu_hal_map_region(0, MMU_TARGET_PSRAM0, vaddr, paddr, len, &mapped);
    const cache_bus_mask_t bus = cache_ll_l1_get_bus(0, vaddr, len);
    cache_ll_l1_enable_bus(0, bus);
#if !CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
    cache_ll_l1_enable_bus(1, bus);
#endif
    cache_hal_invalidate_addr(vaddr, len);
    esp_cache_unfreeze_caches_enable_interrupts();
}

static void IRAM_ATTR NOINLINE_ATTR vm_mmu_do_map_pages(uint32_t vaddr, const uint32_t *paddr, uint32_t pages)
{
    const uint32_t len = pages * SOLAR_OS_VM_PAGE_SIZE;
    uint32_t mapped = 0;
    esp_cache_freeze_caches_disable_interrupts();
    for (uint32_t i = 0; i < pages; i++) {
        mmu_hal_map_region(0, MMU_TARGET_PSRAM0, vaddr + i * SOLAR_OS_VM_PAGE_SIZE, paddr[i],
                           SOLAR_OS_VM_PAGE_SIZE, &mapped);
    }
    const cache_bus_mask_t bus = cache_ll_l1_get_bus(0, vaddr, len);
    cache_ll_l1_enable_bus(0, bus);
#if !CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
    cache_ll_l1_enable_bus(1, bus);
#endif
    cache_hal_invalidate_addr(vaddr, len);
    esp_cache_unfreeze_caches_enable_interrupts();
}

static void IRAM_ATTR NOINLINE_ATTR vm_mmu_do_unmap(uint32_t vaddr, uint32_t len)
{
    esp_cache_freeze_caches_disable_interrupts();
    mmu_hal_unmap_region(0, vaddr, len);
    esp_cache_unfreeze_caches_enable_interrupts();
}

void solar_os_vm_mmu_map(uintptr_t vaddr, uint32_t paddr, size_t pages)
{
    vm_mmu_do_map((uint32_t)vaddr, paddr, (uint32_t)(pages * SOLAR_OS_VM_PAGE_SIZE));
}

void solar_os_vm_mmu_map_pages(uintptr_t vaddr, const uint32_t *paddr, size_t pages)
{
    vm_mmu_do_map_pages((uint32_t)vaddr, paddr, (uint32_t)pages);
}

void solar_os_vm_mmu_unmap(uintptr_t vaddr, size_t pages)
{
    const size_t bytes = pages * SOLAR_OS_VM_PAGE_SIZE;
    /* Dirty lines must reach the physical page before the mapping goes away;
     * a line written back later would land wherever the page is reused. */
    solar_os_vm_mmu_flush((const void *)vaddr, bytes);
    vm_mmu_do_unmap((uint32_t)vaddr, (uint32_t)bytes);
}

/* ---- Step 0 spike ---------------------------------------------------------- */

#define SELFTEST_PAGES 4U
#define SELFTEST_STACK_BYTES 4096U
#define SELFTEST_LOG_BYTES 2048U

typedef struct {
    unsigned iterations;
    bool passed;
    size_t log_used;
    char *log;
    SemaphoreHandle_t done;
} selftest_t;

static uintptr_t selftest_window;

static void selftest_log(selftest_t *test, const char *format, ...)
{
    if (test->log_used >= SELFTEST_LOG_BYTES - 1U) return;
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(test->log + test->log_used, SELFTEST_LOG_BYTES - test->log_used, format, args);
    va_end(args);
    if (written > 0) {
        test->log_used += (size_t)written;
        if (test->log_used >= SELFTEST_LOG_BYTES) test->log_used = SELFTEST_LOG_BYTES - 1U;
    }
}

static uint32_t pattern_word(uint32_t seed, size_t index)
{
    uint32_t x = seed ^ ((uint32_t)index * 0x9e3779b9U);
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    return x;
}

static void fill(volatile uint32_t *words, uint32_t seed)
{
    for (size_t i = 0; i < SOLAR_OS_VM_PAGE_SIZE / 4U; i++) words[i] = pattern_word(seed, i);
}

/* Index of the first wrong word, or -1. */
static long check(const volatile uint32_t *words, uint32_t seed)
{
    for (size_t i = 0; i < SOLAR_OS_VM_PAGE_SIZE / 4U; i++) {
        if (words[i] != pattern_word(seed, i)) return (long)i;
    }
    return -1;
}

static bool expect(selftest_t *test, const char *what, const volatile uint32_t *words, uint32_t seed)
{
    const long bad = check(words, seed);
    if (bad < 0) return true;
    selftest_log(test, "FAIL %s: word %ld is %08" PRIx32 ", expected %08" PRIx32 "\n", what, bad,
                 words[bad], pattern_word(seed, (size_t)bad));
    return false;
}

static void selftest_run(selftest_t *test)
{
    void *pages[SELFTEST_PAGES] = {0};
    uint32_t paddr[SELFTEST_PAGES] = {0};
    bool ok = true;

    selftest_log(test, "free virtual window: %u KiB\n", (unsigned)(solar_os_vm_mmu_free_window() / 1024U));
    if (!selftest_window) {
        if (solar_os_vm_mmu_reserve(SELFTEST_PAGES * SOLAR_OS_VM_PAGE_SIZE, &selftest_window) != ESP_OK) {
            selftest_log(test, "FAIL could not reserve a %u KiB window\n",
                         (unsigned)(SELFTEST_PAGES * SOLAR_OS_VM_PAGE_SIZE / 1024U));
            return;
        }
    }
    selftest_log(test, "window at %08x\n", (unsigned)selftest_window);

    for (unsigned i = 0; i < SELFTEST_PAGES && ok; i++) {
        pages[i] = solar_os_memory_page_run_alloc(SOLAR_OS_VM_PAGE_SIZE, SOLAR_OS_VM_PAGE_SIZE);
        if (!pages[i] || solar_os_vm_mmu_paddr(pages[i], &paddr[i]) != ESP_OK) {
            selftest_log(test, "FAIL no 64 KiB-aligned PSRAM page %u\n", i);
            ok = false;
            break;
        }
        selftest_log(test, "page %u: heap %08x phys %08" PRIx32 "\n", i, (unsigned)(uintptr_t)pages[i], paddr[i]);
        fill(pages[i], 0x1000U + i);
        solar_os_vm_mmu_flush(pages[i], SOLAR_OS_VM_PAGE_SIZE);
    }

    volatile uint32_t *w0 = (volatile uint32_t *)selftest_window;
    if (ok) {
        /* 1. A heap page shows through the window. */
        solar_os_vm_mmu_map(selftest_window, paddr[0], 1);
        ok = expect(test, "map: window shows page 0", w0, 0x1000U);
    }
    if (ok) {
        /* 2. A write through the window reaches the heap alias. */
        fill(w0, 0x2000U);
        solar_os_vm_mmu_unmap(selftest_window, 1);
        solar_os_vm_mmu_flush(pages[0], SOLAR_OS_VM_PAGE_SIZE);
        ok = expect(test, "unmap: dirty window lines reach page 0", pages[0], 0x2000U);
    }
    if (ok) {
        /* 3. Remapping the same virtual page shows the other physical page. */
        solar_os_vm_mmu_map(selftest_window, paddr[0], 1);
        ok = expect(test, "remap: page 0 again", w0, 0x2000U);
        solar_os_vm_mmu_unmap(selftest_window, 1);
        solar_os_vm_mmu_map(selftest_window, paddr[1], 1);
        if (ok) ok = expect(test, "remap: window now shows page 1", w0, 0x1001U);
        solar_os_vm_mmu_unmap(selftest_window, 1);
    }
    if (ok) selftest_log(test, "basic checks passed\n");

    /* 4. Soak: shuffle all window pages over the physical pages, writing a new
     * pattern through the window each time and checking it via the heap. */
    uint32_t current[SELFTEST_PAGES];
    for (unsigned page = 0; page < SELFTEST_PAGES; page++) current[page] = 0x1000U + page;
    current[0] = 0x2000U;
    uint32_t seed = 0x5eed0000U;
    int64_t map_us = 0;
    unsigned remaps = 0;
    for (unsigned iteration = 0; ok && iteration < test->iterations; iteration++) {
        const unsigned rotate = iteration % SELFTEST_PAGES;
        for (unsigned slot = 0; slot < SELFTEST_PAGES; slot++) {
            const unsigned page = (slot + rotate) % SELFTEST_PAGES;
            const int64_t start = esp_timer_get_time();
            solar_os_vm_mmu_map(selftest_window + slot * SOLAR_OS_VM_PAGE_SIZE, paddr[page], 1);
            map_us += esp_timer_get_time() - start;
            remaps++;
        }
        for (unsigned slot = 0; slot < SELFTEST_PAGES && ok; slot++) {
            volatile uint32_t *window = (volatile uint32_t *)(selftest_window + slot * SOLAR_OS_VM_PAGE_SIZE);
            const unsigned page = (slot + rotate) % SELFTEST_PAGES;
            ok = expect(test, "soak: window shows the page's last pattern", window, current[page]);
            current[page] = seed + page;
            fill(window, current[page]);
        }
        const int64_t start = esp_timer_get_time();
        solar_os_vm_mmu_unmap(selftest_window, SELFTEST_PAGES);
        map_us += esp_timer_get_time() - start;
        for (unsigned page = 0; page < SELFTEST_PAGES && ok; page++) {
            solar_os_vm_mmu_flush(pages[page], SOLAR_OS_VM_PAGE_SIZE);
            ok = expect(test, "soak: heap alias shows the window write", pages[page], current[page]);
        }
        seed += 0x100U;
        if ((iteration & 15U) == 15U) vTaskDelay(1);
    }
    if (ok && test->iterations) {
        selftest_log(test, "soak passed: %u iterations, %u remaps, %u us per map/unmap\n",
                     test->iterations, remaps, remaps ? (unsigned)(map_us / remaps) : 0U);
    }
    for (unsigned i = 0; i < SELFTEST_PAGES; i++) solar_os_memory_free(pages[i]);
    test->passed = ok;
}

static void selftest_task(void *argument)
{
    selftest_t *test = argument;
    selftest_run(test);
    xSemaphoreGive(test->done);
    vTaskDelete(NULL);
}

bool solar_os_vm_mmu_selftest(unsigned iterations, solar_os_vm_mmu_print_fn print, void *user)
{
    /* Everything the frozen-cache sections touch lives in internal RAM. */
    selftest_t *test = heap_caps_calloc(1, sizeof(*test), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    char *log = heap_caps_calloc(1, SELFTEST_LOG_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    StackType_t *stack = heap_caps_malloc(SELFTEST_STACK_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    StaticTask_t *tcb = heap_caps_calloc(1, sizeof(*tcb), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    bool passed = false;
    if (test && log && stack && tcb) {
        test->iterations = iterations;
        test->log = log;
        test->done = xSemaphoreCreateBinary();
        if (test->done &&
            xTaskCreateStatic(selftest_task, "vm.selftest", SELFTEST_STACK_BYTES / sizeof(StackType_t),
                              test, 5, stack, tcb)) {
            xSemaphoreTake(test->done, portMAX_DELAY);
            /* Let the task finish deleting itself before its stack goes. */
            vTaskDelay(2);
            passed = test->passed;
            char *line = log;
            while (line && *line) {
                char *end = strchr(line, '\n');
                if (end) *end = '\0';
                print(user, line);
                line = end ? end + 1 : NULL;
            }
        } else {
            print(user, "FAIL could not start the internal-stack test task");
        }
        if (test->done) vSemaphoreDelete(test->done);
    } else {
        print(user, "FAIL not enough internal RAM for the test");
    }
    heap_caps_free(tcb);
    heap_caps_free(stack);
    heap_caps_free(log);
    heap_caps_free(test);
    return passed;
}

#include "solar_os_memory_vm.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "solar_os_memory.h"
#include "solar_os_memory_vm_mmu.h"
#include "solar_os_memory_vm_platform.h"
#include "solar_os_task.h"

/* ESP32-S3 side of the swap regions: physical pages from the PSRAM arena, a
 * reserved window on the data bus, and a worker task with an internal stack
 * that performs every MMU change while the caches are frozen. */

/* 8 MiB of window: room for regions totalling the swap device's size. */
#define VM_WINDOW_BYTES (8U * 1024U * 1024U)
/* Leave this much of the data bus for later esp_mmu_map users. */
#define VM_WINDOW_SPARE_BYTES (1024U * 1024U)
#define VM_RUN_PAGES_MAX 8U
#define VM_RUNS_MAX 64U
#define VM_TASK_STACK 3072U
#define VM_RECLAIM_PRIORITY 150U

static const char *TAG = "vm";

/* A run is one 64 KiB-aligned arena block of up to 8 pages. Pages are handed
 * out individually; the block goes back when none of its pages is in use. */
typedef struct {
    void *block;
    uint32_t paddr;
    uint8_t pages;
    uint8_t used;
} vm_run_t;

typedef enum { VM_OP_MAP, VM_OP_UNMAP } vm_op_t;

typedef struct {
    vm_op_t op;
    uintptr_t vaddr;
    const uint32_t *paddr;
    size_t pages;
} vm_request_t;

static vm_run_t runs[VM_RUNS_MAX];
static StaticSemaphore_t lock_storage, runs_lock_storage, request_lock_storage;
static StaticSemaphore_t ready_storage, done_storage;
static SemaphoreHandle_t vm_lock, runs_lock, request_lock;
static SemaphoreHandle_t request_ready, request_done;
static vm_request_t request;
static TaskHandle_t worker;
static solar_os_memory_reclaimer_t reclaimer;

/* ---- physical pages ---------------------------------------------------------- */

static bool run_add(size_t pages)
{
    size_t slot = 0;
    while (slot < VM_RUNS_MAX && runs[slot].block) slot++;
    if (slot == VM_RUNS_MAX) return false;
    void *block = solar_os_memory_page_run_alloc(pages * SOLAR_OS_VM_PAGE_SIZE, SOLAR_OS_VM_PAGE_SIZE);
    if (!block) return false;
    uint32_t paddr = 0;
    bool linear = solar_os_vm_mmu_paddr(block, &paddr) == ESP_OK;
    for (size_t i = 1; linear && i < pages; i++) {
        uint32_t next = 0;
        linear = solar_os_vm_mmu_paddr((const uint8_t *)block + i * SOLAR_OS_VM_PAGE_SIZE, &next) == ESP_OK &&
                 next == paddr + i * SOLAR_OS_VM_PAGE_SIZE;
    }
    if (!linear) {
        solar_os_memory_free(block);
        return false;
    }
    /* Earlier owners of this memory may have dirty lines under the heap
     * address; flush them so they never land on top of region data. */
    solar_os_vm_mmu_flush(block, pages * SOLAR_OS_VM_PAGE_SIZE);
    runs[slot] = (vm_run_t){.block = block, .paddr = paddr, .pages = (uint8_t)pages};
    return true;
}

static size_t take_free_pages(size_t count, uint32_t *paddr)
{
    size_t got = 0;
    for (size_t r = 0; r < VM_RUNS_MAX && got < count; r++) {
        for (size_t page = 0; runs[r].block && page < runs[r].pages && got < count; page++) {
            if (!(runs[r].used & (1U << page))) {
                runs[r].used |= (uint8_t)(1U << page);
                paddr[got++] = runs[r].paddr + page * SOLAR_OS_VM_PAGE_SIZE;
            }
        }
    }
    return got;
}

static size_t page_alloc(size_t count, uint32_t *paddr)
{
    xSemaphoreTake(runs_lock, portMAX_DELAY);
    size_t got = take_free_pages(count, paddr);
    size_t size = VM_RUN_PAGES_MAX;
    while (got < count && size) {
        const size_t want = count - got < size ? count - got : size;
        if (run_add(want)) got += take_free_pages(count - got, paddr + got);
        else size = want / 2U;
    }
    xSemaphoreGive(runs_lock);
    return got;
}

static void page_free(uint32_t paddr)
{
    void *release = NULL;
    xSemaphoreTake(runs_lock, portMAX_DELAY);
    for (size_t r = 0; r < VM_RUNS_MAX; r++) {
        if (runs[r].block && paddr >= runs[r].paddr &&
            paddr < runs[r].paddr + runs[r].pages * SOLAR_OS_VM_PAGE_SIZE) {
            runs[r].used &= (uint8_t)~(1U << ((paddr - runs[r].paddr) / SOLAR_OS_VM_PAGE_SIZE));
            if (!runs[r].used) {
                release = runs[r].block;
                runs[r] = (vm_run_t){0};
            }
            break;
        }
    }
    xSemaphoreGive(runs_lock);
    solar_os_memory_free(release);
}

/* ---- MMU worker ------------------------------------------------------------- */

static void worker_task(void *argument)
{
    (void)argument;
    for (;;) {
        xSemaphoreTake(request_ready, portMAX_DELAY);
        if (request.op == VM_OP_MAP) solar_os_vm_mmu_map_pages(request.vaddr, request.paddr, request.pages);
        else solar_os_vm_mmu_unmap(request.vaddr, request.pages);
        xSemaphoreGive(request_done);
    }
}

static void run_on_worker(vm_op_t op, uintptr_t vaddr, const uint32_t *paddr, size_t pages)
{
    xSemaphoreTake(request_lock, portMAX_DELAY);
    request = (vm_request_t){.op = op, .vaddr = vaddr, .paddr = paddr, .pages = pages};
    xSemaphoreGive(request_ready);
    xSemaphoreTake(request_done, portMAX_DELAY);
    xSemaphoreGive(request_lock);
}

static void map(uintptr_t vaddr, const uint32_t *paddr, size_t pages)
{
    run_on_worker(VM_OP_MAP, vaddr, paddr, pages);
}

static void unmap(uintptr_t vaddr, size_t pages)
{
    run_on_worker(VM_OP_UNMAP, vaddr, NULL, pages);
}

/* ---- the rest of the platform ----------------------------------------------- */

static void lock(void) { xSemaphoreTake(vm_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(vm_lock); }
static void yield(void) { vTaskDelay(1); }
static int64_t now_us(void) { return esp_timer_get_time(); }

/* Region records and page tables are read while the caches are frozen. */
static void *meta_alloc(size_t bytes)
{
    return solar_os_memory_calloc(1, bytes, SOLAR_OS_MEMORY_INTERNAL_CRITICAL, "vm.meta");
}

static void pressure(size_t bytes, const char *owner)
{
    const solar_os_memory_pressure_request_t pressure_request = {
        /* Pages are 64 KiB-aligned runs: a free block of the right size at
         * the wrong place does not satisfy them. */
        .size = bytes, .alignment = SOLAR_OS_VM_PAGE_SIZE, .capabilities = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
        .memory_class = SOLAR_OS_MEMORY_EXTERNAL_REQUIRED, .tag = owner,
    };
    solar_os_memory_pressure(&pressure_request);
}

static const solar_os_vm_platform_t platform = {
    .page_alloc = page_alloc, .page_free = page_free, .map = map, .unmap = unmap,
    .lock = lock, .unlock = unlock, .yield = yield, .now_us = now_us,
    .meta_alloc = meta_alloc, .meta_free = solar_os_memory_free, .pressure = pressure,
};

static size_t reclaim(const solar_os_memory_pressure_request_t *pressure_request, void *user)
{
    (void)user;
    /* A NULL request asks for everything that can go. */
    return solar_os_vm_swap_out_idle(pressure_request ? pressure_request->size : SIZE_MAX);
}

void solar_os_memory_vm_init(void)
{
    if (worker) return;
    const size_t free_window = solar_os_vm_mmu_free_window();
    size_t window = free_window > VM_WINDOW_SPARE_BYTES ? free_window - VM_WINDOW_SPARE_BYTES : 0U;
    if (window > VM_WINDOW_BYTES) window = VM_WINDOW_BYTES;
    window -= window % SOLAR_OS_VM_PAGE_SIZE;
    uintptr_t base = 0;
    if (!window || solar_os_vm_mmu_reserve(window, &base) != ESP_OK) {
        ESP_LOGW(TAG, "no virtual window for swap regions (%u KiB free)", (unsigned)(free_window / 1024U));
        return;
    }
    vm_lock = xSemaphoreCreateMutexStatic(&lock_storage);
    runs_lock = xSemaphoreCreateMutexStatic(&runs_lock_storage);
    request_lock = xSemaphoreCreateMutexStatic(&request_lock_storage);
    request_ready = xSemaphoreCreateBinaryStatic(&ready_storage);
    request_done = xSemaphoreCreateBinaryStatic(&done_storage);
    if (solar_os_task_create_pinned_internal(worker_task, "vm", VM_TASK_STACK, NULL,
                                             configMAX_PRIORITIES - 2U, &worker, tskNO_AFFINITY,
                                             SOLAR_OS_TASK_ROLE_SYSTEM) != pdPASS) {
        ESP_LOGE(TAG, "could not start the MMU worker");
        worker = NULL;
        return;
    }
    if (!solar_os_vm_core_init(&platform, base, window / SOLAR_OS_VM_PAGE_SIZE)) {
        ESP_LOGE(TAG, "could not start swap regions");
        return;
    }
    reclaimer = (solar_os_memory_reclaimer_t){
        .owner = "vm.swap", .reclaim = reclaim, .priority = VM_RECLAIM_PRIORITY,
    };
    (void)solar_os_memory_register_reclaimer(&reclaimer);
    ESP_LOGI(TAG, "swap regions: %u KiB window at %08x", (unsigned)(window / 1024U), (unsigned)base);
}

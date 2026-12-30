#include "solar_os_app_memory.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "solar_os_vm_heap.h"

/* Each attempt to bring memory in runs a memory-pressure pass, which drops
 * other programs' caches. Events arrive every few milliseconds, so attempts
 * that do not wait keep this distance. */
#define APP_MEMORY_RETRY_TICKS pdMS_TO_TICKS(500)

/* One record per running application that asked for swappable memory or was
 * pinned. The list is short: applications that are open at the same time. */
typedef struct app_memory {
    struct app_memory *next;
    const solar_os_app_t *app;
    solar_os_vm_heap_t *heap;
    bool pinned;
    bool missed_resume;
    bool failed;
    TickType_t failed_at;
} app_memory_t;

static app_memory_t *app_memories;
static portMUX_TYPE app_memories_lock = portMUX_INITIALIZER_UNLOCKED;

/* A record stays valid while its application runs: only the host that stops
 * the application removes it. */
static app_memory_t *app_memory_find(const solar_os_app_t *app)
{
    portENTER_CRITICAL(&app_memories_lock);
    app_memory_t *memory = app_memories;
    while (memory && memory->app != app) memory = memory->next;
    portEXIT_CRITICAL(&app_memories_lock);
    return memory;
}

static app_memory_t *app_memory_get(const solar_os_app_t *app)
{
    app_memory_t *memory = app_memory_find(app);
    if (memory) return memory;
    memory = solar_os_memory_calloc(1, sizeof(*memory), SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, "app.memory");
    if (!memory) return NULL;
    memory->app = app;
    portENTER_CRITICAL(&app_memories_lock);
    memory->next = app_memories;
    app_memories = memory;
    portEXIT_CRITICAL(&app_memories_lock);
    return memory;
}

static bool class_may_swap(solar_os_memory_class_t memory_class)
{
    return memory_class == SOLAR_OS_MEMORY_EXTERNAL_REQUIRED ||
        memory_class == SOLAR_OS_MEMORY_EXTERNAL_PREFERRED ||
        memory_class == SOLAR_OS_MEMORY_TRANSIENT;
}

void *solar_os_app_memory_alloc(const solar_os_app_t *app, size_t bytes,
                                solar_os_memory_class_t memory_class, const char *tag)
{
    app_memory_t *memory = app && app->state_slot && bytes && class_may_swap(memory_class) ?
        app_memory_get(app) : NULL;
    /* Swap can be turned on while the application runs. */
    if (memory && !memory->heap) memory->heap = solar_os_vm_heap_create(app->name);
    void *pointer = memory ? solar_os_vm_heap_alloc(memory->heap, bytes) : NULL;
    return pointer ? pointer : solar_os_memory_alloc(bytes, memory_class, tag);
}

void *solar_os_app_memory_calloc(const solar_os_app_t *app, size_t count, size_t bytes,
                                 solar_os_memory_class_t memory_class, const char *tag)
{
    if (!count || !bytes || count > SIZE_MAX / bytes) return NULL;
    void *pointer = solar_os_app_memory_alloc(app, count * bytes, memory_class, tag);
    if (pointer) memset(pointer, 0, count * bytes);
    return pointer;
}

void *solar_os_app_memory_realloc(const solar_os_app_t *app, void *pointer, size_t bytes,
                                  solar_os_memory_class_t memory_class, const char *tag)
{
    return pointer ? solar_os_memory_realloc(pointer, bytes, memory_class, tag) :
        solar_os_app_memory_alloc(app, bytes, memory_class, tag);
}

void solar_os_app_memory_pin(const solar_os_app_t *app)
{
    app_memory_t *memory = app ? app_memory_get(app) : NULL;
    if (memory) memory->pinned = true;
}

bool solar_os_app_memory_swappable(const solar_os_app_t *app)
{
    app_memory_t *memory = app_memory_find(app);
    return memory && memory->heap && !memory->pinned;
}

bool solar_os_app_memory_enter(const solar_os_app_t *app, uint32_t wait_ms)
{
    app_memory_t *memory = app_memory_find(app);
    if (!memory || solar_os_vm_heap_entered(memory->heap)) return true;
    if (!wait_ms && memory->failed &&
        xTaskGetTickCount() - memory->failed_at < APP_MEMORY_RETRY_TICKS) return false;
    memory->failed = !solar_os_vm_heap_enter(memory->heap, wait_ms);
    memory->failed_at = xTaskGetTickCount();
    return !memory->failed;
}

void solar_os_app_memory_leave(const solar_os_app_t *app)
{
    app_memory_t *memory = app_memory_find(app);
    if (memory && !memory->pinned) solar_os_vm_heap_leave(memory->heap);
}

bool solar_os_app_memory_entered(const solar_os_app_t *app)
{
    app_memory_t *memory = app_memory_find(app);
    return !memory || solar_os_vm_heap_entered(memory->heap);
}

void solar_os_app_memory_miss_resume(const solar_os_app_t *app)
{
    app_memory_t *memory = app_memory_find(app);
    if (memory) memory->missed_resume = true;
}

bool solar_os_app_memory_take_missed_resume(const solar_os_app_t *app)
{
    app_memory_t *memory = app_memory_find(app);
    if (!memory || !memory->missed_resume) return false;
    memory->missed_resume = false;
    return true;
}

void solar_os_app_memory_release(const solar_os_app_t *app)
{
    app_memory_t *memory = NULL;
    portENTER_CRITICAL(&app_memories_lock);
    for (app_memory_t **link = &app_memories; *link; link = &(*link)->next) {
        if ((*link)->app == app) {
            memory = *link;
            *link = memory->next;
            break;
        }
    }
    portEXIT_CRITICAL(&app_memories_lock);
    if (!memory) return;
    solar_os_vm_heap_destroy(memory->heap);
    solar_os_memory_free(memory);
}

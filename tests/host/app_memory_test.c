/* The application lifecycle around swappable application memory: src/solar_os.c
 * and solar_os_app_memory.c, with a heap that can refuse to come back. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "solar_os.h"
#include "solar_os_app_memory.h"
#include "solar_os_log.h"
#include "solar_os_shell_io.h"
#include "solar_os_vm_heap.h"

/* ---- surroundings ------------------------------------------------------------ */

static TickType_t ticks;
TickType_t xTaskGetTickCount(void) { return ticks; }
void vTaskDelay(TickType_t delay) { ticks += delay; }
bool solar_os_shutdown_requested(void) { return false; }
const char *esp_err_to_name(esp_err_t error) { (void)error; return "error"; }
esp_err_t solar_os_log_write(solar_os_log_level_t level, const char *tag, const char *format, ...)
{ (void)level; (void)tag; (void)format; return ESP_OK; }
void solar_os_shell_io_capture_output(solar_os_shell_io_t *io, solar_os_context_t *ctx)
{ (void)io; (void)ctx; }

static unsigned ordinary;
void *solar_os_memory_alloc(size_t bytes, solar_os_memory_class_t memory_class, const char *tag)
{ (void)memory_class; (void)tag; ordinary++; return malloc(bytes); }
void *solar_os_memory_calloc(size_t count, size_t bytes, solar_os_memory_class_t memory_class, const char *tag)
{ (void)memory_class; (void)tag; return calloc(count, bytes); }
void solar_os_memory_free(void *pointer) { free(pointer); }

/* A heap of one block, which tells whether anyone may touch it. */
struct solar_os_vm_heap { bool entered; void *block; };
static bool swap_ready = true, room = true;
static unsigned heaps, enter_calls;
static uint32_t last_wait;
solar_os_vm_heap_t *solar_os_vm_heap_create(const char *owner)
{
    assert(owner);
    if (!swap_ready) return NULL;
    solar_os_vm_heap_t *heap = calloc(1, sizeof(*heap));
    heap->entered = true;
    heaps++;
    return heap;
}
void solar_os_vm_heap_destroy(solar_os_vm_heap_t *heap)
{ if (heap) { free(heap->block); free(heap); heaps--; } }
void *solar_os_vm_heap_alloc(solar_os_vm_heap_t *heap, size_t bytes)
{ return heap && heap->entered && !heap->block ? heap->block = malloc(bytes) : NULL; }
bool solar_os_vm_heap_enter(solar_os_vm_heap_t *heap, uint32_t wait_ms)
{
    if (!heap || heap->entered) return true;
    enter_calls++;
    last_wait = wait_ms;
    return heap->entered = room;
}
void solar_os_vm_heap_leave(solar_os_vm_heap_t *heap) { if (heap) heap->entered = false; }
bool solar_os_vm_heap_entered(const solar_os_vm_heap_t *heap) { return !heap || heap->entered; }

/* ---- an application that uses its memory in every callback -------------------- */

static const solar_os_app_t app;
static solar_os_context_t ctx;
static char *text;
static void *state;
static unsigned resumes, suspends, stops, events, titles;
static void touch(void)
{
    assert(solar_os_app_memory_entered(&app));
    assert(!strcmp(text, "document"));
}
static esp_err_t start(solar_os_context_t *context)
{
    (void)context;
    text = solar_os_app_memory_calloc(solar_os_application_descriptor(), 1, 64,
                                      SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, "text");
    assert(text && !text[0] && !text[63]);
    strcpy(text, "document");
    return ESP_OK;
}
static void stop(solar_os_context_t *context) { (void)context; touch(); stops++; }
static void suspend(solar_os_context_t *context) { (void)context; touch(); suspends++; }
static void resume(solar_os_context_t *context) { (void)context; touch(); resumes++; }
static bool event(solar_os_context_t *context, const solar_os_event_t *input)
{ (void)context; (void)input; touch(); events++; return true; }
static void title(solar_os_context_t *context, char *out, size_t size)
{ (void)context; touch(); titles++; snprintf(out, size, "%s", text); }
static const solar_os_app_t app = {
    .name = "app", .app_class = SOLAR_OS_APP_CLASS_TUI, .start = start, .stop = stop,
    .suspend = suspend, .resume = resume, .event = event, .title = title,
    .state_slot = &state, .state_size = 1, .state_storage = SOLAR_OS_APP_STATE_TRANSIENT,
};
static const solar_os_event_t tick = {.type = SOLAR_OS_EVENT_TICK};

static void begin(void)
{
    resumes = suspends = stops = events = titles = enter_calls = ordinary = 0;
    room = true;
    assert(solar_os_app_start(&app, &ctx) == ESP_OK);
}

static void test_suspended_memory_may_leave_and_returns(void)
{
    begin();
    assert(heaps == 1 && !ordinary && solar_os_app_memory_swappable(&app));
    assert(solar_os_app_event(&app, &ctx, &tick) && !enter_calls);
    solar_os_app_suspend(&app, &ctx);
    assert(suspends == 1 && !solar_os_app_memory_entered(&app));

    /* A list of sessions asks for titles, and must not keep the memory in. */
    char name[16] = "";
    solar_os_app_title(&app, &ctx, name, sizeof(name));
    assert(!strcmp(name, "document") && last_wait == 0 && !solar_os_app_memory_entered(&app));
    room = false;
    solar_os_app_title(&app, &ctx, name, sizeof(name));
    assert(titles == 1);

    room = true;
    solar_os_app_resume(&app, &ctx);
    assert(resumes == 1 && last_wait > 0 && solar_os_app_memory_entered(&app));
    solar_os_app_stop(&app, &ctx);
    assert(stops == 1 && !heaps);
}

static void test_missed_resume_is_made_up_for(void)
{
    begin();
    solar_os_app_suspend(&app, &ctx);
    room = false;
    solar_os_app_resume(&app, &ctx);
    assert(!resumes);
    /* Events are dropped, and do not cause a pressure pass each. */
    ticks += 1000;
    enter_calls = 0;
    for (int i = 0; i < 100; i++) assert(!solar_os_app_event(&app, &ctx, &tick));
    assert(enter_calls == 1 && !events);

    /* Leaving again without having run is not a second suspend. */
    solar_os_app_suspend(&app, &ctx);
    assert(suspends == 1);
    solar_os_app_resume(&app, &ctx);

    room = true;
    ticks += 1000;
    assert(solar_os_app_event(&app, &ctx, &tick) && resumes == 1 && events == 1);
    assert(solar_os_app_event(&app, &ctx, &tick) && resumes == 1 && events == 2);
    solar_os_app_stop(&app, &ctx);
    assert(!heaps);
}

static void test_stop_waits_for_the_memory(void)
{
    begin();
    solar_os_app_suspend(&app, &ctx);
    room = false;
    assert(!solar_os_app_stop_checked(&app, &ctx) && !stops && heaps == 1);
    room = true;
    assert(solar_os_app_stop_checked(&app, &ctx) && stops == 1 && !heaps);
}

static void test_pinned_and_ordinary_memory_stay(void)
{
    begin();
    solar_os_app_memory_pin(&app);
    solar_os_app_suspend(&app, &ctx);
    assert(suspends == 1 && solar_os_app_memory_entered(&app) && !solar_os_app_memory_swappable(&app));
    solar_os_app_stop(&app, &ctx);

    swap_ready = false;
    begin();
    assert(!heaps && ordinary == 1);
    solar_os_app_suspend(&app, &ctx);
    solar_os_app_resume(&app, &ctx);
    solar_os_app_stop(&app, &ctx);
    assert(resumes == 1 && stops == 1);
    free(text);
    swap_ready = true;

    /* No owner, and internal RAM: never swappable. */
    void *pointer = solar_os_app_memory_alloc(NULL, 8, SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, "x");
    solar_os_memory_free(pointer);
    pointer = solar_os_app_memory_alloc(&app, 8, SOLAR_OS_MEMORY_INTERNAL_CRITICAL, "x");
    solar_os_memory_free(pointer);
    /* An application that several sessions can run at once. */
    static const solar_os_app_t shared = {.name = "shell", .app_class = SOLAR_OS_APP_CLASS_TUI};
    pointer = solar_os_app_memory_alloc(&shared, 8, SOLAR_OS_MEMORY_EXTERNAL_PREFERRED, "x");
    solar_os_memory_free(pointer);
    assert(!heaps);
}

int main(void)
{
    test_suspended_memory_may_leave_and_returns();
    test_missed_resume_is_made_up_for();
    test_stop_waits_for_the_memory();
    test_pinned_and_ordinary_memory_stay();
    puts("app memory passed");
    return 0;
}

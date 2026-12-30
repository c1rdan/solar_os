#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "solar_os.h"
#include "solar_os_memory.h"

/* Application memory that can be swapped out while the application is
 * suspended.
 *
 * An application allocates with solar_os_app_memory_alloc() and frees as
 * usual. The kernel does the rest: src/solar_os.c brings the memory in before
 * it calls the application and lets it go after the suspend callback.
 *
 * Only the application's own code may use this memory. A buffer that a job, a
 * driver, DMA or another task may still touch after the suspend callback
 * returned must come from solar_os_memory_alloc(); an application that cannot
 * tell calls solar_os_app_memory_pin().
 *
 * It is for applications with a state_slot, which run once at a time. Several
 * sessions can run any other application (the shell), and suspending one of
 * them must not take the memory of the rest; those get ordinary memory.
 *
 * Without swap, these functions are solar_os_memory_alloc() and nothing else. */

/* app is the application that owns the memory, usually
 * solar_os_application_descriptor(), which is NULL in tasks that are not
 * running an application callback. NULL, a class that asks for internal RAM,
 * and a lack of swap all give ordinary memory. Free with
 * solar_os_memory_free(), resize with solar_os_memory_realloc(). */
void *solar_os_app_memory_alloc(const solar_os_app_t *app, size_t bytes,
                                solar_os_memory_class_t memory_class, const char *tag);
void *solar_os_app_memory_calloc(const solar_os_app_t *app, size_t count, size_t bytes,
                                 solar_os_memory_class_t memory_class, const char *tag);
/* Allocates when pointer is NULL, otherwise solar_os_memory_realloc(). */
void *solar_os_app_memory_realloc(const solar_os_app_t *app, void *pointer, size_t bytes,
                                  solar_os_memory_class_t memory_class, const char *tag);
/* Keep the application's memory resident from now until it stops. */
void solar_os_app_memory_pin(const solar_os_app_t *app);

/* True when the application's memory is swapped out instead of being released
 * piece by piece under memory pressure. */
bool solar_os_app_memory_swappable(const solar_os_app_t *app);

/* ---- for the application lifecycle in src/solar_os.c ------------------------- */

/* Before a callback. False when the memory did not come back within wait_ms;
 * the application must not run then. */
bool solar_os_app_memory_enter(const solar_os_app_t *app, uint32_t wait_ms);
/* The application is suspended: its memory may go. */
void solar_os_app_memory_leave(const solar_os_app_t *app);
/* True while the memory is in use, or the application has none. */
bool solar_os_app_memory_entered(const solar_os_app_t *app);
/* Remember that the resume callback could not run; take_missed_resume() is
 * true once, when it should be made up for. */
void solar_os_app_memory_miss_resume(const solar_os_app_t *app);
bool solar_os_app_memory_take_missed_resume(const solar_os_app_t *app);
/* The application stopped. Frees what it left behind. */
void solar_os_app_memory_release(const solar_os_app_t *app);

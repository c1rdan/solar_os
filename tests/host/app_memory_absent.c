/* solar_os_app_memory.h for tests of the application lifecycle that do not
 * swap: every application's memory is always there. */
#include "solar_os_app_memory.h"

bool solar_os_app_memory_enter(const solar_os_app_t *app, uint32_t wait_ms)
{ (void)app; (void)wait_ms; return true; }
void solar_os_app_memory_leave(const solar_os_app_t *app) { (void)app; }
bool solar_os_app_memory_entered(const solar_os_app_t *app) { (void)app; return true; }
void solar_os_app_memory_miss_resume(const solar_os_app_t *app) { (void)app; }
bool solar_os_app_memory_take_missed_resume(const solar_os_app_t *app) { (void)app; return false; }
void solar_os_app_memory_release(const solar_os_app_t *app) { (void)app; }

/* Tests that link src/solar_os.c have the real one. */
__attribute__((weak)) const solar_os_app_t *solar_os_application_descriptor(void) { return NULL; }
void *solar_os_app_memory_alloc(const solar_os_app_t *app, size_t bytes,
                                solar_os_memory_class_t memory_class, const char *tag)
{ (void)app; return solar_os_memory_alloc(bytes, memory_class, tag); }
void *solar_os_app_memory_calloc(const solar_os_app_t *app, size_t count, size_t bytes,
                                 solar_os_memory_class_t memory_class, const char *tag)
{ (void)app; return solar_os_memory_calloc(count, bytes, memory_class, tag); }
void *solar_os_app_memory_realloc(const solar_os_app_t *app, void *pointer, size_t bytes,
                                  solar_os_memory_class_t memory_class, const char *tag)
{ (void)app; return solar_os_memory_realloc(pointer, bytes, memory_class, tag); }

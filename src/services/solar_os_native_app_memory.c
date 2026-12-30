#include "solar_os_native_app_memory.h"

#include "solar_os.h"
#include "solar_os_app_memory.h"
#include "solar_os_native_media.h"

/* solar_os_application_descriptor() is the program in its own task and NULL in
 * a task that the program started, which then gets ordinary memory. */

static void *alloc_class(size_t bytes, uint32_t memory_class, const char *tag)
{
    if (memory_class >= SOLAR_OS_MEMORY_CLASS_COUNT) return NULL;
    return solar_os_app_memory_alloc(solar_os_application_descriptor(), bytes, memory_class, tag);
}

static void *calloc_class(size_t count, size_t bytes, uint32_t memory_class, const char *tag)
{
    if (memory_class >= SOLAR_OS_MEMORY_CLASS_COUNT) return NULL;
    return solar_os_app_memory_calloc(solar_os_application_descriptor(), count, bytes,
                                      memory_class, tag);
}

static void *realloc_class(void *buffer, size_t bytes, uint32_t memory_class, const char *tag)
{
    if (!bytes) {
        solar_os_memory_free(buffer);
        return NULL;
    }
    if (memory_class >= SOLAR_OS_MEMORY_CLASS_COUNT) return NULL;
    return solar_os_app_memory_realloc(solar_os_application_descriptor(), buffer, bytes,
                                       memory_class, tag);
}

static void *alloc(size_t bytes)
{
    return bytes ? alloc_class(bytes, SOLAR_OS_MEMORY_EXTERNAL_REQUIRED, "native.buffer") : NULL;
}

const void *solar_os_native_app_memory_service(uint32_t abi, uint32_t minimum)
{
    static solar_os_native_memory_api_v1_t service;
    const solar_os_native_memory_api_v1_t *ordinary =
        solar_os_native_media_get_service("memory", abi, minimum);
    if (!ordinary) return NULL;
    /* Freeing, internal RAM and movable buffers stay as they are. Programs that
     * start at the same time write the same values here. */
    solar_os_native_memory_api_v1_t table = *ordinary;
    table.alloc = alloc;
    table.alloc_class = alloc_class;
    table.calloc_class = calloc_class;
    table.realloc_class = realloc_class;
    service = table;
    return &service;
}

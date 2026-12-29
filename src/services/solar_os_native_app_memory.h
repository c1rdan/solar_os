#pragma once

#include <stdint.h>

/* The memory service for a foreground program whose memory may be swapped out
 * while it is suspended. It is the ordinary "memory" service, except that the
 * program's own task allocates from the program's memory
 * (solar_os_app_memory.h). NULL when the ordinary service has no such version. */
const void *solar_os_native_app_memory_service(uint32_t abi_version,
                                               uint32_t minimum_struct_size);

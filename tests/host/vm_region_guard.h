#pragma once
#include <stdbool.h>
/* Set to make every region that is out stay out, as with no PSRAM to spare. */
extern bool vm_region_guard_full;
/* Regions that exist, and how often one came in. */
extern unsigned vm_region_guard_live, vm_region_guard_swap_ins;

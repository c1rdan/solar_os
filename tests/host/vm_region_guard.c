/* Swap regions for testing their users: the memory of a region that nobody has
 * entered is not accessible, and its address never changes. A user that
 * forgets to enter a region crashes here at once, not only when the region
 * happens to be swapped out. Link it with
 * -DSOLAR_OS_PACKAGE_SERVICE_MEMORY_VM=1. */
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "solar_os_memory_vm.h"
#include "vm_region_guard.h"

struct solar_os_vm_region { size_t bytes; void *base; unsigned enters; };
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;
bool vm_region_guard_full;
unsigned vm_region_guard_live, vm_region_guard_swap_ins;

bool solar_os_vm_swap_ready(void) { return true; }
solar_os_vm_region_t *solar_os_vm_region_create(size_t bytes, const char *owner,
                                                solar_os_vm_lost_fn lost, void *user)
{
    (void)lost; (void)user;
    assert(bytes && owner);
    solar_os_vm_region_t *region = calloc(1, sizeof(*region));
    region->bytes = bytes;
    region->base = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(region->base != MAP_FAILED);
    /* New regions are not zeroed. */
    for (size_t i = 0; i < bytes; i++) ((unsigned char *)region->base)[i] = 0xa5;
    assert(!mprotect(region->base, bytes, PROT_NONE));
    pthread_mutex_lock(&guard); vm_region_guard_live++; pthread_mutex_unlock(&guard);
    return region;
}
void solar_os_vm_region_destroy(solar_os_vm_region_t *region)
{
    if (!region) return;
    assert(!munmap(region->base, region->bytes));
    free(region);
    pthread_mutex_lock(&guard); vm_region_guard_live--; pthread_mutex_unlock(&guard);
}
void *solar_os_vm_region_base(const solar_os_vm_region_t *region) { return region ? region->base : NULL; }
bool solar_os_vm_region_enter(solar_os_vm_region_t *region, uint32_t wait_ms)
{
    if (!region) return true;
    pthread_mutex_lock(&guard);
    bool entered = region->enters || !vm_region_guard_full;
    /* Waiting without a limit for memory that never comes is a hang. */
    assert(entered || wait_ms != UINT32_MAX);
    if (entered && region->enters++ == 0) {
        vm_region_guard_swap_ins++;
        assert(!mprotect(region->base, region->bytes, PROT_READ | PROT_WRITE));
    }
    pthread_mutex_unlock(&guard);
    return entered;
}
void solar_os_vm_region_leave(solar_os_vm_region_t *region)
{
    if (!region) return;
    pthread_mutex_lock(&guard);
    assert(region->enters);
    if (--region->enters == 0) assert(!mprotect(region->base, region->bytes, PROT_NONE));
    pthread_mutex_unlock(&guard);
}

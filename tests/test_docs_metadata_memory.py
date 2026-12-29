from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from test_foreground_presenter import production_functions

ROOT = Path(__file__).resolve().parents[1]

# A swap region whose memory is always there: it records entering, leaving and
# losing, which is what the docs index must get right.
FAKE_REGION = r'''
#define DOCS_INDEX_SWAP_IN_WAIT_MS 3000U
typedef struct solar_os_vm_region solar_os_vm_region_t;
typedef void (*solar_os_vm_lost_fn)(solar_os_vm_region_t *region, void *user);
struct solar_os_vm_region { void *base; unsigned enters; bool lost; solar_os_vm_lost_fn lost_fn; void *lost_user; };
static bool regions_available;
static unsigned regions_live;
static inline solar_os_vm_region_t *solar_os_vm_region_create(size_t bytes, const char *owner,
    solar_os_vm_lost_fn lost, void *user)
{
    assert(!strcmp(owner, "docs") && lost);
    if (!regions_available) return NULL;
    solar_os_vm_region_t *r = calloc(1, sizeof(*r));
    r->base = malloc(bytes); r->lost_fn = lost; r->lost_user = user; regions_live++;
    return r;
}
static inline void *solar_os_vm_region_base(const solar_os_vm_region_t *r) { return r ? r->base : NULL; }
static inline bool solar_os_vm_region_enter(solar_os_vm_region_t *r, uint32_t wait)
{ (void)wait; if (!r) return true; if (r->lost) return false; r->enters++; return true; }
static inline void solar_os_vm_region_leave(solar_os_vm_region_t *r) { if (r) { assert(r->enters); r->enters--; } }
static inline void solar_os_vm_region_destroy(solar_os_vm_region_t *r)
{ if (r) { assert(!r->enters); free(r->base); free(r); regions_live--; } }
/* The swap device goes away while the region is swapped out. */
static inline void region_lose(solar_os_vm_region_t *r) { assert(!r->enters); r->lost = true; r->lost_fn(r, r->lost_user); }
'''


class DocsMetadataMemoryTest(unittest.TestCase):
    def test_catalog_validation_reads_each_id_once_and_rejects_duplicates(self):
        source = (ROOT / 'src/services/solar_os_docs.c').read_text()
        functions = production_functions(source, ('docs_validate_catalog_page', 'docs_compare_page_ids',
                                                   'docs_validate_catalog_pages'))
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_err.h"
#define SOLAR_OS_DOCS_PAGE_COUNT_MAX 1024U
#define SOLAR_OS_CRYPTO_SHA256_HEX_LEN 65U
#define SOLAR_OS_MEMORY_EXTERNAL_PREFERRED 1
typedef struct { char id[64]; bool invalid, invalid_packages; } solar_os_json_value_t;
typedef struct { const char *id; } solar_os_manual_page_t;
typedef struct { size_t page_count, index_count, index_bytes; } docs_catalog_t;
typedef struct { const char *json; size_t len; } docs_pages_t;
typedef char docs_page_id_t[64];
typedef struct { docs_page_id_t *ids; size_t capacity; docs_catalog_t *info; } docs_page_ids_t;
typedef esp_err_t (*solar_os_json_element_fn)(const solar_os_json_value_t *, size_t, bool *, void *);
static solar_os_json_value_t pages[1024];
static size_t reads, allocations;
static bool fail_alloc;
static void *solar_os_memory_alloc(size_t n, unsigned cls, const char *tag)
{ assert(cls == 1 && !strcmp(tag, "docs.ids")); if (fail_alloc) return NULL; allocations++; return malloc(n); }
static void solar_os_memory_free(void *p) { if (p) { assert(allocations); allocations--; free(p); } }
/* The pages stream past one at a time, as the JSON scanner delivers them. */
static esp_err_t solar_os_json_array_for_each(const char *array, size_t len,
    solar_os_json_element_fn visit, void *user, size_t *count)
{
    const solar_os_json_value_t *p = (const solar_os_json_value_t *)(const void *)array;
    bool stop = false;
    for (*count = 0; *count < len && !stop; (*count)++) {
        reads++;
        const esp_err_t err = visit(p + *count, *count, &stop, user);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
static esp_err_t docs_page_metadata(const solar_os_json_value_t *p, char *id, size_t id_len,
    char *relative, size_t relative_len, char *sha, uint32_t *size)
{ (void)relative; (void)relative_len; (void)sha; (void)size;
  if (p->invalid) return ESP_ERR_INVALID_RESPONSE; snprintf(id, id_len, "%s", p->id); return ESP_OK; }
static esp_err_t docs_catalog_page_applies(const solar_os_json_value_t *p, bool *applies)
{ *applies = true; return p->invalid_packages ? ESP_ERR_INVALID_RESPONSE : ESP_OK; }
static esp_err_t docs_manual_page_bytes(const solar_os_json_value_t *p, size_t *bytes)
{ (void)p; *bytes = 10U; return ESP_OK; }
static size_t solar_os_manual_embedded_count(void) { return 1; }
static const solar_os_manual_page_t *solar_os_manual_embedded_get(size_t i)
{ assert(i == 0); static const solar_os_manual_page_t p = {"topic-0000"}; return &p; }
''' + functions + r'''
static docs_catalog_t info;
static esp_err_t validate(size_t count, bool require)
{
    info = (docs_catalog_t){.page_count = count};
    const docs_pages_t list = {.json = (const char *)(const void *)pages, .len = count};
    reads = 0;
    return docs_validate_catalog_pages(&list, &info, require);
}
int main(void) {
    for (unsigned i = 0; i < 1024; i++) snprintf(pages[i].id, sizeof(pages[i].id), "topic-%04u", 1023-i);
    assert(validate(1024, true) == ESP_OK);
    assert(reads == 1024 && allocations == 0);
    assert(info.index_count == 1024 && info.index_bytes == 10240);
    strcpy(pages[1023].id, pages[0].id);
    assert(validate(1024, false) == ESP_ERR_INVALID_RESPONSE && allocations == 0);
    strcpy(pages[1023].id, "different");
    assert(validate(1024, true) == ESP_ERR_INVALID_RESPONSE && allocations == 0);
    assert(validate(1024, false) == ESP_OK);
    pages[511].invalid = true;
    assert(validate(1024, false) == ESP_ERR_INVALID_RESPONSE && allocations == 0);
    pages[511].invalid = false; pages[511].invalid_packages = true;
    assert(validate(1024, false) == ESP_ERR_INVALID_RESPONSE && allocations == 0);
    pages[511].invalid_packages = false;
    fail_alloc = true;
    assert(validate(1024, false) == ESP_ERR_NO_MEM && allocations == 0);
    fail_alloc = false;
    assert(validate(0, false) == ESP_ERR_INVALID_RESPONSE);
    assert(validate(1025, false) == ESP_ERR_INVALID_RESPONSE);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp, 'catalog')
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            '-I', str(ROOT / 'tests/host'), '-o', str(binary), '-'],
                           input=code, text=True, check=True)
            subprocess.run([str(binary)], check=True)

    def test_replaced_indexes_live_only_while_a_snapshot_holds_them(self):
        source = (ROOT / 'src/services/solar_os_docs.c').read_text()
        index_type = re.search(r'typedef struct \{[^{}]+?solar_os_manual_page_t \*pages;\n\} docs_manual_index_t;', source).group()
        functions = production_functions(source, ('docs_manual_index_free', 'docs_manual_index_lost',
            'docs_manual_index_replace', 'docs_manual_index_unpin',
            'solar_os_docs_manual_snapshot_acquire', 'solar_os_docs_manual_snapshot_release',
            'docs_store_result_locked', 'docs_set_result', 'docs_reject_loaded_page'))
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "solar_os_docs.h"
''' + FAKE_REGION + index_type + r'''
static portMUX_TYPE docs_lock = portMUX_INITIALIZER_UNLOCKED;
static solar_os_docs_status_t docs_status;
static uint64_t docs_generation;
static docs_manual_index_t *docs_manual_index;
static unsigned live;
static void solar_os_memory_free(void *pointer) { if (pointer) live--; free(pointer); }
#define strlcpy solar_os_local_strlcpy
static size_t strlcpy(char *out, const char *source, size_t size)
{
    const size_t length = strlen(source);
    if (size) {
        const size_t copied = length < size ? length : size - 1;
        memcpy(out, source, copied);
        out[copied] = 0;
    }
    return length;
}

''' + functions + r'''
static docs_manual_index_t *make_index(const char *id)
{
    const size_t bytes = sizeof(docs_manual_index_t) + sizeof(solar_os_manual_page_t);
    docs_manual_index_t *index = calloc(1, bytes + strlen(id) + 1);
    assert(index);
    index->count = 1;
    index->packed = true;
    char *text = (char *)index + bytes;
    strcpy(text, id);
    index->pages = (solar_os_manual_page_t *)(index + 1);
    index->pages[0].id = text;
    live++;
    return index;
}

static docs_manual_index_t *make_swappable_index(void)
{
    regions_available = true;
    docs_manual_index_t *index = make_index("S");
    index->region = solar_os_vm_region_create(64, "docs", docs_manual_index_lost, NULL);
    regions_available = false;
    return index;
}

int main(void)
{
    docs_status.available = true;
    docs_manual_index_replace(make_index("A"));
    solar_os_manual_catalog_t first, second;
    assert(solar_os_docs_manual_snapshot_acquire(&first) && first.count == 1);
    assert(solar_os_docs_manual_snapshot_acquire(&second) && first.pin == second.pin);
    /* A stays for its readers; B and C have none and go when replaced. */
    docs_manual_index_replace(make_index("B"));
    assert(live == 2);
    docs_manual_index_replace(make_index("C"));
    docs_manual_index_replace(make_index("D"));
    assert(live == 2 && !strcmp(first.pages[0].id, "A"));
    solar_os_docs_manual_snapshot_release(&first);
    assert(live == 2 && !first.pin && !strcmp(second.pages[0].id, "A"));
    solar_os_docs_manual_snapshot_release(&second);
    assert(live == 1 && !second.pin);

    docs_status.available = false;
    assert(!solar_os_docs_manual_snapshot_acquire(&first) && !first.pages);
    docs_manual_index_replace(NULL);
    docs_manual_index_replace(NULL);
    assert(!live);

    docs_set_result(true, false, "1", "1234567890123456", 1, "");
    const uint64_t old = docs_generation;
    docs_status.updating = true;
    docs_reject_loaded_page(old);
    assert(docs_status.available && docs_status.updating && docs_generation == old);
    docs_set_result(true, false, "1", "1234567890123456", 1, "");
    docs_reject_loaded_page(old);
    assert(docs_status.available && !docs_status.updating && docs_generation != old);
    docs_reject_loaded_page(docs_generation);
    assert(!docs_status.available && !docs_status.updating && docs_status.last_error[0]);

    /* A swappable index is entered for exactly as long as a snapshot holds it. */
    docs_status.available = true;
    docs_status.last_error[0] = 0;
    docs_manual_index_t *swappable = make_swappable_index();
    docs_manual_index_replace(swappable);
    assert(!swappable->region->enters);
    assert(solar_os_docs_manual_snapshot_acquire(&first) && swappable->region->enters == 1);
    assert(solar_os_docs_manual_snapshot_acquire(&second) && swappable->region->enters == 2);
    solar_os_docs_manual_snapshot_release(&first);
    assert(swappable->region->enters == 1);
    /* Replaced while read: it, and its region, last until the reader is done. */
    docs_manual_index_replace(make_index("E"));
    assert(regions_live == 1 && !strcmp(second.pages[0].id, "S"));
    solar_os_docs_manual_snapshot_release(&second);
    assert(regions_live == 0 && live == 1);

    /* Lost with its swap device: no new readers, and nothing is touched. */
    swappable = make_swappable_index();
    docs_manual_index_replace(swappable);
    region_lose(swappable->region);
    assert(!docs_status.available && strstr(docs_status.last_error, "swap"));
    docs_status.available = true;  /* Even if something marks it available, entering fails. */
    assert(!solar_os_docs_manual_snapshot_acquire(&first) && !first.pin && !swappable->readers);
    docs_manual_index_replace(NULL);
    assert(regions_live == 0 && live == 0);

}
'''
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp, 'manual-lifetime')
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-no-pie',
                '-I', str(ROOT / 'tests/host'), '-I', str(ROOT / 'src/services'),
                '-I', str(ROOT / 'include'), '-o', str(binary), '-'], input=code, text=True, check=True)
            subprocess.run([str(binary)], check=True)

    def test_pack_rebases_metadata_and_keeps_embedded_text_and_failure_state(self):
        source = (ROOT / 'src/services/solar_os_docs.c').read_text()
        function = production_functions(source, ('docs_manual_index_free', 'docs_manual_index_pack'))
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
    const char *id, *title, *section, *section_title, *summary, *aliases;
    const char *keywords, *body, *contract, *markdown;
} solar_os_manual_page_t;
#include <stdint.h>
''' + FAKE_REGION + r'''
typedef struct { size_t count, blob_used; char *blob; bool packed; solar_os_vm_region_t *region;
    solar_os_manual_page_t *pages; } docs_manual_index_t;
#define SOLAR_OS_MEMORY_EXTERNAL_PREFERRED 4
#define SOLAR_OS_MEMORY_EXTERNAL_RESIDENT 6
static bool fail;
static size_t allocated;
static void *solar_os_memory_alloc(size_t n, unsigned cls, const char *tag)
{
    assert((cls == 6 && !strcmp(tag, "docs.metadata")) || (cls == 4 && !strcmp(tag, "docs.index")));
    allocated = n; return fail ? NULL : malloc(n);
}
static void solar_os_memory_free(void *p) { free(p); }
static void docs_manual_index_lost(solar_os_vm_region_t *region, void *user) { (void)region; (void)user; }
''' + function + r'''
static docs_manual_index_t *make(void)
{
    docs_manual_index_t *index = calloc(1, sizeof(*index) + 2 * sizeof(index->pages[0]));
    index->pages = (solar_os_manual_page_t *)(index + 1);
    index->count = 2; index->blob = malloc(512 * 1024); index->blob_used = 32;
    memcpy(index->blob, "abc\0def\0ghi\0jkl\0mno\0pqr\0stu\0vwx\0", 32);
    const char *body = "embedded body", *markdown = "embedded markdown";
    for (unsigned i = 0; i < 2; i++) {
        solar_os_manual_page_t *p = &index->pages[i];
        *p = (solar_os_manual_page_t){ index->blob, index->blob+4, index->blob+8,
            index->blob+12, index->blob+16, index->blob+20, index->blob+24,
            body, index->blob+28, markdown };
    }
    index->pages[1].keywords = NULL;
    return index;
}
static void check(const docs_manual_index_t *index)
{
    for (unsigned i = 0; i < 2; i++) {
        const solar_os_manual_page_t *p = &index->pages[i];
        assert(!strcmp(p->id,"abc") && !strcmp(p->title,"def"));
        assert(!strcmp(p->section,"ghi") && !strcmp(p->section_title,"jkl"));
        assert(!strcmp(p->summary,"mno") && !strcmp(p->aliases,"pqr"));
        assert(!strcmp(p->contract,"vwx") && p->markdown && p->body);
        assert(p->keywords == (i ? NULL : index->blob + 24));
    }
}
int main(void) {
    docs_manual_index_t *index = make();
    const char *body = index->pages[0].body;
    char *original = index->blob; fail = true;
    docs_manual_index_pack(&index);
    assert(index->blob == original && index->pages[0].id == original);
    fail = false; docs_manual_index_pack(&index);
    assert(index->blob != original && allocated == sizeof(*index) + 2 * sizeof(index->pages[0]) + 32 && index->packed);
    assert(!index->region && index->pages[0].body == body);
    check(index);
    docs_manual_index_free(index);

    /* With swap regions, the pages and strings move into a region and only
     * the header stays in ordinary memory. */
    regions_available = true;
    index = make();
    docs_manual_index_pack(&index);
    assert(index->region && regions_live == 1 && !index->region->enters && allocated == sizeof(*index));
    assert((void *)index->pages == index->region->base && index->blob == (char *)index->region->base + 2 * sizeof(index->pages[0]));
    check(index);
    docs_manual_index_free(index);
    assert(regions_live == 0);

    /* No room for the header: the region goes and the resident copy is used. */
    index = make();
    fail = true;
    docs_manual_index_pack(&index);
    assert(regions_live == 0 && !index->packed && !index->region);
    fail = false;
    docs_manual_index_free(index);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp, 'metadata')
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            '-o', str(binary), '-'], input=code, text=True, check=True)
            subprocess.run([str(binary)], check=True)

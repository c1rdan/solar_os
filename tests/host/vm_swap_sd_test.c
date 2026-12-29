/* SD swap on a simulated card, with the real FatFs and the real transfer
 * functions of sd_card.c (sd_card_transfers.inc). The card rejects a transfer
 * that starts before another one has ended, as a real card does. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/lock.h>
#include <unistd.h>

#include "diskio_impl.h"
#include <ff.h> /* the real one, not tests/host/ff.h */
#include "sdmmc_cmd.h"
#include "solar_os_memory.h"
#include "solar_os_memory_vm.h"
#include "solar_os_memory_vm_platform.h"
#include "solar_os_vm_swap_sd.h"

#define CARD_SECTORS (32U * 1024U * 2U)
#define SWAP_PATH "0:/.solaros.swap"
#define PAGE SOLAR_OS_VM_PAGE_SIZE

/* --- The card --- */

static uint8_t (*card_data)[512];
static atomic_int card_busy, card_overlaps;
static bool card_gone;

static esp_err_t card_transfer(void *to, const void *from, size_t bytes)
{
    if (card_gone) return ESP_FAIL;
    esp_err_t err = ESP_OK;
    if (atomic_fetch_add(&card_busy, 1) != 0) {
        atomic_fetch_add(&card_overlaps, 1);
        err = ESP_FAIL;
    } else {
        memcpy(to, from, bytes);
        usleep(20);
    }
    atomic_fetch_sub(&card_busy, 1);
    return err;
}
esp_err_t sdmmc_read_sectors(sdmmc_card_t *card, void *data, size_t sector, size_t count)
{
    (void)card;
    assert(sector + count <= CARD_SECTORS);
    return card_transfer(data, card_data[sector], count * 512U);
}
esp_err_t sdmmc_write_sectors(sdmmc_card_t *card, const void *data, size_t sector, size_t count)
{
    (void)card;
    assert(sector + count <= CARD_SECTORS);
    return card_transfer(card_data[sector], data, count * 512U);
}
esp_err_t sdmmc_get_status(sdmmc_card_t *card) { (void)card; return card_gone ? ESP_FAIL : ESP_OK; }

static sdmmc_card_t card_storage;
static void diagnostics_note_diskio_error(const char *operation, esp_err_t err) { (void)operation; (void)err; }
#include "sd_card_transfers.inc"

/* --- What FatFs and the C library need --- */

void _lock_acquire(_lock_t *lock) { pthread_mutex_lock(lock); }
void _lock_release(_lock_t *lock) { pthread_mutex_unlock(lock); }
static pthread_mutex_t fat_locks[FF_VOLUMES + 1];
int ff_mutex_create(int vol) { return !pthread_mutex_init(&fat_locks[vol], NULL); }
void ff_mutex_delete(int vol) { pthread_mutex_destroy(&fat_locks[vol]); }
int ff_mutex_take(int vol) { return !pthread_mutex_lock(&fat_locks[vol]); }
void ff_mutex_give(int vol) { pthread_mutex_unlock(&fat_locks[vol]); }
void *ff_memalloc(unsigned size) { return malloc(size); }
void ff_memfree(void *p) { free(p); }
DWORD get_fattime(void) { return 0; }
PARTITION VolToPart[FF_VOLUMES];
DSTATUS disk_initialize(BYTE drive) { (void)drive; return 0; }
DSTATUS disk_status(BYTE drive) { (void)drive; return 0; }
DRESULT disk_read(BYTE drive, BYTE *data, LBA_t sector, UINT count) { return sd_card_disk_read(drive, data, sector, count); }
DRESULT disk_write(BYTE drive, const BYTE *data, LBA_t sector, UINT count) { return sd_card_disk_write(drive, data, sector, count); }
DRESULT disk_ioctl(BYTE drive, BYTE command, void *data)
{
    (void)drive;
    if (command == GET_SECTOR_COUNT) *(DWORD *)data = CARD_SECTORS;
    if (command == GET_SECTOR_SIZE) *(WORD *)data = 512;
    return command == GET_BLOCK_SIZE ? RES_ERROR : RES_OK;
}

/* --- The memory VM's side --- */

void *solar_os_memory_alloc(size_t size, solar_os_memory_class_t kind, const char *tag) { (void)kind; (void)tag; return malloc(size); }
void *solar_os_memory_calloc(size_t n, size_t size, solar_os_memory_class_t kind, const char *tag) { (void)kind; (void)tag; return calloc(n, size); }
void solar_os_memory_free(void *p) { free(p); }

static solar_os_vm_swap_choice_t choice = SOLAR_OS_VM_SWAP_SD;
static solar_os_vm_swap_device_t device;
static bool attached, attach_fails, detach_fails;
solar_os_vm_swap_choice_t solar_os_vm_swap_choice(uint32_t *megabytes) { *megabytes = 1; return choice; }
esp_err_t solar_os_vm_swap_attach(const solar_os_vm_swap_device_t *added)
{
    if (attach_fails) return ESP_ERR_NO_MEM;
    device = *added;
    attached = true;
    return ESP_OK;
}
esp_err_t solar_os_vm_swap_detach(bool force)
{
    if (detach_fails && !force) return ESP_ERR_NO_MEM;
    attached = false;
    return ESP_OK;
}

/* --- Tests --- */

static bool swap_file_exists(void) { FILINFO info; return f_stat(SWAP_PATH, &info) == FR_OK; }

static void make_leftover_file(void)
{
    FIL file;
    assert(f_open(&file, SWAP_PATH, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK && f_close(&file) == FR_OK);
    assert(f_chmod(SWAP_PATH, AM_RDO, AM_RDO) == FR_OK);
}

static void test_file_is_protected_while_in_use(void)
{
    FIL file;
    solar_os_vm_swap_sd_mounted(0, &card_storage);
    assert(attached && device.removable && device.size == 1024U * 1024U);
    assert(f_unlink(SWAP_PATH) == FR_DENIED);
    assert(f_open(&file, SWAP_PATH, FA_OPEN_EXISTING | FA_WRITE) == FR_DENIED);
    assert(f_open(&file, SWAP_PATH, FA_CREATE_ALWAYS | FA_WRITE) == FR_DENIED);

    /* A detach that cannot bring memory back leaves the file in use. */
    detach_fails = true;
    assert(solar_os_vm_swap_sd_unmounting() != ESP_OK);
    assert(attached && f_unlink(SWAP_PATH) == FR_DENIED);
    detach_fails = false;

    assert(solar_os_vm_swap_sd_unmounting() == ESP_OK && !attached);
    assert(!swap_file_exists());
}

static void test_leftover_file(void)
{
    make_leftover_file();
    solar_os_vm_swap_sd_mounted(0, &card_storage);
    assert(attached && solar_os_vm_swap_sd_stop() == ESP_OK && !swap_file_exists());

    make_leftover_file();
    choice = SOLAR_OS_VM_SWAP_AUTO;
    solar_os_vm_swap_sd_mounted(0, &card_storage);
    assert(!attached && !swap_file_exists());
    choice = SOLAR_OS_VM_SWAP_SD;

    attach_fails = true;
    assert(solar_os_vm_swap_sd_start() == ESP_ERR_NO_MEM && !swap_file_exists());
    attach_fails = false;
}

static atomic_bool swapping;

static void *swap_pages(void *failures)
{
    static uint8_t out[PAGE], in[PAGE];
    for (unsigned round = 0; atomic_load(&swapping); round++) {
        const uint32_t offset = round % 16U * PAGE;
        memset(out, (int)(round + 1U), PAGE);
        if (device.write(NULL, offset, out, PAGE) != ESP_OK || device.read(NULL, offset, in, PAGE) != ESP_OK ||
            memcmp(in, out, PAGE)) atomic_fetch_add((atomic_int *)failures, 1);
    }
    return NULL;
}

static void test_swapping_while_files_are_written(void)
{
    static uint8_t out[10000], in[10000];
    solar_os_vm_swap_sd_mounted(0, &card_storage);
    atomic_int swap_failures = 0;
    int file_failures = 0;
    pthread_t swapper;
    atomic_store(&swapping, true);
    assert(!pthread_create(&swapper, NULL, swap_pages, &swap_failures));
    for (unsigned round = 0; round < 200; round++) {
        FIL file;
        UINT done = 0;
        memset(out, (int)(round + 1U), sizeof(out));
        if (f_open(&file, "0:/copy.bin", FA_CREATE_ALWAYS | FA_READ | FA_WRITE) != FR_OK) { file_failures++; continue; }
        if (f_write(&file, out, sizeof(out), &done) != FR_OK || f_sync(&file) != FR_OK || f_lseek(&file, 0) != FR_OK ||
            f_read(&file, in, sizeof(in), &done) != FR_OK || memcmp(in, out, sizeof(in))) file_failures++;
        if (f_close(&file) != FR_OK) file_failures++;
    }
    atomic_store(&swapping, false);
    pthread_join(swapper, NULL);
    printf("overlapping transfers %d, failed swaps %d, failed files %d\n", atomic_load(&card_overlaps),
           atomic_load(&swap_failures), file_failures);
    assert(!atomic_load(&card_overlaps) && !atomic_load(&swap_failures) && !file_failures);
}

static void test_pulled_card(void)
{
    detach_fails = true;
    card_gone = true;
    assert(attached && solar_os_vm_swap_sd_unmounting() == ESP_OK && !attached);
    card_gone = detach_fails = false;
}

int main(void)
{
    static uint8_t work[4096];
    static FATFS fs;
    card_data = calloc(CARD_SECTORS, sizeof(*card_data));
    const MKFS_PARM options = {.fmt = FM_FAT | FM_SFD, .n_fat = 1};
    assert(card_data && f_mkfs("0:", &options, work, sizeof(work)) == FR_OK && f_mount(&fs, "0:", 1) == FR_OK);
    test_file_is_protected_while_in_use();
    test_leftover_file();
    test_swapping_while_files_are_written();
    test_pulled_card();
    free(card_data);
    puts("SD swap tests passed");
    return 0;
}

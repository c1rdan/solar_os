import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from test_foreground_presenter import production_functions

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

from patch_fatfs import extended_config

FATFS = Path(os.environ.get("IDF_PATH", Path.home() / ".platformio/packages/framework-espidf")) / "components/fatfs"

HEADERS = {
    "sdkconfig.h": """
#define CONFIG_FATFS_CODEPAGE 437
#define CONFIG_FATFS_VOLUME_COUNT 4
#define CONFIG_FATFS_LFN_HEAP 1
#define CONFIG_FATFS_MAX_LFN 255
#define CONFIG_WL_SECTOR_SIZE 4096
#define CONFIG_FATFS_PER_FILE_CACHE 1
#define CONFIG_FATFS_FS_LOCK 0
#define CONFIG_FATFS_TIMEOUT_MS 1000
#define CONFIG_FATFS_USE_FASTSEEK 0
#define CONFIG_FATFS_USE_LABEL 0
#define CONFIG_FATFS_DONT_TRUST_FREE_CLUSTER_CNT 0
#define CONFIG_FATFS_DONT_TRUST_LAST_ALLOC 0
#define CONFIG_FATFS_USE_DYN_BUFFERS 0
""",
    "solar_os_config.h": """
#pragma once
#define SOLAR_OS_PACKAGE_SERVICE_MEMORY_VM 1
#define SOLAR_OS_PACKAGE_SERVICE_VM_SWAP_SD 1
""",
    "sys/lock.h": """
#pragma once
#include <pthread.h>
typedef pthread_mutex_t _lock_t; /* zero-initialized, like the real one */
void _lock_acquire(_lock_t *lock);
void _lock_release(_lock_t *lock);
""",
    "sd_protocol_types.h": """
#pragma once
typedef struct { int unused; } sdmmc_card_t;
""",
    "sdmmc_cmd.h": """
#pragma once
#include <stddef.h>
#include "esp_err.h"
#include "sd_protocol_types.h"
esp_err_t sdmmc_read_sectors(sdmmc_card_t *card, void *data, size_t sector, size_t count);
esp_err_t sdmmc_write_sectors(sdmmc_card_t *card, const void *data, size_t sector, size_t count);
esp_err_t sdmmc_get_status(sdmmc_card_t *card);
""",
}


@unittest.skipUnless((FATFS / "src/ff.c").is_file(), "ESP-IDF FatFs source unavailable")
class VmSwapSdTest(unittest.TestCase):
    def test_swap_file_and_card_transfers(self):
        source = (ROOT / "src/drivers/sd_card.c").read_text()
        lock = "static _lock_t card_transfer_lock;\n"
        self.assertIn(lock, source)
        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory)
            for name in ("ff.c", "ffunicode.c", "ff.h", "diskio.h"):
                shutil.copy(FATFS / "src" / name, stage / name)
            shutil.copy(FATFS / "diskio/diskio_impl.h", stage)
            (stage / "ffconf.h").write_text(extended_config((FATFS / "src/ffconf.h").read_text(encoding="utf-8")))
            for name, text in HEADERS.items():
                (stage / name).parent.mkdir(exist_ok=True)
                (stage / name).write_text(text)
            (stage / "sd_card_transfers.inc").write_text(lock + production_functions(source, (
                "sd_card_read_sectors", "sd_card_write_sectors", "sd_card_disk_read", "sd_card_disk_write")))
            binary = stage / "vm_swap_sd"
            subprocess.run([
                "cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                "-D_GNU_SOURCE", "-pthread", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                "-include", str(ROOT / "tests/host/compat.h"),
                "-I", str(stage), "-I", str(ROOT / "src/services"), "-I", str(ROOT / "src/drivers"),
                "-I", str(ROOT / "include"), "-I", str(ROOT / "src"), "-I", str(ROOT / "tests/host"),
                str(stage / "ff.c"), str(stage / "ffunicode.c"),
                str(ROOT / "src/services/solar_os_vm_swap_sd.c"),
                str(ROOT / "tests/host/vm_swap_sd_test.c"), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()

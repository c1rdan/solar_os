from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

ESP_ERR = """#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_INVALID_STATE 0x107
"""

FALLBACK_TEST = r"""
#include <assert.h>
#include <stddef.h>
#include "solar_os_memory_vm.h"
int main(void)
{
    /* Without the virtual_memory group, callers take their own path. */
    solar_os_memory_vm_init();
    solar_os_vm_region_t *region = solar_os_vm_region_create(4096, "python", NULL, NULL);
    assert(region == NULL && solar_os_vm_region_base(region) == NULL);
    assert(solar_os_vm_region_enter(region, 0));
    solar_os_vm_region_leave(region);
    solar_os_vm_region_destroy(region);
    assert(!solar_os_vm_contains(&region));
    return 0;
}
"""


class MemoryVmTest(unittest.TestCase):
    def build(self, tmp: Path, config: str, sources: list[Path], name: str) -> Path:
        stubs = tmp / name / "stubs"
        stubs.mkdir(parents=True)
        (stubs / "esp_err.h").write_text(ESP_ERR)
        (stubs / "solar_os_config.h").write_text("#pragma once\n" + config)
        binary = tmp / name / "test"
        subprocess.run([
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I" + str(stubs), "-I" + str(ROOT / "src/services"), "-I" + str(ROOT / "tests/host"),
            "-I" + str(ROOT / "include"), "-I" + str(ROOT / "src"),
            *map(str, sources), "-o", str(binary), "-lpthread",
        ], check=True)
        return binary

    def test_swap_regions_against_a_remapping_fake_mmu(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = self.build(Path(tmp), "#define SOLAR_OS_PACKAGE_SERVICE_MEMORY_VM 1\n", [
                ROOT / "tests/host/memory_vm_test.c",
                ROOT / "src/services/solar_os_memory_vm.c",
            ], "vm")
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertIn("passed", result.stdout)

    def test_swappable_heap(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = self.build(Path(tmp), "#define SOLAR_OS_PACKAGE_SERVICE_MEMORY_VM 1\n", [
                ROOT / "tests/host/vm_heap_test.c",
                ROOT / "src/services/solar_os_memory_vm.c",
                ROOT / "src/services/solar_os_vm_heap.c",
                ROOT / "src/services/solar_os_memory_arena.c",
            ], "heap")
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertIn("passed", result.stdout)

    def test_application_lifecycle_with_swappable_memory(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp, "app-memory")
            subprocess.run([
                "cc", "-std=c11", "-D_GNU_SOURCE", "-DSOLAR_OS_PACKAGE_SERVICE_MEMORY_VM=1",
                "-Wall", "-Wextra", "-Werror", "-g", "-fsanitize=address,undefined",
                "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                "-include", str(ROOT / "tests/host/compat.h"),
                *("-I" + str(ROOT / path) for path in (
                    "tests/host", "include", "src", "src/services", "src/shell",
                    "components/u8g2/src/clib")),
                str(ROOT / "tests/host/app_memory_test.c"), str(ROOT / "src/solar_os.c"),
                str(ROOT / "src/services/solar_os_app_memory.c"),
                str(ROOT / "src/services/solar_os_native_handles.c"), "-o", str(binary),
            ], check=True)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertIn("passed", result.stdout)

    def test_sdk_drivers_recognise_swap_regions_as_psram(self):
        # Otherwise the SD driver gives a region to a DMA engine that cannot
        # reach it, and large files are written as zeros.
        self.assertIn("--wrap=esp_psram_check_ptr_addr", (ROOT / "CMakeLists.txt").read_text())
        memory = (ROOT / "src/services/solar_os_memory.c").read_text()
        wrapper = memory[memory.index("IRAM_ATTR __wrap_esp_psram_check_ptr_addr("):]
        self.assertIn("memory_in_vm_window(ptr)", wrapper[:wrapper.index("}")])

    def test_builds_without_the_group_take_the_fallback(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp, "fallback.c")
            source.write_text(FALLBACK_TEST)
            binary = self.build(Path(tmp), "", [source], "fallback")
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()

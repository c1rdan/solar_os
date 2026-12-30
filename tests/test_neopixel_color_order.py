from pathlib import Path
import tempfile
import unittest

from tests.test_shutdown_policy import run_c

ROOT = Path(__file__).resolve().parents[1]

STUBS = {
    "neopixel.h": r'''
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct { int data_pin; } neopixel_t;
esp_err_t neopixel_init(neopixel_t *strip, int data_pin);
esp_err_t neopixel_write(neopixel_t *strip, const uint8_t *bytes, size_t byte_count);
void neopixel_deinit(neopixel_t *strip);
''',
    "esp_heap_caps.h": r'''
#pragma once
#include <stdlib.h>
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define heap_caps_calloc(count, size, caps) calloc(count, size)
''',
    "esp_log.h": r'''
#pragma once
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
''',
    "esp_check.h": r'''
#pragma once
#define ESP_RETURN_ON_ERROR(x, tag, ...) do { \
    const esp_err_t error = (x); \
    if (error != ESP_OK) return error; \
} while (0)
''',
    "freertos/FreeRTOS.h": "#pragma once\n#define portMAX_DELAY 0xffffffffU\n#define pdTRUE 1\n",
    "freertos/semphr.h": r'''
#pragma once
typedef void *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    static int object;
    return &object;
}
#define vSemaphoreDelete(mutex) ((void)(mutex))
#define xSemaphoreTake(mutex, ticks) ((void)(mutex), pdTRUE)
#define xSemaphoreGive(mutex) ((void)(mutex))
''',
}

SOURCE = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "neopixel.h"
#include "solar_os_neopixel.h"

static uint8_t sent[6];

const char *esp_err_to_name(esp_err_t err) { (void)err; return "error"; }
esp_err_t neopixel_init(neopixel_t *strip, int data_pin) { strip->data_pin = data_pin; return ESP_OK; }
void neopixel_deinit(neopixel_t *strip) { strip->data_pin = -1; }
esp_err_t neopixel_write(neopixel_t *strip, const uint8_t *bytes, size_t byte_count)
{
    assert(strip->data_pin == 21 && byte_count == sizeof(sent));
    memcpy(sent, bytes, byte_count);
    return ESP_OK;
}

/* Attach two pixels. An rgb value below zero leaves the setting out. */
static esp_err_t attach(int rgb)
{
    const solar_os_expansion_binding_t bindings[] = {
        {.kind = SOLAR_OS_EXPANSION_BINDING_GPIO, .role = "data", .value = 21},
        {.kind = SOLAR_OS_EXPANSION_BINDING_PARAMETER, .role = "count", .value = 2},
        {.kind = SOLAR_OS_EXPANSION_BINDING_PARAMETER, .role = "rgb", .value = rgb},
    };
    return solar_os_neopixel_attach("pixels0", bindings, rgb < 0 ? 2 : 3);
}

static void check_order(int setting, bool rgb)
{
    const uint8_t filled[2][6] = {{2, 1, 3, 2, 1, 3}, {1, 2, 3, 1, 2, 3}};
    const uint8_t second_set[2][6] = {{2, 1, 3, 5, 4, 6}, {1, 2, 3, 4, 5, 6}};
    const uint8_t off[6] = {0};
    solar_os_neopixel_info_t info;

    assert(attach(setting) == ESP_OK);
    assert(solar_os_neopixel_get(0, &info) && info.rgb == rgb && info.pixel_count == 2);
    assert(solar_os_neopixel_fill("pixels0", 1, 2, 3) == ESP_OK);
    assert(solar_os_neopixel_show("pixels0") == ESP_OK);
    assert(memcmp(sent, filled[rgb], sizeof(sent)) == 0);
    assert(solar_os_neopixel_set("pixels0", 1, 4, 5, 6) == ESP_OK);
    assert(solar_os_neopixel_show("pixels0") == ESP_OK);
    assert(memcmp(sent, second_set[rgb], sizeof(sent)) == 0);
    assert(solar_os_neopixel_clear("pixels0") == ESP_OK);
    assert(memcmp(sent, off, sizeof(sent)) == 0);
    assert(solar_os_neopixel_detach("pixels0") == ESP_OK);
}

int main(void)
{
    check_order(-1, false);
    check_order(0, false);
    check_order(1, true);
    /* The setting does not outlive its strip. */
    check_order(-1, false);
    assert(attach(2) == ESP_ERR_INVALID_ARG);
    assert(solar_os_neopixel_count() == 0);
    return 0;
}
'''


class NeopixelColorOrderTest(unittest.TestCase):
    def test_green_goes_first_unless_the_strip_takes_red_first(self):
        with tempfile.TemporaryDirectory() as directory:
            stubs = Path(directory)
            for name, text in STUBS.items():
                (stubs / name).parent.mkdir(parents=True, exist_ok=True)
                (stubs / name).write_text(text)
            # -iquote puts these stubs ahead of the shared ones in tests/host.
            run_c(SOURCE, "-D_GNU_SOURCE", "-iquote", str(stubs), "-I", str(ROOT / "src/services"),
                  str(ROOT / "src/services/solar_os_neopixel.c"))


if __name__ == "__main__":
    unittest.main()

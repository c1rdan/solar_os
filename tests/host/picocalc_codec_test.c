#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "solar_os_input.h"
#include "solar_os_keys.h"
#include "solar_os_picocalc_codec.h"

#define PRESSED SOLAR_OS_PICOCALC_STATE_PRESSED
#define HOLD SOLAR_OS_PICOCALC_STATE_HOLD
#define RELEASED SOLAR_OS_PICOCALC_STATE_RELEASED

#define MOD_ALT 0xa1U
#define MOD_SHL 0xa2U
#define MOD_SHR 0xa3U
#define MOD_SYM 0xa4U
#define MOD_CTRL 0xa5U

static solar_os_picocalc_key_result_t decode(
    solar_os_picocalc_keyboard_t *kb,
    uint8_t state,
    uint8_t code,
    solar_os_picocalc_key_transition_t *t)
{
    return solar_os_picocalc_keyboard_decode(kb, state, code, t);
}

/* A FIFO entry that must produce a keymap transition for mapped. */
static void expect(solar_os_picocalc_keyboard_t *kb,
                   uint8_t state,
                   uint8_t code,
                   uint8_t mapped,
                   bool pressed)
{
    solar_os_picocalc_key_transition_t t = {0};
    assert(decode(kb, state, code, &t) == SOLAR_OS_PICOCALC_KEY_TRANSITION);
    assert(t.pressed == pressed);
    assert(t.code == mapped);
}

static void expect_press(solar_os_picocalc_keyboard_t *kb, uint8_t code, uint8_t mapped)
{
    expect(kb, PRESSED, code, mapped, true);
}

static void expect_release(solar_os_picocalc_keyboard_t *kb, uint8_t code, uint8_t mapped)
{
    expect(kb, RELEASED, code, mapped, false);
}

static void expect_none(solar_os_picocalc_keyboard_t *kb, uint8_t state, uint8_t code)
{
    solar_os_picocalc_key_transition_t t = {0};
    assert(decode(kb, state, code, &t) == SOLAR_OS_PICOCALC_KEY_NONE);
}

static void tap(solar_os_picocalc_keyboard_t *kb, uint8_t code)
{
    expect_press(kb, code, code);
    expect_release(kb, code, code);
    assert(kb->down_count == 0U);
}

static void test_fifo_empty(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);
    assert(solar_os_picocalc_keyboard_fifo_empty(0U, 0U));
    assert(!solar_os_picocalc_keyboard_fifo_empty(1U, 'a'));
    expect_none(&kb, 0U, 0U);
    expect_none(&kb, 4U, 'a');
    expect_none(&kb, PRESSED, 0U);
}

static void test_fifo_valid(void)
{
    assert(solar_os_picocalc_keyboard_fifo_valid(0U, 0U));
    assert(solar_os_picocalc_keyboard_fifo_valid(PRESSED, 'a'));
    assert(solar_os_picocalc_keyboard_fifo_valid(HOLD, 0x82U));
    assert(solar_os_picocalc_keyboard_fifo_valid(RELEASED, 'a'));

    /* Replies to other registers: the version {0, 0x16}, the battery, both
     * backlights and the power-off register echo a register number or carry a
     * value with state 0. */
    assert(!solar_os_picocalc_keyboard_fifo_valid(0U, 0x16U));
    assert(!solar_os_picocalc_keyboard_fifo_valid(4U, 0U));
    assert(!solar_os_picocalc_keyboard_fifo_valid(0x05U, 0x50U));
    assert(!solar_os_picocalc_keyboard_fifo_valid(0x0aU, 0x40U));
    assert(!solar_os_picocalc_keyboard_fifo_valid(0x0bU, 0x55U));
    assert(!solar_os_picocalc_keyboard_fifo_valid(0x0eU, 1U));
    assert(!solar_os_picocalc_keyboard_fifo_valid(0xffU, 0xffU));
}

static void test_plain_key_and_repeats(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);

    expect_press(&kb, 'a', 'a');
    /* The controller's own repeats must not become extra presses. */
    expect_none(&kb, HOLD, 'a');
    expect_none(&kb, PRESSED, 'a');
    expect_none(&kb, PRESSED, 'a');
    assert(kb.down_count == 1U);
    assert(solar_os_picocalc_keyboard_is_down(&kb, 'a'));
    expect_release(&kb, 'a', 'a');
    assert(kb.down_count == 0U);
    assert(!solar_os_picocalc_keyboard_is_down(&kb, 'a'));

    /* A release with no recorded press is ignored. */
    expect_none(&kb, RELEASED, 'a');
    /* So is a HOLD that has no recorded press. */
    expect_none(&kb, HOLD, 'b');
}

static void test_release_after_case_change(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);

    /* Pressed as "a", Shift goes down while it is held, released as "A":
     * the release keeps the press's keymap code. */
    expect_press(&kb, 'a', 'a');
    expect_press(&kb, MOD_SHL, MOD_SHL);
    expect_none(&kb, PRESSED, 'A');
    expect_release(&kb, 'A', 'a');
    expect_release(&kb, MOD_SHL, MOD_SHL);
    assert(kb.down_count == 0U);

    /* Shift+1 pressed as "!" and released as "1", and the reverse. */
    expect_press(&kb, MOD_SHR, MOD_SHR);
    expect_press(&kb, '!', '!');
    expect_release(&kb, MOD_SHR, MOD_SHR);
    expect_release(&kb, '1', '!');

    expect_press(&kb, '1', '1');
    expect_press(&kb, MOD_SHL, MOD_SHL);
    expect_release(&kb, '!', '1');
    expect_release(&kb, MOD_SHL, MOD_SHL);
    assert(kb.down_count == 0U);
}

static void test_symbol_identities(void)
{
    static const char pairs[][2] = {
        {'~', '`'}, {'!', '1'}, {'@', '2'}, {'#', '3'}, {'$', '4'}, {'%', '5'},
        {'^', '6'}, {'&', '7'}, {'*', '8'}, {'(', '9'}, {')', '0'}, {'_', '-'},
        {'+', '='}, {'|', '\\'}, {'?', '/'}, {'>', '.'}, {'<', ','}, {':', ';'},
        {'"', '\''}, {'{', '['}, {'}', ']'},
    };
    for (unsigned i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        solar_os_picocalc_keyboard_t kb;
        solar_os_picocalc_keyboard_reset(&kb);
        expect_press(&kb, (uint8_t)pairs[i][0], (uint8_t)pairs[i][0]);
        expect_release(&kb, (uint8_t)pairs[i][1], (uint8_t)pairs[i][0]);
    }
    for (char c = 'A'; c <= 'Z'; c++) {
        solar_os_picocalc_keyboard_t kb;
        solar_os_picocalc_keyboard_reset(&kb);
        expect_press(&kb, (uint8_t)c, (uint8_t)c);
        expect_release(&kb, (uint8_t)(c - 'A' + 'a'), (uint8_t)c);
    }
}

static void test_modifiers(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);

    /* Modifiers are transitions of their own, once per change. */
    expect_press(&kb, MOD_CTRL, MOD_CTRL);
    assert(kb.held_modifiers == SOLAR_OS_INPUT_MOD_LEFT_CTRL);
    expect_none(&kb, HOLD, MOD_CTRL);
    expect_none(&kb, PRESSED, MOD_CTRL);
    expect_press(&kb, 'c', 'c');
    expect_release(&kb, MOD_CTRL, MOD_CTRL);
    assert(kb.held_modifiers == 0U);
    expect_none(&kb, RELEASED, MOD_CTRL);
    expect_release(&kb, 'c', 'c');

    /* A lost press: the HOLD repeat stands in for it. */
    expect(&kb, HOLD, MOD_ALT, MOD_ALT, true);
    expect_release(&kb, MOD_ALT, MOD_ALT);

    /* Shift+Up arrives as Page Up with its own code; the release keeps it. */
    expect_press(&kb, MOD_SHR, MOD_SHR);
    assert(solar_os_picocalc_keyboard_shift_held(&kb));
    expect_press(&kb, 0xd6U, 0xd6U);
    expect_release(&kb, MOD_SHR, MOD_SHR);
    assert(!solar_os_picocalc_keyboard_shift_held(&kb));
    expect_none(&kb, PRESSED, 0xb5U);
    expect_release(&kb, 0xb5U, 0xd6U);

    /* Sym has no physical key; it must not set anything. */
    expect_none(&kb, PRESSED, MOD_SYM);
    expect_none(&kb, RELEASED, MOD_SYM);
    assert(kb.held_modifiers == 0U);
    assert(!solar_os_picocalc_keyboard_any_down(&kb));
}

static void test_alt_normalisation(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);

    /* With Alt held the controller leaves letters uppercase. */
    expect_press(&kb, MOD_ALT, MOD_ALT);
    expect_press(&kb, 'F', 'f');
    expect_release(&kb, 'F', 'f');
    /* And turns I into Insert. */
    expect_press(&kb, 0xd1U, 'i');
    expect_none(&kb, PRESSED, 0xd1U);
    expect_release(&kb, 0xd1U, 'i');

    /* Alt+Shift keeps the capital. */
    expect_press(&kb, MOD_SHL, MOD_SHL);
    expect_press(&kb, 'F', 'F');
    expect_release(&kb, 'F', 'F');
    expect_press(&kb, 0xd1U, 'I');
    expect_release(&kb, 0xd1U, 'I');
    expect_release(&kb, MOD_SHL, MOD_SHL);

    /* Alt released before I: the controller releases plain "i". */
    expect_press(&kb, 0xd1U, 'i');
    expect_release(&kb, MOD_ALT, MOD_ALT);
    expect_release(&kb, 'i', 'i');

    /* Shift+Enter is Insert on the Enter key. */
    expect_press(&kb, MOD_SHL, MOD_SHL);
    expect_press(&kb, 0xd1U, 0xd1U);
    expect_release(&kb, MOD_SHL, MOD_SHL);
    expect_none(&kb, PRESSED, 0x0aU);
    expect_release(&kb, 0x0aU, 0xd1U);

    /* Alt pressed while Shift+Enter is held still releases the Enter key. */
    expect_press(&kb, MOD_SHL, MOD_SHL);
    expect_press(&kb, 0xd1U, 0xd1U);
    expect_press(&kb, MOD_ALT, MOD_ALT);
    expect_release(&kb, 0xd1U, 0xd1U);
    assert(kb.down_count == 0U);
}

static void test_special_keys(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);

    static const uint8_t codes[] = {
        0x0aU, 0x08U, 0x09U, ' ', 0xb1U, 0xb5U, 0xb6U, 0xb4U, 0xb7U, 0xd4U,
        0xd5U, 0xd2U, 0xd6U, 0xd7U, 0xd0U, 0xd1U, 0xc1U,
    };
    for (unsigned i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        tap(&kb, codes[i]);
    }

    /* Shifted forms share the physical key's identity. */
    expect_press(&kb, 0xd5U, 0xd5U);
    expect_none(&kb, PRESSED, 0xd4U);
    expect_release(&kb, 0xd4U, 0xd5U);
    expect_press(&kb, 0xd2U, 0xd2U);
    expect_release(&kb, 0x09U, 0xd2U);
    expect_press(&kb, 0xd0U, 0xd0U);
    expect_release(&kb, 0xb1U, 0xd0U);
    assert(kb.down_count == 0U);
}

static void test_function_keys(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);

    /* The unshifted row is F1..F5; Shift+F1..F5 report F6..F10 (F10 is 0x90,
     * apart from F1..F9). */
    for (uint8_t i = 0; i < 9U; i++) {
        tap(&kb, (uint8_t)(0x81U + i));
    }
    tap(&kb, 0x90U);

    /* Pressed as Shift+F1 and released after Shift went up: still F6. */
    expect_press(&kb, 0x86U, 0x86U);
    expect_release(&kb, 0x81U, 0x86U);
    /* And pressed as F5, released as Shift+F5 (F10): still F5. */
    expect_press(&kb, 0x85U, 0x85U);
    expect_release(&kb, 0x90U, 0x85U);
    assert(kb.down_count == 0U);

    /* A function key sends HOLD once held; it is not a repeat press. */
    expect_press(&kb, 0x82U, 0x82U);
    expect_none(&kb, HOLD, 0x82U);
    expect_none(&kb, HOLD, 0x82U);
    expect_release(&kb, 0x82U, 0x82U);
}

static void test_unsupported_and_power(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);
    solar_os_picocalc_key_transition_t t;

    /* Codes the default keymap does not know. */
    assert(decode(&kb, PRESSED, 0x06U, &t) == SOLAR_OS_PICOCALC_KEY_UNSUPPORTED);
    assert(decode(&kb, PRESSED, 0x11U, &t) == SOLAR_OS_PICOCALC_KEY_UNSUPPORTED);
    assert(decode(&kb, PRESSED, 0xe0U, &t) == SOLAR_OS_PICOCALC_KEY_UNSUPPORTED);
    assert(kb.down_count == 0U);

    /* The power key reports once per press and is never tracked as held. */
    assert(decode(&kb, PRESSED, 0x91U, &t) == SOLAR_OS_PICOCALC_KEY_POWER);
    expect_none(&kb, HOLD, 0x91U);
    expect_none(&kb, RELEASED, 0x91U);
    assert(kb.down_count == 0U);
}

static void test_overflow(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);
    solar_os_picocalc_key_transition_t t;

    /* 26 distinct keys against a 24-entry table: the last two are dropped
     * without disturbing the ones already held. */
    uint8_t pressed = 0U;
    for (uint8_t c = 'a'; c <= 'z'; c++) {
        const solar_os_picocalc_key_result_t result = decode(&kb, PRESSED, c, &t);
        if (result == SOLAR_OS_PICOCALC_KEY_TRANSITION) {
            pressed++;
        } else {
            assert(result == SOLAR_OS_PICOCALC_KEY_NONE);
        }
    }
    assert(pressed == SOLAR_OS_PICOCALC_KEYS_DOWN_MAX);
    assert(kb.down_count == SOLAR_OS_PICOCALC_KEYS_DOWN_MAX);
    expect_release(&kb, 'a', 'a');
    expect_none(&kb, RELEASED, 'z');
    expect_press(&kb, 'z', 'z');
    assert(solar_os_picocalc_keyboard_any_down(&kb));
}

static void test_null_arguments(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_key_transition_t t;
    solar_os_picocalc_keyboard_reset(NULL);
    solar_os_picocalc_keyboard_reset(&kb);
    assert(decode(NULL, PRESSED, 'a', &t) == SOLAR_OS_PICOCALC_KEY_NONE);
    assert(decode(&kb, PRESSED, 'a', NULL) == SOLAR_OS_PICOCALC_KEY_NONE);
    assert(!solar_os_picocalc_keyboard_shift_held(NULL));
    assert(!solar_os_picocalc_keyboard_is_down(NULL, 'a'));
    solar_os_picocalc_default_keymap(NULL);
    assert(!solar_os_picocalc_decode_joystick(NULL, &(uint8_t){0}));
    assert(solar_os_picocalc_shift_arrows_update(NULL, true, true, 0U, 0U, 0U, NULL) == 0U);
}

static void test_default_keymap_codes(void)
{
    static solar_os_input_keymap_t map;
    solar_os_picocalc_default_keymap(&map);
    assert(map.rows == 0U && map.cols == 0U);
    assert(map.slot_count > 100U && map.slot_count <= SOLAR_OS_INPUT_KEYMAP_KEY_MAX);

    /* Every code the decoder accepts has a keymap slot, and the reverse. */
    for (unsigned code = 1U; code < 256U; code++) {
        if (code == 0xa4U || code == 0x91U) {
            continue;
        }
        bool slot = false;
        for (unsigned i = 1U; i <= map.slot_count; i++) {
            slot = slot || map.physical[i] == code;
        }
        solar_os_picocalc_keyboard_t kb;
        solar_os_picocalc_key_transition_t t;
        solar_os_picocalc_keyboard_reset(&kb);
        const solar_os_picocalc_key_result_t result = decode(&kb, PRESSED, (uint8_t)code, &t);
        assert(slot == (result == SOLAR_OS_PICOCALC_KEY_TRANSITION));
    }
}

/* Shift+Left/Right sampler. Switch bits are active low. */
#define JS_IDLE 0xffU
#define JS_LEFT (uint8_t)~0x08U
#define JS_RIGHT (uint8_t)~0x01U
#define RELEASE_MS SOLAR_OS_PICOCALC_SHIFT_ARROW_RELEASE_MS

static unsigned arrows(solar_os_picocalc_shift_arrows_t *a, bool shift, bool valid,
                       uint8_t switches, uint8_t held, uint32_t now,
                       solar_os_picocalc_arrow_transition_t out[2])
{
    memset(out, 0, 2U * sizeof(out[0]));
    return solar_os_picocalc_shift_arrows_update(a, shift, valid, switches, held, now, out);
}

static void test_joystick_register(void)
{
    uint8_t switches = 0U;
    const uint8_t reply[2] = {0x0dU, 0xf7U};
    assert(solar_os_picocalc_decode_joystick(reply, &switches) && switches == 0xf7U);
    const uint8_t other[2] = {0x0bU, 0x55U};
    switches = 0x12U;
    assert(!solar_os_picocalc_decode_joystick(other, &switches) && switches == 0x12U);
}

static void test_shift_arrows(void)
{
    solar_os_picocalc_shift_arrows_t a;
    solar_os_picocalc_arrow_transition_t out[2];
    solar_os_picocalc_shift_arrows_reset(&a);

    /* Shift alone: nothing. */
    assert(arrows(&a, true, true, JS_IDLE, 0U, 1000U, out) == 0U);
    /* Left seen: a Shift+Left press. */
    assert(arrows(&a, true, true, JS_LEFT, 0U, 1004U, out) == 1U);
    assert(out[0].code == 0xb4U && out[0].pressed && out[0].shifted);
    assert(solar_os_picocalc_shift_arrows_active(&a));
    /* The register reads idle on the controller's non-scanning passes; that
     * is not a release. */
    for (uint32_t t = 1008U; t <= 1004U + RELEASE_MS; t += 4U) {
        assert(arrows(&a, true, true, (t / 20U) % 2U ? JS_LEFT : JS_IDLE, 0U, t, out) == 0U);
    }
    /* Invalid samples are ignored. */
    assert(arrows(&a, true, false, 0U, 0U, 1070U, out) == 0U);
    /* Not seen for longer than the release time: released. */
    const uint32_t last = a.last_seen_ms[1];
    assert(arrows(&a, true, true, JS_IDLE, 0U, last + RELEASE_MS, out) == 0U);
    assert(arrows(&a, true, true, JS_IDLE, 0U, last + RELEASE_MS + 1U, out) == 1U);
    assert(out[0].code == 0xb4U && !out[0].pressed && out[0].shifted);
    assert(a.down == 0U && solar_os_picocalc_shift_arrows_active(&a));

    /* Shift released while Right is held: released at once. */
    assert(arrows(&a, true, true, JS_RIGHT, 0U, 2000U, out) == 1U);
    assert(out[0].code == 0xb7U && out[0].pressed);
    assert(arrows(&a, false, false, JS_IDLE, 0U, 2004U, out) == 1U);
    assert(out[0].code == 0xb7U && !out[0].pressed && out[0].shifted);

    /* Both arrows. */
    assert(arrows(&a, true, true, JS_LEFT & JS_RIGHT, 0U, 3000U, out) == 2U);
    assert(out[0].code == 0xb7U && out[1].code == 0xb4U && out[0].pressed && out[1].pressed);
    assert(arrows(&a, false, true, JS_IDLE, 0U, 3004U, out) == 2U);
    assert(!solar_os_picocalc_shift_arrows_active(&a));
    /* Without Shift nothing is sampled or pressed. */
    assert(arrows(&a, false, true, JS_LEFT, 0U, 3008U, out) == 0U);

    /* A later Shift press starts its own timing: a plain arrow held before it
     * is not released by an old timestamp. */
    assert(arrows(&a, true, true, JS_LEFT, SOLAR_OS_PICOCALC_JOYSTICK_LEFT, 90000U, out) == 0U);
    assert(arrows(&a, true, true, JS_IDLE, SOLAR_OS_PICOCALC_JOYSTICK_LEFT, 90004U, out) == 0U);
}

static void test_shift_arrows_plain_arrow_held(void)
{
    solar_os_picocalc_shift_arrows_t a;
    solar_os_picocalc_arrow_transition_t out[2];
    solar_os_picocalc_shift_arrows_reset(&a);
    const uint8_t held_left = SOLAR_OS_PICOCALC_JOYSTICK_LEFT;

    /* Left pressed before Shift and still held: not a second press. */
    assert(arrows(&a, true, true, JS_LEFT, held_left, 5000U, out) == 0U);
    for (uint32_t t = 5004U; t <= 5200U; t += 4U) {
        assert(arrows(&a, true, true, (t / 20U) % 2U ? JS_LEFT : JS_IDLE, held_left, t, out) == 0U);
    }
    /* Let go under Shift: the decoder is told to release it. */
    const uint32_t last = a.last_seen_ms[1];
    assert(arrows(&a, true, true, JS_IDLE, held_left, last + RELEASE_MS + 1U, out) == 1U);
    assert(out[0].code == 0xb4U && !out[0].pressed && !out[0].shifted);

    /* Without a valid sample (firmware without the register) a held arrow is
     * never released by timeout. */
    solar_os_picocalc_shift_arrows_reset(&a);
    assert(arrows(&a, false, false, 0U, held_left, 6000U, out) == 0U);
    for (uint32_t t = 6000U; t <= 6400U; t += 4U) {
        assert(arrows(&a, true, false, 0U, held_left, t, out) == 0U);
    }
}

static void test_lcd_backlight_register(void)
{
    /* The controller clamps to 16..240, so 0 percent must not ask for less. */
    assert(solar_os_picocalc_lcd_register_from_percent(0U) == 16U);
    assert(solar_os_picocalc_lcd_register_from_percent(100U) == 240U);
    assert(solar_os_picocalc_lcd_register_from_percent(200U) == 240U);

    uint8_t previous = 0U;
    for (unsigned percent = 0U; percent <= 100U; percent++) {
        const uint8_t value = solar_os_picocalc_lcd_register_from_percent((uint8_t)percent);
        assert(value >= 16U && value <= 240U);
        assert(value >= previous);
        previous = value;
        /* Mapping back must land on the requested level. */
        assert(solar_os_picocalc_lcd_percent_from_register(value) == percent);
    }

    assert(solar_os_picocalc_lcd_percent_from_register(0U) == 0U);
    assert(solar_os_picocalc_lcd_percent_from_register(16U) == 0U);
    assert(solar_os_picocalc_lcd_percent_from_register(240U) == 100U);
    assert(solar_os_picocalc_lcd_percent_from_register(255U) == 100U);
}

static void test_keyboard_backlight_register(void)
{
    assert(solar_os_picocalc_kbd_register_from_percent(0U) == 0U);
    /* Any non-zero request keeps the backlight on. */
    assert(solar_os_picocalc_kbd_register_from_percent(1U) == 32U);
    assert(solar_os_picocalc_kbd_register_from_percent(100U) == 224U);
    assert(solar_os_picocalc_kbd_register_from_percent(250U) == 224U);

    uint8_t previous = 0U;
    for (unsigned percent = 0U; percent <= 100U; percent++) {
        const uint8_t value = solar_os_picocalc_kbd_register_from_percent((uint8_t)percent);
        /* Whole steps only, and never into the range the controller wraps to
         * off (above 240). */
        assert(value % 32U == 0U);
        assert(value <= 224U);
        assert(value >= previous);
        if (percent > 0U) {
            assert(value >= 32U);
        }
        previous = value;
    }
}

static void test_battery_register(void)
{
    solar_os_picocalc_battery_t battery = {0};
    const uint8_t none[2] = {0x0bU, 0x00U};
    assert(solar_os_picocalc_decode_battery(none, &battery));
    assert(!battery.valid && !battery.charging && battery.percent == 0U);

    const uint8_t discharging[2] = {0x0bU, 0x55U};
    assert(solar_os_picocalc_decode_battery(discharging, &battery));
    assert(battery.valid && !battery.charging && battery.percent == 85U);

    const uint8_t charging[2] = {0x0bU, (uint8_t)(0x80U | 85U)};
    assert(solar_os_picocalc_decode_battery(charging, &battery));
    assert(battery.valid && battery.charging && battery.percent == 85U);

    /* Charging at an empty gauge is still a real reading. */
    const uint8_t empty_charging[2] = {0x0bU, 0x80U};
    assert(solar_os_picocalc_decode_battery(empty_charging, &battery));
    assert(battery.valid && battery.charging && battery.percent == 0U);

    const uint8_t garbage[2] = {0x0bU, 0x7fU};
    assert(solar_os_picocalc_decode_battery(garbage, &battery));
    assert(battery.valid && battery.percent == 100U);

    assert(!solar_os_picocalc_decode_battery(NULL, &battery));
    assert(!solar_os_picocalc_decode_battery(discharging, NULL));
}

static void test_battery_wrong_register(void)
{
    /* A reply to another register must not replace the last reading: a key
     * entry {1, 'a'} would otherwise read as 97 percent. */
    static const uint8_t replies[][2] = {
        {0x01U, 'a'}, {0x03U, 'a'}, {0x00U, 0x16U}, {0x00U, 0x00U},
        {0x05U, 0x50U}, {0x0aU, 0x40U}, {0x0eU, 0x01U}, {0x8bU, 0x55U},
    };
    for (unsigned i = 0; i < sizeof(replies) / sizeof(replies[0]); i++) {
        solar_os_picocalc_battery_t battery = {.valid = true, .percent = 42U, .charging = true};
        assert(!solar_os_picocalc_decode_battery(replies[i], &battery));
        assert(battery.valid && battery.percent == 42U && battery.charging);
    }
}

static void test_voltage_estimate(void)
{
    assert(solar_os_picocalc_estimate_millivolts(0U, 3000U, 4120U) == 3000U);
    assert(solar_os_picocalc_estimate_millivolts(100U, 3000U, 4120U) == 4120U);
    assert(solar_os_picocalc_estimate_millivolts(50U, 3000U, 4120U) == 3560U);
    /* Out-of-range input clamps; a degenerate range returns its floor. */
    assert(solar_os_picocalc_estimate_millivolts(250U, 3000U, 4120U) == 4120U);
    assert(solar_os_picocalc_estimate_millivolts(50U, 4000U, 4000U) == 4000U);
    assert(solar_os_picocalc_estimate_millivolts(50U, 4200U, 3000U) == 4200U);

    uint16_t previous = 0U;
    for (unsigned percent = 0U; percent <= 100U; percent++) {
        const uint16_t mv = solar_os_picocalc_estimate_millivolts((uint8_t)percent, 3000U, 4120U);
        assert(mv >= 3000U && mv <= 4120U);
        assert(mv >= previous);
        previous = mv;
    }
}

static void test_any_down(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_keyboard_reset(&kb);
    assert(!solar_os_picocalc_keyboard_any_down(NULL));
    assert(!solar_os_picocalc_keyboard_any_down(&kb));

    expect_press(&kb, 'a', 'a');
    assert(solar_os_picocalc_keyboard_any_down(&kb));
    expect_release(&kb, 'a', 'a');
    assert(!solar_os_picocalc_keyboard_any_down(&kb));

    /* A modifier on its own counts: the next key follows soon. */
    expect_press(&kb, MOD_CTRL, MOD_CTRL);
    assert(solar_os_picocalc_keyboard_any_down(&kb));
    expect_release(&kb, MOD_CTRL, MOD_CTRL);
    assert(!solar_os_picocalc_keyboard_any_down(&kb));

    /* Sym and the power key are not tracked. */
    expect_none(&kb, PRESSED, MOD_SYM);
    solar_os_picocalc_key_transition_t t = {0};
    assert(decode(&kb, PRESSED, 0x91U, &t) == SOLAR_OS_PICOCALC_KEY_POWER);
    assert(!solar_os_picocalc_keyboard_any_down(&kb));
}

static void test_poll_defaults(void)
{
    solar_os_picocalc_poll_t poll;
    memset(&poll, 0xff, sizeof(poll));
    solar_os_picocalc_poll_defaults(&poll);
    assert(poll.fast_ms == SOLAR_OS_PICOCALC_POLL_FAST_MS);
    assert(poll.idle_ms == SOLAR_OS_PICOCALC_POLL_IDLE_MS);
    assert(poll.screen_off_ms == SOLAR_OS_PICOCALC_POLL_SCREEN_OFF_MS);
    assert(poll.linger_ms == SOLAR_OS_PICOCALC_POLL_LINGER_MS);
    solar_os_picocalc_poll_defaults(NULL);

    /* Fast is no slower than the old fixed 10 ms poll. The others are
     * slower as less is going on, and well inside the controller's 2.5 s
     * I2C timeout. The linger outlasts the controller's 300 ms hold delay,
     * after which a held key is re-sent about every 100 ms. */
    assert(poll.fast_ms <= 10U);
    assert(poll.fast_ms < poll.idle_ms && poll.idle_ms < poll.screen_off_ms);
    assert(poll.screen_off_ms <= SOLAR_OS_PICOCALC_POLL_MAX_MS);
    assert(SOLAR_OS_PICOCALC_POLL_MAX_MS < 2500U);
    assert(poll.linger_ms > 300U);
    /* The first key after a pause: about 20 ms scan + idle + 5 ms exchange. */
    assert(20U + poll.idle_ms + 5U < 100U);
}

static void test_poll_mode(void)
{
    solar_os_picocalc_poll_t poll;
    solar_os_picocalc_poll_defaults(&poll);
    const uint32_t linger = poll.linger_ms;

    /* A key or modifier down is fast however long ago the last entry was. */
    assert(solar_os_picocalc_poll_mode(&poll, true, 0U, false) == SOLAR_OS_PICOCALC_POLL_FAST);
    assert(solar_os_picocalc_poll_mode(&poll, true, 60000U, false) == SOLAR_OS_PICOCALC_POLL_FAST);
    assert(solar_os_picocalc_poll_mode(&poll, true, 60000U, true) == SOLAR_OS_PICOCALC_POLL_FAST);

    /* Fast through the linger time after the last entry, then idle. */
    assert(solar_os_picocalc_poll_mode(&poll, false, 0U, false) == SOLAR_OS_PICOCALC_POLL_FAST);
    assert(solar_os_picocalc_poll_mode(&poll, false, linger - 1U, false) ==
           SOLAR_OS_PICOCALC_POLL_FAST);
    assert(solar_os_picocalc_poll_mode(&poll, false, linger, false) == SOLAR_OS_PICOCALC_POLL_IDLE);
    assert(solar_os_picocalc_poll_mode(&poll, false, UINT32_MAX, false) ==
           SOLAR_OS_PICOCALC_POLL_IDLE);

    /* The screen being off only slows an otherwise idle keyboard. */
    assert(solar_os_picocalc_poll_mode(&poll, false, linger - 1U, true) ==
           SOLAR_OS_PICOCALC_POLL_FAST);
    assert(solar_os_picocalc_poll_mode(&poll, false, linger, true) ==
           SOLAR_OS_PICOCALC_POLL_SCREEN_OFF);

    /* A zero linger leaves only held keys fast. */
    poll.linger_ms = 0U;
    assert(solar_os_picocalc_poll_mode(&poll, false, 0U, false) == SOLAR_OS_PICOCALC_POLL_IDLE);
    assert(solar_os_picocalc_poll_mode(&poll, true, 0U, false) == SOLAR_OS_PICOCALC_POLL_FAST);

    assert(solar_os_picocalc_poll_mode(NULL, false, 60000U, true) == SOLAR_OS_PICOCALC_POLL_FAST);
}

static void test_poll_wait(void)
{
    solar_os_picocalc_poll_t poll;
    solar_os_picocalc_poll_defaults(&poll);
    assert(solar_os_picocalc_poll_wait_ms(&poll, SOLAR_OS_PICOCALC_POLL_FAST) ==
           SOLAR_OS_PICOCALC_POLL_FAST_MS);
    assert(solar_os_picocalc_poll_wait_ms(&poll, SOLAR_OS_PICOCALC_POLL_IDLE) ==
           SOLAR_OS_PICOCALC_POLL_IDLE_MS);
    assert(solar_os_picocalc_poll_wait_ms(&poll, SOLAR_OS_PICOCALC_POLL_SCREEN_OFF) ==
           SOLAR_OS_PICOCALC_POLL_SCREEN_OFF_MS);

    /* Overrides apply, within 1..POLL_MAX_MS. */
    poll = (solar_os_picocalc_poll_t) {.fast_ms = 0U, .idle_ms = 250U, .screen_off_ms = 60000U};
    assert(solar_os_picocalc_poll_wait_ms(&poll, SOLAR_OS_PICOCALC_POLL_FAST) == 1U);
    assert(solar_os_picocalc_poll_wait_ms(&poll, SOLAR_OS_PICOCALC_POLL_IDLE) == 250U);
    assert(solar_os_picocalc_poll_wait_ms(&poll, SOLAR_OS_PICOCALC_POLL_SCREEN_OFF) ==
           SOLAR_OS_PICOCALC_POLL_MAX_MS);

    assert(solar_os_picocalc_poll_wait_ms(NULL, SOLAR_OS_PICOCALC_POLL_IDLE) ==
           SOLAR_OS_PICOCALC_POLL_FAST_MS);
}

/* Feed a FIFO sequence through the decoder and the poll policy together, the
 * way the worker does, and check the wait it would choose after each entry. */
static void test_poll_follows_keys(void)
{
    solar_os_picocalc_keyboard_t kb;
    solar_os_picocalc_poll_t poll;
    solar_os_picocalc_keyboard_reset(&kb);
    solar_os_picocalc_poll_defaults(&poll);
    const uint32_t linger = poll.linger_ms;

#define WAIT_AFTER(since, screen_off)                                                    \
    solar_os_picocalc_poll_wait_ms(&poll, solar_os_picocalc_poll_mode(                   \
        &poll, solar_os_picocalc_keyboard_any_down(&kb), (since), (screen_off)))

    assert(WAIT_AFTER(linger, false) == SOLAR_OS_PICOCALC_POLL_IDLE_MS);
    assert(WAIT_AFTER(linger, true) == SOLAR_OS_PICOCALC_POLL_SCREEN_OFF_MS);

    /* Ctrl held for a long time before C: still fast when C comes. */
    expect_press(&kb, MOD_CTRL, MOD_CTRL);
    assert(WAIT_AFTER(5U * linger, false) == SOLAR_OS_PICOCALC_POLL_FAST_MS);
    expect_press(&kb, 'c', 'c');
    expect_release(&kb, MOD_CTRL, MOD_CTRL);
    /* C still held: its release must be seen quickly. */
    assert(WAIT_AFTER(5U * linger, false) == SOLAR_OS_PICOCALC_POLL_FAST_MS);
    expect_release(&kb, 'c', 'c');
    assert(WAIT_AFTER(0U, false) == SOLAR_OS_PICOCALC_POLL_FAST_MS);
    assert(WAIT_AFTER(linger, false) == SOLAR_OS_PICOCALC_POLL_IDLE_MS);

    /* A held arrow key, re-sent by the controller as HOLD. */
    expect_press(&kb, 0xb5U, 0xb5U);
    expect_none(&kb, HOLD, 0xb5U);
    assert(WAIT_AFTER(5U * linger, true) == SOLAR_OS_PICOCALC_POLL_FAST_MS);
    expect_release(&kb, 0xb5U, 0xb5U);
    assert(WAIT_AFTER(linger, true) == SOLAR_OS_PICOCALC_POLL_SCREEN_OFF_MS);

    /* Losing the controller resets the decoder, so polling slows again. */
    expect_press(&kb, 'q', 'q');
    expect_press(&kb, MOD_ALT, MOD_ALT);
    solar_os_picocalc_keyboard_reset(&kb);
    assert(WAIT_AFTER(linger, false) == SOLAR_OS_PICOCALC_POLL_IDLE_MS);
#undef WAIT_AFTER
}

int main(void)
{
    test_fifo_empty();
    test_fifo_valid();
    test_plain_key_and_repeats();
    test_release_after_case_change();
    test_symbol_identities();
    test_modifiers();
    test_alt_normalisation();
    test_special_keys();
    test_function_keys();
    test_unsupported_and_power();
    test_overflow();
    test_default_keymap_codes();
    test_joystick_register();
    test_shift_arrows();
    test_shift_arrows_plain_arrow_held();
    test_null_arguments();
    test_lcd_backlight_register();
    test_keyboard_backlight_register();
    test_battery_register();
    test_battery_wrong_register();
    test_voltage_estimate();
    test_any_down();
    test_poll_defaults();
    test_poll_mode();
    test_poll_wait();
    test_poll_follows_keys();
    puts("picocalc_codec_test: ok");
    return 0;
}

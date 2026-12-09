/* The PicoCalc key path end to end: controller FIFO entries through the codec,
 * the default source keymap and the input service's HID translation, as the
 * keymap service publishes them. */
#define main input_service_tests
#include "input_test.c"
#undef main

#include "solar_os_input_keymap_mapper.h"
#include "solar_os_picocalc_codec.h"

#define PRESSED SOLAR_OS_PICOCALC_STATE_PRESSED
#define RELEASED SOLAR_OS_PICOCALC_STATE_RELEASED

#define CODE_ALT 0xa1U
#define CODE_SHL 0xa2U
#define CODE_CTRL 0xa5U
#define CODE_ENTER 0x0aU
#define CODE_BACKSPACE 0x08U
#define CODE_TAB 0x09U
#define CODE_ESC 0xb1U
#define CODE_LEFT 0xb4U
#define CODE_UP 0xb5U
#define CODE_DOWN 0xb6U
#define CODE_RIGHT 0xb7U
#define CODE_BREAK 0xd0U
#define CODE_INSERT 0xd1U
#define CODE_HOME 0xd2U
#define CODE_DEL 0xd4U
#define CODE_END 0xd5U
#define CODE_PAGE_UP 0xd6U
#define CODE_PAGE_DOWN 0xd7U
#define CODE_CAPS 0xc1U

typedef struct {
    bool published;
    uint16_t usage;
    /* The key the keymap service writes, and what a character reader gets. */
    uint8_t key;
    uint8_t text;
    uint8_t modifiers;
} published_t;

static solar_os_input_keymap_t map;
static solar_os_input_keymap_state_t state;
static solar_os_picocalc_keyboard_t keyboard;

static void reset(void)
{
    solar_os_picocalc_default_keymap(&map);
    assert(solar_os_input_keymap_validate(&map) == ESP_OK);
    memset(&state, 0, sizeof(state));
    solar_os_picocalc_keyboard_reset(&keyboard);
}

/* One FIFO entry, published as solar_os_input_keymap_process() would. */
static published_t feed(uint8_t fifo_state, uint8_t code)
{
    published_t out = {0};
    solar_os_picocalc_key_transition_t t;
    if (solar_os_picocalc_keyboard_decode(&keyboard, fifo_state, code, &t) !=
        SOLAR_OS_PICOCALC_KEY_TRANSITION) {
        return out;
    }
    solar_os_input_keymap_transition_t mapped;
    if (!solar_os_input_keymap_decode(&state, &map, t.code, t.pressed, &mapped)) {
        return out;
    }
    out.published = true;
    out.usage = mapped.usage;
    out.modifiers = mapped.modifiers;
    out.key = mapped.key != 0U ? mapped.key :
        solar_os_input_translate_hid_usage(mapped.usage, mapped.modifiers, state.caps_lock);
    out.text = solar_os_input_translate_char_key(out.key, out.modifiers);
    return out;
}

static published_t press(uint8_t code) { return feed(PRESSED, code); }
static published_t release(uint8_t code) { return feed(RELEASED, code); }

static void expect_key(uint8_t code, uint8_t key, uint8_t modifiers)
{
    const published_t p = press(code);
    assert(p.published);
    if (p.key != key || p.modifiers != modifiers) {
        fprintf(stderr, "code 0x%02x: key 0x%02x mods 0x%02x, expected 0x%02x 0x%02x\n",
                code, p.key, p.modifiers, key, modifiers);
        assert(false);
    }
    assert(release(code).published);
}

static void test_plain_keys(void)
{
    reset();
    expect_key('a', 'a', 0U);
    expect_key('A', 'A', 0U);
    expect_key('!', '!', 0U);
    expect_key('+', '+', 0U);
    expect_key(' ', ' ', 0U);
    expect_key(CODE_ENTER, SOLAR_OS_KEY_ENTER, 0U);
    expect_key(CODE_BACKSPACE, '\b', 0U);
    expect_key(CODE_TAB, '\t', 0U);
    expect_key(CODE_ESC, SOLAR_OS_KEY_ESCAPE, 0U);
    expect_key(CODE_UP, SOLAR_OS_KEY_UP, 0U);
    expect_key(CODE_DOWN, SOLAR_OS_KEY_DOWN, 0U);
    expect_key(CODE_LEFT, SOLAR_OS_KEY_LEFT, 0U);
    expect_key(CODE_RIGHT, SOLAR_OS_KEY_RIGHT, 0U);
    expect_key(CODE_DEL, SOLAR_OS_KEY_DELETE, 0U);
    for (uint8_t i = 0; i < 9U; i++) {
        expect_key((uint8_t)(0x81U + i), (uint8_t)(SOLAR_OS_KEY_F1 + i), 0U);
    }
    expect_key(0x90U, SOLAR_OS_KEY_F10, 0U);
}

static void test_shifted_navigation_keeps_meaning(void)
{
    reset();
    /* Shift is applied by the controller and never published, so its Page
     * Up/Down, Home, End and Break are not Shift+ variants. */
    assert(!press(CODE_SHL).published);
    expect_key(CODE_PAGE_UP, SOLAR_OS_KEY_PAGE_UP, 0U);
    expect_key(CODE_PAGE_DOWN, SOLAR_OS_KEY_PAGE_DOWN, 0U);
    expect_key(CODE_HOME, SOLAR_OS_KEY_HOME, 0U);
    expect_key(CODE_END, SOLAR_OS_KEY_END, 0U);
    expect_key(CODE_BREAK, SOLAR_OS_KEY_APP_EXIT, 0U);
    expect_key(0x86U, SOLAR_OS_KEY_F6, 0U);
    /* Shift+Enter is Insert, which SolarOS has no character for; it is still
     * published with its usage for apps and keymaps. */
    const published_t insert = press(CODE_INSERT);
    assert(insert.published && insert.usage == 0x49U);
    assert(release(CODE_INSERT).published);
    assert(!release(CODE_SHL).published);
    assert(!press(CODE_CAPS).published);
    assert(!release(CODE_CAPS).published);
}

static void test_ctrl_alt_delete_closes_the_app(void)
{
    reset();
    assert(press(CODE_CTRL).published);
    assert(press(CODE_ALT).published);
    expect_key(CODE_DEL, SOLAR_OS_KEY_APP_EXIT,
               SOLAR_OS_INPUT_MOD_LEFT_CTRL | SOLAR_OS_INPUT_MOD_LEFT_ALT);
}

static void test_zoom_shortcuts(void)
{
    reset();
    assert(press(CODE_CTRL).published);
    expect_key('=', SOLAR_OS_KEY_CTRL_PLUS, SOLAR_OS_INPUT_MOD_LEFT_CTRL);
    expect_key('-', SOLAR_OS_KEY_CTRL_MINUS, SOLAR_OS_INPUT_MOD_LEFT_CTRL);
    /* With Shift as well, as on a PC keyboard. */
    assert(!press(CODE_SHL).published);
    expect_key('+', SOLAR_OS_KEY_CTRL_PLUS, SOLAR_OS_INPUT_MOD_LEFT_CTRL);
    expect_key('_', SOLAR_OS_KEY_CTRL_MINUS, SOLAR_OS_INPUT_MOD_LEFT_CTRL);
}

static void test_modifier_alone_is_published(void)
{
    reset();
    /* Alt alone opens the session overlay, as on other keyboards. */
    const published_t alt = press(CODE_ALT);
    assert(alt.published && alt.key == 0U && alt.usage == 0xe2U &&
           alt.modifiers == SOLAR_OS_INPUT_MOD_LEFT_ALT);
    const published_t up = release(CODE_ALT);
    assert(up.published && up.key == 0U && up.modifiers == 0U);

    const published_t ctrl = press(CODE_CTRL);
    assert(ctrl.published && ctrl.key == 0U && ctrl.modifiers == SOLAR_OS_INPUT_MOD_LEFT_CTRL);
    assert(release(CODE_CTRL).published);
}

static void test_confirmed_shortcuts_still_work(void)
{
    reset();
    /* Alt+Tab, Alt+Left/Right and Alt+Enter: session switching and full
     * screen read these keys with Alt in the modifiers. */
    assert(press(CODE_ALT).published);
    expect_key(CODE_TAB, '\t', SOLAR_OS_INPUT_MOD_LEFT_ALT);
    expect_key(CODE_LEFT, SOLAR_OS_KEY_LEFT, SOLAR_OS_INPUT_MOD_LEFT_ALT);
    expect_key(CODE_RIGHT, SOLAR_OS_KEY_RIGHT, SOLAR_OS_INPUT_MOD_LEFT_ALT);
    expect_key(CODE_ENTER, SOLAR_OS_KEY_ENTER, SOLAR_OS_INPUT_MOD_LEFT_ALT);
    assert(release(CODE_ALT).published);

    /* Ctrl+Left/Right move a word. */
    assert(press(CODE_CTRL).published);
    published_t p = press(CODE_LEFT);
    assert(p.text == SOLAR_OS_KEY_CTRL_LEFT);
    assert(release(CODE_LEFT).published);
    p = press(CODE_RIGHT);
    assert(p.text == SOLAR_OS_KEY_CTRL_RIGHT);
    assert(release(CODE_RIGHT).published);
    assert(release(CODE_CTRL).published);
}

static void test_ctrl_and_alt_letters(void)
{
    reset();
    assert(press(CODE_CTRL).published);
    expect_key('c', 0x03U, SOLAR_OS_INPUT_MOD_LEFT_CTRL);
    /* Ctrl+Shift+Tab is Ctrl+Home. */
    assert(!press(CODE_SHL).published);
    published_t p = press(CODE_HOME);
    assert(p.key == SOLAR_OS_KEY_CTRL_HOME);
    assert(release(CODE_HOME).published);
    assert(!release(CODE_SHL).published);
    assert(release(CODE_CTRL).published);

    /* Alt+letter: the controller sends a capital; the letter is lowercase. */
    assert(press(CODE_ALT).published);
    expect_key('F', 'f', SOLAR_OS_INPUT_MOD_LEFT_ALT);
    /* Alt+I arrives as Insert and is the letter I. */
    expect_key(CODE_INSERT, 'i', SOLAR_OS_INPUT_MOD_LEFT_ALT);
    /* Shift is not published, so Alt+Shift+letter gives the same letter. */
    assert(!press(CODE_SHL).published);
    expect_key('F', 'f', SOLAR_OS_INPUT_MOD_LEFT_ALT);
    /* Break under Ctrl or Alt has no output: only the plain Shift+Esc closes. */
    p = press(CODE_BREAK);
    assert(p.key == 0U);
    assert(release(CODE_BREAK).published);
}

static void test_layout_applies_only_to_ctrl_and_alt(void)
{
    reset();
    assert(solar_os_input_set_keyboard_layout(SOLAR_OS_INPUT_KEYBOARD_LAYOUT_DE) == ESP_OK);
    /* Typed letters are the controller's own characters. */
    expect_key('z', 'z', 0U);
    expect_key('y', 'y', 0U);
    /* Ctrl combinations follow the selected layout's letters. */
    assert(press(CODE_CTRL).published);
    expect_key('z', 'y' - 'a' + 1U, SOLAR_OS_INPUT_MOD_LEFT_CTRL);
    assert(release(CODE_CTRL).published);
    assert(solar_os_input_set_keyboard_layout(SOLAR_OS_INPUT_KEYBOARD_LAYOUT_US) == ESP_OK);
}

/* The driver writes Shift+Left/Right straight to the source with these
 * usages and modifiers; they must reach the selection keys. */
static void test_shift_arrow_keys(void)
{
    const uint8_t shift = SOLAR_OS_INPUT_MOD_LEFT_SHIFT;
    const uint8_t ctrl_shift = SOLAR_OS_INPUT_MOD_LEFT_CTRL | SOLAR_OS_INPUT_MOD_LEFT_SHIFT;
    assert(solar_os_input_translate_hid_usage(0x50U, shift, false) == SOLAR_OS_KEY_SHIFT_LEFT);
    assert(solar_os_input_translate_hid_usage(0x4fU, shift, false) == SOLAR_OS_KEY_SHIFT_RIGHT);
    assert(solar_os_input_translate_hid_usage(0x50U, ctrl_shift, false) ==
           SOLAR_OS_KEY_CTRL_SHIFT_LEFT);
    assert(solar_os_input_translate_hid_usage(0x4fU, ctrl_shift, false) ==
           SOLAR_OS_KEY_CTRL_SHIFT_RIGHT);
}

int main(void)
{
    test_shift_arrow_keys();
    test_plain_keys();
    test_shifted_navigation_keeps_meaning();
    test_ctrl_alt_delete_closes_the_app();
    test_zoom_shortcuts();
    test_modifier_alone_is_published();
    test_confirmed_shortcuts_still_work();
    test_ctrl_and_alt_letters();
    test_layout_applies_only_to_ctrl_and_alt();
    puts("picocalc_keymap_test: ok");
    return 0;
}

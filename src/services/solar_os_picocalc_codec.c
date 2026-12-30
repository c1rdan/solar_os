#include "solar_os_picocalc_codec.h"

#include <stddef.h>
#include <string.h>

#include "solar_os_input.h"
#include "solar_os_keys.h"

/* Key codes from the PicoCalc keyboard controller firmware (keyboard.h). */
#define PICOCALC_KEY_BACKSPACE 0x08U
#define PICOCALC_KEY_TAB 0x09U
#define PICOCALC_KEY_ENTER 0x0aU
#define PICOCALC_KEY_F1 0x81U
#define PICOCALC_KEY_F9 0x89U
#define PICOCALC_KEY_F10 0x90U
#define PICOCALC_KEY_POWER 0x91U
#define PICOCALC_KEY_MOD_ALT 0xa1U
#define PICOCALC_KEY_MOD_SHL 0xa2U
#define PICOCALC_KEY_MOD_SHR 0xa3U
#define PICOCALC_KEY_MOD_SYM 0xa4U
#define PICOCALC_KEY_MOD_CTRL 0xa5U
#define PICOCALC_KEY_ESC 0xb1U
#define PICOCALC_KEY_LEFT SOLAR_OS_PICOCALC_CODE_LEFT
#define PICOCALC_KEY_UP 0xb5U
#define PICOCALC_KEY_DOWN 0xb6U
#define PICOCALC_KEY_RIGHT SOLAR_OS_PICOCALC_CODE_RIGHT
#define PICOCALC_KEY_CAPS_LOCK 0xc1U
#define PICOCALC_KEY_BREAK 0xd0U
#define PICOCALC_KEY_INSERT 0xd1U
#define PICOCALC_KEY_HOME 0xd2U
#define PICOCALC_KEY_DEL 0xd4U
#define PICOCALC_KEY_END 0xd5U
#define PICOCALC_KEY_PAGE_UP 0xd6U
#define PICOCALC_KEY_PAGE_DOWN 0xd7U

/* Shifted character -> the unshifted character on the same physical key. */
static const char shifted_pairs[][2] = {
    {'~', '`'}, {'!', '1'}, {'@', '2'}, {'#', '3'}, {'$', '4'}, {'%', '5'},
    {'^', '6'}, {'&', '7'}, {'*', '8'}, {'(', '9'}, {')', '0'}, {'_', '-'},
    {'+', '='}, {'|', '\\'}, {'?', '/'}, {'>', '.'}, {'<', ','}, {':', ';'},
    {'"', '\''}, {'{', '['}, {'}', ']'},
};

static uint8_t modifier_bit(uint8_t code)
{
    switch (code) {
    case PICOCALC_KEY_MOD_CTRL: return SOLAR_OS_INPUT_MOD_LEFT_CTRL;
    case PICOCALC_KEY_MOD_ALT: return SOLAR_OS_INPUT_MOD_LEFT_ALT;
    case PICOCALC_KEY_MOD_SHL: return SOLAR_OS_INPUT_MOD_LEFT_SHIFT;
    case PICOCALC_KEY_MOD_SHR: return SOLAR_OS_INPUT_MOD_RIGHT_SHIFT;
    default: return 0U;
    }
}

static bool is_modifier(uint8_t code)
{
    return code == PICOCALC_KEY_MOD_ALT || code == PICOCALC_KEY_MOD_SHL ||
        code == PICOCALC_KEY_MOD_SHR || code == PICOCALC_KEY_MOD_SYM ||
        code == PICOCALC_KEY_MOD_CTRL;
}

static bool alt_without_shift(uint8_t held_modifiers)
{
    return (held_modifiers & SOLAR_OS_INPUT_MOD_ALT) != 0U &&
        (held_modifiers & SOLAR_OS_INPUT_MOD_SHIFT) == 0U;
}

/* Map a code to the identity of the physical key that produced it. Insert is
 * Shift+Enter, or Alt+I. */
static uint8_t physical_id(uint8_t code, uint8_t held_modifiers)
{
    if (code >= 'A' && code <= 'Z') {
        return (uint8_t)(code - 'A' + 'a');
    }
    for (size_t i = 0; i < sizeof(shifted_pairs) / sizeof(shifted_pairs[0]); i++) {
        if ((uint8_t)shifted_pairs[i][0] == code) {
            return (uint8_t)shifted_pairs[i][1];
        }
    }
    switch (code) {
    /* Shift+F1..F5 report F6..F10; F10 sits apart from F1..F9 in the table. */
    case PICOCALC_KEY_F1 + 5U:
    case PICOCALC_KEY_F1 + 6U:
    case PICOCALC_KEY_F1 + 7U:
    case PICOCALC_KEY_F1 + 8U:
        return (uint8_t)(code - 5U);
    case PICOCALC_KEY_F10: return (uint8_t)(PICOCALC_KEY_F1 + 4U);
    case PICOCALC_KEY_END: return PICOCALC_KEY_DEL;
    case PICOCALC_KEY_HOME: return PICOCALC_KEY_TAB;
    case PICOCALC_KEY_BREAK: return PICOCALC_KEY_ESC;
    case PICOCALC_KEY_INSERT:
        return (held_modifiers & SOLAR_OS_INPUT_MOD_ALT) != 0U ? (uint8_t)'i' : PICOCALC_KEY_ENTER;
    case PICOCALC_KEY_PAGE_UP: return PICOCALC_KEY_UP;
    case PICOCALC_KEY_PAGE_DOWN: return PICOCALC_KEY_DOWN;
    default: return code;
    }
}

/* The keymap code for a press: the controller code, except that Alt leaves
 * letters uppercase and turns I into Insert. */
static uint8_t keymap_code(uint8_t code, uint8_t held_modifiers)
{
    if (code == PICOCALC_KEY_INSERT && (held_modifiers & SOLAR_OS_INPUT_MOD_ALT) != 0U) {
        return (held_modifiers & SOLAR_OS_INPUT_MOD_SHIFT) != 0U ? (uint8_t)'I' : (uint8_t)'i';
    }
    if (code >= 'A' && code <= 'Z' && alt_without_shift(held_modifiers)) {
        return (uint8_t)(code - 'A' + 'a');
    }
    return code;
}

/* Default keymap entries: code, HID usage, direct key. A zero key leaves the
 * output to the usage. */
typedef struct {
    uint8_t code;
    uint8_t usage;
    uint8_t key;
} default_entry_t;

static const default_entry_t default_entries[] = {
    {' ', 0x2cU, ' '},
    {'-', 0x2dU, '-'}, {'_', 0x2dU, '_'},
    {'=', 0x2eU, '='}, {'+', 0x2eU, '+'},
    {'[', 0x2fU, '['}, {'{', 0x2fU, '{'},
    {']', 0x30U, ']'}, {'}', 0x30U, '}'},
    {'\\', 0x31U, '\\'}, {'|', 0x31U, '|'},
    {';', 0x33U, ';'}, {':', 0x33U, ':'},
    {'\'', 0x34U, '\''}, {'"', 0x34U, '"'},
    {'`', 0x35U, '`'}, {'~', 0x35U, '~'},
    {',', 0x36U, ','}, {'<', 0x36U, '<'},
    {'.', 0x37U, '.'}, {'>', 0x37U, '>'},
    {'/', 0x38U, '/'}, {'?', 0x38U, '?'},
    {'!', 0x1eU, '!'}, {'@', 0x1fU, '@'}, {'#', 0x20U, '#'}, {'$', 0x21U, '$'},
    {'%', 0x22U, '%'}, {'^', 0x23U, '^'}, {'&', 0x24U, '&'}, {'*', 0x25U, '*'},
    {'(', 0x26U, '('}, {')', 0x27U, ')'},
    {PICOCALC_KEY_ENTER, 0x28U, 0U},
    {PICOCALC_KEY_ESC, 0x29U, 0U},
    {PICOCALC_KEY_BACKSPACE, 0x2aU, 0U},
    {PICOCALC_KEY_TAB, 0x2bU, 0U},
    {PICOCALC_KEY_INSERT, 0x49U, 0U},
    {PICOCALC_KEY_HOME, 0x4aU, 0U},
    {PICOCALC_KEY_PAGE_UP, 0x4bU, 0U},
    {PICOCALC_KEY_DEL, 0x4cU, 0U},
    {PICOCALC_KEY_END, 0x4dU, 0U},
    {PICOCALC_KEY_PAGE_DOWN, 0x4eU, 0U},
    {PICOCALC_KEY_RIGHT, 0x4fU, 0U},
    {PICOCALC_KEY_LEFT, 0x50U, 0U},
    {PICOCALC_KEY_DOWN, 0x51U, 0U},
    {PICOCALC_KEY_UP, 0x52U, 0U},
    {PICOCALC_KEY_BREAK, 0U, SOLAR_OS_KEY_APP_EXIT},
    {PICOCALC_KEY_F10, 0x43U, 0U},
    {PICOCALC_KEY_MOD_CTRL, 0xe0U, 0U},
    {PICOCALC_KEY_MOD_ALT, 0xe2U, 0U},
    /* Applied by the controller: entries without output. */
    {PICOCALC_KEY_MOD_SHL, 0U, 0U},
    {PICOCALC_KEY_MOD_SHR, 0U, 0U},
    {PICOCALC_KEY_CAPS_LOCK, 0U, 0U},
};

static void add_entry(solar_os_input_keymap_t *map, uint8_t code, uint8_t usage, uint8_t key)
{
    const unsigned slot = ++map->slot_count;
    map->physical[slot] = code;
    map->keys[0][slot] = (solar_os_input_keymap_key_t) {.usage = usage, .key = key};
}

void solar_os_picocalc_default_keymap(solar_os_input_keymap_t *map)
{
    if (map == NULL) {
        return;
    }
    memset(map, 0, sizeof(*map));
    for (uint8_t i = 0U; i < 26U; i++) {
        add_entry(map, (uint8_t)('a' + i), (uint8_t)(0x04U + i), (uint8_t)('a' + i));
        add_entry(map, (uint8_t)('A' + i), (uint8_t)(0x04U + i), (uint8_t)('A' + i));
    }
    for (uint8_t i = 0U; i < 10U; i++) {
        const uint8_t digit = i == 9U ? (uint8_t)'0' : (uint8_t)('1' + i);
        add_entry(map, digit, (uint8_t)(0x1eU + i), digit);
    }
    for (uint8_t i = 0U; i < 9U; i++) {
        add_entry(map, (uint8_t)(PICOCALC_KEY_F1 + i), (uint8_t)(0x3aU + i), 0U);
    }
    for (size_t i = 0; i < sizeof(default_entries) / sizeof(default_entries[0]); i++) {
        add_entry(map, default_entries[i].code, default_entries[i].usage, default_entries[i].key);
    }
}

static bool known_code(uint8_t code)
{
    if ((code >= 'a' && code <= 'z') || (code >= 'A' && code <= 'Z') ||
        (code >= '0' && code <= '9') || (code >= PICOCALC_KEY_F1 && code <= PICOCALC_KEY_F9)) {
        return true;
    }
    for (size_t i = 0; i < sizeof(default_entries) / sizeof(default_entries[0]); i++) {
        if (default_entries[i].code == code) {
            return true;
        }
    }
    return false;
}

static solar_os_picocalc_down_key_t *find_down(
    solar_os_picocalc_keyboard_t *keyboard,
    uint8_t id,
    size_t *index)
{
    for (size_t i = 0; i < keyboard->down_count; i++) {
        if (keyboard->down[i].id == id) {
            if (index != NULL) {
                *index = i;
            }
            return &keyboard->down[i];
        }
    }
    return NULL;
}

static void remove_down(solar_os_picocalc_keyboard_t *keyboard, size_t index)
{
    keyboard->down_count--;
    if (index < keyboard->down_count) {
        memmove(&keyboard->down[index],
                &keyboard->down[index + 1U],
                (keyboard->down_count - index) * sizeof(keyboard->down[0]));
    }
}

void solar_os_picocalc_keyboard_reset(solar_os_picocalc_keyboard_t *keyboard)
{
    if (keyboard != NULL) {
        memset(keyboard, 0, sizeof(*keyboard));
    }
}

bool solar_os_picocalc_keyboard_fifo_empty(uint8_t state, uint8_t code)
{
    return state == SOLAR_OS_PICOCALC_STATE_IDLE && code == 0U;
}

bool solar_os_picocalc_keyboard_fifo_valid(uint8_t state, uint8_t code)
{
    return state <= SOLAR_OS_PICOCALC_STATE_RELEASED &&
        (state != SOLAR_OS_PICOCALC_STATE_IDLE || code == 0U);
}

static solar_os_picocalc_key_result_t decode_modifier(
    solar_os_picocalc_keyboard_t *keyboard,
    uint8_t state,
    uint8_t code,
    solar_os_picocalc_key_transition_t *transition)
{
    /* Sym has no physical key on the PicoCalc. */
    const uint8_t bit = modifier_bit(code);
    if (bit == 0U) {
        return SOLAR_OS_PICOCALC_KEY_NONE;
    }
    const bool held = (keyboard->held_modifiers & bit) != 0U;
    const bool pressed = state != SOLAR_OS_PICOCALC_STATE_RELEASED;
    /* HOLD repeats of a held modifier, or a release with no press. */
    if (held == pressed) {
        return SOLAR_OS_PICOCALC_KEY_NONE;
    }
    if (pressed) {
        keyboard->held_modifiers |= bit;
    } else {
        keyboard->held_modifiers &= (uint8_t)~bit;
    }
    *transition = (solar_os_picocalc_key_transition_t) {.code = code, .pressed = pressed};
    return SOLAR_OS_PICOCALC_KEY_TRANSITION;
}

solar_os_picocalc_key_result_t solar_os_picocalc_keyboard_decode(
    solar_os_picocalc_keyboard_t *keyboard,
    uint8_t state,
    uint8_t code,
    solar_os_picocalc_key_transition_t *transition)
{
    if (keyboard == NULL || transition == NULL ||
        state == SOLAR_OS_PICOCALC_STATE_IDLE || state > SOLAR_OS_PICOCALC_STATE_RELEASED ||
        code == 0U) {
        return SOLAR_OS_PICOCALC_KEY_NONE;
    }
    if (is_modifier(code)) {
        return decode_modifier(keyboard, state, code, transition);
    }
    if (code == PICOCALC_KEY_POWER) {
        return state == SOLAR_OS_PICOCALC_STATE_PRESSED ?
            SOLAR_OS_PICOCALC_KEY_POWER : SOLAR_OS_PICOCALC_KEY_NONE;
    }

    const uint8_t id = physical_id(code, keyboard->held_modifiers);
    size_t index = 0U;
    solar_os_picocalc_down_key_t *down = find_down(keyboard, id, &index);

    if (state == SOLAR_OS_PICOCALC_STATE_RELEASED) {
        if (down == NULL && code == PICOCALC_KEY_INSERT) {
            /* Alt changed between press and release: Insert names either the
             * Enter key or the I key. */
            down = find_down(keyboard, id == PICOCALC_KEY_ENTER ? (uint8_t)'i' : PICOCALC_KEY_ENTER,
                             &index);
        }
        if (down == NULL) {
            return SOLAR_OS_PICOCALC_KEY_NONE;
        }
        *transition = (solar_os_picocalc_key_transition_t) {.code = down->code, .pressed = false};
        remove_down(keyboard, index);
        return SOLAR_OS_PICOCALC_KEY_TRANSITION;
    }

    /* PRESSED or HOLD. A key that is already down is a repeat of the
     * controller's own timer; SolarOS generates its own repeats. */
    if (down != NULL) {
        return SOLAR_OS_PICOCALC_KEY_NONE;
    }
    if (state == SOLAR_OS_PICOCALC_STATE_HOLD) {
        /* A HOLD with no recorded press: the press was lost or predates the
         * driver. Ignore it rather than invent a press. */
        return SOLAR_OS_PICOCALC_KEY_NONE;
    }

    const uint8_t mapped = keymap_code(code, keyboard->held_modifiers);
    if (!known_code(mapped)) {
        return SOLAR_OS_PICOCALC_KEY_UNSUPPORTED;
    }
    if (keyboard->down_count >= SOLAR_OS_PICOCALC_KEYS_DOWN_MAX) {
        return SOLAR_OS_PICOCALC_KEY_NONE;
    }
    keyboard->down[keyboard->down_count++] = (solar_os_picocalc_down_key_t) {
        .id = id,
        .code = mapped,
    };
    *transition = (solar_os_picocalc_key_transition_t) {.code = mapped, .pressed = true};
    return SOLAR_OS_PICOCALC_KEY_TRANSITION;
}

bool solar_os_picocalc_keyboard_any_down(const solar_os_picocalc_keyboard_t *keyboard)
{
    return keyboard != NULL && (keyboard->down_count > 0U || keyboard->held_modifiers != 0U);
}

bool solar_os_picocalc_keyboard_shift_held(const solar_os_picocalc_keyboard_t *keyboard)
{
    return keyboard != NULL && (keyboard->held_modifiers & SOLAR_OS_INPUT_MOD_SHIFT) != 0U;
}

bool solar_os_picocalc_keyboard_is_down(const solar_os_picocalc_keyboard_t *keyboard,
                                        uint8_t code)
{
    if (keyboard == NULL) {
        return false;
    }
    const uint8_t id = physical_id(code, 0U);
    for (size_t i = 0; i < keyboard->down_count; i++) {
        if (keyboard->down[i].id == id) {
            return true;
        }
    }
    return false;
}

void solar_os_picocalc_shift_arrows_reset(solar_os_picocalc_shift_arrows_t *arrows)
{
    if (arrows != NULL) {
        memset(arrows, 0, sizeof(*arrows));
    }
}

bool solar_os_picocalc_decode_joystick(const uint8_t data[2], uint8_t *switches)
{
    if (data == NULL || switches == NULL || data[0] != SOLAR_OS_PICOCALC_REG_JOYSTICK) {
        return false;
    }
    *switches = data[1];
    return true;
}

unsigned solar_os_picocalc_shift_arrows_update(solar_os_picocalc_shift_arrows_t *arrows,
                                               bool shift_held,
                                               bool sample_valid,
                                               uint8_t switches,
                                               uint8_t held,
                                               uint32_t now_ms,
                                               solar_os_picocalc_arrow_transition_t out[2])
{
    static const uint8_t bits[2] = {
        SOLAR_OS_PICOCALC_JOYSTICK_RIGHT, SOLAR_OS_PICOCALC_JOYSTICK_LEFT,
    };
    static const uint8_t codes[2] = {PICOCALC_KEY_RIGHT, PICOCALC_KEY_LEFT};
    unsigned count = 0U;

    if (arrows == NULL || out == NULL) {
        return 0U;
    }
    if (shift_held && !arrows->shift) {
        arrows->shift_ms = now_ms;
        arrows->sampled = false;
    }
    arrows->shift = shift_held;
    if (shift_held && sample_valid) {
        arrows->sampled = true;
    }

    for (unsigned i = 0U; i < 2U; i++) {
        const uint8_t bit = bits[i];
        const bool seen = shift_held && sample_valid && (switches & bit) == 0U;
        if (seen) {
            arrows->last_seen_ms[i] = now_ms;
        }
        /* Time since the arrow was last seen down, counted from no earlier
         * than when Shift went down. */
        const uint32_t since_seen = now_ms - arrows->last_seen_ms[i];
        const uint32_t since_shift = now_ms - arrows->shift_ms;
        const uint32_t since = since_seen < since_shift ? since_seen : since_shift;
        const bool expired = since > SOLAR_OS_PICOCALC_SHIFT_ARROW_RELEASE_MS;

        if ((arrows->down & bit) != 0U) {
            if (!shift_held || expired) {
                arrows->down &= (uint8_t)~bit;
                out[count++] = (solar_os_picocalc_arrow_transition_t) {
                    .code = codes[i], .pressed = false, .shifted = true,
                };
            }
        } else if (shift_held && (held & bit) != 0U) {
            /* A plain arrow pressed before Shift. Its release under Shift is
             * never reported; end it once samples stop showing it. */
            if (arrows->sampled && expired) {
                out[count++] = (solar_os_picocalc_arrow_transition_t) {
                    .code = codes[i], .pressed = false, .shifted = false,
                };
            }
        } else if (seen) {
            arrows->down |= bit;
            out[count++] = (solar_os_picocalc_arrow_transition_t) {
                .code = codes[i], .pressed = true, .shifted = true,
            };
        }
    }
    return count;
}

bool solar_os_picocalc_shift_arrows_active(const solar_os_picocalc_shift_arrows_t *arrows)
{
    /* After Shift goes up, one more update releases the arrows and clears the
     * Shift state, so the next Shift press starts afresh. */
    return arrows != NULL && (arrows->down != 0U || arrows->shift);
}

void solar_os_picocalc_poll_defaults(solar_os_picocalc_poll_t *poll)
{
    if (poll != NULL) {
        *poll = (solar_os_picocalc_poll_t) {
            .fast_ms = SOLAR_OS_PICOCALC_POLL_FAST_MS,
            .idle_ms = SOLAR_OS_PICOCALC_POLL_IDLE_MS,
            .screen_off_ms = SOLAR_OS_PICOCALC_POLL_SCREEN_OFF_MS,
            .linger_ms = SOLAR_OS_PICOCALC_POLL_LINGER_MS,
        };
    }
}

solar_os_picocalc_poll_mode_t solar_os_picocalc_poll_mode(const solar_os_picocalc_poll_t *poll,
                                                          bool keys_down,
                                                          uint32_t since_entry_ms,
                                                          bool screen_off)
{
    if (poll == NULL || keys_down || since_entry_ms < poll->linger_ms) {
        return SOLAR_OS_PICOCALC_POLL_FAST;
    }
    return screen_off ? SOLAR_OS_PICOCALC_POLL_SCREEN_OFF : SOLAR_OS_PICOCALC_POLL_IDLE;
}

uint32_t solar_os_picocalc_poll_wait_ms(const solar_os_picocalc_poll_t *poll,
                                        solar_os_picocalc_poll_mode_t mode)
{
    uint32_t wait_ms;
    if (poll == NULL) {
        return SOLAR_OS_PICOCALC_POLL_FAST_MS;
    }
    switch (mode) {
    case SOLAR_OS_PICOCALC_POLL_IDLE: wait_ms = poll->idle_ms; break;
    case SOLAR_OS_PICOCALC_POLL_SCREEN_OFF: wait_ms = poll->screen_off_ms; break;
    case SOLAR_OS_PICOCALC_POLL_FAST:
    default: wait_ms = poll->fast_ms; break;
    }
    /* Never spin on the bus, and never wait so long that the controller
     * resets its I2C peripheral. */
    if (wait_ms == 0U) {
        return 1U;
    }
    return wait_ms < SOLAR_OS_PICOCALC_POLL_MAX_MS ? wait_ms : SOLAR_OS_PICOCALC_POLL_MAX_MS;
}

#define LCD_REG_MIN 16U
#define LCD_REG_MAX 240U
#define KBD_REG_STEP 32U
#define KBD_REG_MAX 224U

uint8_t solar_os_picocalc_lcd_register_from_percent(uint8_t percent)
{
    if (percent > 100U) {
        percent = 100U;
    }
    return (uint8_t)(LCD_REG_MIN +
                     ((uint32_t)percent * (LCD_REG_MAX - LCD_REG_MIN) + 50U) / 100U);
}

uint8_t solar_os_picocalc_lcd_percent_from_register(uint8_t value)
{
    if (value <= LCD_REG_MIN) {
        return 0U;
    }
    if (value >= LCD_REG_MAX) {
        return 100U;
    }
    return (uint8_t)(((uint32_t)(value - LCD_REG_MIN) * 100U +
                      (LCD_REG_MAX - LCD_REG_MIN) / 2U) /
                     (LCD_REG_MAX - LCD_REG_MIN));
}

uint8_t solar_os_picocalc_kbd_register_from_percent(uint8_t percent)
{
    if (percent == 0U) {
        return 0U;
    }
    if (percent > 100U) {
        percent = 100U;
    }
    /* Round to a whole step so the value is exact, and keep at least the
     * first step: anything below it switches the backlight off. */
    uint32_t steps = ((uint32_t)percent * (KBD_REG_MAX / KBD_REG_STEP) + 50U) / 100U;
    if (steps == 0U) {
        steps = 1U;
    }
    return (uint8_t)(steps * KBD_REG_STEP);
}

bool solar_os_picocalc_decode_battery(const uint8_t data[2],
                                      solar_os_picocalc_battery_t *battery)
{
    if (data == NULL || battery == NULL || data[0] != SOLAR_OS_PICOCALC_REG_BATTERY) {
        return false;
    }
    const uint8_t value = data[1];
    battery->charging = (value & 0x80U) != 0U;
    battery->percent = (uint8_t)(value & 0x7fU);
    if (battery->percent > 100U) {
        battery->percent = 100U;
    }
    battery->valid = value != 0U;
    return true;
}

uint16_t solar_os_picocalc_estimate_millivolts(uint8_t percent,
                                               uint16_t empty_mv,
                                               uint16_t full_mv)
{
    if (full_mv <= empty_mv) {
        return empty_mv;
    }
    if (percent > 100U) {
        percent = 100U;
    }
    return (uint16_t)(empty_mv +
                      ((uint32_t)percent * (uint32_t)(full_mv - empty_mv) + 50U) / 100U);
}

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "solar_os_input_keymap_types_v1.h"

/* Protocol helpers for the Clockwork PicoCalc keyboard and power controller:
 * the key FIFO decoder, the default source keymap, the Shift+arrow sampler,
 * the backlight register encodings and the battery register. Pure logic with
 * no hardware access, so it is host-testable.
 *
 * Key FIFO decoder.
 *
 * The controller is an STM32 that scans the matrix and has already resolved
 * Shift, Caps Lock and the symbol layer, so most entries are finished
 * characters. Register 0x09 returns two bytes per entry: the key state, then
 * the key code. Its state machine has three quirks this decoder absorbs:
 *
 *  - It reports the character as it stands when the event is generated. A key
 *    pressed as "a" and released after Shift went down is released as "A", and
 *    Shift+1 releases as "!" or "1" depending on timing. Keys are therefore
 *    tracked by a canonical physical identity (the unshifted code), never by
 *    the character, or a release would be lost and the key would stick.
 *  - Printable keys are re-sent as PRESSED about every 100 ms while held and
 *    other keys are re-sent as HOLD. SolarOS owns auto-repeat, so repeats of a
 *    key that is already down are dropped.
 *  - Modifiers arrive as ordinary key events, repeated as HOLD while held.
 *
 * Each transition carries a keymap code: the controller code the key had when
 * it was pressed, normalised as below. The source keymap is indexed by these
 * codes, so "a" and "A", or Up and Page Up, are separate keymap entries, and a
 * release always reuses its press's code. Normalisation: with Alt held and no
 * Shift the controller leaves letters uppercase and turns Alt+I into Insert;
 * both are reported as the lowercase letter.
 */

#define SOLAR_OS_PICOCALC_STATE_IDLE 0U
#define SOLAR_OS_PICOCALC_STATE_PRESSED 1U
#define SOLAR_OS_PICOCALC_STATE_HOLD 2U
#define SOLAR_OS_PICOCALC_STATE_RELEASED 3U

/* Controller key codes used outside the codec. */
#define SOLAR_OS_PICOCALC_CODE_LEFT 0xb4U
#define SOLAR_OS_PICOCALC_CODE_RIGHT 0xb7U

#define SOLAR_OS_PICOCALC_KEYS_DOWN_MAX 24U

typedef struct {
    /* Canonical physical identity, used to pair a release with its press. */
    uint8_t id;
    /* Keymap code recorded at press time. */
    uint8_t code;
} solar_os_picocalc_down_key_t;

typedef struct {
    /* HID modifier bits for the modifier keys currently held, Shift included. */
    uint8_t held_modifiers;
    uint8_t down_count;
    solar_os_picocalc_down_key_t down[SOLAR_OS_PICOCALC_KEYS_DOWN_MAX];
} solar_os_picocalc_keyboard_t;

typedef struct {
    /* Keymap code: the physical key ID handed to the source keymap. */
    uint8_t code;
    bool pressed;
} solar_os_picocalc_key_transition_t;

typedef enum {
    /* Empty FIFO entry, a repeat to ignore, or a key that is not tracked. */
    SOLAR_OS_PICOCALC_KEY_NONE,
    /* Hand the transition to the source keymap. */
    SOLAR_OS_PICOCALC_KEY_TRANSITION,
    /* A code the default keymap has no entry for. */
    SOLAR_OS_PICOCALC_KEY_UNSUPPORTED,
    /* The mainboard power key was pressed (short press only). */
    SOLAR_OS_PICOCALC_KEY_POWER,
} solar_os_picocalc_key_result_t;

void solar_os_picocalc_keyboard_reset(solar_os_picocalc_keyboard_t *keyboard);

/* A FIFO read of {0, 0} means the controller's queue is empty. */
bool solar_os_picocalc_keyboard_fifo_empty(uint8_t state, uint8_t code);

/* False for a FIFO read the controller never sends: a state above 3, or state
 * 0 with a key code. Such a reply answers some other register. */
bool solar_os_picocalc_keyboard_fifo_valid(uint8_t state, uint8_t code);

solar_os_picocalc_key_result_t solar_os_picocalc_keyboard_decode(
    solar_os_picocalc_keyboard_t *keyboard,
    uint8_t state,
    uint8_t code,
    solar_os_picocalc_key_transition_t *transition);

/* True while any key or modifier is tracked as down. */
bool solar_os_picocalc_keyboard_any_down(const solar_os_picocalc_keyboard_t *keyboard);

/* True while either Shift key is held. */
bool solar_os_picocalc_keyboard_shift_held(const solar_os_picocalc_keyboard_t *keyboard);

/* True while the key with this keymap code's physical identity is down. */
bool solar_os_picocalc_keyboard_is_down(const solar_os_picocalc_keyboard_t *keyboard,
                                        uint8_t code);

/* Default source keymap. Physical IDs are keymap codes; there is no matrix.
 * Printable codes carry their character and the HID usage of the key that
 * types it; navigation, editing and function keys carry only a usage, so the
 * input service resolves Ctrl and Alt combinations (Ctrl+Alt+Del, Ctrl++)
 * exactly as for a USB keyboard. Ctrl and Alt map to the left modifiers. The
 * Shift keys and Caps Lock have entries but no output: the controller has
 * already applied them, and a published Shift would turn its Page Up into
 * Shift+Page Up. Break (Shift+Esc) closes the foreground app. */
void solar_os_picocalc_default_keymap(solar_os_input_keymap_t *map);

/* Shift+Left/Right.
 *
 * The controller sends nothing for Shift+Left or Shift+Right: the arrows have
 * no shifted symbol, and an empty symbol is never queued. The arrow switches
 * are readable in register 0x0d (active low: bit 0 Right, bit 3 Left), but the
 * controller rewrites that register to 0xff at the start of every pass of its
 * main loop and only refills it on the passes that scan, so a sample shows a
 * held arrow only part of the time. While Shift is held the driver samples it
 * faster than that window and treats an arrow as released once no sample has
 * shown it for SOLAR_OS_PICOCALC_SHIFT_ARROW_RELEASE_MS.
 *
 * The sampler also releases an arrow that was pressed before Shift and let go
 * while Shift was held: the controller never reports that release either. */
#define SOLAR_OS_PICOCALC_REG_JOYSTICK 0x0dU
#define SOLAR_OS_PICOCALC_JOYSTICK_RIGHT 0x01U
#define SOLAR_OS_PICOCALC_JOYSTICK_LEFT 0x08U
#define SOLAR_OS_PICOCALC_SHIFT_ARROW_POLL_MS 4U
#define SOLAR_OS_PICOCALC_SHIFT_ARROW_RELEASE_MS 60U

typedef struct {
    /* Shift was held at the previous update, and a valid sample has been read
     * since it went down. */
    bool shift;
    bool sampled;
    /* Arrows published as Shift+arrow (JOYSTICK_* bits). */
    uint8_t down;
    /* When Shift went down, and when each arrow (0 Right, 1 Left) was last
     * sampled down. */
    uint32_t shift_ms;
    uint32_t last_seen_ms[2];
} solar_os_picocalc_shift_arrows_t;

typedef struct {
    /* SOLAR_OS_PICOCALC_CODE_LEFT or _RIGHT. */
    uint8_t code;
    bool pressed;
    /* True: a Shift+arrow press or release to publish. False: the release of
     * a plain arrow the key decoder still holds; feed it to the decoder. */
    bool shifted;
} solar_os_picocalc_arrow_transition_t;

void solar_os_picocalc_shift_arrows_reset(solar_os_picocalc_shift_arrows_t *arrows);

/* Decode a register 0x0d reply {0x0d, bits}; false when it answers some other
 * register. */
bool solar_os_picocalc_decode_joystick(const uint8_t data[2], uint8_t *switches);

/* Feed one sample (switches active low, as read) taken at now_ms. held is the
 * JOYSTICK_* mask of plain arrows the key decoder holds. Writes up to two
 * transitions and returns how many. Call with shift_held false once Shift goes
 * up to release whatever is still down. */
unsigned solar_os_picocalc_shift_arrows_update(solar_os_picocalc_shift_arrows_t *arrows,
                                               bool shift_held,
                                               bool sample_valid,
                                               uint8_t switches,
                                               uint8_t held,
                                               uint32_t now_ms,
                                               solar_os_picocalc_arrow_transition_t out[2]);

/* True while the sampler needs updates: Shift was down at the last update or
 * a Shift+arrow is held. */
bool solar_os_picocalc_shift_arrows_active(const solar_os_picocalc_shift_arrows_t *arrows);

/* Key FIFO polling. The controller has no interrupt line, so the host polls,
 * and each poll keeps the CPU out of light sleep for the whole transfer.
 *
 *  - Fast while a key or modifier is down, so a held key's release is seen
 *    within one of the input service's repeats (15 per second by default),
 *    and for the linger time after any FIFO entry, so typing stays fast.
 *  - Idle otherwise. The controller scans about every 20 ms, so the first
 *    key after a pause is read within about 20 ms + idle + one exchange.
 *  - Slower while the screen is off, where the key that wakes it waits for
 *    the panel to restart anyway.
 *
 * The controller queues 31 entries, far more than one wait can fill, so a
 * slow poll only delays keys. It resets its I2C peripheral after 2.5 s
 * without traffic, so no interval may come near that. */
#define SOLAR_OS_PICOCALC_POLL_FAST_MS 10U
#define SOLAR_OS_PICOCALC_POLL_IDLE_MS 40U
#define SOLAR_OS_PICOCALC_POLL_SCREEN_OFF_MS 100U
#define SOLAR_OS_PICOCALC_POLL_LINGER_MS 1000U
#define SOLAR_OS_PICOCALC_POLL_MAX_MS 1000U

typedef struct {
    uint16_t fast_ms;
    uint16_t idle_ms;
    uint16_t screen_off_ms;
    uint16_t linger_ms;
} solar_os_picocalc_poll_t;

typedef enum {
    SOLAR_OS_PICOCALC_POLL_FAST,
    SOLAR_OS_PICOCALC_POLL_IDLE,
    SOLAR_OS_PICOCALC_POLL_SCREEN_OFF,
} solar_os_picocalc_poll_mode_t;

void solar_os_picocalc_poll_defaults(solar_os_picocalc_poll_t *poll);

/* since_entry_ms is the time since the last non-empty FIFO read. */
solar_os_picocalc_poll_mode_t solar_os_picocalc_poll_mode(const solar_os_picocalc_poll_t *poll,
                                                          bool keys_down,
                                                          uint32_t since_entry_ms,
                                                          bool screen_off);

/* The wait before the next poll in a mode, kept within 1..POLL_MAX_MS. */
uint32_t solar_os_picocalc_poll_wait_ms(const solar_os_picocalc_poll_t *poll,
                                        solar_os_picocalc_poll_mode_t mode);

/* Controller registers (write: register | 0x80, then the value; read: write
 * the register, wait, read two bytes). */
#define SOLAR_OS_PICOCALC_REG_VERSION 0x01U
#define SOLAR_OS_PICOCALC_REG_KEY_COUNT 0x04U
#define SOLAR_OS_PICOCALC_REG_LCD_BACKLIGHT 0x05U
#define SOLAR_OS_PICOCALC_REG_RESET 0x08U
#define SOLAR_OS_PICOCALC_REG_FIFO 0x09U
#define SOLAR_OS_PICOCALC_REG_KBD_BACKLIGHT 0x0aU
#define SOLAR_OS_PICOCALC_REG_BATTERY 0x0bU
#define SOLAR_OS_PICOCALC_REG_POWER_OFF 0x0eU
#define SOLAR_OS_PICOCALC_REG_WRITE 0x80U

/* The controller quantises both backlight registers itself: the LCD to steps
 * of 16 within 16..240 (so the panel is never fully off), the keyboard to
 * steps of 32 within 32..224 where anything below 32 is off and anything
 * above 240 wraps to off. These map 0..100 percent onto the usable range. */
uint8_t solar_os_picocalc_lcd_register_from_percent(uint8_t percent);
uint8_t solar_os_picocalc_lcd_percent_from_register(uint8_t value);
uint8_t solar_os_picocalc_kbd_register_from_percent(uint8_t percent);

typedef struct {
    /* False when the controller reports 0: no battery, or no reading yet. */
    bool valid;
    uint8_t percent;
    bool charging;
} solar_os_picocalc_battery_t;

/* Decode the two bytes read from the battery register: {register, value} with
 * the percentage in bits 0..6 and the charging flag in bit 7. Returns false and
 * leaves *battery unchanged when the first byte is not the battery register:
 * the reply answers some other register. */
bool solar_os_picocalc_decode_battery(const uint8_t data[2],
                                      solar_os_picocalc_battery_t *battery);

/* The controller reports no voltage. Estimate one linearly from the
 * percentage over the battery service's configured empty..full range, so the
 * voltage-based consumers (trend, time left, the low-voltage guard) see a
 * value that agrees with the percentage instead of zero. */
uint16_t solar_os_picocalc_estimate_millivolts(uint8_t percent,
                                               uint16_t empty_mv,
                                               uint16_t full_mv);

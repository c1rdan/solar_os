+++
id = "boards.picocalc"
title = "Clockwork PicoCalc"
section = "build"
summary = "PicoCalc with an ESP32-S3-Pico: wiring, keyboard, display, storage, swap, audio, and power"
aliases = ["picocalc", "board.picocalc"]
keywords = "picocalc clockwork esp32-s3-pico waveshare keyboard stm32 st7365p sdmmc psram swap ram disk pwm audio battery backlight"
packages_any = []
+++
# Clockwork PicoCalc

The `picocalc_esp32_s3_pico` target runs SolarOS on a [Clockwork PicoCalc](https://github.com/clockworkpi/PicoCalc)
whose Raspberry Pi Pico has been replaced by a
[Waveshare ESP32-S3-Pico](https://www.waveshare.com/esp32-s3-pico.htm). The
module is an ESP32-S3R2 with 16 MB flash and 2 MB of in-package **quad** PSRAM,
so the target builds with `CONFIG_SPIRAM_MODE_QUAD`. An octal configuration
would claim GPIO33-37, which carry the LCD signals, and a PSRAM mode mismatch
aborts the boot. The PicoCalc mainboard also carries an 8 MB SPI PSRAM; it is
not memory mapped on an ESP32-S3 and is not counted in `psram_bytes`, but in
the `full_with_swap` flavor it is swap for the module's 2 MB (see below).

Flash and use the console through the **Waveshare module's own USB-C port**.
The PicoCalc's USB-C port cannot put the ESP32-S3 into its bootloader, and the
mainboard (keyboard, battery and backlight controller) only runs while the
PicoCalc itself is powered, so connect the PicoCalc's battery or USB-C supply
as well. To enter the bootloader, hold BOOT (GPIO0), tap RESET, and release BOOT.
The USB console carries the system log; the shell runs on the LCD. For a shell
over USB as well, run `session create shell cdc0`. To start it at every boot,
add that line to the startup script (`setterm startup` shows its path).

The Waveshare module does not number its header like a Pico. The mainboard
signals reach the module through this mapping:

| PicoCalc signal | Pico pin | ESP32-S3 GPIO |
| --- | --- | --- |
| LCD SCK, MOSI, MISO, CS | GP10, GP11, GP12, GP13 | 35, 36, 37, 38 |
| LCD D/C, reset | GP14, GP15 | 39, 40 |
| Keyboard/power MCU I2C SDA, SCL | GP6, GP7 | 17, 18 |
| microSD CLK, CMD, DAT0, CD/DAT3 | GP18, GP19, GP16, GP17 | 1, 2, 42, 41 |
| microSD card detect | GP22 | 6 |
| Audio left, right (PWM) | GP26, GP27 | 7, 8 |
| Mainboard PSRAM CE, SCLK | GP20, GP21 | 4, 5 |
| Mainboard PSRAM SIO0 to SIO3 | GP2 to GP5 | 13, 14, 15, 16 |
| PicoCalc debug UART0 TX, RX | GP0, GP1 | 11, 12 |
| UART1 to the keyboard MCU | GP8, GP9 | 33, 34 |
| Free header GPIO / ADC | GP28 | 9 |

The Pico `ADC_VREF` pad is GPIO10 on this module; never drive it. GPIO39-42 are
the ESP32-S3 JTAG pads and are used here as ordinary GPIO.

Current state (staged bring-up):

- Display: the 320x320 ST7365P panel uses the `st7365p` driver, streams
  RGB565, and runs at 40 MHz, about 23 full frames per second. The datasheet
  write cycle is about 15 MHz, but frames written at up to 80 MHz and read
  back over the panel's SDO line had no wrong pixel, so 40 MHz leaves a
  twofold margin (`SOLAR_OS_BOARD_DISPLAY_SPI_CLOCK_HZ` sets the clock). If
  red and blue are swapped, set `SOLAR_OS_BOARD_DISPLAY_MADCTL` to `0x48`. The
  driver programs the controller's own power and gamma values: the ILI9488
  sequence in the vendor firmware sets these registers wrongly on the
  ST7365P, which shows as bright bands on text rows over white or light grey
  backgrounds. VCOM is 0.8 V: at the datasheet's 1.0 V the screen edges show
  lighter than the centre on grey. A longer source equalizing time removes
  the last faint banding.
- Keyboard, battery, backlights and power: the mainboard's STM32 controller
  (`core0`, I2C address 0x1f on a private 100 kHz bus) supplies `keyboard0`,
  `battery0`, both backlights and the system power-off. It only runs while the
  PicoCalc itself is powered; on the module's own USB power it does not answer,
  the keyboard stays not ready and polling resumes once it appears. The stock
  PicoMite firmware runs this bus at 10 kHz; at 100 kHz an exchange takes
  about 0.8 ms instead of about 5 ms, so each key poll keeps the
  processor awake for far less time. The
  optional `gap` binding (milliseconds, default 0) adds a wait between
  writing a register number and reading it back. None is needed: the
  controller builds its reply as soon as the write ends, and the stock
  PicoMite firmware reads it straight away.
- Keys: the controller has already applied Shift, Caps Lock and the symbol
  layer, so SolarOS receives finished characters. Ctrl and Alt are passed as
  modifiers; Shift is not. Shift+Up/Down arrive as Page Up/Down, Shift+Tab is
  Home, Shift+Del is End, Shift+Esc is Break (app exit), Shift+Enter is
  Insert, and Shift+F1 to F5 are F6 to F10. Held keys repeat at the SolarOS
  repeat rate, not the controller's. Alt+`,` and Alt+`.` change the LCD
  backlight and Alt+Space cycles the keyboard backlight inside the controller
  itself.
- Keymap: `keyboard0` goes through the source keymap, so `input keymap
  keyboard0 show|load|reset` works. Its entries are the controller's key codes
  (physical IDs 1 to 255, no matrix): "a" and "A", or Up and Page Up, are
  separate entries. The default gives each key the USB usage of the key that
  types it, so Ctrl and Alt combinations, Ctrl+Alt+Del and `Ctrl++` behave as
  on a USB keyboard. Shift and Caps Lock have entries without output.
- Shift+Left/Right: the controller queues nothing for them. While Shift is
  held, SolarOS reads the arrow switches (register 0x0d) every 4 ms and sends
  Shift+Left and Shift+Right itself; an arrow counts as released 60 ms after
  the register last showed it. The controller only refreshes that register on
  alternate passes of its main loop, which this timing allows for. See
  [Navigation and keys](navigation.md#clockwork-picocalc) for the full key
  table.
- Key polling: the controller has no interrupt line, so its key queue is
  polled every 10 ms while a key is down and for a second after the last one,
  every 40 ms otherwise, and every 100 ms while the screen is off. The first
  key after a pause can take up to about 70 ms to arrive, including the
  controller's own 20 ms keyboard scan.
- Battery: the controller reports the charge percentage and whether it is
  charging, but no voltage, so the voltage `battery` shows is an estimate
  derived from the percentage. The first reading can be inaccurate until a
  full charge cycle completes. With no battery, `battery` reports no reading.
- Backlights: `setterm brightness` drives the LCD backlight and
  `setterm backlight` the keyboard backlight. The controller quantises both
  and never turns the LCD fully off (its lowest step is about 6 percent).
  While the screen is off (`suspend`, deep sleep, shutdown) the LCD backlight
  drops to that lowest step. Waking restores the `setterm brightness` level,
  including one set while the screen was off; a change made with Alt+`,` or
  Alt+`.` is not kept. Light sleep (`sleep`) does not dim it.
- Power: a short press of the power key acts as a KEY tap: it runs the
  `setterm powerkey short` action (`suspend` by default; `shutdown` gives an
  orderly shutdown) and resumes a suspended screen. Holding it makes the
  controller cut power outright, whatever the settings. `shutdown` stops everything,
  flushes storage, and asks the controller to remove power after six seconds.
- Wake: there is no interrupt line from the controller to the module, so a key
  press cannot wake the system from sleep; KEY (the module's BOOT button)
  does. The idle timeout (`power idle`, 60 seconds in the `lowpower` profile)
  therefore suspends the screen instead of sleeping, as `suspend` does. KEY,
  the power key or a keypress resumes it, and the keypress is then handled as
  usual, so Enter also runs the command line. Ctrl or Alt alone resumes it;
  Shift or Caps Lock alone does not.
- Light sleep: in the `battery` and `lowpower` profiles, and while the screen
  is suspended, the module sleeps between key polls, about 80 percent of the
  time when nothing is typed. Each sleep also switches off the module's
  native USB port, so a computer loses the `cdc0` console and may stop trying
  to reconnect; use `performance` or `balanced` while working over USB.
- Storage: the microSD slot (`storage0`) is used in one-bit SDMMC mode on
  CLK1/CMD2/DAT0=42. DAT1 and DAT2 are not wired on the mainboard, so one bit is
  the maximum in any mode. GPIO41 (CD/DAT3) is driven high at boot so the card
  stays in SD mode. The mainboard has no pull-ups on these lines, so the
  module's internal pull-ups are used; if a card is unreliable, try another card.
  The slot's card-detect switch (GPIO6) is polled: inserting a card mounts it
  and removing it unmounts the volume, after about three quarters of a second
  of stable state. Remove a card only when nothing is writing to it, because a
  card pulled mid-write can lose data.
- Swap: the mainboard's 8 MB ESP-PSRAM64H (`psram0`) runs in quad SPI mode on
  SPI3 at 32 MHz, about 3 MB/s each way. The ESP32-S3 cannot map a second
  PSRAM chip, so in the `full_with_swap` flavor the chip is swap for *swap regions*:
  memory whose address never changes while its contents move between the
  module's PSRAM and the chip. When PSRAM runs short, a region no one is using
  is copied to the chip and its PSRAM is freed; it comes back, at the same
  address, when it is used again. Swap regions hold the memory of suspended
  native apps, the documents and images of suspended editors and viewers,
  Python and Lua sessions waiting at their prompt, the message history, the
  chat gateways, the manual index and the Playground catalog. A suspended
  program can take a moment to come back: moving 1 MB takes about a third of a
  second each way. If other programs hold all of the PSRAM, it stays suspended
  until one of them is closed or suspended. `mem swap` shows the regions and
  the device, and `mem swap use` can move swap to the SD card or turn it off.
  A card can be pulled out, so only the Python session and the manual index go
  to the SD card; everything else then stays in PSRAM. Swap is cleared at every
  reset.
  In other flavors, and when `mem swap use` turns PSRAM swap off, the chip is a
  FAT RAM disk at `/psram` instead, formatted on every boot, so its contents
  are lost at every reset and power-off. Either way, at boot the driver checks
  the chip's address lines and a few test patterns first; if the chip does not
  answer or a check fails, it is not used and the rest of the system starts
  normally. The whole chip has been verified at 40 MHz, the fastest clock
  tested, so 32 MHz leaves margin. The SPI3 host and GPIO4, 5 and 13 to 16
  belong to it.
- Audio: `audio0` plays 16-bit PCM in stereo through two LEDC PWM outputs
  (left GPIO7, right GPIO8) at 16 kHz with 8-bit resolution on a 78 kHz
  carrier; the mainboard's RC filter and amplifier turn them into line level.
  Mono sources play on both channels. The outputs ramp up over 40 ms before
  each sound and back down after it, and are held low between sounds. A pop
  when the PicoCalc switches on comes from the mainboard amplifier powering
  up, which the module cannot control. The amplifier enable and the
  headphone-jack detection that mutes the speaker belong to the keyboard
  controller and are not reachable from here, so there is no software mute and
  the speaker cannot be told apart from headphones.
- LED: the module's WS2812 RGB LED is `pixels0` on GPIO21, one pixel. The
  mainboard's charge LED is driven by the keyboard controller and cannot be
  controlled from here.
- Header pins: GPIO9 (Pico GP28, the only ADC1 pin), GPIO11/GPIO12 (the PicoCalc
  debug UART) and GPIO33/GPIO34 (the link to the keyboard controller's second
  UART) are free for GPIO, PWM and UART expansion. GPIO10, the Pico `ADC_VREF`
  pad, is never driven. `expansion layout` draws the two side headers, Core
  GPIOs (J703) and Mainboard GPIOs (J702), pin 1 (3V3) to pin 8 (GND); on
  this module only GP28 (GPIO9) on J703 and UART0 (GPIO11/GPIO12) on J702 are
  free.

The target defaults to the `full_with_swap` flavor. It has all the software of
`full`, plus swap, because the module maps only 2 MB of PSRAM. It leaves out
the drivers for hardware the PicoCalc does not have, including the header
add-ons (servo, motor, encoder, 1-Wire, GPIO keys, I2S audio), and the programs
that need such hardware. Under `SOLAR_OS_FLAVOR=full` there is no swap: too
little PSRAM stays free for Python's 512 KB heap or for the 512 KB download
buffer of `help update`.

```sh
pio run -e picocalc_esp32_s3_pico
```

## Quick reference

Build with `pio run -e picocalc_esp32_s3_pico`; the default flavor is
`full_with_swap`. Keep the PicoCalc power switch on: the mainboard's keyboard,
battery and backlight controller, its PSRAM, and the SD slot are powered only
then. The SD card (`storage0`) mounts at `/sdcard` and hot-plugs. In the
`full_with_swap` flavor the mainboard PSRAM (`psram0`) is swap: `mem swap` shows the
device and the swap regions, `mem swap test` checks it, and
`mem swap use auto|psram|sd [MB]|off` chooses the device. In other flavors the
chip is a RAM disk at `/psram`, cleared at every boot.

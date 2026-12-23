# LilyGo T-Deck Pro, hardware V1.0

ESP32-S3 (16 MB flash, 8 MB quad PSRAM), 3.1" GDEQ031T10 black-and-white panel
(UC8253, 240x320, mounted portrait, no reset line on V1.0), CST328 touch,
TCA8418 keyboard with a key light, BQ27220 gauge with a BQ25896 charger, SPI
microSD on the panel's bus. The audio variant has a PCM5102A and no modem. V1.0
has no front light.

**Status: built and checked on the host and in the simulator only. Nothing on
this page has run on a T-Deck Pro with this firmware.** The bench checklist below
is the order to prove it. The panel's refresh sequence and the card's bring-up
order come from measurements on the owner's V1.0 with another firmware (see
below), not from this firmware.

## Hardware revisions

LilyGo moved pins between V1.0, V1.1 and the Max. Each revision is its own SDK
profile and its own env; **only V1.0 is built** (`FREEINK_DEVICE_TDECK_PRO_V10`,
board tag `tdeckpro_v10`). At boot the firmware checks the revision with I2C
ACKs only: 0x20 (XL9555) means Max, 0x5A (DRV2605) means V1.1, neither means
V1.0. On another revision it drives no revision-specific pin and does not touch
the radio's CS and reset lines (whether the radio is powered is unknown there),
keeps touch and the keyboard off, and shows "This build is for T-Deck Pro V1.0;
this unit looks like V1.1" (or Max) on the whole screen. BOOT still sleeps the
board.

## Build and install

```sh
pio run -e tdeckpro_v10                    # bare board, own partition table
pio run -e tdeckpro_v10 -t upload
pio run -e tdeckpro_v10-launcher           # app-only image for bmorcelli's Launcher
```

`tdeckpro_v10` uses CrossPoint's `partitions.csv` (two 0x640000 app slots) and
flashes like any S3 board **that has no Launcher**: its `firmware.factory.bin`
carries its own bootloader, partition table and otadata from 0x0, so writing it
to a unit with Launcher removes Launcher and every app installed under it. On a
unit with Launcher, install only the `firmware.bin` of `tdeckpro_v10-launcher`,
from Launcher's menu, as a further app: Launcher owns the partition table, so that
build has no self-update, uses only a `cpcache` data partition for the font cache
(`CROSSPOINT_HOSTED_APP`) and latches no pin in sleep (see Sleep below). Whether
Launcher has room for its 5 MB next to the apps already installed is Launcher's
check at install time. On the card it keeps its state in `.crosspoint`; other
files and folders it makes only on request or after a fault (`screenshots`, the
read-books folder when that setting is on, an OPDS download folder you name,
`.fonts` when you install a font, `crash_report.txt` after a crash).
It does not write to other apps' files (Launcher's `config.conf`, `ripple`,
downloads); the file browser shows them, and deletes only what you delete. Board JSON
`esp32-s3-devkitc1-n16r2` (quad PSRAM, `BOARD_HAS_PSRAM`) with `qio_qspi`, the
memory type that found the 8 MB on the owner's V1.0; the flash header keeps
[base]'s DIO mode.

## What is in place

- SDK (`tbot/small-panel-boards`): profile `LILYGO_TDECK_PRO_V10`,
  `Uc8253Gdeq031Driver`, CST328 touch, the BQ25896 charge profile, and the
  `BoardTDeckPro` library (revision check, chip-select parking, rails, TCA8418
  keyboard and its light, pre-sleep hook).
- **Panel.** Every refresh is the sequence measured on this panel: soft reset,
  panel setting, power on, (Fast only: the partial waveform over the whole
  screen), the old plane with what is on the glass, the new plane, refresh,
  (Fast only: partial out after BUSY), power off. Full and Half refreshes use the
  temperature-compensated waveform (about 3 s), Fast the partial one (about
  0.8 s). 2 MHz SPI.
- **Boot order** (`HalGPIO::begin()`, then `setup()`), final:
  1. `BoardTDeckPro::begin()`: EPD CS (34) and SD CS (48) HIGH, before anything
     else;
  2. I2C at 100 kHz and the revision check;
  3. on V1.0: modem, GPS and gyro rails, motor and key light off; the LoRa rail
     (46) on, then LoRa CS (3) and LoRa RST (4) HIGH;
  4. touch (`InputManager::begin()`) and the keyboard hook;
  5. the charger profile (`HalPowerManager::begin()`);
  6. the SD card at 4 MHz (`Storage.begin()`);
  7. the panel's first refresh.

  Measured on the owner's V1.0: the card (32 GB SDHC, FAT32) mounted in a plain
  Arduino sketch at 20 MHz with chip selects 34, 3 and 48 HIGH, the LoRa rail
  LOW and no panel initialization before it. So the card needs every chip select
  on the bus HIGH first, and neither the panel nor a powered radio. 4 MHz is kept
  as the conservative clock. Nothing revision-specific is latched before step 1:
  the profile's power latches are unassigned. The LoRa rail stays on while awake,
  as the vendor firmware and Launcher keep it, so the radio on the shared bus is
  powered and deselected; its standby current is the cost
  (`-DFREEINK_TDECK_PRO_LORA_RAIL_AWAKE=0` turns it off and leaves its CS and
  reset undriven).
- **Charger.** At every boot the BQ25896 gets the vendor factory profile: 512 mA
  fast charge (its power-on value is 2048 mA, 1.5C for this 1400 mAh cell),
  1000 mA input limit, 4208 mV, 128 mA precharge and termination, 3.3 V minimum
  system voltage, watchdog off (so the values stay).
- **Keyboard.** Navigation keys reach every screen as buttons; text fields switch
  the keyboard to typing (see the key map). A key tapped faster than the input
  loop still counts.
- **Key light** (GPIO42): off while reading and in menus. In a text field, a
  typed key turns it on for 5 s from the last key. Leaving the field and sleep
  turn it off.
- **No front light** on V1.0: no light control in the control center, in
  Settings or in the web settings.
- **Sleep.** The CST328 sleep command, then `BoardTDeckPro::prepareForSleep()`
  (keyboard FIFO drained, key light off, motor, LoRa CS and LoRa RST released,
  then the unused rails driven off and EPD CS high), then deep sleep with BOOT as
  the wake key (the vendor wakes on BOOT only). On the S3 a pad hold outlasts the
  wake reset, so the two builds differ:
  - `tdeckpro_v10` (the board is CrossPoint's) holds those rails off, EPD CS high
    and SD CS high through sleep; CrossPoint releases them when it starts.
  - `tdeckpro_v10-launcher` holds nothing (`FREEINK_TDECK_PRO_SLEEP_HOLDS=0`):
    Launcher starts on a deep-sleep wake and never releases a hold, so a latched
    chip select would leave its screen and card dead, and a latched LoRa rail
    would leave other apps without their radio. The rails and chip selects are
    left to the board's own pulls in sleep; that sleep current is not measured.
- **Display**: no gray passes in the reader; the Text anti-aliasing switch is
  hidden (device and web). Full refresh every 5 pages by default (the panel
  datasheet advises one after five partial refreshes).
- **Small-panel UI**: as on the Murphy M3 (5-10 pt reader cuts, default 7 pt;
  SD TrueType fonts from 5 to 16 pt; 6/7/8 pt UI faces; 0.6 density; touch
  targets at least 28 px, except the on-screen keyboard's keys, which shrink to
  as little as 20 px so the keyboard fits under the text field on the 320 px
  screen, too short for the small symbol in a digit key's corner, so it is not
  drawn; the hardware keyboard types there anyway). Selections are outlined or
  inverted, not filled with a gray dot pattern.

## Key map

The map is Launcher's (`boards/lilygo-t-deck-pro/interface.cpp`); the factory
map (`examples/factory/peri_keypad.cpp`) disagrees on row 1, column 9
(Backspace there is '0' in the factory map) and on most of row 3, so it is used
only where Launcher has no character: the key at row 3, column 6 types `*`.

**Navigation** (lists, menus, the reader):

| Key | Button | Notes |
|---|---|---|
| W, I | Up | reader: page back |
| S, K, Space | Down | reader: page forward |
| A, J | Left | |
| D, L | Right | |
| Enter | OK | reader: opens the reader menu |
| Backspace | Back | |
| BOOT (side) | power | hold 0.4 s to sleep; hold to wake |

Touch works everywhere as well: taps, the header arrow and a swipe from the left
edge for Back, the status bar for the control center.

**Text fields** (Wi-Fi password, search, sync credentials, OPDS, bookmarks and
every other field use the same screen): keys type instead of navigating.

| Row | Base | Shift | Sym |
|---|---|---|---|
| 0 | `q w e r t y u i o p` | `Q W E R T Y U I O P` | `# 1 2 3 ( ) _ - + @` |
| 1 | `a s d f g h j k l` Backspace | `A S D F G H J K L` Backspace | `* 4 5 6 / : ; ' "` Backspace |
| 2 | Alt `z x c v b n m $` Enter | Alt `Z X C V B N M 0` Enter | Alt `7 8 9 ? ! , . 0` Enter |
| 3 | Space, Shift, `*`, Space, Sym, Shift | same | Space, Shift, `0`, Space, Sym, Shift |

Enter saves, Backspace deletes, Alt + Backspace cancels (the screen's tip line
says so). Shift and Sym act while held; Shift pressed while Sym is held toggles
caps lock. The on-screen keyboard stays on screen for touch typing.

The keys have no `%` `^` `&` `=` `[` `]` `{` `}` `<` `>` `\` `|` `~` or `` ` ``:
type those on the on-screen keyboard by touch: its symbols page (`&`), or the
second symbols page behind `#+=` (all the others).

## Bench checklist, in order

Serial log at 115200 on the native USB port. Each step names what to look for.

1. **Revision.** Flash `tdeckpro_v10`. Log:
   `[HW] T-Deck Pro probe: 0x20=0 0x5A=0 0x23=<0|1> -> V1.0 (build: V1.0)`.
2. **PSRAM.** About 10 s after boot: `[MEM] PSRAM: ... Total: ...`, about 8 MB.
3. **Display.** The first full refresh: upright in portrait, not mirrored, no
   horizontal lines, about 3 s. Turn pages: each Fast refresh (under 1 s)
   changes the page. No busy timeouts naming ` GDEQ031_RST`, `_PON`, `_DRF` or
   `_POF`. Stripes in the bottom rows mean the OTP resolution is not 240x320:
   rebuild with `-DFREEINK_UC8253_GDEQ031_WRITE_TRES=1`.
4. **SD card.** `[SD] SD card detected`, Home appears, Browse Files lists the
   card. Open a book and turn pages while the panel refreshes: no garbage bands.
5. **Keyboard.** No `[HW] T-Deck Pro keyboard (TCA8418) did not answer`. W/S move
   in lists, Enter selects, Backspace goes back; a quick tap is never lost. In a
   text field every key types what the table says, in each layer; row 3 (Shift,
   `*`, Space, Sym, Shift) is where it is printed.
6. **Key light.** Off in menus and the reader. In a text field it comes on with a
   typed key and goes off 5 s after the last one, and at once on leaving the
   field.
7. **Touch.** Log `[INPUT] CST328 chip 0x.... project 0x.... fw ... res WxH ...`,
   not `CST328 info read failed; touch disabled`. The four corners land where
   the finger is; a 2 s hold gives one press and one release; a swipe from the
   left edge goes back.
8. **Shared I2C bus.** Type, touch and wait for a battery poll at the same time:
   no I2C errors in the log.
9. **Charger.** Log `[PWR] Charger configured`. On USB with a partly charged
   cell, the charge current is near 512 mA, not 2 A (a USB meter, or the gauge's
   average current); the cell stays cool.
10. **Sleep and wake.** BOOT held 0.4 s draws the sleep screen and sleeps; BOOT
    held wakes it, and the first frame after wake is clean (V1.0 sleeps the panel
    by power-off only). Touch works after wake. Measure the sleep current, with
    `tdeckpro_v10` (pins held) and with the Launcher image (nothing held).
11. **Reader.** 10 pages: a full refresh on every 5th, no dark flash, legibility
    of 6-8 pt.
12. **Launcher.** Install the `tdeckpro_v10-launcher` image from Launcher next to
    the two apps already there (never `tdeckpro_v10`'s factory image, which
    replaces Launcher's partition table). It boots the same way; Settings >
    System lists no firmware update entries. Put it to sleep and wake it with
    BOOT: Launcher's boot screen draws, its card access works, and CrossPoint
    comes back. Sleep CrossPoint again, wake into Launcher and start one of the
    other apps: its screen, card and radio work. If Launcher's screen stays
    blank after a CrossPoint sleep, a pin is latched: report it, and switch the
    board off and on to clear it. The card's other folders (`ripple`,
    `config.conf`, downloads) are untouched.
13. **Wi-Fi and sync.** The sync test from the [Murphy M3 page](murphy-m3.md),
    with this board as one of the two devices.

## Not in this branch

- V1.1 and Max profiles and envs (CST3530 touch, XL9555 expander, front light,
  EPD reset).
- Audio (PCM5102A on I2S 7/8/9), PDM microphone, LTE, GPS, LoRa, gyroscope,
  light sensor, vibration motor.
- Keyboard or touch wake.
- CI and release matrix rows.

The FreeInk SDK revision this needs: see [README.md](README.md).

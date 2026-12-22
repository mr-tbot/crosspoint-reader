# LilyGo T-Deck Pro, hardware V1.0

ESP32-S3 (16 MB flash, 8 MB quad PSRAM), 3.1" GDEQ031T10 black-and-white panel
(UC8253, 240x320, mounted portrait, no reset line on V1.0), CST328 touch,
TCA8418 keyboard, BQ27220 gauge with a BQ25896 charger, SPI microSD on the
panel's bus. The audio variant has a PCM5102A and no modem.

**Status: built and checked on the host and in the simulator only. Nothing on
this page has run on a T-Deck Pro with this firmware.** The bench checklist below
is the order to prove it.

## Hardware revisions

LilyGo moved pins between V1.0, V1.1 and the Max. Each revision is its own SDK
profile and its own env; **only V1.0 is built** (`FREEINK_DEVICE_TDECK_PRO_V10`,
board tag `tdeckpro_v10`). At boot the firmware checks the revision with I2C
ACKs only: 0x20 (XL9555) means Max, 0x5A (DRV2605) means V1.1, neither means
V1.0. On another revision it drives no revision-specific pin, keeps touch and
the keyboard off, and shows "This build is for T-Deck Pro V1.0; this unit looks
like V1.1" (or Max) on the whole screen. BOOT still sleeps the board.

## Build and install

```sh
pio run -e tdeckpro_v10                    # bare board, own partition table
pio run -e tdeckpro_v10 -t upload
pio run -e tdeckpro_v10-launcher           # app-only image for bmorcelli's Launcher
```

`tdeckpro_v10` uses CrossPoint's `partitions.csv` (two 0x640000 app slots) and
flashes like any S3 board. Under Launcher, install the `firmware.bin` of
`tdeckpro_v10-launcher` from Launcher's menu: Launcher owns the partition table,
so that build has no self-update and uses only a `cpcache` data partition for
the font cache (`CROSSPOINT_HOSTED_APP`). Board JSON `esp32-s3-devkitc1-n16r2`
(quad PSRAM, `BOARD_HAS_PSRAM`) with `dio_qspi`, which matches [base]'s DIO flash
mode; the PSRAM size is detected at boot.

## What is in place

- SDK (`tbot/small-panel-boards`): profile `LILYGO_TDECK_PRO_V10`,
  `Uc8253Gdeq031Driver` (OTP waveforms, 2 MHz, power-off-only sleep on V1.0,
  temperature-compensated Full and Half refreshes), CST328 touch, and the
  `BoardTDeckPro` library (revision check, chip-select parking, rails, TCA8418
  keyboard, pre-sleep hook).
- **Boot order** (`HalGPIO::begin()`): `BoardTDeckPro::begin()` first: it parks
  EPD CS, SD CS, LoRa CS and LoRa RST high, starts I2C at 100 kHz, checks the
  revision and, on V1.0, sets the rails (modem, GPS, gyro, motor and keyboard
  light off; the LoRa rail stays on while awake, as the vendor firmware and
  Launcher keep it, because the radio sits on the SD and panel bus). Nothing
  revision-specific is latched before that: the profile's power latches are
  unassigned. Then touch (`InputManager::begin()`), then the keyboard hook, then
  the SD card at 4 MHz, then the panel.
- **Keyboard**: navigation keys reach every screen as buttons; text fields
  switch the keyboard to typing (see the key map).
- **Sleep**: the CST328 sleep command, then `BoardTDeckPro::prepareForSleep()`
  (keyboard FIFO drained, unused rails driven off and held, LoRa CS and RST held
  low with their rail, EPD CS held high), then the profile's SD CS hold, then
  deep sleep with BOOT as the wake key (the vendor wakes on BOOT only).
- **Display**: no gray passes in the reader; the Text anti-aliasing switch is
  hidden. Full refresh every 5 pages by default (the panel datasheet advises one
  after five partial refreshes).
- **Small-panel UI**: as on the Murphy M3 (5-10 pt reader cuts, default 7 pt,
  6/7/8 pt UI faces, 0.6 density, 28 px minimum touch targets), plus a keyboard
  whose keys shrink to fit under the text field on the 320 px screen.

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
edge for Back.

**Text fields** (Wi-Fi password, search, sync credentials, OPDS, bookmarks and
every other field use the same screen): keys type instead of navigating.

| Row | Base | Shift | Sym |
|---|---|---|---|
| 0 | `q w e r t y u i o p` | `Q W E R T Y U I O P` | `# 1 2 3 ( ) _ - + @` |
| 1 | `a s d f g h j k l` Backspace | `A S D F G H J K L` Backspace | `* 4 5 6 / : ; ' "` Backspace |
| 2 | Alt `z x c v b n m $` Enter | Alt `Z X C V B N M 0` Enter | Alt `7 8 9 ? ! , . 0` Enter |
| 3 | Space, Shift, `*`, Space, Sym, Shift | same | Space, Shift, `0`, Space, Sym, Shift |

Enter saves, Backspace deletes, Alt + Backspace cancels. Shift and Sym act while
held; Shift pressed while Sym is held toggles caps lock. The on-screen keyboard
stays on screen for touch typing.

## Bench checklist, in order

Serial log at 115200 on the native USB port. Each step names what to look for.

1. **Card first.** Check the microSD card with the vendor factory firmware. On
   this unit a plain Arduino test got no answer to CMD0 (chip selects 34/3/48
   high, LoRa rail low and high, 20 and 4 MHz); a badly seated card is the first
   suspect.
2. **Revision.** Flash `tdeckpro_v10`. Log:
   `[HW] T-Deck Pro probe: 0x20=0 0x5A=0 0x23=<0|1> -> V1.0 (build: V1.0)`. On
   a V1.1 or Max: the full-screen mismatch text and `[MAIN] This build is for
   T-Deck Pro V1.0; ...`, and the board must not do anything else.
3. **PSRAM.** About 10 s after boot: `[MEM] PSRAM: ... Total: ...`, about 8 MB.
   Zero means `dio_qspi` is wrong for this module.
4. **Display, card removed.** The "SD card error" screen: one full refresh,
   upright in portrait, not mirrored. Full and Half refreshes take about 3 s
   (temperature-compensated waveform), Fast under 1 s. No busy timeouts naming
   ` GDEQ031_PON`, `_DRF` or `_POF`. Stripes in the bottom rows mean the OTP
   resolution is not 240x320: rebuild with
   `-DFREEINK_UC8253_GDEQ031_WRITE_TRES=1`. The first refresh after a soft reset
   must not swap old and new frames.
5. **SD card inserted.** `[SD] SD card detected`, Home appears, Browse Files lists
   the card. Open a book and turn pages while the panel refreshes: no garbage
   bands. If the card does not answer: try `-DFREEINK_TDECK_PRO_LORA_RAIL_AWAKE=0`,
   then mounting after the panel's first refresh (the vendor's order); raise the
   4 MHz clock only after it works.
6. **Keyboard.** No `[HW] T-Deck Pro keyboard (TCA8418) did not answer`. W/S move
   in lists, Enter selects, Backspace goes back. In a text field every key types
   what the table says, in each layer; row 3 (Shift, `*`, Space, Sym, Shift) is
   where it is printed. INT (GPIO15) goes low on a key.
7. **Touch.** Log `[INPUT] CST328 chip 0x.... project 0x.... fw ... res WxH ...`,
   not `CST328 info read failed; touch disabled`. The four corners land where
   the finger is; a 2 s hold gives one press and one release; a swipe from the
   left edge goes back.
8. **Shared I2C bus.** Type, touch and wait for a battery poll at the same time:
   no I2C errors in the log.
9. **Battery.** A plausible percentage; on USB the charging state. The BQ25896
   runs at its power-on settings (not the vendor's 512 mA fast charge): watch the
   charge rate and the cell temperature for 10 minutes before leaving it on
   USB.
10. **Sleep and wake.** BOOT held 0.4 s draws the sleep screen and sleeps; BOOT
    held wakes it, and the first frame after wake is clean (V1.0 sleeps the panel
    by power-off only). Touch works after wake (reset pulse on GPIO45). Measure
    the sleep current with the rails held off.
11. **Reader.** 10 pages: a full refresh on every 5th, no dark flash (no gray
    pass), legibility of 6-8 pt.
12. **Launcher.** Install the `tdeckpro_v10-launcher` image from Launcher: it
    boots the same way, and Settings > System lists no firmware update entries
    (the other app slot belongs to Launcher).
13. **Wi-Fi and sync.** The sync test from the [Murphy M3 page](murphy-m3.md),
    with this board as one of the two devices.

## Not in this branch

- V1.1 and Max profiles and envs (CST3530 touch, XL9555 expander, front light,
  EPD reset).
- Audio (PCM5102A on I2S 7/8/9), PDM microphone, LTE, GPS, LoRa, gyroscope,
  light sensor, vibration motor.
- BQ25896 charge configuration, keyboard light, keyboard or touch wake.
- CI and release matrix rows.

The FreeInk SDK revision this needs: see [README.md](README.md).

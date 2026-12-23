# Murphy M3

ESP32-S3 (16 MB flash, OPI PSRAM), 3.7" UC8253 black-and-white panel
(240x416, mounted portrait), CHSC6x touch, three keys, PWM front light, 4-bit
SDMMC card slot.

**Status: built and checked on the host only. Nothing on this page has run on a
Murphy M3 with this firmware.** The bench checklist below is the order to prove it.

## Build and install

```sh
pio run -e murphy                 # firmware.bin, for an SD-card update or Launcher-free flashing
pio run -e murphy -t upload       # USB
```

The env uses CrossPoint's own `partitions.csv`, which is the same table the
firmware the device shipped with uses (nvs 0x9000, otadata 0xe000, app0/app1
0x640000 each, spiffs 0xc90000, coredump 0xff0000), so an SD-card update from that
firmware keeps the layout. The firmware board tag is `murphy`. The env uses
`qio_opi` with [base]'s DIO flash header, the combination the firmware the device
runs today (1.5.0-murphy, built with the n16r8 defaults) was built with.

The device has no Launcher. Flashing the whole `firmware.factory.bin` also
overwrites NVS; `firmware.bin` through the old firmware's SD-card update or
`pio run -t upload` keeps it. After an esptool session the board stays in ROM
download mode until a watchdog reset (or a power cycle).

## What is in place

- SDK profile `MURPHY_M3` (FreeInk SDK `tbot/small-panel-boards`): SDMMC card with
  its GPIO10 rail, battery divider 2.0, CHSC6x touch with its rail, I2C rail
  latch, USB presence as the charging state.
- **Keys.** GPIO0 is both OK and power. The SDK profile runs it as a shared key
  (`DigitalConfirmPowerHold`): a click is OK, a hold is power. Sleep takes a
  1.5 s hold. A hold released before that is Back, the board's only Back key
  (`lib/hal/SharedKeyBack.h`, host test `SharedKeyBackTest`), except when Up or
  Down was pressed during the hold (OK + Down is the screenshot).
- **Every screen by keys alone.** Screens that use Left and Right elsewhere get an
  Up/Down or OK path on this board: the front light (Settings > Display >
  Frontlight, Up and Down set the level), the reader toolbar (Up and Down move between
  Contents, Text and More), the Cover Grid home (Up and Down walk the covers and
  then the tabs), Wi-Fi (OK on a saved network offers Connect or Forget) and text
  fields (in cursor mode Up and Down move the cursor, OK returns to the
  keyboard).
- **Display.** No gray passes in the reader: text prints in the black-and-white
  pass and images dither there. The Text anti-aliasing switch is hidden.
- **Small-panel UI** (`CROSSPOINT_SMALL_PANEL`): reader fonts Noto Sans 5-10 pt
  (2-bit, ink floor 3), default 7 pt; UI faces Ubuntu Sans 7/8 pt and 6 pt for
  the small text; SD TrueType fonts from 5 to 16 pt; theme metrics and FreeInkUI
  touch sizes at 0.6, touch targets at least 28 px (the on-screen keyboard's keys
  excepted: they shrink to fit under the text field, down to 20 px, too short
  for the small symbol in a digit key's corner, so it is not drawn: a long press
  still types it, and the symbols pages have it); the battery
  icon keeps its 15x12 size so the charging bolt fits; selections are outlined or
  inverted, not filled with a gray dot pattern; home tile capped so five menu rows
  fit; full refresh every 5 pages by default.
- **Settings from the earlier Murphy firmware** load as they read there: font
  size 7 pt stays 7 pt, Noto Sans stays, and the old spacing keeps its line
  pitch (Tight was 0.90 x the face's line height, 18 px at 7 pt; it becomes
  "+20%", also 18 px). Host test: `SmallPanelSettingsTest`.

## Key map

Three keys: Up (GPIO1), Down (GPIO2), OK (GPIO0, also power).

| Key | In lists and menus | In the reader | Text field |
|---|---|---|---|
| Up | previous row | page back | previous key (reading order); held: cursor mode |
| Down | next row | page forward | next key |
| OK, click | select | reader menu | type the selected key |
| OK held 0.4-1.5 s, released | Back | Back (leave the book) | cancel |
| OK held 1.5 s | sleep | sleep | sleep |
| OK held, then Down (or Down held, then OK) | screenshot, and no Back | screenshot | |
| Touch | tap, header arrow = Back, swipe from the left edge = Back, status bar = control center | taps and swipes per the reader's touch settings | on-screen keyboard; tap the field to place the cursor |

Where other boards use Left and Right:

| Screen | Keys | Touch |
|---|---|---|
| Front light | Settings > Display > Frontlight; Up brighter, Down dimmer (1 % per step, repeats while held); OK turns the light on or off; OK held = Back | status bar tap or a swipe down from the top; the slider and its -/+ buttons |
| Reader toolbar (menu style Toolbar) | Up and Down move between Contents, Text and More; OK opens | tap a tool; the chapter arrows |
| Cover Grid home | Up and Down walk the covers, then the tabs | tap |
| Wi-Fi networks | OK on a saved network: Connect or Forget. Rescan: leave the screen and open it again (it scans on opening) | long-press a saved network to forget it; the Retry button |
| Text field, cursor mode | Up held enters it; then Up and Down move the cursor left and right; OK returns to the keyboard | tap in the field |

Wake: hold OK until the screen changes (at least 0.4 s).

This board has no "Short power button press" setting (Settings > Controls has
no Power Button group, and the web settings do not list it): a short press of OK
is always OK, whatever an older settings file says, and sleep always takes the
1.5 s hold. The earlier Murphy firmware ran a power action on every OK click as
well; that is gone.

## Bench checklist, in order

Serial log at 115200 on the native USB port. Each step names what to look for.

1. **Flash.** `pio run -e murphy -t upload`, or copy `firmware.bin` for the
   shipped firmware's SD-card update. Log: `[MAIN] Device: murphy_m3`, then the
   boot screen.
2. **PSRAM.** About 10 s after boot: `[MEM] PSRAM: Free: ..., Total: ...`.
   Expect about 8 MB.
3. **Display.** The first full refresh shows Home upright in portrait, not
   mirrored. No busy timeouts naming ` M3_PON` (or another `M3_` label).
4. **SD card.** Log `[SD] SDMMC card mounted`; Browse Files lists the card. On
   `[SD] SDMMC init failed`, check that GPIO10 (card rail, active low) is driven
   low.
5. **Keys.** Up and Down move the selection; an ordinary OK press (about
   0.3 s) selects and neither sleeps nor goes back; a 1 s hold goes back; a 1.5 s
   hold sleeps. Hold OK and press Down: a screenshot is saved and releasing OK
   does not go back.
6. **Touch.** Tap the top-left row: the highlight lands there (if not, the
   `swapXY`/`flipY` mount is wrong). The header arrow and a swipe from the left
   edge go back. No `[touch] no driver` and no I2C error spam.
7. **Front light.** Settings > Display > Frontlight with the keys: Up and Down
   change the level smoothly, no flicker (GPIO48, 25 kHz); OK turns it off and
   on; OK held goes back. The same panel from a status-bar tap: the slider.
   Then go through the key-only paths in the table above: the reader toolbar,
   Wi-Fi Connect/Forget, cursor mode in a text field.
8. **Battery.** The header shows a plausible percentage (3.6-4.2 V cell), not the
   6.3 V a wrong divider would give. On USB the charging icon shows.
9. **Your settings.** With the card from the old firmware (its
   `.crosspoint/settings.json`): log `[CPS] Resaving settings to update format`;
   Settings > Reader > Text Settings > Size shows 7 pt selected; a book page
   has the line pitch it had before (compare a page side by side). A book from
   `/eBooks` that was open under the old firmware opens at its saved page (its
   6-byte `progress.bin`: spine, page, chapter page count).
10. **Reader.** Open an EPUB, turn 10 pages. On a fresh install a full refresh
    lands on every 5th page (your settings file keeps your 15). No dark flash
    after a page turn: the reader runs no gray pass on this panel. Judge the
    ghosting against the shipped firmware.
11. **Sleep and wake.** OK held 1.5 s draws the sleep screen and sleeps; OK held
    wakes it. Touch works after wake (its rail comes back). Measure the sleep
    current.
12. **Wi-Fi and sync.** Join a network (Settings > Connectivity > Wi-Fi
    Networks), then the sync test: the same EPUB on both devices, read to
    mid-chapter on one and run Sync Progress; Sync Progress on the other lands on
    the page with the first device's first character; a bookmark added on one
    appears on the other.

## Not in this branch

- Audio: the ES8388 player of the earlier Murphy firmware.
- The earlier firmware's OEM partial-refresh waveform for Fast refreshes (only if
  the bench shows the pinned Fast refresh ghosting).
- USB Drive (`FREEINK_CAP_USB_MSC`) is not enabled for this board.
- CI and release matrix rows.

The FreeInk SDK revision this needs: see [README.md](README.md).

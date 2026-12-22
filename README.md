# Cyber Deck Plus SDR

ESP-SDR firmware with an on-device mini UI for the **Attaky Cyber Deck Plus**,
plus an optional web UI.

- **Radio:** the ESP32-S3 radio chip inside the Core becomes a receive-only SDR.
  It uses the ESP-SDR raw I/Q capture path ([ESPARGOS/esp-sdr](https://github.com/ESPARGOS/esp-sdr)).
  No extra radio module is needed.
- **Mini UI (no computer needed):** the deck's own 320×240 screen shows the
  spectrum and waterfall. The Core front keys, the keyboard and the gamepad
  control it. The firmware captures the I/Q bursts and computes the FFT itself.
  See [On-device controls](#on-device-controls).
- **Optional web UI:** a web app opens in Chrome, Edge or Firefox on a computer
  (or Chrome on Android). It connects to the deck over USB-C with WebSerial. The
  page shows the live spectrum and waterfall and sends tuning, gain and
  bandwidth commands. You can still use it while the mini UI runs, but you do
  not need it.
- **Hardware target:** Attaky **Cyber Deck Plus** — Core: ESP32 1.0
  (ESP32-S3-WROOM-1U-N16R8, 16 MB flash, 8 MB PSRAM), USB-C through the CH340X
  bridge, plus Media I/O, keyboard and gamepad modules. The Media I/O
  speaker (NS4168 amp on I2S) plays FM audio of the tuned signal.

This is an unofficial community port. It is not made or supported by Attaky.
Attaky, Cyber Deck Plus, Core and the module names are trademarks of their owner.

## Credits and original projects

This project builds on open source work by others. Thank you to:

- **ESPARGOS / ESP-SDR** — the original ESP-SDR project: the firmware, the
  I/Q capture path and the serial protocol. This repo is a port that adds the
  Attaky Cyber Deck Plus board profile and the on-device mini UI.
  <https://github.com/ESPARGOS/esp-sdr> (GPL-3.0-or-later)
- **ESPARGOS / ESP-WebSDR** — the base of the web UI in `web/`.
  <https://github.com/ESPARGOS/esp-web-sdr> (GPL-3.0-or-later)
- **bmorcelli / Launcher** — the launcher that runs the app bin from the SD
  card, and the Attaky launcher port with its app bin format:
  <https://github.com/bmorcelli/Launcher> and
  <https://github.com/WRLS6H05T/Attaky-Launcher-Firmware-Ports>
- **Attaky docs and module datasheets** — pin maps, I2C addresses and button
  labels: <https://docs.attaky.com>
- **Espressif** — ESP-IDF, the esp-dsp FFT kernels, and esptool-js for browser
  flashing.

## What you need

- An Attaky Cyber Deck Plus with a 2.4 GHz antenna on the Core's U.FL connector
  (the radio chip needs an antenna to receive).
- A USB-C **data** cable.
- Windows with ESP-IDF 6.1 at `C:\esp\esp-idf-v6.1` (only to build or to use
  `flash.ps1`). Flashing from the browser needs no toolchain.
- A browser with WebSerial: desktop Chrome, Edge or Firefox 151+.

## Use it

1. **Start the web UI** from this folder:

   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File start-web.ps1
   ```

   Open <http://localhost:8080/>. Keep the window open while you use the UI.
   WebSerial needs `localhost` or HTTPS. Opening `index.html` from `file://`
   does not work.

2. **Flash the firmware** (first time, or to update). Use one of these:

   - Browser: open <http://localhost:8080/flash.html>, select the profile
     **Attaky Cyber Deck Plus · Core: ESP32 1.0**, then **Connect via
     WebSerial** and **Install**. The browser writes and verifies the image.
   - Command line:

     ```powershell
     powershell -NoProfile -ExecutionPolicy Bypass -File flash.ps1 -Port COM5
     ```

     Replace `COM5` with the Core's CH340X port.

3. **Use the mini UI on the deck.** After the flash the deck screen shows the
   mini UI right away: a status bar, a spectrum plot and a waterfall. Reception
   starts at 2412 MHz with 80 MHz span and AGC. Use the deck keys, keyboard or
   gamepad to tune and change gain. No computer is needed for this.

4. **Optional: connect the web UI.** Close any serial monitor, then in the
   viewer click **Connect Cyber Deck Plus** and pick the CH340X serial port
   (`USB-SERIAL CH340`, vendor `1A86`). Reception starts right away at
   2412 MHz. Type a center frequency, click the spectrum to tune, and pick the
   sample rate, FFT size and gain. While the web UI captures, the mini UI
   pauses its own captures and continues after the burst.

Outside 2400–2483.5 MHz the viewer shows a warning. The ESP32-S3 PLL may not
lock there; measurements were made around 1850–2750 MHz.

## On-device controls

Screen layout (320×240): top bar with center frequency, span and gain mode
(`AGC` or manual `G<index>`), spectrum trace, waterfall (newest data on top),
and a bottom bar that is a frequency scroller ruler: tick marks scroll as the
frequency changes and an orange line in the middle marks the tune point.

Touch: the firmware has a default touch map that works on the Cyber Deck
Plus. For an exact fit, open the settings menu and pick `CALIBRATE`, or send
`TOUCHCAL` on the serial port. Tap the centre of the orange box at the
top-left corner, then at the top-right corner, then at the bottom-right
corner. The three taps set the axis order, direction, scale and offset of the
touch panel, and the firmware saves them in NVS and returns to the UI. If the
taps do not fit (too close together or a missed tap), the screen says `TAPS
DID NOT FIT - RETRY` and starts again. An empty NVS uses the defaults.

Then: drag left or right on the bottom scroller, or on the spectrum or
waterfall, to scroll the frequency. One bar width of drag moves one full span,
and a quick swipe keeps scrolling for a moment after you lift your finger
(flick). Tap on the spectrum or waterfall to tune to that point. The bottom bar is a
ruler with MHz labels that scroll with the frequency. Tap the left half of the
top bar to open the frequency number pad (digits, `DEL`, `OK`; tap the pad
header to cancel). Tap the right half of the top bar, gamepad L2 or the Core
Boot button (top edge, just inside L1) to open the **settings** menu: `DC FILL` (hide the 0 Hz spike), `AVERAGE`, `MAX
HOLD`, `SPAN`, `PRESET` (next of 100 / 121 / 145 / 162 / 433 / 446 / 868 / 915 /
1090 / 1575 / 2412 / 2442 / 5500 MHz), `AUDIO` (ON / OFF), `VOLUME` (0 to
100 % in 10 % steps), `ROTATE` (0 or 90
degrees; 90 turns the screen into portrait and moves the touch map and the
D-pad/button map with it, saved in NVS), `CALIBRATE` (three-point touch
calibration) and `CLOSE`. In 90 mode physical
Up/Down tune left/right and physical Left/Right change gain. Tap a
row to change it, or use D-pad + A (Enter) and B (Tab) to close; tap the
header to close.

Audio: set `AUDIO` to ON in the settings menu to listen to the tuned signal
on the Media I/O speaker. A small FM demodulator runs on the ESP32-S3 core 1
and sends 48 kHz audio to the NS4168 amp on I2S (BCLK IO17, SDATA IO18,
LRCLK IO21; Media I/O 1.0 datasheet, docs.attaky.com). The top bar shows
`AUD` and the volume, for example `AUD V70`. The `VOLUME` row sets the
speaker volume (0 to 100 % in 10 % steps, software volume; saved in NVS). Tuning, gain and
AGC changes restart audio on the new setting. Audio does not change the
waterfall look: while audio is ON the spectrum and waterfall stay live in the
normal wideband style with whole MHz ruler labels. The receiver runs at
16 MHz for audio, so the live view is 16 MHz wide and the SPAN row shows
`16M` until audio is OFF again. The top bar shows `AUD16M` and the volume.
Serial commands (Web UI) answer `ERR busy` while audio is ON; set
`AUDIO` back to OFF to use the Web UI. The demodulator is simple and works
best on a strong narrowband FM signal; it is not a broadcast FM receiver
(FM broadcast needs an upconverter on this radio).

Keyboard: press the digit keys to type a frequency (the top bar shows `>2412_`
in orange), then `Enter` to set it. `Delete` removes the last digit. While
not typing, the keys are shortcuts (table below).

| Action | Core front keys | Keyboard | Gamepad | Touch |
| --- | --- | --- | --- | --- |
| Tune −1 / +1 MHz | Left / Right (hold repeats) | `,` / `.` | D-pad Left / Right (hold repeats) | drag scroller (span/320 per px) |
| Drag / swipe to scroll frequency | — | — | — | drag bottom scroller, spectrum or waterfall (flick scrolls on) |
| Tune −10 / +10 MHz | — | Shift + `,` / `.` | L1 / R1 | — |
| Set frequency | Power short press opens pad | digits + Enter | Select (FN_L1) opens pad | tap top bar, use the number pad |
| Number pad cursor / press / delete / cancel | Left/Right/Up/Down, Enter, L1 (span = delete), R1 | — | D-pad, A, B, X | tap the keys |
| Preset cycle (13 presets, 100 to 5500 MHz) | — | `#` | — | — |
| Tune to point | — | — | — | tap spectrum or waterfall |
| Gain down / up | Down / Up | `Z` / `X` | D-pad Down / Up | — |
| Gain −10 / +10 | — | Shift + `Z` / `X` | L2 / R2 | — |
| AGC ↔ manual gain | Enter | Space | A | — |
| Span 80 / 40 / 16 MHz | L1 | Tab | B | — |
| Pause / resume | R1 | Enter | X | — |
| Clear waterfall | — | `C` | Y | — |
| Settings menu (DC fill, average, max hold, span, preset, audio ON / OFF, volume, rotate 0 / 90, calibrate) | Boot top button (inside L1) opens menu | Enter / Space change, Tab close | L2 opens menu | tap right half of top bar |

The first gain step switches from AGC to manual gain. A long press of the Core
power key is still the hardware power switch (power off); a short press opens
the frequency number pad. Inside the number pad, Left/Right/Up/Down move the
orange cursor, A/Enter press the key, B deletes a digit and X cancels.

[`on-device-ui-preview.png`](on-device-ui-preview.png) is a computer-made mock
of the screen layout, not a photo from hardware.

## Limits of this build

- **Receive only.** ESP-SDR captures I/Q samples; it does not transmit.
- **Burst captures with gaps.** The firmware sends 16 380-sample bursts over
  serial and the browser computes the FFT. This is not a gap-free stream.
- **2 MBaud UART.** USB-C on the Core goes through the CH340X bridge on UART0
  (GPIO43 TX / GPIO44 RX). The web UI can switch to **1 MBaud** if captures
  report CRC or timeout errors. The RF sample rate does not change.
- **No on-chip spectrum or `IQS` stream.** `SPEC` and the continuous `IQS`
  stream need native USB, which the Attaky Core does not route. The viewer hides
  those modes on this build.
- **Mini UI resolution and speed.** The mini UI shows 320 columns from a
  1024-point FFT, averaged over 8 bursts per frame. It uses the same burst
  capture as the serial protocol (gaps between bursts), with a fixed −100 to
  −20 dBFS scale. Its FFT and waterfall buffers use the module's 8 MB octal
  PSRAM, so it is slower than the web UI; the frame interval is 120 ms. The
  microphone and speaker are not used and stay idle.
- **Gain and power are uncalibrated**, as in upstream ESP-SDR.
- **The web UI is not served by the deck.** The ESP32's radio can do SDR capture
  or Wi-Fi, not both at once, so the browser UI (if you use it) runs on the
  computer connected over USB.

## Files

| Path | What it is |
| --- | --- |
| `firmware/` | ESP-SDR firmware source (upstream GPL-3.0-or-later) plus the Attaky Core board profile |
| `firmware/sdkconfig.defaults.attaky-esp32s3` | Board config: 16 MB, QIO flash, UART0 console, UART0 transport on GPIO43/44 at 2 MBaud |
| `firmware/build.ps1` | Builds `esp_sdr.bin` with ESP-IDF 6.1 into `%TEMP%\cyber-deck-sdr-build` |
| `on-device-ui-preview.png` | Mock image of the mini UI layout (not a hardware photo) |
| `web/` | Web UI and browser flasher (fork of ESP-WebSDR, GPL-3.0-or-later) |
| `web/firmware/` | Built images and manifest used by the browser flasher and `flash.ps1` |
| `start-web.ps1` | Serves `web/` at <http://localhost:8080/> |
| `flash.ps1` | Flashes `web/firmware` over a COM port with esptool |
| `publish/launcher/` | App-only bin for the Attaky bmorcelli Launcher (SD card install) |
| `publish/fwstore/` | Staged Attaky Firmware Store entry: flash files, `submission.md` (form fields), `index.html` (local preview) |

## Build from source

```powershell
cd firmware
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
```

The script uses ESP-IDF 6.1 (`-IdfPath` changes the path). It builds in a short
temp folder because ESP-IDF's mbedtls paths exceed the Windows 260-character
limit inside deep project folders. The `esp-dsp` component is vendored in
`firmware/components/esp-dsp` at the pinned upstream commit.
To regenerate the web package after a build:

```powershell
python firmware\tools\export_web_firmware.py `
  --build-dir "$env:TEMP\cyber-deck-sdr-build" `
  --output "$env:TEMP\cdp-fw-out" `
  --board esp32s3 `
  --label "Attaky Cyber Deck Plus · Core: ESP32 1.0 (ESP32-S3, 16 MB)" `
  --version "cyber-deck-plus-1.0" --allow-larger-flash
```

Then copy `manifest.json` to `web/firmware/`, and `esp32s3/*` to
`web/firmware/esp32s3/`.

## Changes from upstream ESP-SDR

Firmware source is upstream ESP-SDR plus the board profile and the local UI:

- Flash: 16 MB (`ESPTOOLPY_FLASHSIZE_16MB`) and QIO build
  (`ESPTOOLPY_FLASHMODE_QIO`). The Attaky Core (N16R8) fails to boot when the
  build is forced to DIO; QIO is the validated setting.
- PSRAM enabled for the N16R8 module: 8 MB octal at 80 MHz, capabilities
  allocator (`CONFIG_SPIRAM_USE_CAPS_ALLOC`), so plain `malloc()` still uses
  internal RAM. The mini UI allocates its FFT and waterfall buffers with
  `MALLOC_CAP_SPIRAM`. The display DMA strip buffer stays in internal RAM.
- `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`, and the large SPEC/IQS
  buffers in `common/ring_capture.c` (output queue, FFT and window buffers)
  carry `EXT_RAM_BSS_ATTR`, so they live in PSRAM. Internal DRAM must stay
  below the RF ring banks (`sram_guard.ld`). The Wi-Fi stack BSS also moves to
  PSRAM with this option.
- Console on UART0 instead of USB Serial/JTAG, because the Core has no native
  USB. The burst transport uses the same UART0 at 2 Mbaud (GPIO43/44).
- UART pins, baud and transport are set explicitly in the board defaults.
- An explicit freeze of `ESP_SDR_UART_ENABLED`.
- `main/local_ui.c` (new, ESP32-S3 only): ST7789 display on SPI2, I²C buttons,
  keyboard and gamepad scan, 1024-point FFT of the raw burst capture, and the
  spectrum/waterfall rendering. Large buffers are allocated from PSRAM at
  start, so static RAM use changes only by small state.
- `main/sdr_local_api.h` (new): local radio API for the mini UI.
- `main/targets/esp32s3/receiver.c`: the RF part of `capture()` is split into
  `capture_raw()`, and a mutex (`radio_lock`) shares the receiver between the
  serial command handler and the mini UI. Serial protocol behavior is
  unchanged; the serial server now runs in its own task.
- `main/common/ring_capture.c`: the large ring buffer globals are marked
  `EXT_RAM_BSS_ATTR` (PSRAM). No logic changed.
- `main/CMakeLists.txt`: compiles `local_ui.c` and adds `esp_lcd`,
  `esp_driver_spi`, `esp_driver_i2c`, `esp_rom` for the ESP32-S3 target.

The UART transport and the serial command handlers are unchanged upstream code.

## Changes from upstream ESP-WebSDR

- Title, labels and connection text name the Cyber Deck Plus.
- The WebUSB connection menu item is hidden (the Core only exposes CH340X).
- Installer instructions and per-profile hint text describe the CH340X UART
  path and note that on-chip spectrum / `IQS` need native USB.
- Only the `esp32s3` firmware profile is bundled, built for the Attaky Core.

## Tests and checks done in this workspace

- Firmware built with ESP-IDF 6.1 for `esp32s3`: `esp_sdr.bin` (751 488
  bytes; 28% free in the 1 MB app partition), bootloader and partition table
  exported to `web/firmware/esp32s3/` and the manifest to `web/firmware/`.
  The build config has `CONFIG_ESPTOOLPY_FLASHMODE_QIO=y`, 16 MB flash and
  octal PSRAM at 80 MHz. Link check: `_bss_end = 0x3fca1c30`, below the RF
  ring limit `0x3fcb0000` (`sram_guard.ld`), and `.ext_ram.bss` (70 KB of
  ring buffers and Wi-Fi BSS) is in PSRAM.
- Web UI test suite: `node --test tests/*.test.mjs` in `web/` — 176 passed,
  0 failed.
- Web UI served on `localhost` and opened in Chromium. The viewer and the
  flasher page load; the flasher lists the Cyber Deck Plus profile.
- Firmware host tests (`python -m unittest discover -s tests` in `firmware/`):
  16 passed, 40 skipped, 2 errors, 1 failure. The errors and failure come from
  the Windows host: no host C compiler for the C harness tests, and a path
  separator check in `test_firmware_collect`. They do not touch this port's
  files.

Not done: no Cyber Deck Plus hardware was attached, so nothing was flashed.
The mini UI, its display, keyboard, gamepad and front keys, PSRAM startup and
RF reception were not run on a real deck. `on-device-ui-preview.png` is a mock
image of the layout, not a capture from the screen.

## Attaky Launcher bin and store staging

- `publish/launcher/ESP-SDR-1.0-A001.bin` is the app-only image (magic
  `0xE9`, ESP32-S3, 759,616 bytes) for the Attaky bmorcelli Launcher. Copy it
  to a FAT32 SD card, then open Launcher > SD, select the file and Install. It
  fits the 1.5 MB launcher app partition (`0x30000`, size `0x180000`).
- `publish/fwstore/` holds the staged store entry: the three flash files
  (`0x0` bootloader, `0x8000` partitions, `0x10000` app), `SHA256SUMS`,
  `submission.md` (form fields to paste into
  <https://fwstore.attaky.com/en/developer_upload/>) and `index.html` (local
  preview of the listing, open it in a browser). Nothing is uploaded yet.
  Before publishing, add the project source URL and test the install from the
  Launcher.

## Licences

- This repository as a whole: GPL-3.0-or-later, see `LICENSE`.
- ESP-SDR firmware (upstream): GPL-3.0-or-later, see `firmware/LICENSE`.
- ESP-WebSDR web UI: GPL-3.0-or-later, see `web/LICENSE`; bundled esptool-js and
  other third-party code keep their own licences under `web/flasher/vendor/`.
- Upstream projects: <https://github.com/ESPARGOS/esp-sdr> and
  <https://github.com/ESPARGOS/esp-web-sdr>.

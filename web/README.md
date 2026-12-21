# Cyber Deck Plus SDR — web UI

Web SDR interface for the Attaky Cyber Deck Plus. It runs in Chrome, Edge or
Firefox 151+ on a computer, and in Chrome on Android with a USB-C cable. It
talks to the ESP-SDR firmware on the deck through WebSerial over the Core's
CH340X USB-to-UART bridge at 2 MBaud (1 MBaud fallback).

This folder is a fork of [ESPARGOS/esp-web-sdr](https://github.com/ESPARGOS/esp-web-sdr)
(GPL-3.0-or-later). The spectrum viewer, protocol driver and browser flasher are
upstream code. The changes are:

- `index.html`, `app.js`: Cyber Deck Plus title, labels and connection text. The
  WebUSB menu entry is hidden because the Attaky Core has no native USB port.
- `flash.html`, `flasher/app.js`: Cyber Deck Plus install steps and notes. The
  flasher package contains only the firmware built for the Attaky Core.
- `firmware/`: the generated package built from `../firmware` (ESP32-S3 target,
  16 MB, QIO, CH340X UART).
- `docs/` was removed (upstream images and notes).

## Use

Serve this folder on localhost. WebSerial needs a secure context (HTTPS or
localhost). From the project root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File start-web.ps1
```

Then open <http://localhost:8080/>. Open `flash.html` to install the firmware,
and `index.html` to view the spectrum and waterfall.

## What works on this hardware

- Burst I/Q captures (`CAP16` / `CAP20`) at 80 MS/s and 40 MS/s over UART0.
  The browser computes the FFT and draws the spectrum and waterfall.
- 2.4 GHz reception (measured roughly 1850–2750 MHz on ESP32-S3). Tuning outside
  the 2.4 GHz ISM band shows a warning and may not lock.
- 2 MBaud is the default. If captures fail with CRC or timeout errors, the
  viewer offers **Switch to 1 MBaud**. The RF sample rate does not change.
- On-chip spectrum streaming (`SPEC`) and the continuous `IQS` stream need
  native USB, which the Attaky Core does not route. They are not offered on
  this build.

The deck keyboard, gamepad, display, microphone and speaker are not used by
this firmware. The web UI is the only control surface.

## Tests

```sh
node --test tests/*.test.mjs
```

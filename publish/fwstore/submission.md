# FW Store submission — staged, NOT published yet

Review this file, then paste the fields below into
https://fwstore.attaky.com/en/developer_upload/ (sign-in required).
Open `index.html` in a browser to see how the store entry will look.

## Fields

| Field | Value |
| --- | --- |
| Name | ESP-SDR |
| Version | 1.0-A001 |
| Short summary | Listen to the 2.4 GHz spectrum on the Attaky Cyber Deck Plus. No computer needed. |
| License | GPL-3.0-or-later |
| Upstream source | https://github.com/ESPARGOS/esp-sdr |
| Project source | https://github.com/WRLS6H05T/ESP-SDR |
| Mandatory modules | Core: ESP32 1.0 |
| Optional modules | Gamepad (Bottom) 1.0, Keyboard (Bottom) 1.0, Media I/O 1.0 |
| Runs on (Complete Builds) | Cyber Deck Plus (tested); Cyber Deck (not tested) |
| Tested hardware | Attaky Cyber Deck Plus — Core: ESP32 1.0 (ESP32-S3, 16 MB flash, 8 MB PSRAM), 2.4 GHz antenna on the Core U.FL connector |

## Description (paste into the long description box)

ESP-SDR turns the ESP32-S3 radio in the Attaky Core into a receive-only
2.4 GHz spectrum analyzer. It works on the deck alone: the screen shows the
live spectrum and waterfall, and the Core keys, touch, gamepad and keyboard
control it. An optional web UI also runs in a desktop browser over USB-C
(WebSerial).

Features:

- Live spectrum and waterfall on the deck screen, no computer needed.
- Tune with the bottom ruler, the spectrum, the waterfall, or the number pad
  (tap the left half of the top bar).
- Drag the spectrum or waterfall to scroll the frequency.
- Settings menu (Core Boot button, gamepad L2, or right half of the top bar):
  DC fill, average, max hold, span 80 / 40 / 16 MHz, preset 2412 / 2442 /
  5500 MHz, audio ON / OFF, volume 0-100 % in 10 % steps, rotate 0 or 90 degrees,
  calibrate touch, and close.
- Audio on the Media I/O speaker: turn AUDIO ON to hear FM audio from the
  tuned signal. A small FM demodulator runs on the ESP32-S3 and feeds the
  NS4168 amp on the Media I/O module over I2S. Tune to a signal first. The
  top bar shows AUD and the volume, for example AUD V70. The VOLUME row sets
  the speaker volume (0-100 % in 10 % steps; saved in NVS). While AUDIO is ON the spectrum
  and waterfall stay live in the normal wideband style with whole MHz ruler
  labels. The receiver runs at 16 MHz for audio, so the live view is 16 MHz
  wide and the SPAN row shows 16M until audio is OFF again. The top bar shows
  AUD16M and the volume.
- Rotate 90 turns the screen to a 240×320 portrait layout with upright text
  and the top bar at the button edge. Touch and the button map turn with it.
  The setting is saved.
- Presets, gain steps, span and clear also on the Core keys, gamepad and
  keyboard.
- Web UI in Chrome, Edge or Firefox: spectrum, waterfall, gain, rate, pause,
  clear.

What you need:

- Attaky Cyber Deck Plus (Core: ESP32 1.0, 16 MB flash).
- A 2.4 GHz antenna on the Core U.FL connector. No extra radio module is
  needed.

Notes:

- Receive only. This firmware does not transmit.
- Unofficial community port. Not made or supported by Attaky.
- For the 16 MB flash only. The app starts at 0x10000 and is 788,912 bytes.
  A launcher build for the Attaky bmorcelli Launcher (SD card install) is
  available too.
- Audio output needs the Media I/O module (NS4168 speaker amp, I2S on
  BCLK IO17, SDATA IO18, LRCLK IO21). It is a simple FM demodulator of the
  tuned signal, not a full broadcast receiver. The Web UI does not work while
  AUDIO is ON: serial commands answer ERR busy. Set AUDIO OFF to use it again.
  While AUDIO is ON the live spectrum and waterfall view is 16 MHz wide (the
  audio capture rate), with the normal whole MHz ruler labels.

## Flash files (upload these to the store)

| Flash address | File | Size | SHA-256 |
| --- | --- | --- | --- |
| `0x0` | ESP-SDR-1.0-A001-bootloader.bin | 22,512 | `9dc4c24e1ce41cfa9d6015d8ff5f5af8ee908f370341a3629c82a3b53f92985a` |
| `0x8000` | ESP-SDR-1.0-A001-partitions.bin | 3,072 | `7f00b6c042a89b15b0cac534f82ed988caf29278ff5700b0c511eb1b5bb7c820` |
| `0x10000` | ESP-SDR-1.0-A001-firmware.bin | 788,912 | `c5ffa6bce712c38f8db58ae96ea50167929543179ddc53d7ab607d9e47cb3135` |

The partition table has no OTA slot (single factory app). Do not add a
`boot_app0.bin` at `0xe000`.

## Screenshots (in `img/`)

- `img/ui-main.png` — main screen (0°): spectrum, waterfall, bottom ruler.
- `img/ui-portrait.png` — main screen (90°): portrait layout.
- `img/ui-menu.png` — settings menu.
- `img/ui-keypad.png` — frequency number pad.
- `img/web-ui.png` — optional web UI in the browser.

The four `ui-*.png` files are drawings made from the firmware layout code
(`make_ui_shots.py`, 320×240 at 3× scale). They are not photos of the deck
screen. Replace them with real photos if you want.

## Short description (one line)

Listen to the 2.4 GHz spectrum on the Attaky Cyber Deck Plus. No computer needed.

## Launcher package (not part of the store entry)

`publish/launcher/ESP-SDR-1.0-A001.bin` is the same app image as
`ESP-SDR-1.0-A001-firmware.bin` (0x10000). It is a plain app image (magic
`0xE9`, ESP32-S3, 788,912 bytes), the same format as the other SD-card app
firmware in Attaky-Launcher-Firmware-Ports. Launcher installs it from the SD
card into an app partition (1.5 MB test partition or a new OTA app label). To
install: copy the bin to a FAT32 SD card, open Launcher > SD, select the file,
Install. `publish/launcher/ESP-SDR-1.0-A001-merged-0x0.bin` (854,448 bytes) is
the full flash image for offset 0x0: bootloader + partition table + app. Use
it for a single-file flash at 0x0 (esptool or the Attaky site). Launcher also
accepts merged images from SD, but the app-only bin above is the tested
format.
To go back to the Launcher, hold the Launcher's exit key sequence or reflash
the Launcher image.

## Checks done before staging

- App image header: magic `0xE9`, ESP32-S3 chip id `0x9`, flash mode DIO,
  16 MB flash size, same as the working launcher ports.
- Size 0xc09b0 (788,912 bytes) fits the 1.5 MB launcher app partition
  (0x180000) with 0x3f650 bytes free, and fits the 16 MB layout.
- Icon: `img/icon.png` (512 x 512).
- `SHA256SUMS` in `fwstore/` and `launcher/` matches the files.
- Flashed to the Cyber Deck Plus (COM8) and boot checked with `UIDBG`.
- NOT tested: installing and launching from the Attaky Launcher. Test it
  before you publish.

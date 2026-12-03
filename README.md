# ESP32 Apple Music Real-Time Lyrics

An ESP32-S3 and ILI9488 TFT display that shows real-time Apple Music metadata, album artwork, playback progress, and synchronized lyrics received from a macOS computer over USB.

![ESP32 Apple Music lyrics display](docs/IMG_1120.jpg)

> The current version uses USB Serial/JTAG, so the ESP32 does not need a Wi-Fi connection. The Mac helper retrieves synchronized lyrics from [LRCLIB](https://lrclib.net).

## Features

- Displays the track title, artist, and album
- Retrieves and updates album artwork automatically
- Shows the current position, track duration, and playback progress
- Displays the previous, current, and next synchronized lyric lines
- Wraps long lyric lines automatically
- Updates metadata, artwork, and lyrics when the track changes
- Displays the current play or pause state
- Transfers UTF-8 JSON and RGB565 image data over USB

## Architecture

```text
Apple Music
    │ AppleScript
    ▼
Mac Python helper ── LRCLIB
    │ USB Serial/JTAG
    │ JSON + RGB565 artwork
    ▼
ESP32-S3 ── LVGL ── ILI9488 TFT
```

The Mac helper reads the Apple Music playback state once per second. When the track changes, it retrieves the album artwork, looks up synchronized lyrics on LRCLIB, and sends the data to the ESP32. An ESP32 USB task receives the data and passes updates to LVGL through FreeRTOS queues.

## Hardware

- ESP32-S3
- 480 × 320 ILI9488 SPI TFT display
- USB cable with data support
- Mac running Apple Music

The TFT pin configuration is defined in `main/Display.cpp`:

| TFT pin | ESP32-S3 GPIO |
| --- | ---: |
| CS | 10 |
| DC | 9 |
| RST | 14 |
| MOSI | 11 |
| MISO | 13 |
| SCLK | 12 |

If your wiring is different, update the GPIO constants in `main/Display.cpp`.

## Requirements

- macOS with Apple Music
- ESP-IDF 6.1.1 (currently tested version)
- Python 3
- ESP-IDF Component Manager

ESP-IDF installs LVGL and cJSON from the dependencies declared in `main/idf_component.yml`.

## Build and Flash the ESP32

Open an ESP-IDF shell and enter the project directory:

```bash
cd ~/Desktop/esp32-am-real-time-lyrics
idf.py set-target esp32s3
idf.py build
```

Find the ESP32 serial device:

```bash
ls /dev/cu.usbmodem*
```

Flash at 115200 baud, which has been the most reliable speed for the current hardware:

```bash
idf.py -p /dev/cu.usbmodem1301 -b 115200 flash
```

To inspect the startup log:

```bash
idf.py -p /dev/cu.usbmodem1301 monitor
```

Stop the ESP-IDF monitor before starting the Mac helper. Only one program can open the serial device at a time.

## Set Up the Mac Helper

Create a dedicated Python virtual environment and install the dependencies:

```bash
python3 -m venv apple-music-helper/.venv
source apple-music-helper/.venv/bin/activate
pip install -r apple-music-helper/requirements.txt
```

On its first run, macOS may ask whether your terminal can control Music. Grant access under **System Settings → Privacy & Security → Automation**.

Run the helper with the serial device detected earlier:

```bash
python apple-music-helper/main.py --port /dev/cu.usbmodem1301
```

Replace the value passed to `--port` if your ESP32 uses a different device name. Press `Ctrl+C` to stop the helper.

## Test the USB Connection

Make sure that `main.py` and the ESP-IDF monitor are stopped, then run:

```bash
source apple-music-helper/.venv/bin/activate
python apple-music-helper/test_serial.py
```

A successful test prints:

```text
PASS: ESP32 received the complete message
```

`test_serial.py` currently uses `/dev/cu.usbmodem1301` as a fixed device path. Update its `PORT` constant if your device name is different.

## USB Protocol

Playback information is sent as one UTF-8 JSON object per line:

```json
{
  "type": "now_playing",
  "title": "Song title",
  "artist": "Artist",
  "album": "Album",
  "duration": 180.0,
  "position": 42.0,
  "playing": true,
  "previous_lyric": "Previous line",
  "current_lyric": "Current line",
  "next_lyric": "Next line"
}
```

Album artwork uses the following handshake:

1. The Mac sends an `artwork` JSON header containing the dimensions and data length.
2. The ESP32 replies with `READY`.
3. The Mac sends a 112 × 112 little-endian RGB565 binary image.
4. The ESP32 replies with `ACK`.

## Project Structure

```text
.
├── apple-music-helper/
│   ├── main.py             # Apple Music, LRCLIB, and USB transport
│   ├── requirements.txt
│   └── test_serial.py      # USB JSON transport test
├── main/
│   ├── main.cpp            # LVGL UI, USB protocol, and FreeRTOS tasks
│   ├── Display.cpp         # ILI9488 SPI driver
│   ├── Display.hpp
│   └── idf_component.yml
├── CMakeLists.txt
└── sdkconfig.defaults
```

## Known Limitations

- The current font mainly supports Latin characters. Korean and some other scripts may not render correctly.
- Synchronized lyrics are available only when LRCLIB has a matching track.
- The Mac helper supports the macOS Music app only.
- The previous, play/pause, and next controls are currently visual elements. Touch or physical button input has not been implemented yet.
- Only one program can use the ESP32 serial device at a time.

## Roadmap

- Send previous, play/pause, and next commands from the ESP32 to Apple Music over USB
- Add touch or physical button input
- Add CJK and Korean font support
- Accept a command-line serial port in the USB test utility

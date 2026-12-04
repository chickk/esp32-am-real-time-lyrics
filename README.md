# ESP32 Apple Music Real-Time Lyrics

An ESP32-S3 and ILI9488 TFT display that shows real-time Apple Music metadata, album artwork, playback progress, and synchronized multilingual lyrics received from a macOS computer over USB.

![ESP32 Apple Music lyrics display](docs/IMG_1123.jpg)

> The current version uses USB Serial/JTAG, so the ESP32 does not need a Wi-Fi connection. The Mac helper retrieves synchronized lyrics from [LRCLIB](https://lrclib.net).

## Features

- Displays the track title, artist, and album
- Retrieves and updates album artwork automatically
- Shows the current position, track duration, and playback progress
- Displays the previous, current, and next synchronized lyric lines
- Wraps long lyric lines automatically
- Supports multilingual metadata and lyrics, including CJK and Korean text
- Updates metadata, artwork, and lyrics when the track changes
- Displays the current play or pause state
- Controls previous track, play/pause, and next track from the touchscreen
- Automatically reconnects when the USB serial connection is interrupted
- Uses external PSRAM for image buffers during track and lyric changes
- Transfers UTF-8 JSON, RGB565 images, and A8 masks over USB

## Architecture

```text
Apple Music
    │ AppleScript
    ▼
Mac Python helper ── LRCLIB
    │ USB Serial/JTAG (bidirectional)
    │ metadata/images ▼   ▲ touch controls
    ▼
ESP32-S3 ── LVGL ── ILI9488 TFT + XPT2046 touch
```

The Mac helper reads the Apple Music playback state four times per second. When the track changes, it retrieves the album artwork and looks up synchronized lyrics on LRCLIB. Pillow renders metadata and lyric text with a macOS Unicode font before the images are sent to the ESP32, avoiding the need to store a large multilingual font in flash. An ESP32 USB task receives the data and passes updates to LVGL through FreeRTOS queues.

Artwork, metadata, and lyric buffers are allocated in the ESP32-S3's external PSRAM. This allows the device to keep the currently displayed image while receiving its replacement.

## Hardware

- ESP32-S3 with 8 MB octal PSRAM
- 480 × 320 ILI9488 SPI TFT display with XPT2046 touch controller
- USB cable with data support
- Mac running Apple Music

The TFT pin configuration is defined in `main/Display.cpp`:

| TFT pin | ESP32-S3 GPIO |
| --- | ---: |
| CS | 10 |
| DC | 9 |
| RST | 14 |
| MOSI | 11 |
| MISO / SDO | Not connected |
| SCLK | 12 |

The touch controller shares the TFT's SPI clock and data-out lines:

| Touch pin | ESP32-S3 GPIO |
| --- | ---: |
| T_CLK | 12 |
| T_CS | 8 |
| T_DIN | 11 |
| T_DO | 13 |
| T_IRQ | 7 |

Leave the TFT's `MISO`/`SDO` pin disconnected. On the tested display module it
continues driving the shared MISO line even when its chip select is inactive,
which conflicts with `T_DO` and causes every touch reading to return zero.
The current project only writes pixels to the TFT, so TFT MISO is not required.

If your wiring is different, update the GPIO constants in `main/Display.cpp`
and `main/Touch.cpp`.

## Requirements

- macOS with Apple Music
- ESP-IDF 6.1.1 (currently tested version)
- Python 3
- ESP-IDF Component Manager
- Pillow and pyserial, installed through `apple-music-helper/requirements.txt`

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

If synchronized lyrics consistently appear late, use a positive offset to show
them earlier:

```bash
python apple-music-helper/main.py \
  --port /dev/cu.usbmodem1301 \
  --lyrics-offset 0.5
```

A negative offset delays the lyrics. The default polling interval is 0.25
seconds and can be changed with `--poll-interval`.

## Touchscreen Playback Controls

While the helper is running, tap the three controls at the bottom of the TFT:

| Control | Action |
| --- | --- |
| `<<` | Previous track |
| `PAUSE` / `PLAY` | Toggle playback |
| `>>` | Next track |

The ESP32 sends a line such as `CONTROL:next` to the helper over USB. The
helper accepts only the three supported control names and maps them to
AppleScript commands for Music.app. A successful action appears in the helper
terminal as:

```text
Music control: next
```

The same USB serial connection carries display data and touch commands in both
directions. Do not run `idf.py monitor`, `test_serial.py`, or another serial
program while the helper is running.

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

## Run a USB Stress Test

Stop `main.py` and the ESP-IDF monitor before running the automated stress test. The test simulates track changes by repeatedly sending artwork, metadata, a lyric image, and a JSON update while recording acknowledgements, latency, and ESP32 memory statistics.

Start with 100 iterations:

```bash
source apple-music-helper/.venv/bin/activate
python apple-music-helper/stress_test.py \
  --port /dev/cu.usbmodem1301 \
  --iterations 100
```

After the short test succeeds, run 1,000 iterations:

```bash
python apple-music-helper/stress_test.py \
  --port /dev/cu.usbmodem1301 \
  --iterations 1000 \
  --output stress-test-report.json
```

The command succeeds only if every iteration receives all expected `READY` and `ACK` responses. The JSON report includes total bytes transferred, elapsed time, average and maximum acknowledgement latency, failure details, and minimum internal RAM and PSRAM values. The report is ignored by Git by default because it describes one hardware test run rather than the source code.

### Verified Hardware Result

The following result was measured on the ESP32-S3 hardware described above using 1,000 iterations:

| Metric | Result |
| --- | ---: |
| Completed iterations | 1,000 / 1,000 |
| Success rate | 100% |
| Data transferred | 145.40 MB |
| USB disconnects / protocol failures | 0 |
| Elapsed time | 275.20 seconds |
| Average ACK latency | 1.16 ms |
| Maximum ACK latency | 15.04 ms |
| Minimum free internal RAM | 271,204 bytes |
| Minimum free PSRAM | 7,993,936 bytes |

The current free-memory readings at iteration 1,000 matched the stable readings observed during the run, with no progressive decline detected.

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

Metadata and lyrics use the same `READY`/`ACK` handshake:

| Image type | Format | Dimensions | Payload size |
| --- | --- | ---: | ---: |
| `artwork` | RGB565 little-endian | 112 × 112 | 25,088 bytes |
| `metadata_image` | A8 grayscale mask | 350 × 66 | 23,100 bytes |
| `lyrics_image` | RGB565 little-endian | 432 × 112 | 96,768 bytes |

The metadata image contains the title, artist, and album. The lyric image contains the previous, current, and next lyric lines. Large image buffers are stored in PSRAM so repeated lyric changes do not exhaust internal RAM.

Touch controls travel in the opposite direction as newline-terminated text:

```text
CONTROL:previous
CONTROL:play_pause
CONTROL:next
```

The helper recognizes these messages while waiting for normal `READY` and
`ACK` responses, then invokes the corresponding Music.app command.

## Project Structure

```text
.
├── apple-music-helper/
│   ├── main.py             # Apple Music, LRCLIB, and USB transport
│   ├── requirements.txt
│   ├── stress_test.py      # Automated USB and memory stress test
│   ├── test_main.py        # Helper unit tests
│   └── test_serial.py      # USB JSON transport test
├── main/
│   ├── main.cpp            # LVGL UI, USB protocol, and FreeRTOS tasks
│   ├── Display.cpp         # ILI9488 SPI driver
│   ├── Display.hpp
│   ├── Touch.cpp           # XPT2046 input and screen calibration
│   ├── Touch.hpp
│   └── idf_component.yml
├── docs/
│   └── USB_DATA_FLOW.md    # Detailed bidirectional USB protocol
├── CMakeLists.txt
└── sdkconfig.defaults
```

## Known Limitations

- Multilingual rendering currently depends on a compatible Unicode font installed at the expected macOS system path.
- Synchronized lyrics are available only when LRCLIB has a matching track.
- The Mac helper supports the macOS Music app only.
- Touch calibration constants are specific to the tested 480 × 320 panel and
  may need adjustment for another XPT2046 display.
- Only one program can use the ESP32 serial device at a time.

## Roadmap

- Accept a command-line serial port in the USB test utility
- Add an interactive touch calibration screen

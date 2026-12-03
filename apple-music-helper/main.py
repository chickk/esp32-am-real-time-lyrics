# Apple Music data flow
#
# Mac: apple-music-helper/main.py reads Music through AppleScript, processes
# the result, and sends JSON and artwork data to the ESP32 over USB.
# ESP32: main/main.cpp receives the data and updates the display.

import argparse
import bisect
import json
import re
import subprocess
import time
import urllib.error
import urllib.parse
import urllib.request

import serial
from fastapi import FastAPI
from PIL import Image, ImageOps

app = FastAPI()

LRCLIB_BASE_URL = "https://lrclib.net"
LRCLIB_CLIENT = "esp32-am-real-time-lyrics/0.1"
LRC_TIMESTAMP = re.compile(r"\[(\d{1,3}):(\d{2}(?:\.\d{1,3})?)\]")
ARTWORK_SIZE = 112

ARTWORK_SCRIPT = r'''
tell application "Music"
    if player state is stopped then error "Nothing is playing"

    set t to current track
    if (count of artworks of t) is 0 then error "Current track has no artwork"

    tell artwork 1 of t
        if format is JPEG picture then
            set imgFormat to ".jpg"
        else
            set imgFormat to ".png"
        end if
    end tell

    set artData to raw data of artwork 1 of t
end tell

set outputPath to "/tmp/esp32_current_artwork" & imgFormat
set outputFile to POSIX file outputPath

try
    set fileRef to open for access outputFile with write permission
    set eof fileRef to 0
    write artData to fileRef
    close access fileRef
on error errMsg number errNum
    try
        close access fileRef
    end try
    error errMsg number errNum
end try

return outputPath
'''

SCRIPT = r'''
tell application "Music"
	if player state is stopped then
		return "STOPPED"
	end if

	set t to current track

	set trackName to name of t
	set artistName to artist of t
	set albumName to album of t
	set trackDuration to duration of t
	set trackPosition to player position
	set playState to player state as string

	return trackName & "|||" & artistName & "|||" & albumName & "|||" & trackDuration & "|||" & trackPosition & "|||" & playState
end tell
'''


def parse_music_number(value, fallback=0.0):
    if value is None:
        return fallback

    text = str(value).strip()
    if not text or text == "missing value":
        return fallback

    try:
        return float(text)
    except (TypeError, ValueError):
        return fallback


def get_now_playing():
    result = subprocess.run(
        ["osascript", "-e", SCRIPT],
        capture_output=True,
        text=True
    )

    if result.returncode != 0:
        return {
            "error": result.stderr.strip() or "AppleScript failed"
        }

    output = result.stdout.strip()

    if output == "STOPPED":
        return {
            "playing": False
        }

    parts = output.split("|||")

    if len(parts) != 6:
        return {
            "error": "Could not parse Music output"
        }

    return {
        "title": parts[0],
        "artist": parts[1],
        "album": parts[2],
        "duration": parse_music_number(parts[3]),
        "position": parse_music_number(parts[4]),
        "state": parts[5],
        "playing": parts[5] == "playing"
    }


@app.get("/now-playing")
def now_playing():
    return get_now_playing()


def parse_lrc(synced_lyrics):
    lines = []

    for raw_line in synced_lyrics.splitlines():
        timestamps = LRC_TIMESTAMP.findall(raw_line)
        text = LRC_TIMESTAMP.sub("", raw_line).strip()
        if not timestamps or not text:
            continue

        for minutes, seconds in timestamps:
            lines.append((int(minutes) * 60 + float(seconds), text))

    lines.sort(key=lambda line: line[0])
    return lines


def lrclib_request(path, params):
    url = f"{LRCLIB_BASE_URL}{path}?{urllib.parse.urlencode(params)}"
    request = urllib.request.Request(
        url,
        headers={"Lrclib-Client": LRCLIB_CLIENT},
    )

    with urllib.request.urlopen(request, timeout=8) as response:
        return json.load(response)


def fetch_synced_lyrics(track):
    exact_params = {
        "track_name": track["title"],
        "artist_name": track["artist"],
        "album_name": track.get("album", ""),
        "duration": round(track["duration"]),
    }

    try:
        record = lrclib_request("/api/get", exact_params)
        synced = record.get("syncedLyrics")
        if synced:
            return parse_lrc(synced)
    except urllib.error.HTTPError as error:
        if error.code != 404:
            raise

    results = lrclib_request(
        "/api/search",
        {
            "track_name": track["title"],
            "artist_name": track["artist"],
        },
    )
    candidates = [result for result in results if result.get("syncedLyrics")]
    if not candidates:
        return []

    best = min(
        candidates,
        key=lambda result: abs(float(result.get("duration", 0)) - track["duration"]),
    )
    return parse_lrc(best["syncedLyrics"])


def lyric_window(lines, position):
    if not lines:
        return "", "No synced lyrics", ""

    timestamps = [line[0] for line in lines]
    index = bisect.bisect_right(timestamps, position) - 1

    if index < 0:
        return "", "", lines[0][1]

    previous = lines[index - 1][1] if index > 0 else ""
    current = lines[index][1]
    following = lines[index + 1][1] if index + 1 < len(lines) else ""
    return previous, current, following


def load_current_artwork_rgb565():
    result = subprocess.run(
        ["osascript", "-e", ARTWORK_SCRIPT],
        capture_output=True,
        text=True,
    )
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or "Could not read artwork")

    artwork_path = result.stdout.strip()
    with Image.open(artwork_path) as source:
        image = ImageOps.fit(
            source.convert("RGB"),
            (ARTWORK_SIZE, ARTWORK_SIZE),
            method=Image.Resampling.LANCZOS,
        )
        rgb = image.tobytes()

    rgb565 = bytearray(ARTWORK_SIZE * ARTWORK_SIZE * 2)
    output_index = 0
    for index in range(0, len(rgb), 3):
        red, green, blue = rgb[index:index + 3]
        pixel = ((red & 0xF8) << 8) | ((green & 0xFC) << 3) | (blue >> 3)
        rgb565[output_index] = pixel & 0xFF
        rgb565[output_index + 1] = pixel >> 8
        output_index += 2

    return bytes(rgb565)


def wait_for_serial_token(ser, expected, timeout):
    deadline = time.monotonic() + timeout

    while time.monotonic() < deadline:
        line = ser.readline().decode(errors="replace").strip()
        if not line:
            continue
        if line == expected:
            return True
        print(f"ESP32: {line}")

    return False


def send_artwork(ser, artwork):
    header = {
        "type": "artwork",
        "width": ARTWORK_SIZE,
        "height": ARTWORK_SIZE,
        "length": len(artwork),
    }
    ser.write((json.dumps(header, separators=(",", ":")) + "\n").encode())
    ser.flush()

    if not wait_for_serial_token(ser, "READY", 3):
        raise RuntimeError("ESP32 did not become ready for artwork")

    ser.write(artwork)
    ser.flush()

    if not wait_for_serial_token(ser, "ACK", 5):
        raise RuntimeError("ESP32 did not acknowledge artwork")


def wait_for_ack(ser, timeout=2):
    return wait_for_serial_token(ser, "ACK", timeout)


def stream_to_esp32(port):
    print(f"Opening {port}")

    active_track = None
    active_lyrics = []

    with serial.Serial(port, 115200, timeout=0.2) as ser:
        time.sleep(1)
        ser.reset_input_buffer()
        print("Connected. Press Ctrl+C to stop.")

        while True:
            started_at = time.monotonic()
            now_playing_data = get_now_playing()

            if "title" in now_playing_data:
                track_key = (
                    now_playing_data["title"],
                    now_playing_data["artist"],
                    now_playing_data["album"],
                    round(now_playing_data["duration"]),
                )

                if track_key != active_track:
                    active_track = track_key

                    try:
                        artwork = load_current_artwork_rgb565()
                        send_artwork(ser, artwork)
                        print(f"Sent {len(artwork)} artwork bytes")
                    except (OSError, RuntimeError) as error:
                        print(f"Artwork unavailable: {error}")

                    print(f"Looking up lyrics: {track_key[0]} - {track_key[1]}")
                    try:
                        active_lyrics = fetch_synced_lyrics(now_playing_data)
                        print(f"Loaded {len(active_lyrics)} timed lyric lines")
                    except (urllib.error.URLError, TimeoutError, ValueError) as error:
                        print(f"Lyrics unavailable: {error}")
                        active_lyrics = []

                previous, current, following = lyric_window(
                    active_lyrics,
                    now_playing_data["position"],
                )
            else:
                active_track = None
                active_lyrics = []
                previous, current, following = "", "Not playing", ""

            message = {
                "type": "now_playing",
                **now_playing_data,
                "previous_lyric": previous,
                "current_lyric": current,
                "next_lyric": following,
            }
            encoded = (
                json.dumps(message, ensure_ascii=False, separators=(",", ":"))
                + "\n"
            ).encode("utf-8")

            ser.write(encoded)
            ser.flush()

            if wait_for_ack(ser):
                print(f"Sent: {message}")
            else:
                print("Warning: ESP32 did not return ACK")

            elapsed = time.monotonic() - started_at
            time.sleep(max(0, 1 - elapsed))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description="Send Apple Music state to ESP32 over USB serial"
    )
    parser.add_argument(
        "--port",
        default="/dev/cu.usbmodem1301",
        help="ESP32 serial device",
    )
    args = parser.parse_args()

    try:
        stream_to_esp32(args.port)
    except KeyboardInterrupt:
        print("\nStopped")

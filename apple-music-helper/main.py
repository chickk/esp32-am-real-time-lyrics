# Apple Music data flow
#
# Mac: apple-music-helper/main.py reads Music through AppleScript, processes
# the result, and sends JSON and artwork data to the ESP32 over USB.
# ESP32: main/main.cpp receives the data and updates the display.

import argparse
import bisect
import difflib
import json
import re
import subprocess
import time
import unicodedata
import urllib.error
import urllib.parse
import urllib.request

import serial
from fastapi import FastAPI
from PIL import Image, ImageDraw, ImageFont, ImageOps

app = FastAPI()

LRCLIB_BASE_URL = "https://lrclib.net"
LRCLIB_CLIENT = "esp32-am-real-time-lyrics/0.1"
LRC_TIMESTAMP = re.compile(r"\[(\d{1,3}):(\d{2}(?:\.\d{1,3})?)\]")
CONTROL_MESSAGE = re.compile(r"(?:^|\s)CONTROL:(previous|play_pause|next)(?:$|\s)")
MUSIC_CONTROL_SCRIPTS = {
    "previous": 'tell application "Music" to previous track',
    "play_pause": 'tell application "Music" to playpause',
    "next": 'tell application "Music" to next track',
}
ARTWORK_SIZE = 112
LYRICS_IMAGE_WIDTH = 432
LYRICS_IMAGE_HEIGHT = 112
METADATA_IMAGE_WIDTH = 350
METADATA_IMAGE_HEIGHT = 66
LYRICS_FONT_PATH = "/System/Library/Fonts/Supplemental/Arial Unicode.ttf"
LYRICS_BACKGROUND = (0x10, 0x12, 0x14)
LYRICS_DIM_COLOR = (0x77, 0x7C, 0x82)
LYRICS_CURRENT_COLOR = (0xFF, 0xFF, 0xFF)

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


def normalize_match_text(value):
    normalized = unicodedata.normalize("NFKC", value or "").casefold()
    words = "".join(
        character if character.isalnum() else " "
        for character in normalized
    )
    return " ".join(words.split())


def base_track_title(value):
    without_qualifiers = re.sub(
        r"\s*[\(\[\{].*?[\)\]\}]\s*",
        " ",
        value or "",
    )
    return normalize_match_text(without_qualifiers)


def text_similarity(left, right):
    normalized_left = normalize_match_text(left)
    normalized_right = normalize_match_text(right)
    if not normalized_left or not normalized_right:
        return 0.0
    return difflib.SequenceMatcher(
        None,
        normalized_left,
        normalized_right,
    ).ratio()


def is_safe_lyrics_candidate(track, candidate):
    candidate_title = candidate.get("trackName") or candidate.get("name", "")
    if base_track_title(track["title"]) != base_track_title(candidate_title):
        return False

    duration_difference = abs(
        float(candidate.get("duration", 0.0)) - track.get("duration", 0.0)
    )
    if duration_difference > 10.0:
        return False

    artist_matches = text_similarity(
        track.get("artist", ""),
        candidate.get("artistName", ""),
    ) >= 0.7
    album_matches = text_similarity(
        track.get("album", ""),
        candidate.get("albumName", ""),
    ) >= 0.7
    return artist_matches or album_matches


def select_lyrics_candidate(track, results):
    candidates = [
        result
        for result in results
        if result.get("syncedLyrics")
        and is_safe_lyrics_candidate(track, result)
    ]
    if not candidates:
        return None

    return min(
        candidates,
        key=lambda result: abs(
            float(result.get("duration", 0.0)) - track["duration"]
        ),
    )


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
        error.close()

    searches = [
        {
            "track_name": track["title"],
            "artist_name": track["artist"],
        },
        {"track_name": track["title"]},
    ]
    for params in searches:
        results = lrclib_request("/api/search", params)
        best = select_lyrics_candidate(track, results)
        if best is not None:
            return parse_lrc(best["syncedLyrics"])

    return []


def estimate_playback_position(track, observed_at, now=None):
    position = track.get("position", 0.0)
    if not track.get("playing", False):
        return position

    if now is None:
        now = time.monotonic()

    estimated = position + max(0.0, now - observed_at)
    duration = track.get("duration", 0.0)
    if duration > 0:
        estimated = min(estimated, duration)
    return estimated


def lyric_window(lines, position, offset=0.0):
    if not lines:
        return "", "No synced lyrics", ""

    adjusted_position = position + offset
    timestamps = [line[0] for line in lines]
    index = bisect.bisect_right(timestamps, adjusted_position) - 1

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
        return image_to_rgb565(image)


def image_to_rgb565(image):
    rgb = image.convert("RGB").tobytes()

    rgb565 = bytearray(len(rgb) // 3 * 2)
    output_index = 0
    for index in range(0, len(rgb), 3):
        red, green, blue = rgb[index:index + 3]
        pixel = ((red & 0xF8) << 8) | ((green & 0xFC) << 3) | (blue >> 3)
        rgb565[output_index] = pixel & 0xFF
        rgb565[output_index + 1] = pixel >> 8
        output_index += 2

    return bytes(rgb565)


def wrap_text(draw, text, font, max_width, max_lines):
    if not text:
        return []

    lines = []
    remaining = text.strip()

    while remaining and len(lines) < max_lines:
        best_end = 0
        last_space = 0

        for end in range(1, len(remaining) + 1):
            candidate = remaining[:end]
            if remaining[end - 1].isspace():
                last_space = end

            width = draw.textlength(candidate, font=font)
            if width <= max_width:
                best_end = end
                continue
            break

        if best_end == 0:
            best_end = 1

        if best_end < len(remaining) and last_space > 0:
            best_end = last_space

        lines.append(remaining[:best_end].strip())
        remaining = remaining[best_end:].strip()

    return lines


def fit_single_line(draw, text, font, max_width):
    text = text or "-"
    if draw.textlength(text, font=font) <= max_width:
        return text

    ellipsis = "…"
    candidate = text
    while candidate:
        candidate = candidate[:-1]
        shortened = candidate.rstrip() + ellipsis
        if draw.textlength(shortened, font=font) <= max_width:
            return shortened

    return ellipsis


def render_metadata_a8(title, artist, album):
    image = Image.new(
        "L",
        (METADATA_IMAGE_WIDTH, METADATA_IMAGE_HEIGHT),
        0,
    )
    draw = ImageDraw.Draw(image)
    title_font = ImageFont.truetype(LYRICS_FONT_PATH, 18)
    artist_font = ImageFont.truetype(LYRICS_FONT_PATH, 14)
    album_font = ImageFont.truetype(LYRICS_FONT_PATH, 12)

    draw.text(
        (0, 0),
        fit_single_line(draw, title, title_font, METADATA_IMAGE_WIDTH),
        font=title_font,
        fill=255,
    )
    draw.text(
        (0, 26),
        fit_single_line(draw, artist, artist_font, METADATA_IMAGE_WIDTH),
        font=artist_font,
        fill=170,
    )
    draw.text(
        (0, 47),
        fit_single_line(draw, album, album_font, METADATA_IMAGE_WIDTH),
        font=album_font,
        fill=105,
    )

    return image.tobytes()


def render_lyrics_rgb565(previous, current, following):
    image = Image.new(
        "RGB",
        (LYRICS_IMAGE_WIDTH, LYRICS_IMAGE_HEIGHT),
        LYRICS_BACKGROUND,
    )
    draw = ImageDraw.Draw(image)
    dim_font = ImageFont.truetype(LYRICS_FONT_PATH, 14)
    current_font = ImageFont.truetype(LYRICS_FONT_PATH, 18)

    previous_lines = wrap_text(
        draw,
        previous,
        dim_font,
        LYRICS_IMAGE_WIDTH,
        1,
    )
    current_lines = wrap_text(
        draw,
        current,
        current_font,
        LYRICS_IMAGE_WIDTH,
        3,
    )
    following_lines = wrap_text(
        draw,
        following,
        dim_font,
        LYRICS_IMAGE_WIDTH,
        1,
    )

    if previous_lines:
        draw.text((0, 0), previous_lines[0], font=dim_font, fill=LYRICS_DIM_COLOR)

    for index, line in enumerate(current_lines):
        draw.text(
            (0, 22 + index * 21),
            line,
            font=current_font,
            fill=LYRICS_CURRENT_COLOR,
        )

    if following_lines:
        draw.text((0, 92), following_lines[0], font=dim_font, fill=LYRICS_DIM_COLOR)

    return image_to_rgb565(image)


def handle_control_message(line):
    match = CONTROL_MESSAGE.search(line)
    if match is None:
        return False

    action = match.group(1)
    result = subprocess.run(
        ["osascript", "-e", MUSIC_CONTROL_SCRIPTS[action]],
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode == 0:
        print(f"Music control: {action}")
    else:
        error = result.stderr.strip() or "unknown AppleScript error"
        print(f"Music control failed ({action}): {error}")
    return True


def wait_for_serial_token(ser, expected, timeout):
    deadline = time.monotonic() + timeout

    while time.monotonic() < deadline:
        line = ser.readline().decode(errors="replace").strip()
        if not line:
            continue
        control_handled = handle_control_message(line)
        if line == expected or line.endswith(expected):
            return True
        if not control_handled:
            print(f"ESP32: {line}")

    return False


def send_binary_image(ser, image_type, width, height, pixels):
    header = {
        "type": image_type,
        "width": width,
        "height": height,
        "length": len(pixels),
    }
    ser.write((json.dumps(header, separators=(",", ":")) + "\n").encode())
    ser.flush()

    if not wait_for_serial_token(ser, "READY", 3):
        raise RuntimeError(f"ESP32 did not become ready for {image_type}")

    ser.write(pixels)
    ser.flush()

    if not wait_for_serial_token(ser, "ACK", 10):
        raise RuntimeError(f"ESP32 did not acknowledge {image_type}")


def send_artwork(ser, artwork):
    send_binary_image(
        ser,
        "artwork",
        ARTWORK_SIZE,
        ARTWORK_SIZE,
        artwork,
    )


def send_lyrics_image(ser, lyrics_image):
    send_binary_image(
        ser,
        "lyrics_image",
        LYRICS_IMAGE_WIDTH,
        LYRICS_IMAGE_HEIGHT,
        lyrics_image,
    )


def send_metadata_image(ser, metadata_image):
    send_binary_image(
        ser,
        "metadata_image",
        METADATA_IMAGE_WIDTH,
        METADATA_IMAGE_HEIGHT,
        metadata_image,
    )


def wait_for_ack(ser, timeout=2):
    return wait_for_serial_token(ser, "ACK", timeout)


def stream_to_esp32(port, lyrics_offset=0.0, poll_interval=0.25):
    print(f"Opening {port}")
    print(
        f"Lyrics offset: {lyrics_offset:+.2f}s; "
        f"poll interval: {poll_interval:.2f}s"
    )

    active_track = None
    active_lyrics = []
    active_lyric_window = None

    with serial.Serial(port, 115200, timeout=0.2) as ser:
        time.sleep(1)
        ser.reset_input_buffer()
        print("Connected. Press Ctrl+C to stop.")

        while True:
            started_at = time.monotonic()
            now_playing_data = get_now_playing()
            position_observed_at = time.monotonic()

            if "title" in now_playing_data:
                track_key = (
                    now_playing_data["title"],
                    now_playing_data["artist"],
                    now_playing_data["album"],
                    round(now_playing_data["duration"]),
                )

                if track_key != active_track:
                    active_track = track_key
                    active_lyric_window = None

                    try:
                        artwork = load_current_artwork_rgb565()
                        send_artwork(ser, artwork)
                        print(f"Sent {len(artwork)} artwork bytes")
                    except (OSError, RuntimeError) as error:
                        print(f"Artwork unavailable: {error}")

                    try:
                        metadata_image = render_metadata_a8(
                            now_playing_data["title"],
                            now_playing_data["artist"],
                            now_playing_data["album"],
                        )
                        send_metadata_image(ser, metadata_image)
                        print(f"Sent {len(metadata_image)} metadata image bytes")
                    except (OSError, RuntimeError) as error:
                        print(f"Metadata image unavailable: {error}")

                    print(f"Looking up lyrics: {track_key[0]} - {track_key[1]}")
                    try:
                        active_lyrics = fetch_synced_lyrics(now_playing_data)
                        print(f"Loaded {len(active_lyrics)} timed lyric lines")
                    except (urllib.error.URLError, TimeoutError, ValueError) as error:
                        print(f"Lyrics unavailable: {error}")
                        active_lyrics = []

                lyric_position = estimate_playback_position(
                    now_playing_data,
                    position_observed_at,
                )
                previous, current, following = lyric_window(
                    active_lyrics,
                    lyric_position,
                    offset=lyrics_offset,
                )
            else:
                active_track = None
                active_lyrics = []
                previous, current, following = "", "Not playing", ""

            lyric_window_key = (previous, current, following)
            if lyric_window_key != active_lyric_window:
                try:
                    lyrics_image = render_lyrics_rgb565(*lyric_window_key)
                    send_lyrics_image(ser, lyrics_image)
                    active_lyric_window = lyric_window_key
                    print(f"Sent {len(lyrics_image)} lyric image bytes")
                except (OSError, RuntimeError) as error:
                    print(f"Lyric image unavailable: {error}")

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
            time.sleep(max(0, poll_interval - elapsed))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description="Send Apple Music state to ESP32 over USB serial"
    )
    parser.add_argument(
        "--port",
        default="/dev/cu.usbmodem1301",
        help="ESP32 serial device",
    )
    parser.add_argument(
        "--lyrics-offset",
        type=float,
        default=0.7,
        help=(
            "lyrics timing adjustment in seconds; positive values display "
            "lyrics earlier (default: 0.0)"
        ),
    )
    parser.add_argument(
        "--poll-interval",
        type=float,
        default=0.25,
        help="Apple Music polling interval in seconds (default: 0.25)",
    )
    args = parser.parse_args()
    if args.poll_interval <= 0:
        parser.error("--poll-interval must be greater than zero")

    while True:
        try:
            stream_to_esp32(
                args.port,
                lyrics_offset=args.lyrics_offset,
                poll_interval=args.poll_interval,
            )
        except KeyboardInterrupt:
            print("\nStopped")
            break
        except serial.SerialException as error:
            print(f"Serial connection lost: {error}")
            print("Retrying in 2 seconds. Press Ctrl+C to stop.")
            time.sleep(2)

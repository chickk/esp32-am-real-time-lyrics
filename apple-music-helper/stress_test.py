import argparse
import json
import re
import statistics
import time

import serial


ARTWORK_WIDTH = 112
ARTWORK_HEIGHT = 112
METADATA_WIDTH = 350
METADATA_HEIGHT = 66
LYRICS_WIDTH = 432
LYRICS_HEIGHT = 112
MEMORY_LOG = re.compile(
    r"STRESS: cycle=(?P<cycle>\d+) "
    r"internal_free=(?P<internal_free>\d+) "
    r"internal_min=(?P<internal_min>\d+) "
    r"psram_free=(?P<psram_free>\d+) "
    r"psram_min=(?P<psram_min>\d+)"
)


def make_payload(length, seed):
    pattern = bytes(((seed + offset) & 0xFF for offset in range(256)))
    repeats, remainder = divmod(length, len(pattern))
    return pattern * repeats + pattern[:remainder]


def parse_memory_log(line):
    match = MEMORY_LOG.search(line)
    if not match:
        return None
    return {key: int(value) for key, value in match.groupdict().items()}


def read_until(ser, expected, timeout, memory_samples):
    started_at = time.monotonic()
    deadline = started_at + timeout

    while time.monotonic() < deadline:
        line = ser.readline().decode(errors="replace").strip()
        if not line:
            continue

        memory = parse_memory_log(line)
        if memory:
            memory_samples.append(memory)

        if line == expected or line.endswith(expected):
            return time.monotonic() - started_at

        if "NACK" in line:
            raise RuntimeError(f"ESP32 returned NACK while waiting for {expected}")

    raise TimeoutError(f"Timed out waiting for {expected}")


def send_image(ser, image_type, width, height, pixels, memory_samples):
    header = {
        "type": image_type,
        "width": width,
        "height": height,
        "length": len(pixels),
    }
    encoded_header = (
        json.dumps(header, separators=(",", ":")) + "\n"
    ).encode()
    ser.write(encoded_header)
    ser.flush()
    ready_seconds = read_until(ser, "READY", 3, memory_samples)

    ser.write(pixels)
    ser.flush()
    ack_seconds = read_until(ser, "ACK", 15, memory_samples)
    return len(encoded_header) + len(pixels), ready_seconds, ack_seconds


def send_cycle(ser, cycle, memory_samples):
    artwork = make_payload(ARTWORK_WIDTH * ARTWORK_HEIGHT * 2, cycle)
    metadata = make_payload(METADATA_WIDTH * METADATA_HEIGHT, cycle + 1)
    lyrics = make_payload(LYRICS_WIDTH * LYRICS_HEIGHT * 2, cycle + 2)

    bytes_sent = 0
    ready_latencies = []
    ack_latencies = []
    for image_type, width, height, pixels in (
        ("artwork", ARTWORK_WIDTH, ARTWORK_HEIGHT, artwork),
        ("metadata_image", METADATA_WIDTH, METADATA_HEIGHT, metadata),
        ("lyrics_image", LYRICS_WIDTH, LYRICS_HEIGHT, lyrics),
    ):
        size, ready_seconds, ack_seconds = send_image(
            ser,
            image_type,
            width,
            height,
            pixels,
            memory_samples,
        )
        bytes_sent += size
        ready_latencies.append(ready_seconds)
        ack_latencies.append(ack_seconds)

    message = {
        "type": "stress_test",
        "cycle": cycle,
        "title": f"Stress cycle {cycle}",
        "artist": "Automated test",
        "album": "USB reliability",
        "duration": 180.0,
        "position": float(cycle % 180),
        "playing": True,
        "previous_lyric": "Previous test line",
        "current_lyric": f"Cycle {cycle}",
        "next_lyric": "Next test line",
    }
    encoded_message = (
        json.dumps(message, separators=(",", ":")) + "\n"
    ).encode()
    ser.write(encoded_message)
    ser.flush()
    json_ack_seconds = read_until(ser, "ACK", 3, memory_samples)
    bytes_sent += len(encoded_message)
    ack_latencies.append(json_ack_seconds)

    return bytes_sent, ready_latencies, ack_latencies


def summarize(args, started_at, completed, failures, total_bytes, ready, ack, memory):
    elapsed = time.monotonic() - started_at
    report = {
        "port": args.port,
        "requested_iterations": args.iterations,
        "completed_iterations": completed,
        "failures": failures,
        "success_rate_percent": (
            completed / args.iterations * 100 if args.iterations else 0
        ),
        "total_bytes_sent": total_bytes,
        "total_megabytes_sent": total_bytes / 1_000_000,
        "elapsed_seconds": elapsed,
        "throughput_bytes_per_second": total_bytes / elapsed if elapsed else 0,
        "ready_latency_ms_average": statistics.fmean(ready) * 1000 if ready else None,
        "ready_latency_ms_max": max(ready) * 1000 if ready else None,
        "ack_latency_ms_average": statistics.fmean(ack) * 1000 if ack else None,
        "ack_latency_ms_max": max(ack) * 1000 if ack else None,
        "memory_samples": len(memory),
        "minimum_internal_free_bytes": (
            min(sample["internal_min"] for sample in memory) if memory else None
        ),
        "minimum_psram_free_bytes": (
            min(sample["psram_min"] for sample in memory) if memory else None
        ),
        "last_memory_sample": memory[-1] if memory else None,
    }
    return report


def run(args):
    completed = 0
    failures = []
    total_bytes = 0
    ready_latencies = []
    ack_latencies = []
    memory_samples = []
    started_at = time.monotonic()

    try:
        with serial.Serial(args.port, args.baud, timeout=0.2) as ser:
            time.sleep(1)
            ser.reset_input_buffer()

            for cycle in range(1, args.iterations + 1):
                try:
                    size, ready, ack = send_cycle(ser, cycle, memory_samples)
                except (RuntimeError, TimeoutError, serial.SerialException) as error:
                    failures.append({"cycle": cycle, "error": str(error)})
                    break

                completed += 1
                total_bytes += size
                ready_latencies.extend(ready)
                ack_latencies.extend(ack)

                if cycle == 1 or cycle % args.progress_every == 0:
                    print(
                        f"Completed {cycle}/{args.iterations} cycles "
                        f"({total_bytes / 1_000_000:.2f} MB)"
                    )
    except serial.SerialException as error:
        failures.append({"cycle": completed + 1, "error": str(error)})
    except KeyboardInterrupt:
        failures.append({"cycle": completed + 1, "error": "Interrupted by user"})

    report = summarize(
        args,
        started_at,
        completed,
        failures,
        total_bytes,
        ready_latencies,
        ack_latencies,
        memory_samples,
    )
    report_text = json.dumps(report, indent=2)
    print(report_text)

    if args.output:
        with open(args.output, "w", encoding="utf-8") as output_file:
            output_file.write(report_text + "\n")
        print(f"Saved report to {args.output}")

    return 0 if completed == args.iterations and not failures else 1


def parse_args():
    parser = argparse.ArgumentParser(
        description="Stress-test ESP32 USB image and JSON transport"
    )
    parser.add_argument("--port", default="/dev/cu.usbmodem1301")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--iterations", type=int, default=100)
    parser.add_argument("--progress-every", type=int, default=10)
    parser.add_argument("--output", default="stress-test-report.json")
    args = parser.parse_args()
    if args.iterations < 1:
        parser.error("--iterations must be at least 1")
    if args.progress_every < 1:
        parser.error("--progress-every must be at least 1")
    return args


if __name__ == "__main__":
    raise SystemExit(run(parse_args()))

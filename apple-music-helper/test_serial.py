import serial
import time

PORT = "/dev/cu.usbmodem1301"
MESSAGE = b'{"type":"test","message":"hello ESP32"}\n'

with serial.Serial(PORT, 115200, timeout=0.5) as ser:
    time.sleep(1)
    ser.reset_input_buffer()

    print(f"Sending to {PORT}: {MESSAGE.decode().strip()}")
    ser.write(MESSAGE)
    ser.flush()

    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        line = ser.readline().decode(errors="replace").strip()
        if not line:
            continue

        print(f"ESP32 -> {line}")
        if line == "ACK":
            print("PASS: ESP32 received the complete message")
            break
    else:
        raise SystemExit("FAIL: no ACK received from ESP32")

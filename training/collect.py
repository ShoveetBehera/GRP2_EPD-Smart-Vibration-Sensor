"""
Record labelled vibration data from the ESP32 into a CSV file.

Usage:
    python collect.py COM7 normal 90
                      ^port ^label ^seconds to record

Labels: idle, normal, imbalance, looseness
IMPORTANT: close the Arduino Serial Monitor first (only one program can use the port).
"""
import sys
import time
import serial

KEYS = {"idle": "i", "normal": "n", "imbalance": "b", "looseness": "l"}
HEADER = "label,rmsX,rmsY,rmsZ,rmsTotal,peak,crest,kurt,zcr_hz,fs_hz"
COUNTDOWN = 5   # seconds to start the motor before recording begins

if len(sys.argv) != 4 or sys.argv[2] not in KEYS:
    print(__doc__)
    sys.exit(1)

port, label, seconds = sys.argv[1], sys.argv[2], int(sys.argv[3])

ser = serial.Serial(port, 115200, timeout=1)
time.sleep(2)               # the ESP32 restarts when the port opens
ser.reset_input_buffer()

print(f"Get ready: '{label}' recording starts in {COUNTDOWN} s. Start/prepare the motor now.")
for s in range(COUNTDOWN, 0, -1):
    print(f"  {s}...")
    time.sleep(1)

ser.write(KEYS[label].encode())     # tell the ESP32 which label to use
ser.reset_input_buffer()

filename = f"data_{label}_{int(time.time())}.csv"
rows = 0
start = time.time()

with open(filename, "w") as f:
    f.write(HEADER + "\n")
    while time.time() - start < seconds:
        line = ser.readline().decode(errors="ignore").strip()
        if not line.startswith("D,"):
            continue
        fields = line[2:]
        if fields.split(",")[0] != label:   # skip rows from before the label switched
            continue
        f.write(fields + "\n")
        rows += 1
        if rows % 100 == 0:
            print(f"  {rows} rows...")

ser.write(b"p")                     # pause logging
ser.close()
print(f"Done. Saved {rows} rows to {filename}")

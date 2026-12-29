#!/usr/bin/env bash
# 无复位 2,000,000 bps 串口监控（dtr=False, rts=False）
# 用法: monitor.sh [PORT] [LOG_FILE]
set -euo pipefail
unset PYTHONPATH

if [ -n "${1:-}" ]; then
    PORT="$1"
elif [ -e /dev/ttyACM0 ]; then
    PORT="/dev/ttyACM0"
else
    PORT="$(ls /dev/ttyACM* 2>/dev/null | head -n1 || true)"
    PORT="${PORT:-/dev/ttyACM0}"
fi

LOG_FILE="${2:-}"
PY_BIN="${PY_BIN:-$HOME/.espressif/tools/python/v6.1.1/venv/bin/python}"

exec "$PY_BIN" -u - "$PORT" "$LOG_FILE" <<'PY'
import os, sys, time, serial

port = sys.argv[1]
log_path = sys.argv[2] if len(sys.argv) > 2 else ""

ser = serial.Serial()
ser.port = port
ser.baudrate = 2000000
ser.timeout = 0.5
ser.dtr = False
ser.rts = False
ser.open()

banner = f"[SERIAL OPEN] {port} @ 2000000 (no-reset)"
print(banner, flush=True)

fh = None
if log_path:
    os.makedirs(os.path.dirname(os.path.abspath(log_path)), exist_ok=True)
    fh = open(log_path, "w", encoding="utf-8", buffering=1)
    fh.write(f"{time.strftime('%H:%M:%S')} {banner}\n")
    fh.flush()

try:
    while True:
        raw = ser.readline()
        if not raw:
            continue
        line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
        out = f"{time.strftime('%H:%M:%S')} {line}"
        print(out, flush=True)
        if fh:
            fh.write(out + "\n")
            fh.flush()
finally:
    if fh:
        fh.close()
    ser.close()
PY

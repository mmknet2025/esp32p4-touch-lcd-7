#!/usr/bin/env bash
# 烧录 ESP32-P4 Tablet OS v0.8.0 app 槽（仅写 0x200000，保留 NVS / Wi-Fi / 词典分区）
# 用法: flash.sh [PORT]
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

if [ ! -e "$PORT" ]; then
    echo "ERROR: 串口设备不存在: $PORT（请确认平板已开机并接入 USB）" >&2
    exit 1
fi

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP_DIR="${APP_DIR:-$REPO_ROOT/firmware/tablet-os}"
IDF61_ACTIVATE="${IDF61_ACTIVATE:-$HOME/.espressif/tools/activate_idf_v6.1.1.sh}"

echo "Flashing p4-tablet-os to $PORT @ 2000000..."
# shellcheck source=/dev/null
set +u
source "$IDF61_ACTIVATE" >/dev/null
set -u
cd "$APP_DIR"
idf.py -p "$PORT" -b 2000000 app-flash

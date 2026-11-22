#!/usr/bin/env bash
# 一键烧录现役 Hermes 座舱固件到 ESP32-P4（自动检测 /dev/ttyACM* 并切 dialout 组）
set -euo pipefail

if [ -n "${1:-}" ]; then
  PORT="$1"
elif [ -e /dev/ttyACM0 ]; then
  PORT="/dev/ttyACM0"
else
  PORT="$(ls /dev/ttyACM* 2>/dev/null | head -n1 || true)"
  PORT="${PORT:-/dev/ttyACM0}"
fi
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP_DIR="$REPO_ROOT/upstream/board-repo/examples/factory/brookesia"

if [ ! -e "$PORT" ]; then
  echo "ERROR: 串口设备不存在: $PORT（请确认平板已开机并接入 USB）" >&2
  exit 1
fi

echo "Using serial port: $PORT"
exec sg dialout -c "bash -lc 'set -e; source \"$REPO_ROOT/scripts/env.sh\"; cd \"$APP_DIR\"; idf.py -p \"$PORT\" app-flash'"

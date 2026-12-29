#!/usr/bin/env bash
unset PYTHONPATH
# [DEPRECATED / 历史 0.6 归档脚本] 现役 v0.8.0 固件请改用 scripts/flash.sh
# 一键烧录现役 Hermes 座舱固件到 ESP32-P4（自动检测 /dev/ttyACM* 并切 dialout 组）
# 用法: flash-cockpit.sh [--idf] [PORT]  （默认走 esptool @flash_app_args 秒烧；--idf 走 idf.py app-flash）
set -euo pipefail

USE_IDF=0
if [ "${1:-}" = "--idf" ]; then
  USE_IDF=1
  shift
fi

if [ -n "${1:-}" ]; then
  PORT="$1"
elif [ -e /dev/ttyACM0 ]; then
  PORT="/dev/ttyACM0"
else
  PORT="$(ls /dev/ttyACM* 2>/dev/null | head -n1 || true)"
  PORT="${PORT:-/dev/ttyACM0}"
fi
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
APP_DIR="$REPO_ROOT/upstream/board-repo/examples/factory/brookesia"

if [ ! -e "$PORT" ]; then
  echo "ERROR: 串口设备不存在: $PORT（请确认平板已开机并接入 USB）" >&2
  exit 1
fi

echo "Using serial port: $PORT"
if [ "$USE_IDF" -eq 0 ] && [ -f "$APP_DIR/build/flash_app_args" ] && [ -f "$APP_DIR/build/esp32-p4-lcd-x-brookesia.bin" ]; then
  exec bash -c "bash -lc 'set -e; source \"$REPO_ROOT/scripts/env.sh\"; cd \"$APP_DIR/build\"; python -m esptool --chip esp32p4 -p \"$PORT\" -b 460800 --before default_reset --after hard_reset write_flash @flash_app_args'"
fi
exec bash -c "bash -lc 'set -e; source \"$REPO_ROOT/scripts/env.sh\"; cd \"$APP_DIR\"; idf.py -p \"$PORT\" app-flash'"

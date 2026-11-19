#!/usr/bin/env bash
# 编译 xiaozhi-esp32，目标板 Waveshare ESP32-P4-WIFI6-Touch-LCD-7 (P4 rev3.x, build: esp32-p4x-*)
set -o pipefail
. "$HOME/workspace/esp32p4-touch-lcd-7/scripts/env61.sh" || exit 1
cd "$HOME/workspace/xiaozhi-esp32" || exit 1

rm -f sdkconfig sdkconfig.old

echo "===== [$(date +%H:%M:%S)] set-target (含板型 defaults) ====="
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.esp32p4;sdkconfig.board" \
       set-target esp32p4 || exit 11

echo "===== [$(date +%H:%M:%S)] 板型/配置核对 ====="
grep -E "^CONFIG_BOARD_TYPE|^CONFIG_CAMERA_OV5647=|^CONFIG_USE_DEVICE_AEC=|^CONFIG_ESP32P4_REV" sdkconfig || echo "(!! 未找到板型)"

echo "===== [$(date +%H:%M:%S)] build ====="
idf.py build || exit 12
echo "===== [$(date +%H:%M:%S)] BUILD OK ====="
ls -lh build/*.bin 2>/dev/null

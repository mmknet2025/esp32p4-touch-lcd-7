#!/usr/bin/env bash
set -o pipefail
. "$HOME/workspace/esp32p4-touch-lcd-7/scripts/env.sh" || exit 1
cd "$HOME/workspace/esp32p4-touch-lcd-7/firmware/colorbar" || exit 1
rm -f sdkconfig sdkconfig.old
echo "===== [$(date +%H:%M:%S)] set-target ====="
idf.py set-target esp32p4 || exit 11
echo "===== [$(date +%H:%M:%S)] LCD 配置 ====="
grep -E "^CONFIG_BSP_LCD_TYPE" sdkconfig || echo "(!! 未找到)"
echo "===== [$(date +%H:%M:%S)] build ====="
idf.py build || exit 12
echo "===== [$(date +%H:%M:%S)] BUILD OK ====="
ls -lh build/*.bin

#!/usr/bin/env bash
unset PYTHONPATH
# 编译 lvgl-starter（首次会下载托管组件 BSP+LVGL）
set -o pipefail
. "$HOME/workspace/esp32p4-touch-lcd-7/scripts/env.sh" || exit 1
cd "$HOME/workspace/esp32p4-touch-lcd-7/firmware/lvgl-starter" || exit 1

# 组件重新下载后会自动重新打上 i2c1 泄漏补丁（幂等）
"$HOME/workspace/esp32p4-touch-lcd-7/scripts/legacy/patch-ili9881c.sh" || exit 10

rm -f sdkconfig sdkconfig.old
echo "===== [$(date +%H:%M:%S)] set-target ====="
idf.py set-target esp32p4 || exit 11

echo "===== [$(date +%H:%M:%S)] lcd 型号确认 ====="
grep -E "BSP_LCD_TYPE" sdkconfig || echo "(!! none found)"

echo "===== [$(date +%H:%M:%S)] build ====="
idf.py build || exit 12
echo "===== [$(date +%H:%M:%S)] BUILD OK ====="
ls -la build/*.bin 2>/dev/null

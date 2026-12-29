#!/usr/bin/env bash
# 用法: source scripts/env.sh
# 加载 ESP-IDF 环境到当前 shell（必须在当前 shell source，不能直接执行）

unset PYTHONPATH
ESP_IDF_DIR="${ESP_IDF_DIR:-$HOME/esp/esp-idf}"

if [ ! -f "$ESP_IDF_DIR/export.sh" ]; then
  echo "ESP-IDF 未安装: $ESP_IDF_DIR/export.sh 不存在" >&2
  return 1 2>/dev/null || exit 1
fi

. "$ESP_IDF_DIR/export.sh" >/dev/null
echo "ESP-IDF 已加载: $(idf.py --version 2>/dev/null)  target 提示: esp32p4"

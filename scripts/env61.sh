#!/usr/bin/env bash
# 加载 ESP-IDF v6.1 环境（与小智工程配套）
# 用法: source scripts/env61.sh
# 注意：必须同时设 IDF_TOOLS_PATH 指向独享工具链目录，否则 export.sh 会去捡 v5.5.5 的工具链而失败

export IDF_TOOLS_PATH="${IDF_TOOLS_PATH_61:-$HOME/.espressif61}"
ESP_IDF61_DIR="${ESP_IDF61_DIR:-$HOME/esp/esp-idf61}"

if [ ! -f "$ESP_IDF61_DIR/export.sh" ]; then
  echo "ESP-IDF 6.1 未安装: $ESP_IDF61_DIR/export.sh 不存在" >&2
  return 1 2>/dev/null || exit 1
fi

. "$ESP_IDF61_DIR/export.sh" >/dev/null
echo "ESP-IDF(6.1) 已加载: $(idf.py --version 2>/dev/null)  IDF_TOOLS_PATH=$IDF_TOOLS_PATH"

#!/usr/bin/env bash
# 加载 ESP-IDF v6.1 环境（小智历史验证线兼容入口）
# 用法: source scripts/env61.sh
#
# 2026-12-04 并轨：直接复用现役 EIM 树 ~/esp/eim/v6.1.1/esp-idf（v6.1.1），
# 不再依赖 ESP_IDF61_DIR 与独享工具链 ~/.espressif61（两者已删除）。
# 兼容性：变量 ESP_IDF61_DIR / IDF_TOOLS_PATH_61 现已忽略；要换工具链请改 EIM 激活脚本。

unset PYTHONPATH
_ACTIVATE="$HOME/.espressif/tools/activate_idf_v6.1.1.sh"

if [ ! -f "$_ACTIVATE" ]; then
  echo "EIM 激活脚本缺失: $_ACTIVATE（重装: eim install -i v6.1.1）" >&2
  unset _ACTIVATE
  return 1 2>/dev/null || exit 1
fi

. "$_ACTIVATE" >/dev/null 2>&1
echo "ESP-IDF(6.1) 已加载: $(idf.py --version 2>/dev/null)  IDF_PATH=$IDF_PATH"
unset _ACTIVATE

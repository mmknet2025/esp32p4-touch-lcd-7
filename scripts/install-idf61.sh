#!/usr/bin/env bash
# 并存安装 ESP-IDF release/v6.1（供 xiaozhi-esp32 使用）
# 不影响 ~/esp/esp-idf (v5.5.5) 及其 ~/.espressif 工具链
set -o pipefail

IDF_DIR="$HOME/esp/esp-idf61"
export IDF_TOOLS_PATH="$HOME/.espressif61"
BRANCH="release/v6.1"

ts() { date '+%H:%M:%S'; }
step() { echo; echo "===== [$(ts)] $* ====="; }

step "0. 环境"
mkdir -p "$HOME/esp"
echo "IDF_DIR=$IDF_DIR"
echo "IDF_TOOLS_PATH=$IDF_TOOLS_PATH"
df -h "$HOME" | tail -1

step "1. clone $BRANCH"
if [ -d "$IDF_DIR/.git" ]; then
  echo "已存在，跳过 clone"
else
  git clone -b "$BRANCH" --depth 1 https://github.com/espressif/esp-idf.git "$IDF_DIR" || {
    echo "GITHUB 直连失败，换 jihulab 镜像"
    rm -rf "$IDF_DIR"
    git clone -b "$BRANCH" --depth 1 https://jihulab.com/esp-mirror/espressif/esp-idf.git "$IDF_DIR"
  }
fi
echo "HEAD: $(git -C "$IDF_DIR" rev-parse --short HEAD)  $(git -C "$IDF_DIR" describe --tags --always 2>/dev/null)"

step "2. submodules (shallow)"
cd "$IDF_DIR" || exit 1
git submodule update --init --depth 1 || exit 1
echo "submodules done"

step "3. install tools (esp32p4)"
./install.sh esp32p4 || exit 1
echo "install.sh exit=0"

step "4. verify"
. "$IDF_DIR/export.sh" >/dev/null 2>&1
echo "idf.py: $(command -v idf.py)"
idf.py --version
echo "IDF_PATH=$IDF_PATH"

step "DONE"

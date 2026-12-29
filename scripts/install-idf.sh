#!/usr/bin/env bash
# ESP-IDF v5.5.6 安装脚本（esp32p4 target only）
# 由 systemd-run --user --collect 启动，日志见 ~/workspace/esp-idf-install-20261119.log
set -o pipefail

IDF_VER="v5.5.6"
IDF_DIR="$HOME/esp/esp-idf"
export IDF_TOOLS_PATH="$HOME/.espressif"

ts() { date '+%H:%M:%S'; }
step() { echo; echo "===== [$(ts)] $* ====="; }

step "0. 环境"
mkdir -p "$HOME/esp"
echo "IDF_DIR=$IDF_DIR"
echo "IDF_TOOLS_PATH=$IDF_TOOLS_PATH"
df -h "$HOME" | tail -1

step "1. clone esp-idf $IDF_VER"
if [ -d "$IDF_DIR/.git" ]; then
  echo "已存在，跳过 clone（$(git -C "$IDF_DIR" describe --tags 2>/dev/null)）"
else
  git clone -b "$IDF_VER" --depth 1 https://github.com/espressif/esp-idf.git "$IDF_DIR" || {
    echo "GITHUB DIRECT FAILED, retry via jihulab mirror"
    rm -rf "$IDF_DIR"
    env -u http_proxy -u https_proxy -u HTTP_PROXY -u HTTPS_PROXY \
      git -c http.proxy= -c https.proxy= clone -b "$IDF_VER" --depth 1 https://jihulab.com/esp-mirror/espressif/esp-idf.git "$IDF_DIR"
  }
fi
echo "clone done: $(git -C "$IDF_DIR" rev-parse --short HEAD)"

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

step "DONE"

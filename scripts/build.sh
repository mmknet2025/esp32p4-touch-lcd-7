#!/usr/bin/env bash
# 编译 ESP32-P4 Tablet OS v0.8.0 (firmware/tablet-os, IDF v6.1.1)，并执行补丁校验与密钥扫描
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP_DIR="${APP_DIR:-$REPO_ROOT/firmware/tablet-os}"
IDF61_ACTIVATE="${IDF61_ACTIVATE:-$HOME/.espressif/tools/activate_idf_v6.1.1.sh}"

# shellcheck source=/dev/null
set +u
source "$IDF61_ACTIVATE" >/dev/null
set -u
cd "$APP_DIR"

if [ ! -f sdkconfig ] || [ ! -d managed_components ]; then
    echo ">>> Running initial two-pass reconfigure (IDF 6.1.1 + board_manager conditional deps)..."
    rm -rf build
    idf.py set-target esp32p4
    idf.py reconfigure
fi

echo ">>> Applying & verifying managed_components patches..."
APP_DIR="$APP_DIR" bash "$REPO_ROOT/scripts/patch-deps.sh"

echo ">>> Building p4-tablet-os..."
idf.py build

BIN="$APP_DIR/build/p4-tablet-os.bin"
if [ ! -f "$BIN" ]; then
    echo "FATAL: missing built binary $BIN" >&2
    exit 1
fi
echo "Built binary: $BIN ($(stat -c %s "$BIN") bytes)"

echo ">>> Secret scan on $BIN..."
/usr/bin/python3 - "$BIN" <<'PY'
import pathlib, sys
data = pathlib.Path(sys.argv[1]).read_bytes()
pats = [b"sk-", b"API_SERVER_KEY", b"DASHSCOPE_API_KEY"]
hits = {p.decode(): data.count(p) for p in pats if data.count(p) > 0}
if hits:
    sys.exit(f"FATAL: secret pattern hits in binary: {hits}")
print("Secret scan: 0 hits (OK)")
PY

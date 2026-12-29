#!/usr/bin/env bash
unset PYTHONPATH
# 编译 Brookesia 0.8 (IDF v6.1.1) 冒烟/服务化工程，并执行补丁校验与密钥扫描
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SMOKE_DIR="${SMOKE_DIR:-$REPO_ROOT/upstream/board-repo/examples/smoke/brookesia08-smoke}"
IDF61_ACTIVATE="${IDF61_ACTIVATE:-$HOME/.espressif/tools/activate_idf_v6.1.1.sh}"

# shellcheck source=/dev/null
set +u
source "$IDF61_ACTIVATE" >/dev/null
set -u
cd "$SMOKE_DIR"

if [ ! -f sdkconfig ] || [ ! -d managed_components ]; then
    echo ">>> Running initial two-pass reconfigure (IDF 6.1.1 + board_manager conditional deps)..."
    rm -rf build
    idf.py set-target esp32p4
    idf.py reconfigure
fi

echo ">>> Applying & verifying 0.8 managed_components patches..."
bash "$REPO_ROOT/scripts/legacy/patch-smoke08-deps.sh"

echo ">>> Building brookesia08-smoke..."
idf.py build

BIN="$SMOKE_DIR/build/brookesia08-smoke.bin"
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

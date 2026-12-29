#!/usr/bin/env bash
unset PYTHONPATH
# [DEPRECATED / 历史 0.6 归档脚本] 现役 v0.8.0 固件请改用 scripts/build.sh
# 一键编译现役 Hermes 座舱固件（ESP-IDF v5.5.6）并自动执行仓外补丁校验与密钥 0 泄漏扫描
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
APP_DIR="$REPO_ROOT/upstream/board-repo/examples/factory/brookesia"
BIN="$APP_DIR/build/esp32-p4-lcd-x-brookesia.bin"

# shellcheck disable=SC1091
source "$REPO_ROOT/scripts/env.sh"

"$REPO_ROOT/scripts/legacy/patch-cockpit-deps.sh"

cd "$APP_DIR"
idf.py build

echo "=== 产物校验 ==="
ls -lh "$BIN"
md5sum "$BIN"

/usr/bin/python3 - "$BIN" <<'PY'
import pathlib, sys
bin_path = pathlib.Path(sys.argv[1])
env_path = pathlib.Path.home() / ".hermes" / ".env"
env = {}
if env_path.exists():
    for line in env_path.read_text(encoding="utf-8", errors="ignore").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            k, _, v = line.partition("=")
            env[k.strip()] = v.strip().strip('"').strip("'")
blob = bin_path.read_bytes()
leaks = [k for k in ("API_SERVER_KEY", "DASHSCOPE_API_KEY") if env.get(k) and env[k].encode() in blob]
if leaks:
    sys.exit(f"FATAL: secret leaked into firmware binary: {leaks}")
print("Secret scan: 0 hits (OK)")
PY

#!/usr/bin/env bash
unset PYTHONPATH
# [DEPRECATED / 历史 smoke 归档脚本] 现役 v0.8.0 固件请改用 scripts/patch-deps.sh（含 IDF ppa_srm.c #19462 补丁）
# 幂等校验并应用 Brookesia 0.8 (IDF 6.1.1) 线所需 3 处 managed_components 补丁
# 注：IDF 6.1.1 ppa_srm.c 已原生合入 90°/270° DIG-734 修复，故不改 IDF 源码树。
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SMOKE_DIR="${SMOKE_DIR:-$REPO_ROOT/upstream/board-repo/examples/smoke/brookesia08-smoke}"

/usr/bin/python3 - "$SMOKE_DIR" <<'PY'
import pathlib, subprocess, sys

smoke = pathlib.Path(sys.argv[1])
mc = smoke / "managed_components"
bmgr = mc / "espressif__esp_board_manager"

# 1. dev_lcd_touch_sub_i2c.c (GT911/GT9271 50ms I2C timeout)
touch_file = bmgr / "devices/dev_lcd_touch/dev_lcd_touch_sub_i2c.c"
if not touch_file.exists():
    sys.exit(f"FATAL: missing {touch_file}")
touch_src = touch_file.read_text(encoding="utf-8")
touch_done = "io_i2c_config.transaction_timeout_ms = 50;"
touch_anchor = "    io_i2c_config.dev_addr = runtime_addr;"
touch_ins = """    io_i2c_config.dev_addr = runtime_addr;
    if (io_i2c_config.transaction_timeout_ms <= 0) {
        io_i2c_config.transaction_timeout_ms = 50;
    }"""
if touch_done in touch_src:
    print("OK (already patched): dev_lcd_touch_sub_i2c.c [timeout=50ms]")
elif touch_src.count(touch_anchor) == 1:
    touch_file.write_text(touch_src.replace(touch_anchor, touch_ins, 1), encoding="utf-8")
    print("PATCHED: dev_lcd_touch_sub_i2c.c [timeout=50ms]")
else:
    sys.exit(f"FATAL: anchor mismatch in {touch_file}")

# 2. periph_i2s.c (TX DMA descriptors 6 -> 12)
i2s_file = bmgr / "peripherals/periph_i2s/periph_i2s.c"
if not i2s_file.exists():
    sys.exit(f"FATAL: missing {i2s_file}")
i2s_src = i2s_file.read_text(encoding="utf-8")
i2s_done = "chan_cfg.dma_desc_num = 12;"
i2s_anchor = "    chan_cfg.auto_clear = true;"
i2s_ins = """    chan_cfg.auto_clear = true;
    /* 本地补丁：增大 TX DMA 描述符 6→12（缓冲约 30ms→60ms），吸收 AFE/Wi-Fi 抢占供数延迟。 */
    chan_cfg.dma_desc_num = 12;"""
if i2s_done in i2s_src:
    print("OK (already patched): periph_i2s.c [dma_desc_num=12]")
elif i2s_src.count(i2s_anchor) == 1:
    i2s_file.write_text(i2s_src.replace(i2s_anchor, i2s_ins, 1), encoding="utf-8")
    print("PATCHED: periph_i2s.c [dma_desc_num=12]")
else:
    sys.exit(f"FATAL: anchor mismatch in {i2s_file}")

# 3. espressif__brookesia_agent_manager/include/brookesia/agent_manager/base.hpp
base_hpp = mc / "espressif__brookesia_agent_manager/include/brookesia/agent_manager/base.hpp"
patch_file = smoke / "patches/0001-agent_manager-reconfigure-decoder-rate.patch"
if not base_hpp.exists():
    sys.exit(f"FATAL: missing {base_hpp}")
if "reconfigure_decoder_rate" in base_hpp.read_text(encoding="utf-8"):
    print("OK (already patched): agent_manager base.hpp [reconfigure_decoder_rate]")
else:
    subprocess.run(["patch", "-p1", "-i", str(patch_file)], cwd=str(smoke), check=True)
    print("PATCHED: agent_manager base.hpp [reconfigure_decoder_rate]")
PY

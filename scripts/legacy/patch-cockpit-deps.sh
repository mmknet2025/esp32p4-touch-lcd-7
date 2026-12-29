#!/usr/bin/env bash
unset PYTHONPATH
# 幂等校验并应用 Hermes 座舱固件依赖的 3 处仓外本地补丁
# 覆盖对象：ESP-IDF (ppa_srm.c) + managed_components (dev_lcd_touch_sub_i2c.c, periph_i2s.c)
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
APP_DIR="$REPO_ROOT/upstream/board-repo/examples/factory/brookesia"
IDF_DIR="${IDF_PATH:-$HOME/esp/esp-idf}"

/usr/bin/python3 - "$IDF_DIR" "$APP_DIR" <<'PY'
import pathlib, sys

idf_dir = pathlib.Path(sys.argv[1])
app_dir = pathlib.Path(sys.argv[2])

# 1. ESP-IDF: components/esp_driver_ppa/src/ppa_srm.c (DIG-734 / IDFGH-18204)
ppa_file = idf_dir / "components/esp_driver_ppa/src/ppa_srm.c"
if not ppa_file.exists():
    sys.exit(f"FATAL: missing {ppa_file}")
ppa_src = ppa_file.read_text(encoding="utf-8")
ppa_done = "    ppa_ll_srm_bypass_mb_order(platform->hal.dev, true);"
ppa_old = """    // Hardware bug workaround (DIG-734)
    uint32_t w_out = srm_trans_desc->in.block_w * srm_trans_desc->scale_x_int + srm_trans_desc->in.block_w * srm_trans_desc->scale_x_frag / PPA_LL_SRM_SCALING_FRAG_MAX;
    uint32_t w_divisor = (ppa_out_color_mode == PPA_SRM_COLOR_MODE_ARGB8888 || ppa_out_color_mode == PPA_SRM_COLOR_MODE_RGB888) ? 32 : 64;
    uint32_t w_left = w_out % w_divisor;
    w_left = (w_left == 0) ? w_divisor : w_left;
    uint32_t h_mb = (ppa_ll_srm_get_mb_size(platform->hal.dev) == PPA_LL_SRM_MB_SIZE_16_16) ? 16 : 32;
    uint32_t h_in_left = srm_trans_desc->in.block_h % h_mb;
    h_in_left = (h_in_left == 0) ? h_mb : h_in_left;
    uint32_t h_left = h_in_left * srm_trans_desc->scale_y_int + h_in_left * srm_trans_desc->scale_y_frag / PPA_LL_SRM_SCALING_FRAG_MAX;
    const uint32_t dma2d_fifo_depth_bits = 12 * 128;
    color_space_pixel_format_t out_pixel_format = {
        .color_type_id = ppa_out_color_mode,
    };
    uint32_t out_pixel_depth = color_hal_pixel_format_get_bit_depth(out_pixel_format);
    bool bypass_mb_order = false;
    if (((w_out > w_divisor) || (srm_trans_desc->in.block_h > h_mb)) && // will be cut into more than one trans unit
            ((w_left * h_left * out_pixel_depth) < dma2d_fifo_depth_bits)
       ) {
        bypass_mb_order = true;
    }
    ppa_ll_srm_bypass_mb_order(platform->hal.dev, bypass_mb_order);"""
ppa_new = """    // Hardware bug workaround (DIG-734 / IDFGH-18204): always bypass macro-block order
    // Matches esp_lvgl_adapter/0001-bugfix-ppa-Temporary-fix-for-the-PPA-hang-issue.patch
    ppa_ll_srm_bypass_mb_order(platform->hal.dev, true);"""

if ppa_done in ppa_src:
    print("OK (already patched): ppa_srm.c [DIG-734]")
elif ppa_src.count(ppa_old) == 1:
    ppa_file.write_text(ppa_src.replace(ppa_old, ppa_new, 1), encoding="utf-8")
    print("PATCHED: ppa_srm.c [DIG-734]")
else:
    sys.exit(f"FATAL: anchor mismatch in {ppa_file}")

# 2. managed_components: dev_lcd_touch_sub_i2c.c (GT911 50ms timeout)
bmgr = app_dir / "managed_components/espressif__esp_board_manager"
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

# 3. managed_components: periph_i2s.c (TX DMA descriptors 6 -> 12)
i2s_file = bmgr / "peripherals/periph_i2s/periph_i2s.c"
if not i2s_file.exists():
    sys.exit(f"FATAL: missing {i2s_file}")
i2s_src = i2s_file.read_text(encoding="utf-8")
i2s_done = "chan_cfg.dma_desc_num = 12;"
i2s_anchor = "    chan_cfg.auto_clear = true;"
i2s_ins = """    chan_cfg.auto_clear = true;
    /* 本地补丁：增大 TX DMA 描述符 6→12（缓冲约 30ms→60ms），吸收 AFE/Wi-Fi 抢占供数延迟，消滋滋声。
       注意：升级 esp_board_manager 组件后需重新应用此补丁。 */
    chan_cfg.dma_desc_num = 12;"""

if i2s_done in i2s_src:
    print("OK (already patched): periph_i2s.c [dma_desc_num=12]")
elif i2s_src.count(i2s_anchor) == 1:
    i2s_file.write_text(i2s_src.replace(i2s_anchor, i2s_ins, 1), encoding="utf-8")
    print("PATCHED: periph_i2s.c [dma_desc_num=12]")
else:
    sys.exit(f"FATAL: anchor mismatch in {i2s_file}")
PY

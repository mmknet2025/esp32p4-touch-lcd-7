#!/usr/bin/env bash
# 修复 waveshare esp_lcd_ili9881c 的 i2c1 泄漏 bug（幂等，可重复执行）
#
# 问题：esp_lcd_ili9881c.c 在面板初始化时用 i2c_bus_create(I2C_NUM_1) 借 i2c1
#       给屏的电源 IC（0x45）发命令，用完把释放那行注释掉了 ⇒ 总线泄漏。
#       随后 BSP 的 bsp_i2c_init() 为触摸再申请 i2c1 → "already been acquired"
#       → ESP_ERROR_CHECK abort → 板子重启循环（表现为黑屏）。
# 修法：取消注释 i2c_bus_delete(&i2c0_bus);
#
# 触发条件：managed_components 被重新下载（fullclean / 依赖变更）后需要重跑。

set -u
FILES=$(find "$HOME/workspace/esp32p4-touch-lcd-7/firmware" \
        -path "*waveshare__esp_lcd_ili9881c/esp_lcd_ili9881c.c" 2>/dev/null)

[ -z "$FILES" ] && { echo "[patch] 未找到 ili9881c 组件（尚未下载），跳过"; exit 0; }

for f in $FILES; do
    if grep -qE '^[[:space:]]*//[[:space:]]*i2c_bus_delete\(&i2c0_bus\);' "$f"; then
        sed -i 's|^\([[:space:]]*\)//[[:space:]]*i2c_bus_delete(&i2c0_bus);|\1i2c_bus_delete(\&i2c0_bus);|' "$f"
        echo "[patch] 已修复 i2c1 泄漏: $f"
    elif grep -qE '^[[:space:]]*i2c_bus_delete\(&i2c0_bus\);' "$f"; then
        echo "[patch] 补丁已存在: $(basename $(dirname $f))"
    else
        echo "[patch] !! 源码结构已变，请人工检查: $f"
    fi
done

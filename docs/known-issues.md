# 已知问题与修复

## 1. `08_lvgl_demo_v9` 上板崩溃重启（黑屏）— 已修

**症状**：烧录后串口刷一段日志就 `ESP-ROM:` 复位，屏幕不亮，循环重启。

**错误日志**：
```
I (2512) esp32_p4_wifi6_touch_lcd_x: Display initialized
I (2517) esp_lvgl:bridge: Initializing hardware resources
E (2529) i2c.common: I2C bus id(1) has already been acquired
E (2537) i2c.master: i2c_new_master_bus(1058): I2C bus acquire failed
ESP-ROM:esp32p4-eco7-20260109      ← 复位
```

**根因**：托管组件 `waveshare/esp_lcd_ili9881c` 的面板初始化里，为给屏的电源 IC（I2C 0x45）发命令，临时创建了 i2c1：

```c
i2c_bus_handle_t i2c0_bus = i2c_bus_create(I2C_NUM_1, &conf);
...
i2c_bus_device_delete(&i2c0_device1);
// i2c_bus_delete(&i2c0_bus);   ← 释放被注释掉了
```

总线泄漏后，BSP 的 `bsp_i2c_init()` 为 GT911 触摸再申请 i2c1，拿不到 → `ESP_ERROR_CHECK` abort。
BSP 自己的幂等保护（`i2c_initialized`）管不到别的组件占用的总线。

**修法**：取消注释那一行，让面板初始化完把 i2c1 还回去。

```sh
scripts/legacy/patch-ili9881c.sh        # 幂等，scripts/legacy/build-starter.sh 已自动调用
```

**验证**（修复后串口）：
```
I (1185) i2c_bus: i2c1 bus deinited        ← 总线被释放
I (2533) ...Display initialized
I (2565) ...Touch 0x5d found
I (2595) esp_lvgl:touch: Touch input device registered successfully
I (2604) esp_lvgl:adapter: LVGL task started successfully
```

**注意**：补丁打在 `managed_components/` 下，`idf.py fullclean`、删 `managed_components/`、或组件版本变更后会被冲掉 —— 重跑 `scripts/legacy/patch-ili9881c.sh` 即可，`scripts/legacy/build-starter.sh` 已内置。

## 2. `W ledc: GPIO 26 is not usable` — 仅限早期 `lvgl-starter`

`esp_lvgl:adapter` 早于 BSP 抢占了背光引脚 GPIO26，导致早期诊断工程 `lvgl-starter` 的 BSP LEDC PWM 背光配置失败。现役生产工程 `firmware/tablet-os` 已独立接管 `ledc_backlight`，**软件背光调光完全正常**。

**实测结果**：背光照常点亮，LVGL 正常显示（`07_Displaycolorbar` 和 `08_lvgl_demo_v9` 都验证过）。
仅意味着**软件调光（`bsp_display_brightness_set`）可能无效**，固定全亮。

如果以后需要调光，再把 adapter 的背光占用去掉，或让 BSP 先初始化背光。

## 3. 烧录/监视串口权限（Arch / Omarchy vs Ubuntu）

本机现役 **Omarchy（Arch Linux）** 下串口节点 `/dev/ttyACM0`（CH343P 走 `cdc_acm` 驱动）属组为 **`uucp`**（`mmknet` 已在组内，直接跑 `scripts/flash.sh` 即可，Arch 无 `dialout` 组）。若在旧 Debian/Ubuntu 环境且尚未重新登录生效，可用 `sg dialout -c "bash -lc '<命令>'"`。

# 首次上板检查清单

> **适用范围说明**：以下编译步骤针对早期诊断工程 `firmware/lvgl-starter`（IDF v5.5.6）；现役主工程 `firmware/tablet-os` 请直接运行 `scripts/build.sh`（IDF v6.1.1）。

顺序不能乱：跳过 revision 判定直接烧官方镜像，黑屏时无法区分「版本不匹配」和「屏型号错」。

## 0. 前置

- [ ] ESP-IDF **v6.1.1** 已装。本机现役为 EIM 树 `~/esp/eim/v6.1.1/esp-idf`，`scripts/env61.sh`（build/flash 默认调用）走 `~/.espressif/tools/activate_idf_v6.1.1.sh`，安装：`eim install -i v6.1.1`；`source scripts/env61.sh` 后 `idf.py --version` 应输出 `v6.1.1`
- [ ] 预留 `ESP_IDF_DIR` / `IDF61_ACTIVATE` 覆盖点：其他机器路径不同时用环境变量指过去，不必改脚本
- [ ] 板子用 **USB-UART 那个 Type-C 口**接电脑（另一个是 OTG，不供电不烧录）
- [ ] 电源拨动开关拨到 ON，PWR 灯亮

## 1. 认口 + 认芯片

```sh
dmesg --follow | grep -i -E "ttyACM|ttyUSB|ch34|cp210"   # 插拔看新增哪个口
ls -l /dev/ttyACM* /dev/ttyUSB*
```

判据：出现 `/dev/ttyACM0`（P4 原生 USB-Serial-JTAG）或 `/dev/ttyUSB0`（板载 USB-UART 桥）。
两者都在时优先试 ttyACM；都用不通再换另一个 Type-C 口。

```sh
esptool.py --chip esp32p4 -p /dev/ttyACM0 chip_id
```

**这条必须过**：
- 报 `Chip is ESP32-P4 (revision v3.x)` ⇒ 用默认 `rev3_x` 配置，路径正确
- 报 `revision v1.x` ⇒ 必须使用 `rev1_3.defaults` 重编（详见 `docs/board.md` 与 `docs/known-issues.md`），否则烧进去也起不来

## 2. 编译（不依赖硬件，可先做）

```sh
source ~/workspace/esp32p4-touch-lcd-7/scripts/env.sh
cd ~/workspace/esp32p4-touch-lcd-7/firmware/lvgl-starter
rm -f sdkconfig sdkconfig.old     # 关键：残留 sdkconfig 会压过 sdkconfig.defaults
idf.py set-target esp32p4
idf.py build
```

判据：`Project build complete`，且 build 日志里能搜到
`BSP_LCD_TYPE_720_1280_7_INCH`（说明 7 寸被选中）。
若 `idf.py menuconfig` 里看到的是 10.1 英寸，说明覆盖没生效，回去删 sdkconfig 重来。

## 3. 烧录 + 观察

> ⚠️ **生产平板红线警告**：`firmware/lvgl-starter` 的 `idf.py flash` 会烧录并覆盖芯片分区表（`partitions.csv`）与出厂布局，**严禁直接对现役生产平板执行**，否则将破坏 `nvs` / `storage` / `dict` 分区；生产固件更新请始终使用 `scripts/flash.sh`（仅刷 `0x200000` app 槽）。

```sh
idf.py -p /dev/ttyACM0 flash monitor        # 退出 monitor: Ctrl+]
```

按顺序验收：

| 现象 | 说明什么 | 不满足时查 |
| --- | --- | --- |
| 串口出 bootloader 日志 | 芯片活着、revision 匹配 | revision / 供电 / 烧录口 |
| 背光亮 | GPIO26 与电源正常 | 背光配置、屏排线 |
| 屏幕出色条或 LVGL benchmark 画面 | DSI 链路 + ILI9881C 初始化成功 | lane 数、DPI clock、屏型号宏 |
| 串口打 `Touch 0x5d found` | 触摸 I2C 通 | 触摸排线、I2C 引脚 |
| 手指划过有坐标/控件响应 | GT911 轮询 + 坐标映射正确 | `swap_xy` / `mirror_x,y` |

## 4. 常见失败对照

| 症状 | 首查 |
| --- | --- |
| 完全黑屏、串口有日志 | 屏型号宏选错（选成 8/10.1 的 JD9365）、排线 |
| 完全黑屏、串口无日志 | revision 不匹配、电源开关没拨 ON |
| 花屏 / 撕裂 | 帧缓冲数、PSRAM 速率（`lvgl-starter` 200 MHz / `tablet-os` 250 MHz）、DPI 时序 |
| 图像上下颠倒或左右镜像 | BSP 的 `swap_xy` / `mirror_x` / `mirror_y` flags |
| `Touch not found` | I2C 引脚、触摸 FPC、地址 0x5D/0x14 |
| 触摸坐标偏 | x_max/y_max 与横竖屏方向不一致 |

## 5. 恢复出厂固件（兜底）

官方合并镜像已随仓库下载：
`upstream/board-repo/firmware/ESP32-P4-WIFI6-Touch-LCD-7/ESP32-P4-WIFI6-Touch-LCD-7_FactoryOnly_20261105.bin`
（16 MB，Rev3.x 专用）。烧录参数见该目录 `README_ZH.md`。

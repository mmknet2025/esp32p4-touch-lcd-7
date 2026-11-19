# ESP32-P4-WIFI6-Touch-LCD-7 开发项目

7 英寸 MIPI-DSI 触控屏开发板（**SKU 30738**）的固件调试与开发工作区。

- 板卡：Waveshare ESP32-P4-WIFI6-Touch-LCD-7
- 主控：ESP32-P4NRW32（双核 HP RISC-V 400 MHz + LP 单核 40 MHz）
- 显示：7 英寸 IPS，720×1280，**ILI9881C**，双通道 MIPI-DSI
- 触摸：**GT9271** 十点电容
- 无线：ESP32-C6-MINI-1U-H8（SDIO，Wi-Fi 6 + BT5 LE）
- 开发框架：**ESP-IDF**（官方明确 Arduino 对 P4 适配有限，推荐 IDF）

## 目录

| 路径 | 用途 |
| --- | --- |
| `firmware/lvgl-starter/` | 我们的第一个工程（官方 08 LVGL 9 demo 派生，已锁 7 英寸屏），用于点屏 + 触摸验证 |
| `firmware/<next>/` | 后续自建工程放这里 |
| `upstream/board-repo/` | 官方仓库镜像 `waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X`（只读参考，git 忽略） |
| `docs/board.md` | 硬件事实表：规格、驱动、引脚、分区、可信度标注 |
| `docs/bringup.md` | 首次上板检查清单（含芯片 revision 判定） |
| `scripts/env.sh` | 一行加载 ESP-IDF 环境 |

## 当前状态（2026-11-19）

| 项 | 状态 |
| --- | --- |
| 项目骨架 + 官方仓库镜像 | ✅ 已完成 |
| ESP-IDF 工具链 | ❌ 未安装（本机无 `idf.py`、无 `~/esp/esp-idf`） |
| 开发板连接 | ❌ 未连接（无 `/dev/ttyACM*`、`/dev/ttyUSB*`，`lsusb` 无 Espressif 设备） |
| 首次编译 / 烧录验证 | ⏸ 阻断在前两项 |

## 上手三步

```sh
# 1) 加载环境（ESP-IDF 装好后）
source ~/workspace/esp32p4-touch-lcd-7/scripts/env.sh

# 2) 编译
cd ~/workspace/esp32p4-touch-lcd-7/firmware/lvgl-starter
idf.py set-target esp32p4
idf.py build

# 3) 烧录（把 PORT 换成实际串口，如 /dev/ttyACM0）
idf.py -p PORT flash monitor
```

## 必须记住的两个坑

1. **芯片 revision 决定二进制能否启动。** 官方示例默认 `rev3_x`（P4 v3.0+，最低版本 `CONFIG_ESP32P4_REV_MIN_300=y`）；v1.x/1.3 老片必须显式构 `rev1_3` 配置。选错的表现是**不亮屏**。上板后先跑
   `esptool.py --chip esp32p4 -p PORT chip_id` 读 revision 再决定。
2. **屏幕型号要在 menuconfig 里选对。** 官方默认是 10.1 英寸；本项目已在 `sdkconfig.defaults` 里覆盖成 7 英寸（`CONFIG_BSP_LCD_TYPE_720_1280_7_INCH=y`），但**首次 `set-target` 前不能有残留 `sdkconfig`**，否则旧值优先。

## 来源

- 产品文档：<https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-X/>
- 官方仓库：<https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X>（Apache-2.0）
- 以上规格均取自官方仓库 `README_ZH.md` 与 `docs/`，非商家文案。

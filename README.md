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
| `scripts/env.sh` | 加载 ESP-IDF 环境（`source` 用） |
| `scripts/install-idf.sh` | ESP-IDF v5.5.5 安装脚本（已执行过，重装可复用） |
| `scripts/build-starter.sh` | 清空 sdkconfig 并编译 lvgl-starter（自动打 ili9881c 补丁） |
| `scripts/patch-ili9881c.sh` | 修复托管组件的 i2c1 总线泄漏（幂等，组件重下载后自动重打） |
| `firmware/colorbar/` | 07 色条示例：纯 esp_lcd、不碰触摸，用于隔离显示层问题 |
| `docs/known-issues.md` | 已知问题与修复记录（黑屏根因 / 背光警告 / 串口权限） |
| `docs/xiaozhi-firmware.md` | 小智固件：IDF 6.1 并存、板型选择、编译刷机配网全流程 |
| `scripts/env61.sh` | 加载 ESP-IDF 6.1 环境（与 v5.5.5 并存） |
| `scripts/build-xiaozhi.sh` | 编译小智固件（自动注入 7 寸板型） |
| `.vscode/settings.json` | `firmware/lvgl-starter/` 内：编译数据库 + 串口烧录参数 |

## VS Code 环境（可选，已配好）

| 项 | 状态 |
| --- | --- |
| VS Code | 1.147.0（微软官方 deb，`/usr/bin/code`） |
| 扩展 | `espressif.esp-idf-extension` 2.3.0 + `ms-vscode.cpptools` 1.35.6 |
| IDF 复用 | `~/.espressif/tools/eim_idf.json`（手写，指向 CLI 装的 `~/esp/esp-idf`，未重复下载） |
| 实测状态栏 | `ESP-IDF v5.5.5` ✅（不是 InvalidSetup） |

打开方式：

```sh
code ~/workspace/esp32p4-touch-lcd-7/firmware/lvgl-starter
```

GUI 里可用：状态栏 `ESP-IDF` 图标（构建/烧录/监视）、`F1` → `ESP-IDF: Doctor Command`（诊断）、
`sdkconfig` 图形编辑器、断点调试（OpenOCD）。

> 已关闭 VS Code 的 workspace trust 询问（`security.workspace.trust.enabled=false`），
> 否则扩展在 Restricted Mode 下不激活。代价：以后打开陌生仓库不再提示。
> 恢复：删掉该设置项即可。

## 当前状态（2026-11-19）

| 项 | 状态 |
| --- | --- |
| 项目骨架 + 官方仓库镜像 | ✅ 已完成 |
| ESP-IDF 工具链 | ✅ **v5.5.5**：`~/esp/esp-idf`（625 MB）+ `~/.espressif` 工具链（2.6 GB） |
| 宿主侧串口权限 | ✅ 已加 `dialout` 组 + `/etc/udev/rules.d/99-esp32-serial.rules`（屏蔽 ModemManager）；**需重登或新终端生效** |
| 首次编译验证 | ✅ `lvgl_demo_v9.bin` 1.15 MB，2174 个构建目标全过，托管组件 23 个拉取成功 |
| 开发板连接 | ✅ `/dev/ttyACM0`（CH343P，`1a86:55d3`），ESP32-P4 **rev v3.2**，MAC `e8:f6:0a:ee:9c:be` |
| 烧录 + 点屏验证 | ✅ **已通过**：`lvgl_demo_v9` 烧录成功，LVGL benchmark 正常显示、GT911 触摸有响应 |
| **板上当前固件** | **官方出厂 Brookesia**（2026-11-19 20:05 实读 flash：分区表 @0x9000、app @0x200000 = `esp32-p4-lcd-x-brookesia`/`f15098f-dirty`，与 `~/workspace/ESP32-P4-WIFI6-Touch-LCD-7_FactoryOnly_20261105.bin` 逐字一致）；小智固件与自定义 UI 仅存在于 `build/` 产物中 |

> 首次上板时 `08_lvgl_demo_v9` 崩溃黑屏，根因是托管组件 `esp_lcd_ili9881c` 泄漏 i2c1 总线。
> 已修复并固化到 `scripts/patch-ili9881c.sh`，详见 `docs/known-issues.md`。

已确认生效的构建配置（读自 `firmware/lvgl-starter/sdkconfig`）：
`CONFIG_BSP_LCD_TYPE_720_1280_7_INCH=y`、`CONFIG_ESP32P4_REV_MIN_300=y`（rev3_x）、
`CONFIG_SPIRAM_SPEED_200M=y`、`CONFIG_ESPTOOLPY_FLASHSIZE="32MB"`。

> 注：esptool 实际下发的烧录参数是 `--flash_mode dio`（sdkconfig 的 choice 为 QIO）。
> 这是 ESP-IDF 对二级 bootloader 下载模式的既有取值，不影响功能，仅理论上比 QIO 略慢。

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

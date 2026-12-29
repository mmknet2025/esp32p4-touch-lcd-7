# 硬件事实表 — ESP32-P4-WIFI6-Touch-LCD-7（SKU 30738）

> **适用范围说明**：本表记录早期 `firmware/lvgl-starter`（BSP `2.0.3` / LVGL `9.5.0`）点屏基线参数；现役生产固件 `firmware/tablet-os`（`p4-tablet-os v0.8.0`）实际使用 `waveshare/waveshare_boards 0.4.1`、`espressif/esp_lcd_ili9881c 1.1.0`、`espressif/esp_codec_dev 2.0.0`、`espressif/esp_lvgl_adapter 0.8.0~1`、`lvgl/lvgl 9.6.1`、PSRAM **250 MHz**，且本板芯片 revision 已实测确认为 **v3.2**。

可信度标记：**[V]** = 已从官方仓库 / 官方 BSP 源码核实；**[U]** = 未核实；**[?]** = 待上板实测。

## 1. 核心规格

| 项 | 值 | 来源 |
| --- | --- | --- |
| 主控 | ESP32-P4NRW32，双核 HP RISC-V @400 MHz + 单核 LP @40 MHz | [V] 官方 README + docs.waveshare.net |
| 内存 | 封装内 32 MB PSRAM | [V] |
| Flash | 板载 32 MB NOR（`CONFIG_ESPTOOLPY_FLASHSIZE_32MB`） | [V] |
| 无线 | ESP32-C6-MINI-1U-H8，SDIO 接 P4，Wi-Fi 6 + BT5 LE。**P4 自身无射频** | [V] |
| 摄像头 | OV5647 500 万像素，MIPI-CSI 双 lane（15PIN 1.0mm） | [V] 官方 README；实物是否随附 [?] |
| 音频 | ES8311 编解码 + ES7210 回声消除 + 双麦 + 扬声器座（1.25mm 2PIN） | [V] |
| 存储扩展 | SDIO 3.0 MicroSD | [V] |
| USB | Type-C ×2：USB-UART（供电/烧录/调试）、USB 2.0 OTG HS（数据） | [V] |
| 扩展 | 40PIN 排座、JST 1.2mm 电池座、16PIN 0.5mm 板间 FPC | [V] |

## 2. 显示屏（7 英寸）— 关键参数

| 项 | 值 |
| --- | --- |
| 分辨率 | 720 × 1280（竖屏） |
| 驱动 IC | **ILI9881C**（`waveshare/esp_lcd_ili9881c ^2.0.0`） |
| 接口 | MIPI-DSI，**2 lane** |
| Lane 速率 | 1000 Mbps/lane |
| DPI clock | 80 MHz |
| 时序 | hbp 239 / hpw 50 / hfp 33；vbp 20 / vpw 30 / vfp 2 |
| 像素格式 | 默认 RGB565（可切 RGB888，`CONFIG_BSP_LCD_COLOR_FORMAT_RGB888`） |
| 帧缓冲 | 3 张（`CONFIG_BSP_LCD_DPI_BUFFER_NUMS=3`） |
| 背光 | GPIO26（PWM 可调） |
| 复位 | GPIO27 |

以上全部 [V]，来自托管组件 `waveshare/esp32_p4_wifi6_touch_lcd_x` v2.0.3 的
`esp32_p4_wifi6_touch_lcd_x.c` 与 `include/bsp/display.h`。

> 同系列 8 寸 / 10.1 寸是 **JD9365** + 1500 Mbps/lane，与本板不通用，别混。

## 3. 触摸

| 项 | 值 |
| --- | --- |
| 控制器 | GT9271（驱动用 `esp_lcd_touch_gt911 ^1`） |
| 点数 | 十点 |
| I2C 地址 | 先探 `0x5D`，失败再探 `0x14` |
| RST / INT | **GPIO_NUM_NC**（无独立复位与中断，纯轮询） |

[V] 源码 `bsp_touch_new()`。意味着：**触摸不会有中断回调**，必须轮询；
`sdkconfig` 里别指望 INT 触发省 CPU。

## 4. 引脚（BSP 2.0.3 定义，[V]）

| 功能 | GPIO |
| --- | --- |
| I2C SCL / SDA（触摸 + ES8311 共用） | 8 / 7 |
| I2S MCLK / SCLK(BCLK) / LCLK(WS) | 13 / 12 / 10 |
| I2S DOUT / DSIN | 9 / 11 |
| 功放使能（POWER_AMP） | 53 |
| LCD 背光 | 26 |
| LCD 复位 | 27 |
| 触摸 RST / INT | NC / NC |
| SD D0 / D1 / D2 / D3 | 39 / 40 / 41 / 42 |
| SD CMD / CLK | 44 / 43 |

完整 40PIN 扩展口分配见 `upstream/board-repo/schematic/ESP32-P4-WIFI6-Touch-LCD-X-Schematic.pdf`。**[U]** 未逐条抄录。

## 5. 芯片 revision（决定固件能否启动）

| 配置 | 适用 | 关键宏 |
| --- | --- | --- |
| `rev3_x`（**官方默认**） | P4 v3.0 及以上 | `CONFIG_ESP32P4_REV_MIN_300=y`，400 MHz |
| `rev1_3` | P4 v1.x / v1.3 | `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`，360 MHz |

两组二进制**互斥**，bootloader 会拒绝在不匹配芯片上启动 ⇒ 表现是黑屏。
本项目 `sdkconfig.defaults` 走 `rev3_x`。本板已实测确认为 **ESP32-P4 revision v3.2**：**[V]**

```sh
esptool.py --chip esp32p4 -p PORT chip_id
```

## 6. 分区（示例 08 布局，[V]，32 MB Flash）

```
nvs       data  nvs    0x9000   24K
phy_init  data  phy    0xf000    4K
factory   app   factory          8M
storage   data  spiffs           7M
```

## 7. 板级软件栈

| 层 | 组件 |
| --- | --- |
| BSP | `waveshare/esp32_p4_wifi6_touch_lcd_x ^2.0.3`（托管，仓库 `waveshareteam/Waveshare-ESP32-components`） |
| 显示驱动 | `waveshare/esp_lcd_ili9881c ^2.0.0` |
| 触摸驱动 | `esp_lcd_touch_gt911 ^1` |
| 音频 | `esp_codec_dev ~1.5` |
| LVGL 适配 | `espressif/esp_lvgl_adapter ~0.6` + `lvgl/lvgl 9.5.0` |
| 门槛 | `idf >= 5.5`（BSP 强行要求） |

BSP 能力宏：DISPLAY / TOUCH / AUDIO(SPK+MIC) / SDCARD = 1；BUTTONS / IMU = 0。

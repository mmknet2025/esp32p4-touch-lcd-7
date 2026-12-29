# 小智（xiaozhi-esp32）固件：编译 / 刷机 / 验证

本机实测记录。目标板 `ESP32-P4-WIFI6-Touch-LCD-7`（P4 rev v3.2）。

## 1. 为什么需要第二套 IDF

`78/xiaozhi-esp32` 的 README 明确要求 **ESP-IDF v6.0.1+**，推荐 `release/v6.1`，且声明 5.x 不再支持。
本机原有 v5.5.5 供 Waveshare BSP / LVGL 工程使用，因此**并存安装**：

| 用途 | IDF 路径 | 工具链 | 加载脚本 |
| --- | --- | --- | --- |
| Waveshare BSP、LVGL 工程 | `~/esp/esp-idf` (v5.5.6) | `~/.espressif` | `scripts/env.sh` |
| 小智固件（历史验证线） | `~/esp/eim/v6.1.1/esp-idf` (v6.1.1，EIM 托管) | `~/.espressif/tools` | `scripts/env61.sh`（兼容入口） |

**2026-12-04 并轨**：原独立安装的 `~/esp/esp-idf61`（release/v6.1 分支跟踪树）与独享工具链 `~/.espressif61` 已删除（回收约 4.9 GB）。`scripts/env61.sh` 保留为兼容入口，内部改为直接 `source ~/.espressif/tools/activate_idf_v6.1.1.sh`，复用现役 EIM 树。**重编小智固件前需先干净构建**（旧 `build/` 缓存硬绑已删除路径，已一并清理）。

## 2. 板型选择（关键，选错黑屏）

板卡目录：`main/boards/waveshare/esp32-p4-wifi6-touch-lcd/`，`config.json` 里 18 个 build。

| build 名 | 适用芯片 |
| --- | --- |
| `esp32-p4-wifi6-touch-lcd-7` | P4 **rev < 3**（带 `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`） |
| **`esp32-p4x-wifi6-touch-lcd-7`** | P4 **rev ≥ 3**（本板 v3.2 用这个） |

本板实测参数（`config.h` 第 69–75 行）：720×1280、`esp_lcd_ili9881c`、1000 Mbps/lane、RST GPIO27、背光 GPIO26。
音频引脚与 Waveshare BSP 完全一致（MCLK13/WS10/BCLK12/DIN11/DOUT9、PA53、I2C 7/8），ES8311 + ES7210，`CONFIG_USE_DEVICE_AEC=y`。

## 3. 编译

```sh
scripts/legacy/build-xiaozhi.sh     # 自动 source env61.sh、写入板型、set-target、build
```

板型通过追加一份 defaults 注入（不改仓库文件）：

```sh
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.esp32p4;sdkconfig.board" set-target esp32p4
```

`sdkconfig.board` 内容取自 `config.json` 里 `esp32-p4x-wifi6-touch-lcd-7` 的 `sdkconfig_append`（9 项，含 `BOARD_TYPE`、`USE_DEVICE_AEC`、`CAMERA_OV5647`）。

产物：`build/xiaozhi.bin` 3.5 MB + `build/generated_assets.bin` 2.6 MB（烧到 0x800000）。

分区表用仓库自带 `partitions/v2/16m.csv`（16 MB，板子 32 MB 只用前一半，官方布局，不改）。

## 4. 烧录 / 配网 / 绑定

```sh
bash -lc 'source scripts/env61.sh; cd ~/workspace/xiaozhi-esp32 && idf.py -p /dev/ttyACM0 flash'  # Omarchy 属组为 uucp（非旧 Ubuntu dialout）
```

首次开机流程：

1. 板子起热点 **`Xiaozhi-DAB5`**（SSID 后缀随设备变化）
2. 手机/电脑连该热点 → 打开 **http://192.168.4.1** → 选 WiFi 输密码
3. 连上后屏幕显示 **6 位绑定码**
4. 登录 **https://xiaozhi.me** → 控制台设备管理 → 输入该码绑定
5. 绑定完成后状态 `activating -> idle`，进入待命

## 5. 验收日志特征（实测）

```
WiFi connecting to <SSID> → Got IP: 192.168.x.x
Ota: Current version: 2.6.0 / Current is the latest version
MQTT: Connected to endpoint api.tenclass.net:8883
Application: Activation done
StateMachine: State: activating -> idle
EspVideo: Camera init success, captured 179 frames in 5005ms   ← OV5647 正常
```

对话一次（说「你好小智」或按 BOOT 键）：

```
Application: >> <ASR 识别文本>
StateMachine: State: listening -> speaking
Application: << <LLM/TTS 回复>
StateMachine: State: speaking -> listening
MQTT: UDP RTT: ~130 ms
```

## 6. 已知现象

- **ASR 会把「小智」识别成「小长」等近似音**：唤醒词本身识别正常，偏差出现在后续对话文本，属云端识别精度，不是固件问题。
- 屏幕会报 `EmojiCollection: Emoji not found: gear` —— 某条提示用的图标不在本地资源集里，不影响功能。
- 板上 `OV5647` 摄像头默认开启（`config.json` 里 `CONFIG_CAMERA_OV5647=y`），实测初始化成功；若不需要可关掉以省启动时间和内存。

## 7. 回滚到 LVGL 工程

```sh
bash -lc 'source ~/workspace/esp32p4-touch-lcd-7/scripts/env.sh; \
  cd ~/workspace/esp32p4-touch-lcd-7/firmware/lvgl-starter && idf.py -p /dev/ttyACM0 flash'
```

两套固件互不干扰，只是覆盖 flash 里的内容。

## 8. 能力边界（对这块板）

板子只承担**音频前端 + 显示**：麦克风阵列采集、AEC、Opus 编码、屏幕呈现、摄像头。
ASR / LLM / TTS 全部在 `xiaozhi.me` 云端（或你自建的 server）执行。没有联网时只能配网和待命。
想换成本地/自建后端：服务端协议（WebSocket 或 MQTT+UDP）是公开的，固件侧可改 server 地址，不必重写固件。

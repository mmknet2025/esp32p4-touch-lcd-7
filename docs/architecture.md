# ESP32-P4 Tablet OS v0.8.0 架构说明

> **工程定位**：自包含独立固件工程 `firmware/tablet-os/`（`p4-tablet-os`），基于 **ESP-IDF v6.1.1** + **Brookesia 0.8** 服务化架构 + **LVGL 9.6**（VisionOS 纯白液态空间玻璃 UI），彻底与 `upstream/board-repo/` 解耦，支持单仓开发、编译、烧录、截屏验机与 NAS 备份。

---

## 1. 四层系统架构

```
+-------------------------------------------------------------------------+
| 应用与桌面壳层 (LVGL 9.6 · 1280×720横屏 rotation=270)                   |
|  - ui_shell: VisionOS 空间玻璃桌面、右上角时钟/24px日期星期/南京实时天气、  |
|    左侧栏(点桌面空白收回)、顶部控制中心(Wi-Fi/亮度/音量/硬件遥测)、     |
|    右下角紧凑音乐小卡(带 PSRAM 专辑封面同步)、底部小智语音胶囊          |
|  - hermes_terminal_08: 三栏玻璃座舱 (会话/指令/自动) + 流式 SSE/PTT     |
|  - music_player_08: 3-Tab (本地/网络/功能) + QQ 320k 单源 + 硬件 JPEG + 语音避让 |
|  - glass_ime_08: 1040px 共享全拼/英文/数符浮层输入法 + 缺字过滤         |
|  - fb_server: 16KB PSRAM 栈按需帧缓冲 HTTP 截屏服务 (:8080/fb.raw)      |
+-------------------------------------------------------------------------+
| Brookesia 0.8 服务与 Agent 编排层                                       |
|  - service_manager + agent_manager (HalfDuplex / Barge-in / MCP)        |
|  - brookesia_agent_xiaozhi (0.8.2 本地覆盖，锁定 esp_xiaozhi 0.2.0)     |
|  - brookesia_service_audio (0.8.3) + brookesia_mcp_utils (0.8.0)        |
+-------------------------------------------------------------------------+
| HAL 胶水与硬件底座层                                                    |
|  - hal_glue: 包装 CodecPlayer / Playback / Encoder / Decoder /          |
|    StorageKv / StorageFs / Connectivity / SntpClient 8 接口             |
|  - board: display (ILI9881C + GT9271), audio (ES8311+ES7210), wifi, font|
|  - gen_bmgr_codes + waveshare_boards (0.4.1) + esp_board_manager        |
|  - esp-sr (3.0.0) + esp_codec_dev (2.0.0) + lvgl (9.6.1) + esp_h264(1.5.2)|
|  - libgooglepinyin (0x1200000 dict 分区读取进 PSRAM)                    |
+-------------------------------------------------------------------------+
| ESP-IDF v6.1.1 + ESP32-P4 (rev v3.2) + ESP32-C6 (esp_hosted 3.1.0 SDIO) |
+-------------------------------------------------------------------------+
```

---

## 2. 目录结构（整合后）

| 路径 | 角色 | 说明 |
|---|---|---|
| `firmware/tablet-os/` | **现役主固件工程 (`v0.8.0`)** | 独立自包含 CMake 工程，含 `main/`、`components/`、`patches/`、`partitions.csv`、`sdkconfig.defaults` |
| `firmware/lvgl-starter/` | 点屏诊断基线 | 最小 LVGL 9 触摸验证工程（IDF v5.5） |
| `firmware/colorbar/` | 显示层隔离基线 | 纯 `esp_lcd` 色条验证工程（不碰触摸） |
| `scripts/build.sh` | **主编译脚本** | 激活 IDF v6.1.1 → 自动 `patch-deps.sh` → 编译 `p4-tablet-os.bin` → 正则与 `.env` 密钥 0 命中扫描 |
| `scripts/flash.sh` | **主烧录脚本** | 2,000,000 bps 仅刷 `0x200000` app 槽（保留 NVS / SPIFFS / 词典分区） |
| `scripts/monitor.sh` | **无复位串口监控** | `2,000,000` bps (`dtr=False, rts=False`) 实时日志采集 |
| `scripts/capture-screen.py` | **实机帧缓冲抓图** | 请求 `:8080/fb.raw` 转正横屏 `1280×720` PNG + 右上角 2× 放大图 |
| `scripts/gen-visionos-assets.py` | UI 资产生成器 | 生成 `wp_snowlake_v12.rgb565`、`visionos_icons.c`、`font_clock_thin_84.c` |
| `scripts/backup-to-nas.sh` | 离机冷备脚本 | 备份三仓 git bundle + 最新 3 档固件归档至绿联 NAS |
| `docs/visionos-glass-current.html` | UI 交互参考原型 | 与实机对齐的 VisionOS 空间玻璃离线原型 |
| `upstream/board-repo/` | 只读上游参考（git 忽略） | 保留 Waveshare 原厂示例、`v0.6-stable-baseline` 与 `v0.8.0-smoke-final` |

---

## 3. 32 MB Flash 分区布局 (`firmware/tablet-os/partitions.csv`)

| 分区 | 类型 | 偏移 | 大小 | 用途与红线 |
|---|---|---|---|---|
| `nvsfactory` | data/nvs | `0xa000` | 200 KB | 出厂 NVS |
| `nvs` | data/nvs | `0x3c000` | 840 KB | Wi-Fi 凭据、Hermes 运行配置、音量/亮度设置 |
| `otadata` | data/ota | `0xee000` | 8 KB | OTA 数据槽 |
| `phy_init` | data/phy | `0x110000` | 4 KB | PHY 初始化数据 |
| `model` | data/spiffs | `0x111000` | ~956 KB | ESP-SR 唤醒词/VAD 模型（**必须 `< 16 MiB`**） |
| `factory` | app/factory | `0x200000` | **10 MB** | 主固件 `p4-tablet-os.bin` |
| `storage` | data/spiffs | `0xc00000` | 6 MB | 共享 30px 字体 `font.bin`、本地音频资源 |
| `dict` | data/`0x82` | `0x1200000` | 2 MB | 拼音词典 `dict_pinyin.dat`（**禁 mmap，须 `esp_partition_read` 读入 PSRAM**） |

---

## 4. 核心硬件与架构红线

1. **内部 DMA 内存红线**：`BOARD_DISPLAY_LVGL_BUFFER_HEIGHT=20`（在 `firmware/tablet-os/CMakeLists.txt` 钉死），确保 `esp-aes` TLS 描述符与 Wi-Fi/I2S 稳态余量充足（实测稳态 `internal DMA free >= 70 KB, largest >= 60 KB`；最低红线 `free >= 60 KB / largest >= 32 KB`）。
2. **PSRAM 栈与 Flash 隔离**：LVGL 与 `fb_server` 任务均使用 PSRAM 栈，严禁在 LVGL 回调或 PSRAM 栈任务中直接读写 Flash / NVS。
3. **密钥零进包**：`API_SERVER_KEY` / `DASHSCOPE_API_KEY` 仅存主机 `~/.hermes/.env`，由 `build.sh` 编译后自动执行 3 类正则模式 + `~/.hermes/.env` 真实密钥值扫描，确保 0 命中。
4. **5 处上游补丁自动化**：由 `scripts/patch-deps.sh` 在每次 `build.sh` 前幂等应用（`0001` `agent_manager` 采样率重配 v3 含 `is_decoder_started()` 与范围守卫、`0004` `esp-audio-player` `PAUSE→STOP→IDLE`、触摸 I2C `50ms` 超时、I2S TX DMA 描述符 `6→12`，以及 IDF v6.1.1 `ppa_srm.c` 12×128-bit FIFO 边界 `<` → `<=` 修复 `espressif/esp-idf#19462`）。

---

## 5. 官方参考源与上游对照

| 架构层级 | 权威在线参考源 | 本机对照 / 镜像路径 |
|---|---|---|
| 硬件与板级 BSP | [Waveshare LCD-X Wiki](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-X/) · [waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X) | `upstream/board-repo/`（只读镜像） |
| Brookesia 0.8 & 小智 | [ESP-Brookesia Docs](https://docs.espressif.com/projects/esp-brookesia) · [espressif/esp-brookesia](https://github.com/espressif/esp-brookesia) · [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) | `~/workspace/xiaozhi-esp32` |
| 托管组件版本源 | [ESP Component Registry](https://components.espressif.com/)（`brookesia_*` / `esp_xiaozhi` / `esp_hosted` / `waveshare_boards`） | `firmware/tablet-os/dependencies.lock` |
| LVGL 9.6 UI 层 | [LVGL 9.6 Docs](https://docs.lvgl.io/9.6/) | `docs/visionos-glass-current.html` |
| 工具链与排障检索 | 乐鑫 MCP 三件套（`espressif-docs` / `espressif-engineering` / `esp-idf-tools`）+ `deepwiki` / `context7` | `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/ai-tooling.md` |

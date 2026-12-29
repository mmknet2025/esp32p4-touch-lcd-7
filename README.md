# ESP32-P4-WIFI6-Touch-LCD-7 · Tablet OS (`v0.8.0`)

基于 **Waveshare ESP32-P4-WIFI6-Touch-LCD-7**（7 英寸 `720×1280` `ILI9881C` + `GT9271` + `ES8311/ES7210` + `ESP32-C6` SDIO Wi-Fi 6）的独立自研平板固件仓库。

当前正式版 **`p4-tablet-os v0.8.0`** 已完成 **ESP-IDF v6.1.1 + Brookesia 0.8 服务化 + VisionOS 纯白空间玻璃 UI** 的全量落地，并抽离至 `firmware/tablet-os/` 独立自治构建，不再依赖 `upstream/board-repo/` 进行日常开发。

---

## 核心特性（`v0.8.0`）

- **服务化底座（Brookesia 0.8 + XiaoZhi 0.2.0）**：统一由 `ServiceManager` 与 `AgentManager` 编排音频焦点、WakeNet 语音打断（barge-in）、MCP 工具分发与 SNTP 校时。
- **VisionOS 空间玻璃桌面（`ui_shell`）**：`1280×720` 横屏、雪湖壁纸、右上角时钟 + 24px 统一字高日期星期 + 26px 温度、左侧垂直玻璃应用栏（支持点击桌面空白立即收回）、顶部统一控制中心（Wi-Fi 切换 / 亮度音量能量柱 / 硬件遥测翻转）、底部系统级语音胶囊、右下角紧凑音乐小卡（带 PSRAM 专辑封面同步）。
- **双生产 App**：
  - `hermes_terminal_08`：三栏玻璃座舱（会话 / 2×3 指令卡 / 自动任务）+ 流式语音 PTT。
  - `music_player_08`：3-Tab（本地 / 网络 / 功能）+ NAS QQ 320k 单源 + 硬件 JPEG 封面硬解 + 4 个 `self.music.*` MCP 工具 + 语音避让。
- **共享组件与开发工具链**：`glass_ime_08`（1040px 浮层全拼/英文/数符输入法，含缺字过滤）+ `fb_server`（`:8080/fb.raw` 局域网按需帧缓冲截屏）。

---

## 目录结构

| 路径 | 说明 |
|---|---|
| `firmware/tablet-os/` | **现役正式版主工程 (`p4-tablet-os v0.8.0`, IDF v6.1.1)** |
| `firmware/lvgl-starter/` | 点屏与触摸诊断基线工程 |
| `firmware/colorbar/` | 纯 `esp_lcd` 色条隔离工程 |
| `scripts/` | 现役 v0.8.0 构建、烧录、补丁、无复位串口监控、截屏、资产生成与 NAS 备份脚本（内聚 `unset PYTHONPATH`） |
| `scripts/legacy/` | 历史 0.6 / smoke / 诊断工程归档脚本（`build-cockpit.sh`、`build-starter.sh`、`build-xiaozhi.sh` 等） |
| `docs/` | `architecture.md`、`visionos-glass-current.html` 及硬件/调试参考文档（`2026-12-04-*.md` 为历史冻结排障快照） |
| `upstream/board-repo/` | 只读上游镜像（git 忽略，保留出厂及 0.6 基线参照） |
| `upstream-pin.txt` | 上游树的仓库地址与 commit pin（clone 指引，供 0.6 对照线复现） |

---

## 快速开发闭环

> 注意：全量/重编译请使用 `systemd-run --user --collect --wait --property=MemoryMax=infinity`，避免默认 cgroup 4 GiB 内存限制触发 OOM。

```bash
# 1. 编译 v0.8.0 正式版固件（自动清 PYTHONPATH、激活 IDF v6.1.1、校验补丁、扫描密钥）
systemd-run --user --collect --wait --property=MemoryMax=infinity --property=UnsetEnvironment=PYTHONPATH \
  bash scripts/build.sh

# 2. 烧录 0x200000 app 槽（保留 NVS / Wi-Fi / 词典分区）
env -u PYTHONPATH bash scripts/flash.sh /dev/ttyACM0

# 3. 启动 2,000,000 bps 无复位串口监控
env -u PYTHONPATH bash scripts/monitor.sh /dev/ttyACM0

# 4. 局域网拉取实机帧缓冲画面（1280×720 PNG）
python3 scripts/capture-screen.py

# 5. 备份三仓 git bundle 与归档固件到绿联 NAS
bash scripts/backup-to-nas.sh
```

完整架构与分区细节见 [`docs/architecture.md`](docs/architecture.md)，智能体开发红线见 [`AGENTS.md`](AGENTS.md)。

---

## 参考源与配套档案

- **Waveshare 板卡 Wiki 与官方仓**：<https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-X/> · <https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X>（本地只读镜像 `upstream/board-repo/`）
- **ESP-Brookesia 0.8 官方文档与仓**：<https://docs.espressif.com/projects/esp-brookesia> · <https://github.com/espressif/esp-brookesia>
- **ESP Component Registry & 小智参考仓**：<https://components.espressif.com/> · <https://github.com/78/xiaozhi-esp32>
- **LVGL 9.6 文档**：<https://docs.lvgl.io/9.6/>
- **乐鑫官方 MCP 套件**：`espressif-docs`、`espressif-engineering`、`esp-idf-tools`（`idf.py mcp-server`）
- **本机知识库归档**：`~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/`

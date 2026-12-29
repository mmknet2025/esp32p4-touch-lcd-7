# AGENTS.md · ESP32-P4 平板开发库入口（`v0.8.0` 独立版）

> 面向所有接入本仓库的智能体与开发者。当前正式版固件已收敛至本仓 **`firmware/tablet-os/`**（`p4-tablet-os v0.8.0`，ESP-IDF v6.1.1 + Brookesia 0.8 + VisionOS Glass UI）。
> 知识库配套档案：`~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/manifest.md`、`~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/DEV-GUIDE.md`。

---

## 1. 真实代码仓与源码地图

- **主固件仓（`~/workspace/esp32p4-touch-lcd-7`, `master`, tag `v0.8.0`）**：
  - **正式版工程**：`firmware/tablet-os/`（完全自包含，不再依赖 `upstream/board-repo`）：
    - `main/`：`main.cpp`、`ui_shell.cpp/.hpp`、`fb_server.cpp/.hpp`、`assets/`
    - `components/hermes_terminal_08/`：`hermes_terminal.cpp`、`glass_ime_08.cpp/.hpp`、`google_pinyin_engine.cpp/.h`、`assets/`
    - `components/music_player_08/`：`music_player_08.cpp/.hpp`、`music_backend_08.cpp/.hpp`
    - `components/hal_glue/`：Brookesia 0.8 HAL 8 接口胶水与 `XiaozhiAudioProcessor`
    - `components/espressif__brookesia_agent_xiaozhi/`：本地覆盖（锁定 `esp_xiaozhi 0.2.0`）
    - `components/board/`、`components/libgooglepinyin/`、`components/gen_bmgr_codes/`、`components/Camera/`
  - **脚本与工具**：`scripts/build.sh`、`flash.sh`、`monitor.sh`、`patch-deps.sh`、`capture-screen.py`、`gen-visionos-assets.py`、`backup-to-nas.sh`
  - **文档与原型**：`docs/architecture.md`、`docs/visionos-glass-current.html`
  - **诊断工程**：`firmware/lvgl-starter/`、`firmware/colorbar/`
- **主机桥接仓（`~/workspace/hermes-voice-bridge`, `main`）**：`:8643` systemd user socket 激活服务（`bridge.py` + `cards.json` + `music_service.py`）。
- **上游只读参考仓（`upstream/board-repo/`, git 忽略）**：保留原厂示例、`v0.6-stable-baseline`（`44ed757`）及 `v0.8.0-smoke-final`（`e5c0590`），日常开发勿改此目录。

---

## 2. 标准开发与运维命令

```bash
# 注：在 Hermes shell 下跑 IDF/烧录/监控命令须前置 env -u PYTHONPATH（防止 Hermes venv 污染 IDF 约束）
# 1. 编译 v0.8.0 固件（必须走 systemd-run 解除 4 GiB 内存上限）
systemd-run --user --collect --wait --property=MemoryMax=infinity --property=UnsetEnvironment=PYTHONPATH \
  bash ~/workspace/esp32p4-touch-lcd-7/scripts/build.sh

# 2. 烧录 0x200000 app 槽（先停掉占用 /dev/ttyACM0 的串口监控）
env -u PYTHONPATH bash ~/workspace/esp32p4-touch-lcd-7/scripts/flash.sh /dev/ttyACM0

# 3. 无复位 2,000,000 bps 串口监控
env -u PYTHONPATH bash ~/workspace/esp32p4-touch-lcd-7/scripts/monitor.sh /dev/ttyACM0

# 4. 局域网拉取实机屏幕画面 (1280×720 PNG)
python3 ~/workspace/esp32p4-touch-lcd-7/scripts/capture-screen.py

# 5. 提交后一键备份三仓 git bundle + 归档固件到绿联 NAS
bash ~/workspace/esp32p4-touch-lcd-7/scripts/backup-to-nas.sh
```

---

## 3. 核心开发纪律与硬件红线

1. **先对齐再动手 & 两轮熔断**：涉及架构、状态机或跨模块改动前先只读查证；同一 Bug 两轮未定位根因立即停手输出「卡壳简报」交用户外审。
2. **工具链与补丁**：`firmware/tablet-os/` 绑定 **ESP-IDF v6.1.1**（`$HOME/.espressif/tools/activate_idf_v6.1.1.sh`）；在 Hermes shell 中调用 `idf.py` / `scripts/{build,flash,monitor}.sh` 必前置 `env -u PYTHONPATH`（现役脚本内亦已自净 `unset PYTHONPATH`），避免 Hermes venv 的 `cryptography`/`click` 覆盖 IDF 6.1 约束；`managed_components` 禁止直接提交进 git，**5 处必需补丁**由 `scripts/patch-deps.sh` 幂等托管 —— 其中 2 处是 `firmware/tablet-os/patches/` 下的 `.patch`（`0001` agent_manager 采样率重配 v3 含 `is_decoder_started()` 与 `8000..48000` 采样率范围守卫、`0004` audio-player PAUSE→STOP→IDLE），2 处是脚本内联替换（`dev_lcd_touch_sub_i2c.c` I2C 50 ms、`periph_i2s.c` TX DMA 描述符 6→12），另 1 处为 IDF v6.1.1 `$IDF_PATH/components/esp_driver_ppa/src/ppa_srm.c` 12×128-bit FIFO 边界 `<` → `<=` 修复（`espressif/esp-idf#19462`）。
3. **禁止密钥进 `.bin`**：`API_SERVER_KEY` / `DASHSCOPE_API_KEY` 只留主机 `~/.hermes/.env`，编译后必须通过 `Secret scan: 0 hits (OK)`。
4. **分区与 Quad Flash 16 MB 门禁**：严禁改动 `partitions.csv` 或擦写 `nvs`/`storage`/`dict`；超过 16 MB 的 `dict` 分区（`0x1200000`）必须用 `esp_partition_read` 读入 PSRAM，禁止 `esp_partition_mmap`。
5. **LVGL 9.6 线程安全与 PSRAM 栈**：后台服务回调禁止直调 `lv_*`（走状态快照 + `lv_timer` 或严格持 `board_display_lock`）；PSRAM 栈任务（含 LVGL 与 `fb_server`）严禁执行 Flash/NVS 读写操作。
6. **内部 DMA 内存红线**：`firmware/tablet-os/CMakeLists.txt` 钉死 `BOARD_DISPLAY_LVGL_BUFFER_HEIGHT=20`；每次验收必查串口 `heartbeat: internal DMA`，确保稳态 `free >= 60 KB`、`largest >= 32 KB`。
7. **汇报格式与归档门禁**：汇报严格走「**结论 → 实测数据/代码证据 → 下一步待确认项**」；重要里程碑先本地提交代码仓、归档 `.bin` + `SHA256SUMS` 至 `~/workspace/firmware-archive/`、同步 `~/Gulong_Vault` 并用系统 `/usr/bin/python3` 过 `vault-full-audit` + `vault-audit-close commit` 本地提交（或跑 `vault_audit_v2.py --live` 与 `vault-link-audit --all --strict`），最后跑 `scripts/backup-to-nas.sh`（未经明确指令不 `git push`）。

---

## 4. 资料参考源与官方检索入口（动手前先查，禁盲猜）

1. **乐鑫官方 MCP 与在线检索工具（排错 / 查 API 首选）**：
   - `espressif-docs` MCP（`search_espressif_sources`）：ESP32-P4 Datasheet / TRM / ESP-IDF 编程指南 / 硬件设计指南。
   - `espressif-engineering` MCP（`ts_skill_list` → `ts_skill_get`）：官方技术支持排障 SOP。
   - `esp-idf-tools` MCP（`idf.py mcp-server`，已与现役 IDF v6.1.1 对齐，可传 `project_dir` 操作 `firmware/tablet-os/`）。
   - `deepwiki` / `context7` MCP：检索开源仓源码与 LVGL 9.6 API 文档。
2. **ESP-Brookesia 0.8 & 小智权威源**：
   - 官方文档：<https://docs.espressif.com/projects/esp-brookesia>（`service/agent/xiaozhi.html`、`service/audio`、`utils/mcp_utils`、`system/super/architecture.html`）
   - 官方仓与编排范本：<https://github.com/espressif/esp-brookesia>（`examples/agent/chatbot/main/` 为唤醒与服务编排权威参照）
   - 组件注册表：<https://components.espressif.com/>（`espressif/brookesia_service_audio`、`espressif/brookesia_agent_xiaozhi`、`espressif/esp_xiaozhi`、`espressif/esp_hosted`、`waveshare/waveshare_boards`、`78/xiaozhi-fonts`）
   - 官方小智固件对照：<https://github.com/78/xiaozhi-esp32>（本机对照仓 `~/workspace/xiaozhi-esp32`）
3. **Waveshare 7 寸硬件与板级参考源**：
   - 产品 Wiki 与原理图：<https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-X/>
   - 官方板仓：<https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-X>（本机只读镜像 `upstream/board-repo/`）
4. **LVGL 9.6 文档**：
   - <https://docs.lvgl.io/9.6/>
5. **本机 `~/Gulong_Vault` 全套项目档案**（Vault 2.2 已统一归并至 `40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/`）：
   - `40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/`：`DEV-GUIDE.md`、`manifest.md`、`firmware-components.md`、`ai-tooling.md`、`hermes-terminal-app.md`、`music-player-app.md`（现役为 3-Tab 本地/网络/功能，无电台，4 个 `self.music.*` MCP 工具）、`voice-stream-design.md`、`architecture-decisions-and-plan.md`、`visionos-glass-ui-spec.md`

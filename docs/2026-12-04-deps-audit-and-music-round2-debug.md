# 2026-12-04 · 平板固件依赖审计 + A 批升级（已验收）与音乐第二轮无声（未解决，已熔断停手）

- **工程**：`~/workspace/esp32p4-touch-lcd-7/firmware/tablet-os`（`p4-tablet-os` v0.8.0，ESP-IDF v6.1.1，ESP32-P4 rev v3.2）
- **仓库 HEAD**：`8236858`（本地提交，**未 push**）
- **会话时间**：2026-12-04 19:43 – 21:31 CST
- **设备**：`/dev/ttyACM0` @ 2000000 bps，IP `192.168.5.49`，MAC `90:64:9b:d4:da:b4`
- **本文性质**：成果 + 未解决问题的完整导出，供外审。**Part 2 的故障尚未修复**，板上当前跑的是诊断版。

---

## 摘要（结论先出）

| 部分 | 结论 |
|---|---|
| **Part 1 依赖审计 + A 批升级** | ✅ **完成并真机验收通过**。62 个 registry 组件全查通，8 个有新版，逐项查证后升了 3 项（约束已放行的全部）；三层验收 + 内部 DMA 红线全过；已本地提交 + 归档 |
| **Part 2 音乐第二轮无声** | ❌ **未解决，3 轮修改后按两轮熔断纪律停手**。截断问题已修好，但「第二轮点歌无声」仍在。根因已高度确证（服务 Paused 态 + 本地捷径缺前置 Stop），**修法未执行，等外审/放行** |
| **当前板上固件** | 诊断版 sha256 `5898ce56…`，**音乐无声**，服务侧 DEBUG 日志仍开着 |
| **可用回滚件** | `…-deps-A/p4-tablet-os.bin` sha256 `2b81338f…`（已上板验收通过） |

---

# Part 1 · 依赖审计与 A 批升级（已完成）

## 1.1 审计口径

- 工具：`~/.hermes/skills/hardware/esp-idf-board-bringup/scripts/esp-component-update-audit.py`
- 范围：**只审生产主线 `firmware/tablet-os`**（用户明确「只需要关注生产主线」）。其余 4 个带 lock 的工程（0.6 对照线 / 0.8 冒烟 / lvgl-starter / colorbar）曾补审一轮，结论不纳入生产待办。
- 判据顺序：工程 manifest 注释 → `dependencies.lock` 反查谁钉谁 → **候选新版自身的依赖 spec** → 才谈版本差。
- 「registry 有新版」≠「可升」；「可升」≠「有收益」。收益判据落到 **map 符号 + 调用方 + sdkconfig 功能宏**。

## 1.2 审计结果（62 个 registry 组件，lock 63 条含 idf，查询失败 0）

8 个有新版，逐项判定：

| 组件 | 当前 → 最新 | 判定 | 证据 |
|---|---|---|---|
| `78/xiaozhi-fonts` | 1.6.0 → 2.0.0 | ❌ 硬冲突 | 2.0.0 自身钉 `lvgl ~9.5.0` + `idf>=5.5.2`；本工程 `lvgl 9.6.0~1` |
| `waveshare/waveshare_boards` | 0.3.7 → 0.3.9 | ⚪ 零收益 → **已升** | 下载两版 zip 对比：只新增 10.1 寸 P4 DB 板 + S3 LR1121 墨水屏；本工程板 `esp32_p4_wifi6_touch_lcd_x` 的 11 个文件聚合 sha256 两版一致 `6254c849…` |
| `espressif/usb_host_uac` | 1.5.0 → 1.5.1 | ⚪ 零收益 → **已升** | `# CONFIG_CODEC_UAC_SUPPORT is not set`；map 中 `uac_host_*` **零符号** |
| `espressif/esp_h264` | 1.4.1 → 1.5.1 | 🔒→✅ 官方解钉 → **已升** | 见 1.4 |
| `espressif/esp-dl` | 3.3.13 → 3.3.16 | 🔒 被钉 | `esp-sr 2.6.2`（已最新）**精确钉** `3.3.13`；**master 也一样**，无条件开关 |
| `espressif/esp_h264`（原判定） | 1.4.1 → 1.5.1 | 🔒 被钉 | `esp_video 2.6.0` 钉 `1.4.*`，但带 `matches` 条件 → 可解 |
| `espressif/cmake_utilities` | 0.5.3 → 1.4.1 | 🔒 被钉 | 10 个组件钉 `0.*`，`usb_host_uac` 钉更死的 `0.5.*`（1.5.1 仍未放宽） |
| `espressif/esp_service` | 0.5.3 → 1.0.0-beta2 | 🔒 且只有 beta | `esp_wifi_service` 钉 `^0.5` |
| `espressif/adf_event_hub` | 0.5.0~1 → 1.0.0-beta1 | 🔒 且只有 beta | `esp_service`/`esp_wifi_service` 钉 `^0.5` |

**已最新的关键件**：IDF `6.1.1`、`lvgl 9.6.0~1`、`esp_lvgl_adapter 0.8.0`、`esp_board_manager 0.7.6`、`esp-sr 2.6.2`、`esp_lcd_touch_gt911 1.2.2`、`esp_xiaozhi 0.2.0`、Brookesia 全家（`service_audio 0.8.3` / `lib_utils 0.8.5` / `hal_interface 0.8.4` / `service_helper 0.8.7` / `agent_manager 0.8.2` / `service_manager 0.8.3` / `service_sntp 0.8.3` / `service_storage 0.8.4` / `mcp_utils 0.8.0`）。

**本地覆盖件**：`components/espressif__brookesia_agent_xiaozhi` = 上游最新 0.8.2，但上游（含 master）仍钉 `esp_xiaozhi: "0.1.*"`，我们放宽到 `>=0.2.0` 的覆盖**仍必需，撤不掉**。

## 1.3 上游/网上交叉查证（按平台分别实测，非搜索摘要）

| 查证项 | 方法 | 结果 |
|---|---|---|
| IDF 6.1 线是否有更新 | `gh api repos/espressif/esp-idf/tags` + `compare/v6.1.1...release/v6.1` | 无 `v6.1.2`；**release 分支领先 753 个提交**，含 11-24～11-28 的 P4 专项修复：`fix(psram): suspend external cache during CPU freq switch on esp32p4`、`fix(esp32p4): force RTC clock functions into IRAM`、`fix(esp32p4): lower MSPI speed during boot CPU freq switch`、`ci: catch P4 hang when RTC clock functions live in flash`、`fix(esp_psram): restore deterministic MR4 on halfsleep resume`，另有 `fix/supp_security_issues_v6.1` |
| IDF 6.2 | tags/branches | `v6.2-beta1` + `release/v6.2` 已存在，**beta 不算可升**；组件约束 `idf >=6.0,<=6.2` 会放行它，别被「约束允许」骗 |
| LVGL | `gh api repos/lvgl/lvgl/releases` | 最新 `v9.6.0`（2026-09-16），无 9.7 ⇒ 我们的 `9.6.0~1` 已是最新 |
| Brookesia 组件是否落后 | `gh api …/git/trees/master?recursive=1` + 逐个读 `idf_component.yml` | 我们用的 10 个组件版本与 master **逐一相同** |
| Brookesia 是否有 stable 分支 | `gh api repos/espressif/esp-brookesia/branches` | 只有 `release/v0.6`、`release/v0.7`、master ⇒ **0.8 是开发线，无 stable 分支**（风险认知，非待办） |
| 真实上游仓名 | registry `versions[].repository` | `esp_video`→`espressif/esp-video-components`；`esp_service`→`espressif/esp-adf`；`cmake_utilities`/`esp_lvgl_adapter`→`espressif/esp-iot-solution`；`xiaozhi-fonts`→`78/noto-fonts`（**GitHub API 404，仓不存在/私有 ⇒ unknown**） |
| `esp_lvgl_adapter 0.8.0` 改动面 | esp-iot-solution CHANGELOG | v0.8.0 含「Fix rotated PARTIAL and dummy-draw buffers」「bound framebuffer repair」，与本机踩的旋转后 partial buffer 挤干内部 DMA 同源 |

**待盯**：IDF `v6.1.2` 一旦发布，那批 P4 挂起/PSRAM 修复值得升（本次未建 cron）。

## 1.4 A 批升级：三项（用户批准「a都做了」）

| 组件 | 怎么升 |
|---|---|
| `usb_host_uac` 1.5.0→1.5.1 | `esp_codec_dev` 钉 `^1.5.0` 已放行；显式钉住防 lock 回退 |
| `waveshare_boards` 0.3.7→0.3.9 | `main/idf_component.yml:3` 改版本号 |
| `esp_h264` 1.4.1→1.5.1 | **官方解钉开关** `CONFIG_ESP_VIDEO_USE_CUSTOMIZED_ESP_H264_VERSION=y`（Kconfig 第 492 行，default n，help 明写「启用后忽略 esp_video 里的版本，改用 main 的 manifest」）+ main 加 `espressif/esp_h264: "1.5.1"` |

`esp_h264` 1.5.1 的修复内容（changelog 原文摘要）：P4 不再在 `h264bsdExtractNalUnit` store-fault；DMA AXI burst 在飞时复位会挂总线；1.5.0 修「RTC RAM/SPM 是 internal 但不可 DMA ⇒ 每个 P 帧静默损坏到下个 IDR」。

**收益复核（map 符号级，比 Kconfig 更硬）**：
- `uac_host_*` → 零符号，确定未链入。
- `libtinyh264.a` **仍部分链入**（`h264bsd_cavlc`/`intra_prediction`/`reconstruct`/`stream`/`transform` 在 map），但 1.5.1 点名的 **`h264bsdExtractNalUnit` 不在 map**，且本工程与其它 managed 组件均无 h264 解码调用方。
- ⇒ 三项均属**仓库整洁 / 为将来预置**，运行时收益未证实。

## 1.5 构建坑：`$CONFIG{}` 读 stale cmake 配置导致死锁（已解，重要）

翻开 Kconfig 开关后首次构建 **`Version solving failed`**，`esp_video` 的 `1.4.*` 约束照旧生效。根因**不是**开关无效：

```
sdkconfig:5696                     CONFIG_ESP_VIDEO_USE_CUSTOMIZED_ESP_H264_VERSION=y
build/config/sdkconfig.cmake:2429  set(CONFIG_ESP_VIDEO_USE_CUSTOMIZED_ESP_H264_VERSION "")
```

组件管理器求值 `$CONFIG{X}` 用的是**上一次生成的 `build/config/sdkconfig.cmake`**，不是当前 `sdkconfig`；求解失败又让 kconfgen 没机会刷新它 ⇒ **鸡生蛋死锁，重跑多少遍都一样**。

**解法（两遍 reconfigure）**：① 临时摘除 main manifest 里的 `esp_h264` 声明 → `idf.py reconfigure`（无冲突，kconfgen 正常跑，cmake 配置变 `"y"`）→ ② 装回声明再全量 `build.sh`。全新检出（无 `build/`）不受影响。

## 1.6 编译 / 烧录 / 三层验收（全部实测）

| 项 | 实测 |
|---|---|
| 编译 | `scripts/build.sh`（systemd-run `MemoryMax=infinity`，`env -u PYTHONPATH`）成功；3 处 managed 补丁幂等 `OK (already patched)`（gt911 I2C timeout=50ms / periph_i2s dma_desc_num=12 / agent_manager base.hpp） |
| 密钥扫描 | `Secret scan: 0 hits (OK)` |
| 分区门禁 | app `0x8905c0` / 最小 app 分区 `0xa00000`，`0x16fa40 bytes (14%) free`；bootloader 25% free；**`partitions.csv` 未动** |
| 版本回读 | lock 与 `managed_components/*/idf_component.yml` 双向确认三项均落地；`esp_h264` 的 `sw/libs/esp32p4/libtinyh264.a` 哈希 1.4.1=`53087c74…` → 1.5.1=`7bd11a44…`（下载旧版 zip 对比），证明新预编译库真落地 |
| 烧录 | esptool v5.7.0 走 **差量烧录**（`--diff-with`），`Changed data sectors found, fast reflashing...`，只重写 2 个扇区（`0x200000` app 描述符 + `0xa90000` 尾部 SHA）；`Hash of data verified` |
| **读回校验** | `read-flash 0x200000 0x8905c0` → 8,979,904 字节，`cmp` **逐字节一致**，sha256 `2b81338f…` |
| ① 屏幕渲染 | `capture-screen.py` 实拍 1280×720，壁纸 + 右上角时钟 widget 正常，无黑屏/花屏/撕裂/错误弹窗；与 `20261202-visionos` 基线布局一致，**左缘白色竖线基线也有 ⇒ 非本次回归** |
| ② 网络存在性 | ping `192.168.5.49` 2/2 通、0% 丢包；`ip neigh` → `lladdr 90:64:9b:d4:da:b4 REACHABLE`（静态租约保持） |
| ③ 串口日志 | `App version: v0.8.0-2-g8236858`、`Compile time: Dec 4 2026 20:14:36`、`ESP-IDF v6.1.1`；WiFi 连 `Gulong`（8000 ms）、C6 ESP-Hosted 3.1.0、`XiaoZhi: connected`、5 个 `self.music.*` MCP 工具注册成功、AFE `AEC→SE(BSS)→VAD→WakeNet(wn9s_nihaoxiaozhi)` 已武装 |
| **内部 DMA 红线** | 130 s 抓取，**36.7 s 起连续 7 个采样零漂移**：`free=73839`（72.1 KB ≥ 60 KB ✅）、`largest=65536`（64 KB ≥ 32 KB ✅） |
| 崩溃扫描 | panic / abort / assert / Backtrace **0 命中**；唯一 E 行 `lcd_panel: swap_xy is not supported by this panel`（板级文件哈希两版一致 + `esp_lcd_ili9881c` 未变 ⇒ 升级前既有） |
| 改动面 | lock 前后 diff **恰好 3 项变化 / 63 组件** |

**未做**：语音唤醒→对话实测、屏上触控实测（需用户本人在设备前闭环）。

## 1.7 归档纠正：归档必须在烧录之后做

原先归档的 `13d09d9a…` **不是实烧件**。因为归档后才 `git commit`，`app-flash` 依赖 `app` 会重跑 ninja，把新 `git describe`（`v0.8.0-2-g8236858`）嵌进 app 描述符。

`cmp -l` 显示差异**仅 82 字节，全落在描述符区（0x37–0xcf）与尾部 SHA（0x89059f–0x8905bf）** ⇒ **纯元数据、零代码变化**（也印证三项升级无链接产物差异）。已把实烧那份 + 读回件重新归档并重算 `SHA256SUMS`。

**正确顺序**：改声明 → build → **flash → read-flash 校验** → 用读回一致的产物归档 → commit（或 commit 后重烧再归档）。

---

# Part 2 · 音乐第二轮无声（未解决，已熔断停手）

## 2.1 症状演进

| 轮次 | 用户报的症状 |
|---|---|
| 初始 | 第一轮小智交互、下载、播放都正常；第二轮可交互、可下载，但**播放不正常** |
| 补充 | 「彩虹」已在 TF 卡，说「播放彩虹」→ 执行了搜索、**没下载**、也没播放 |
| 诊断版第 1 次复现 | 第一轮播放彩虹成功但**起播瞬间有电音**；第二轮小智唤醒了、回应了，但**很快被截断** |
| fixB 后 | 第一轮播放后**小智好像一直在监听**；第二轮只回复「在呢」就截断 |
| fix4 后 | 截断已修（对话完整），但**第二轮播放歌曲失败** |
| fix5 后 | **第二轮还是没能播放出声音** ← 当前状态 |

## 2.2 三轮修改逐轮记录

### 第 1 轮（fixB）：Sleep 判据加 per-turn 门控

- **假设**：`main.cpp:318`（改动前行号；现 `:335`）把「音乐在播」当「本轮结束」，问候语后的第一个 TTS 句间停顿就触发 Sleep。
- **改动**（`main.cpp`，+19 −2）：新增 `g_agent_spoke_this_turn` / `g_user_spoke_after_agent`；Awake 清零；`IsSpeaking=true` 与 `AgentSpeakingTextGot` 置前者；`UserSpeakingTextGot` **仅当小智本轮已开口**才置后者；Sleep 判据改为 `(g_local_playing && g_user_spoke_after_agent) || has_pending_voice_action()`。
- **实施前查证的必要修正**：`UserSpeakingTextGot` 对**唤醒词转写本身**也发射（`agent_xiaozhi.cpp:1016` → `base.cpp:262`），且早于问候语（`161285` vs `162132`）⇒ 原方案「任何用户文本就置位」会失效，故收紧为「小智先开口之后用户再说的话」。
- **结果**：门控本身生效，但**被恒真旁路绕过**。铁证：`119992 TTS finished (local_playing=0 user_spoke_after_agent=0): returning agent to Slept` —— 两标志皆 0 仍 Sleep ⇒ 走的是 `|| has_pending_voice_action()`。
- **bin**：`c56ec77d…`（8,986,192 字节）

### 第 2 轮（fix4）：补清 `s_xz_triggered_dl` + 补 Slept 的 UI 态

- **根因 D1**：`s_xz_triggered_dl` 置位于 `music_backend_08.cpp:2905`（`mcp_search_and_download`），**清零点原本只有 `:2278` / `:2306`，两处都在 `download_and_stream_task` 内部**。彩虹已在 TF 卡 ⇒ 走本地捷径（`:2351-2363`）**在建任务之前就 return** ⇒ 标志永不复位 ⇒ `hasPendingXzAction()` 恒真 ⇒ 每次 `IsSpeaking=false` 都 Sleep。
- **根因 D2**：`main.cpp` Slept 分支在「音乐在播 且 本轮未被语音暂停」时两个分支都不命中 ⇒ UI 语音态卡在 Listening（对应「小智好像一直在监听」）。
- **改动**（4 处）：`:2341` 参数无效早退补清零；`:2356-2359` 本地捷径补注释 + 清零；`:2415` 建任务失败补清零；`main.cpp:310-315` Slept 补 `else` 落确定态。
- **结果**：**截断确实修好了**。第二轮完整走完：`167490 我：播放器。` → `170896 MCP list_local` → `174361 本地有这些歌喔…` → `181827 要播哪一首？` → `194662 我：播放晴天。` → `196364 MCP play_local` → `198931 正在播放《晴天》～` → `200623 TTS finished (user_spoke_after_agent=1)` → Sleep。**但晴天无声**。
- **bin**：`6eeeb40f…`（8,986,192 字节）

### 第 3 轮（fix5，用户明确放行）：Slept 的 Resume 加 `!had_pending` 门控

- **假设**：`200682 Play(晴天)` → `200683（1 ms 后）Resume` 竞态，Resume 搅乱 pending interrupt。
- **改动**（`main.cpp:304-312`，2 行）：先取 `const bool had_pending = has_pending_voice_action();`，再 `on_agent_voice_state(false)`，Resume 条件加 `&& !had_pending`。
- **结果**：**门控必然失效**。因为 MCP 在**轮内**（`204152`）就发了 Play，而第 2 轮新加的清零点同时把 `s_xz_triggered_dl` 复位 ⇒ 到 Slept 时 `hasPendingXzAction()==false` ⇒ 门控放行 ⇒ `240890` 又发了 Resume。
- **附带实测到预警过的副作用**：TTS 说完后不 Sleep，**干等 34 秒**到 `240873 AFE WakeEnd` 才由 agent 自己收尾（因为 `g_local_playing=false`、pending 也 false）。
- **bin**：`5898ce56…`（8,986,320 字节）← **当前板上固件**

## 2.3 根因（高度确证，两个条件叠加）

1. **`Play(interrupt=true)` 在服务 `Paused` 态下不会立即起播**
   `managed_components/espressif__brookesia_service_audio/src/audio_playback.cpp:168-186`：
   `should_stop_paused_playback = (play_state_==Paused) || pause_requested_` 为真 ⇒ 只挂 `pending_interrupt_request_` + `stop()`，**必须等底层回 `Idle` 事件**才由 `:551-556` 的 `start_pending_interrupt_playback_after_idle()` 起播。
   **直证**：全日志只有 **1 条** `SvcAudio: [audio_playback.cpp:0342] (play_playlist_url_at_index) : Playing […]`，是彩虹（`152377`）；**晴天没有**。有 `[DIAG] svc Play` 但无这条 = 请求被挂起，不是解码失败。

2. **本地捷径路径缺前置 `Stop`（真正的结构缺口）**
   `startDownloadAndPlayNetTrack` 正常路径在 `:2389-2390` 有 `board_codec_request_mute(true)` + `svc_simple_ctrl("Stop")`，但「已在 TF 卡 → 直接本地播」的捷径在 `:2362` 就 return，**跳过这两行**；`play_local_internal`（`:1757`）自己也不发 Stop。⇒ 第二轮（服务已被语音 Pause）点本地歌，Play 必然落在 Paused 态。

3. 随后 Slept 的 `Resume` 搅乱底层，`Idle` 永不到来 ⇒ 新歌永久挂起、无声。

**关键日志（fix5 轮，`~/workspace/music-fix5.log`）**：
```
174122  [DIAG] svc Pause                       ← 第二轮唤醒，音乐暂停
174151  [DIAG] PlayStateChanged <- 'Paused'
203736  MCP self.music.search_and_download(晴天 周杰伦)
204152  [DIAG] svc Play(interrupt=1) url=file:///sdcard/music/晴天 - 周杰伦.mp3
        ★ 无 play_playlist_url_at_index（晴天从未起播）
206026  小智：正在播放《晴天》！
207712  threshold restored                   ← TTS 说完，未触发 Sleep
240873  AgentMgr: AFE WakeEnd                ← 34 秒后 agent 自己空闲收尾
240875  Agent do 'Sleep'
240890  [DIAG] svc Resume                    ← 门控没挡住
240891  Agent Slept: resumed local AudioPlayback
241219  underrun delta=1000（此后恒 1000/5s，无 PCM 流动）
```

## 2.4 已验证排除项

- 文件/索引正确：`Album cover ready: 晴天 - 周杰伦`
- 服务可用：`svc=ok`，无 `AudioPlayback service unavailable`
- 非静音/音量：`_vloume_intensity=64`，且无 PCM 流动（全窗口零 `Applied volume:`）
- 非内存：`internal DMA free=72627 largest=65536`，红线内
- 非崩溃：零 panic / abort / assert / Backtrace
- 截断/门控/标志漏清：已修，对话链完整

## 2.5 过程失误自查（为什么 3 轮没修好）

1. **修的全是外围**（门控标志漏清、Sleep 判据、Resume 门控），**没碰真正的结构缺口「捷径路径跳过前置 Stop/mute」**。那段代码读过三次、两次写进报告，却没做「正常路径 vs 捷径路径的**前置动作差集**」比对。
2. **用业务侧标志给服务态做门控，判据本身就错**：`had_pending` 在轮内就被清零，到 Slept 时必然放行。门控要看**服务实际态**。
3. **第 1 轮下过一个错误断言并已撤回**：曾说 `audio_player_get_state()` 是 0.6 残留死代码、恒 false。依据只是「`brookesia_service_audio` 零引用 + music 组件没注册回调」，**没追到 board 层**。实际 `components/board/src/board_audio.c:218/265/311/346` 确实 `audio_player_callback_register` + `audio_player_play()`，创建了 legacy `g_instance`（`audio_player.cpp:681`）⇒ 函数有效，DIAG 实测空闲返回 0、播放返回 1，`suspendForXiaozhi` 的 Pause/Resume **一直正常工作**。违反「禁凭单文件断言」。
4. **第 1 轮已列出正确嫌疑却没跟进**：最初报告的「嫌疑 2：Slept 时的 Resume 与新曲 Play 竞态」就是最终根因的一半，当时因 `interrupt=true` 理论上能打断旧曲而自行降级。

## 2.6 建议修法（供外审，**未执行**）

| 优先级 | 内容 | 理由 |
|---|---|---|
| **主修** | `play_local_internal` 起播前补 `svc_simple_ctrl("Stop")`，让服务先回 Idle，Play 才走 `start_playlist` 直路 | **覆盖所有本地播放入口**，比在捷径里补更根治 |
| 配套 | Slept 的 Resume 门控改看**服务实际态**（是否 Paused 且本轮已发过 Play），不用业务标志；或主修生效后重新评估 Resume 是否还需要 | 业务标志在轮内会变，门控必然漏 |
| 同源 | 起播电音（首个采样 `underrun total=24957 delta=24957`，之后恒 0）与无声同源——捷径也跳过了 `board_codec_request_mute(true)`，主修时一并补 | 同一处结构缺口 |
| 待评估 | 主动 Sleep 判据（干等 34 s）需重新设计 | 官方范本只由 `SuspendStatusChanged` 驱动 Sleep |

**注意**：`request_mute` 靠音频任务在 `music_i2s_write_tap` 里应用，**起播前无 PCM 流动时能否生效尚未查证**，补 mute 前需先确认，否则可能无效。

## 2.7 官方范本对照（网上查证结论）

**没有同类公开案例**（按平台分别实测）：

| 平台/范围 | 查法 | 结果 |
|---|---|---|
| `espressif/esp-brookesia` | `gh api search/issues` 关键词 `Sleep`/`music`/`playback`/`interrupt`/`wake` | 命中 6/1/5/2/2 条，**零条**匹配 |
| 同上 | 全部 open issues（40 条）人工扫标题 | 无同类 |
| `78/xiaozhi-esp32` | `音乐 播放`/`第二轮`/`打断`/`music playback` | 37/2/93/2 条，无同类 |
| 全网 GitHub issues | `SpeakingStatusChanged Sleep` | **total=0** |
| 全网 GitHub issues | `brookesia agent sleep while playing` | total=1，无关 |

最接近的两条**不同源**：`esp-brookesia#70`「Echo ear conversational bot interrupts itself」与 `xiaozhi-esp32#919`「小智在说话时会自己打断自己」都是**声学自打断**（AEC 抑制不足，把自己喇叭输出当麦克风输入）；我们这条是**软件状态机误触发 Sleep + 服务态竞态**，`audio channel closed` 是自己 `TriggerGeneralAction Sleep` 关的。

**官方 chatbot 范本的 Sleep 判据**（`examples/agent/chatbot/main/modules/ai_agents.cpp` @master）：
- 全文件 `GeneralAction::Sleep` **只 2 处**：`:431` 在 `process_agent_general_suspend_status_changed()`，由 **`SuspendStatusChanged(is_suspended=true)`** 驱动（唯一触发点）；`:623` 在 `process_emote_when_general_action_triggered()`，只是收到动作后更新表情。
- `SpeakingStatusChanged` 的订阅（`:753-786`）**只做表情/UI**，且用 `is_listening()` 门控（`:775`），**从不触发 Sleep**。
- `is_music_active`（`:524`，BtSpeaker state）用于决定要不要播激活码音频，**与 agent 何时 Sleep 无关**。

⇒ 本机 `main.cpp` 那条「TTS 停 + (本地在放音乐 ‖ 有 pending 动作) → 主动 Sleep」是**本地自创逻辑，官方无对应物**。

**「改成官方 suspend 驱动」（曾称选项 C）经查证不可行**：本机**零处调 `Suspend`**（`grep '"Suspend"\|GeneralAction::Suspend' main/ components/` → 空），而 `SuspendStatusChanged` 唯一发射点是 `Base::do_suspend()`（`base.cpp:727`）/ `do_resume()`（`:772`）⇒ **该事件永不发射，Sleep 永不触发**。后果：点歌后音乐永久暂停（无 Slept 就无 Resume）、agent 永不睡麦克风常开、UI 永远停在 Listening、声学自打断风险上升。要 C 就得再补一个 Suspend 驱动源，等于把自创判据换名重写。

---

# Part 3 · 当前状态

## 3.1 设备

- 板上固件：诊断版 sha256 `5898ce56…`（8,986,320 字节），`App version` 为 `v0.8.0-2-g8236858` 之后的未提交构建
- **音乐无声**（第二轮点歌失败），agent 已 Sleep
- **服务侧 DEBUG 日志仍开着**：`CONFIG_BROOKESIA_SERVICE_AUDIO_ENABLE_DEBUG_LOG=y`、`CONFIG_BROOKESIA_UTILS_LOG_LEVEL=1`(DEBUG)
- 串口已释放（所有抓包 unit 已 stop）

## 3.2 仓库

- HEAD `8236858`（A 批升级，本地提交，**未 push**）
- **未提交改动**（3 文件，+47 −5）：
  - `firmware/tablet-os/main/main.cpp`（+34 −…：per-turn 门控、Sleep 判据、Slept UI 态、Resume `!had_pending` 门控）
  - `firmware/tablet-os/components/music_player_08/music_backend_08.cpp`（+11：3 处 `s_xz_triggered_dl` 清零 + 4 行 `[DIAG]` 日志）
  - `firmware/tablet-os/sdkconfig.defaults`（+7：2 个诊断开关 + 注释）
- `partitions.csv` 全程未动

## 3.3 归档与回滚件

| 目录 | bin sha256 | 说明 |
|---|---|---|
| `~/workspace/firmware-archive/esp32-p4-v0.8.0-20261204-deps-A-pre/` | `37368140…` | A 批升级**前**的件 |
| `~/workspace/firmware-archive/esp32-p4-v0.8.0-20261204-deps-A/` | **`2b81338f…`** | ✅ **A 批升级后、已上板三层验收通过的可用件**（含 readback、manifest、lock、defaults、6 份日志、screen/、SHA256SUMS）← **推荐回滚目标** |
| `~/workspace/firmware-archive/esp32-p4-v0.8.0-20261204-diag-pre/` | `2b81338f…` | 诊断改动前快照（含 sdkconfig、backend 源码） |

## 3.4 本轮日志与读回件（全部在 `~/workspace/`）

| 文件 | 字节 | 内容 |
|---|---|---|
| `music-round2.log` | 14241 | 初始症状抓包（INFO 级，「播放彩虹」无下载无播放） |
| `music-diag.log` | 34964 | 诊断版首次复现（第一轮电音 + 第二轮截断） |
| `music-fixB.log` | 30699 | fixB 后（门控生效但被恒真旁路绕过） |
| `music-fix4.log` | 46970 | fix4 后（截断已修，晴天无声，Play→Resume 1 ms 竞态） |
| `music-fix5.log` | 33462 | fix5 后（门控失效，干等 34 s，仍无声）← **最新证据** |
| `build-A-20261204.log` / `build-A-final.log` / `pass1-A.log` / `reconf-A-20261204.log` | — | A 批构建与两遍 reconfigure |
| `build-diag.log` / `build-fixB.log` / `build-fix4.log` / `build-fix5.log` | — | 各轮构建 |
| `flash-A-20261204.log` / `flash-diag.log` / `flash-fixB.log` / `flash-fix4.log` / `flash-fix5.log` | — | 各轮烧录 |
| `readback-A.bin` / `readback-diag.bin` / `readback-fixB.bin` / `readback-fix4.bin` / `readback-fix5.bin` | 8979904 / 8986064 / 8986192 / 8986192 / 8986320 | 各轮读回件（均与 build 产物 `cmp` 逐字节一致） |
| `boot-A-20261204.log` / `steady-A-20261204.log` | 31766 / 33135 | A 批验收启动日志与 130 s 稳态 |
| `screen-A/screen-A.png` | 647055 | A 批验收屏幕实拍（已归档） |

---

# Part 4 · 待决项

1. **音乐无声主修是否放行**（`play_local_internal` 起播前补 `Stop`）——已熔断停手，等外审或明确放行第 4 轮。
2. **是否先回滚到 `…-deps-A`（`2b81338f…`）恢复可用**——该件已三层验收通过，但**不含任何音乐修复**，第二轮点歌问题会回到初始状态。
3. **诊断日志回退**：2 个 Kconfig 开关 + 4 行 `[DIAG]` 日志，按纪律验收后应清零或转为可开关诊断。
4. **起播电音**：与无声同源（捷径跳过 mute），主修时一并处理；`request_mute` 在无 PCM 流动时能否生效**未查证**。
5. **主动 Sleep 判据重构**（干等 34 s）：官方只由 `SuspendStatusChanged` 驱动，但本机无人调 Suspend，需先设计驱动源。
6. **未提交改动的归属**：当前 3 文件改动含「已验证有效的截断修复」与「已证明失效的 Resume 门控」，回滚/提交时需分开处理，不要整块丢弃或整块提交。
7. **IDF v6.1.2 盯发布**：release/v6.1 领先 753 提交，含 P4 挂起/PSRAM 专项修复（未建 cron）。
8. **Vault 同步 + 双审计 + NAS 备份**：AGENTS.md 的里程碑门禁链，本次只做到本地提交 + `.bin` 归档，**未跑**。

---

# Part 5 · 导出范围声明

## 已导出（本文含）

- 依赖审计全部 8 个「有新版」项的判定与证据、已最新关键件清单、本地覆盖件结论
- 上游/网上交叉查证 7 项（IDF tag/branch/compare、LVGL releases、Brookesia master 逐组件版本、分支拓扑、真实仓名反查、adapter CHANGELOG）
- A 批三项升级的完整实测链（编译/补丁/密钥/分区/版本回读/库哈希/差量烧录/读回校验/三层验收/DMA 红线/崩溃扫描/lock diff）
- `$CONFIG{}` stale cmake 死锁的根因、诊断判据与两遍 reconfigure 解法
- 归档纠正（commit 改 git describe → 82 字节纯元数据差异）
- 音乐故障 5 次症状演进、3 轮修改的假设/改动/结果/bin 哈希、根因与关键日志、已验证排除项
- 过程失误自查 4 条 + 撤回的错误结论 1 条
- 官方 chatbot 范本 Sleep 判据对照、选项 C 不可行的查证、网上无同类案例的分平台计数
- 当前设备/仓库/归档/日志清单、8 项待决项

## 有意不导（及原因）

- **其余 4 个工程的审计明细**（0.6 对照线 56 组件 / 0.8 冒烟 66 / lvgl-starter 23 / colorbar 20）：用户明确「只需要关注生产主线」，非生产待办。仅保留一条对生产有用的发现：老 BSP `waveshare/esp32_p4_wifi6_touch_lcd_x 2.0.4` 已把 `esp_lvgl_adapter` 从 `~0.6` 放宽到 `>=0.8.0`（IDF 门槛 `>=5.5`→`>=5.5.5`），只影响诊断工程。
- **历史会话的旧日志**（`~/workspace/qq-*.log`、`smoke-serial-v*.log`、`upgrade-r*.log` 等约 150 个文件）：非本轮产物，不纳入。
- **NAS QQMusicApi 部署与凭证细节**：本轮未触及音源服务端，故障不在该层（文件已在 TF 卡、走本地播放）。
- **完整原始日志正文**：只摘录关键锚点行；全文在 `~/workspace/*.log`，路径已列于 3.4。

## 漏掉的 / 未取证的（显式标注）

- **`78/xiaozhi-fonts` 上游是否已适配 LVGL 9.6**：`repository` 指向 `github.com/78/noto-fonts`，GitHub API **404**（仓不存在/私有）⇒ **unknown**，无法核实。
- **`request_mute` 在起播前无 PCM 流动时能否被应用**：未查证，直接影响电音修法是否有效。
- **长期不进 Slept 是否影响后续唤醒转发**：`base.cpp:996` 检查 `Slept` 就绪，开机注释亦写明「唤醒事件转发要求 Slept」⇒ **unverified**。
- **云端会话常开的时长/计费影响**：取决于小智服务端策略 ⇒ **unverified**。
- **`esp_h264` 1.5.1 在本机的实际运行时收益**：修复点 `h264bsdExtractNalUnit` 不在 map、无调用方 ⇒ 收益未证实（非 unknown，是已判定无收益）。
- **语音唤醒→对话、屏上触控的真机闭环**：A 批验收只做了显示/网络/串口三层，交互需用户本人操作，**未实测**。
- **UI 语音态卡在 Listening 的屏幕实证**：D2 由代码路径确证 + 症状吻合，但**未截图对比**（fix4 后未抓屏）。
- **晴天无声时服务内部 `play_state_` / `pause_requested_` / `stop_for_pending_interrupt_` 的确切值**：DEBUG 日志已开但这些是 `BROOKESIA_LOGD`/TRACE_GUARD 级，本轮抓包中**未出现**对应行 ⇒ 根因第 1 条由「缺 `play_playlist_url_at_index`」反证，**非直接读到状态值**。若要直证需再开 TRACE 级。

---

# 附录 A · 关键代码位置索引

| 主题 | 位置 |
|---|---|
| Sleep 判据（自创，故障入口） | `main/main.cpp:325`（`SpeakingStatusChanged` 订阅）、**`:335-340`（判据与 Sleep 触发）** |
| Slept 分支 / Resume / UI 态 | `main/main.cpp:304-320` |
| Awake 分支 / Pause | `main/main.cpp:294-303` |
| `g_local_playing` 真实来源 | `main/main.cpp:258-280`（`PlayStateChanged` 订阅） |
| 开机进 Slept（唤醒转发前提） | `main/main.cpp:215-217` |
| UI `on_sleep` 回调 | `main/main.cpp:127-129` |
| `svc_play_url`（`interrupt=true, only_if_idle=false`） | `components/music_player_08/music_backend_08.cpp:48-65` |
| `svc_simple_ctrl` | 同上 `:67-73` |
| `suspendForXiaozhi` | 同上 `:2763` |
| `hasPendingXzAction` | 同上 `:2792-2799` |
| `onXiaozhiTurnFinished`（消费 pending） | 同上 `:2801` |
| `mcp_search_and_download`（置 `s_xz_triggered_dl`） | 同上 `:2878`（置位在 `:2905`） |
| **本地捷径（缺 Stop/mute，结构缺口）** | 同上 `:2351-2363`（**`:2362` return**） |
| 正常路径的 mute + Stop | 同上 **`:2389`（mute）/ `:2390`（Stop）** |
| `play_local_internal`（起播前无 Stop） | 同上 `:1757` |
| 下载完成起播 / `voice_hold` | 同上 `:2279-2304`（电台路径另有 `:2618`） |
| `s_xz_triggered_dl` 全部读写点 | 同上 `:634`(声明) `:2278` `:2306` `:2341` `:2359` `:2415`(清零) `:2796`(消费) `:2905`(置位)；`:2356` 为注释 |
| `prepare_codec_for_music` | 同上 `:1742-1755` |
| underrun diag | 同上 `:866`（`background_monitor_task` 内） |
| **服务 interrupt 延迟起播分支** | `managed_components/espressif__brookesia_service_audio/src/audio_playback.cpp:164-192` |
| 服务 `function_resume` | 同上 `:211-225` |
| 服务 `function_stop` | 同上 `:228-240` |
| 服务 Idle → 起播 pending | 同上 `:523-556` |
| 服务实际起播日志点 | 同上 `:342`（`play_playlist_url_at_index`） |
| `esp_video` 的 `matches` 条件约束 | `managed_components/espressif__esp_video/idf_component.yml`（`esp_h264` 段） |
| 官方解钉 Kconfig | `managed_components/espressif__esp_video/Kconfig:492-501` |
| legacy `g_instance` 赋值 | `managed_components/chmorgan__esp-audio-player/audio_player.cpp:648-650, 681` |
| board 层驱动 esp-audio-player | `components/board/src/board_audio.c:218, 265, 311, 346` |
| `SuspendStatusChanged` 唯一发射点 | `managed_components/espressif__brookesia_agent_manager/src/base.cpp:727, 772` |
| `UserSpeakingTextGot` 发射链 | `components/espressif__brookesia_agent_xiaozhi/src/agent_xiaozhi.cpp:1016` → `managed_components/espressif__brookesia_agent_manager/src/base.cpp:262-282` |
| `AUTO_STOP` 续听 | `components/espressif__brookesia_agent_xiaozhi/src/agent_xiaozhi.cpp:659, 879, 992` |
| LVGL buffer_height 实际钉值 | `firmware/tablet-os/CMakeLists.txt:6` → `BOARD_DISPLAY_LVGL_BUFFER_HEIGHT=20`（51.2 KB；25 是上限不是必须值） |

> 行号为 2026-12-04 21:31 工作区状态（含未提交改动），提交/回滚后会漂移。

# 附录 B · 复现与取证命令

```bash
# 编译（必须 systemd-run 解内存上限 + env -u PYTHONPATH 防 Hermes 污染 IDF venv）
systemd-run --user --collect --wait --property=MemoryMax=infinity \
  /usr/bin/env -u PYTHONPATH bash -c \
  "bash /home/mmknet/workspace/esp32p4-touch-lcd-7/scripts/build.sh > /home/mmknet/workspace/build.log 2>&1"

# 烧录（只写 0x200000 app 槽，保留 NVS/WiFi/词典）
systemd-run --user --collect --wait --property=MemoryMax=infinity \
  /usr/bin/env -u PYTHONPATH bash -c \
  "bash /home/mmknet/workspace/esp32p4-touch-lcd-7/scripts/flash.sh /dev/ttyACM0 > /home/mmknet/workspace/flash.log 2>&1"

# 读回校验（权威判据，别只信 Hash of data verified）
source ~/.espressif/tools/activate_idf_v6.1.1.sh
SZ=$(stat -c%s firmware/tablet-os/build/p4-tablet-os.bin)
esptool --chip esp32p4 -p /dev/ttyACM0 -b 2000000 --before default-reset --after hard-reset \
  read-flash 0x200000 $SZ /home/mmknet/workspace/readback.bin
cmp /home/mmknet/workspace/readback.bin firmware/tablet-os/build/p4-tablet-os.bin

# 运行时抓包（不复位，窗口须覆盖用户操作；烧录前必须先 stop 释放串口）
systemd-run --user --collect --unit=rawcap --property=MemoryMax=256M /usr/bin/env -u PYTHONPATH bash -c \
  "sg dialout -c '/home/mmknet/.espressif/tools/python/v6.1.1/venv/bin/python \
   /home/mmknet/.hermes/skills/hardware/esp-idf-board-bringup/scripts/raw-cap.py \
   /dev/ttyACM0 600 2000000 /home/mmknet/workspace/music.log'"
systemctl --user stop rawcap.service

# 屏幕实拍（第一层验收判据）
env -u PYTHONPATH /usr/bin/python3 scripts/capture-screen.py 192.168.5.49 \
  ~/workspace/screen.png --crop-out ~/workspace/screen-topright.png

# 组件更新审计
/usr/bin/python3 ~/.hermes/skills/hardware/esp-idf-board-bringup/scripts/esp-component-update-audit.py \
  firmware/tablet-os
```

**日志锚点速查**：`[DIAG] svc Play` → `SvcAudio … play_playlist_url_at_index`（**有前者无后者 = 请求被挂起**）→ `[DIAG] PlayStateChanged <- 'Playing'` → `Applied volume:` → `I2S TX underrun diag … delta=0`。缺任一环即在该层断链。

# 附录 C · 本轮写进 skill 的判据（可复用教训）

skill `esp-idf-board-bringup`：
1. 审计脚本新增 `self_conflicts()` 与第四段输出「新版自身引入冲突」——原先只反查「谁钉候选组件」，会把 `xiaozhi-fonts 2.0.0`（自身钉 `lvgl ~9.5.0`）误报成可升。
2. 板级组件新版常只是新增别的板型：下载新旧 zip，对**本工程实际选用的板目录**（读 `CONFIG_ESP_BOARD_NAME`）做聚合哈希对比，**必须在板目录内跑**（外层跑会把路径前缀算进哈希，得出假冲突）。
3. 传递依赖 patch 升级先查功能宏 + map 符号 + 调用方，三者都空判「可升但无收益」。
4. 被钉 ≠ 永远被钉：读上游 **master** 的 manifest，看约束带不带 `matches`/`rules` 条件（官方解钉开关）。
5. IDF「已最新」只对 tag 成立，必查 `compare/v<X.Y.Z>...release/v<X.Y>` 的 `ahead_by` 与目标芯片相关修复。
6. Brookesia 0.8 无 stable 分支；组件真实路径层级是 `service/media/…`、`service/framework/…`、`service/agent/…`。
7. **门控标志必须列生命周期表**（全部置位/清零/消费点 + 逐条 early-return 核对复位），只写事件真值表不够。
8. **宣判「死代码/恒返回 X」前必须跨全部层追到谁创建/驱动它**，含 board 层。
9. `$CONFIG{}` 读 stale cmake 配置的死锁与两遍 reconfigure 解法。
10. IDF 6.x + esptool 5.x 差量烧录识别；**归档必须在烧录之后做**。
11. 官方范本从不拿 `SpeakingStatusChanged(IsSpeaking=false)` 当 Sleep 触发条件。
12. `references/music-source.md` 新增 §10：服务 Paused 态下 `interrupt=true` 的延迟起播分支、捷径路径前置动作差集、业务标志不能给服务态做门控、主动 Sleep 判据的坑。

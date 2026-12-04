# 2026-12-04 · Step 0 只读查证结论 + 第 4 轮改动设计（草案，待放行）

- **工程**：`~/workspace/esp32p4-touch-lcd-7/firmware/tablet-os`（`p4-tablet-os` v0.8.0，ESP-IDF v6.1.1，ESP32-P4 rev v3.2）
- **仓库 HEAD**：`8236858`（未 push）；3 个未提交文件**保持现状**（未整块 checkout、未提交）
- **本轮性质**：**纯只读核查**。未改代码、未编译、未烧录、未回滚仓库。
- **触发**：外审裁定 Part 1 签收；Part 2 原主修方案（`play_local_internal` 前补 `Stop`）**暂不放行**，提出三点硬伤，要求先做 Step 0 四项查证。
- **配套文档**：`docs/2026-12-04-deps-audit-and-music-round2-debug.md`（本轮成果与问题全量导出）
- **行号基准**：2026-12-04 21:41 工作区状态（含未提交改动），提交/回滚后会漂移。

---

## 摘要（结论先出）

| 项 | 结论 |
|---|---|
| **真因** | **底层 `chmorgan/esp-audio-player` 的 `aplay()` 在「PAUSE 态收到 STOP」时不做状态迁移**：`clean_up:` 只有 `return ret;`，无 `set_state(IDLE)`、无回调 ⇒ 状态永久卡 `PAUSE` ⇒ Brookesia 服务等的 `Idle` 永不到来 ⇒ `pending_interrupt_request_`（新歌）永久挂起 ⇒ 无声 |
| **外审三点质疑** | **全部成立**。①36.7 秒空白推翻「Resume 搅乱底层」归因（Resume 在卡死态被外层循环忽略，什么也没做）；②fix4/fix5 确实走两条不同入口，但踩的是**同一个底层缺陷的两个触发面**；③用瞬态标志控制 Sleep/Resume 必然漏拦或干等 |
| **原主修方案** | **确认无效且有害**：外层补异步 `Stop` 走同一条死路，且 `function_stop()` 会 `clear_pending_interrupt_playback()` 把新歌请求直接清掉 |
| **Brookesia 服务本身** | **没有 bug**。它依赖底层在 `stop()` 后发 `Idle`，而底层在 PAUSE 态不发 |
| **外审方案缺口** | 方向 1-3 把起播统一推迟到 Slept，**但 Slept 时服务仍是 `Paused`**，消费 pending 时 `Play(interrupt=1)` 照样撞死锁 ⇒ **必须补方向 5（解暂停/修底层），否则第 4 轮必然再失败** |
| **取证限定** | `BROOKESIA_LOGD` 实际未输出（连成功执行的彩虹也没有 `Params: url`）⇒ DEBUG 级对该模块未真正生效；断链判据改用 **LOGI 级 `play_playlist_url_at_index`**（彩虹有、晴天无），这条是硬的 |

---

# Step 0 · 四项查证结论

## 0.1 `204152` 后 36.7 秒卡死在何处

### 完整调用链（逐层追到底，全部只读核对）

```
music_backend_08.cpp:48-65   svc_play_url()  cfg{interrupt=true, only_if_idle=false}
└ audio_playback.cpp:80-97   AudioPlayback::function_play(url, config)
  └ :133-161                 submit_playback_request()
    └ :148-149               if (request.config.interrupt) → submit_interrupt_playback_request()
      └ :164-192             submit_interrupt_playback_request()
        ├ :168               should_stop_paused_playback = (play_state_==Paused) || pause_requested_   ← 本轮为真
        ├ :177-178           pending_interrupt_request_ = 晴天;  stop_for_pending_interrupt_ = true
        ├ :181               playback_iface_->stop()        ← 只发 STOP，不发 PLAY
        └ :185               return {}                      ← 等 Idle 事件才起播
          └ glue_audio.cpp:265   bool Playback::stop() { return audio_player_stop() == ESP_OK; }
            └ audio_player.cpp:673  audio_player_stop() → audio_instance_stop(g_instance)
              └ :508-514          audio_player_event_t{type=STOP} → audio_send_event()
                └ :467-477        xQueueSend(i->event_queue, &event, 0)
                                  队列深度 4（:554 xQueueCreate(4, …)）⇒ 发送成功，**不是队列满拒收**
```

### 服务侧关键代码（`managed_components/espressif__brookesia_service_audio/src/audio_playback.cpp`）

```cpp
// :164-192
std::expected<void, std::string> AudioPlayback::submit_interrupt_playback_request(PlaybackRequest request)
{
    bool should_stop_paused_playback = (play_state_ == AudioPlayState::Paused) || pause_requested_;   // :168
    bool allow_gap_idle_before_start = (play_state_ != AudioPlayState::Idle) && (request.config.delay_ms > 0);

    std::queue<PlaybackRequest>().swap(playback_queue_);
    is_processing_queue_ = false;
    clear_pending_interrupt_playback();
    cancel_playlist_scheduled_task();

    if (should_stop_paused_playback) {                    // :176
        pending_interrupt_request_ = std::move(request);  // :177
        stop_for_pending_interrupt_ = true;               // :178
        pause_requested_ = false;
        if (!playback_iface_ || !playback_iface_->stop()) {   // :181
            clear_pending_interrupt_playback();
            return std::unexpected("Failed to stop paused playback before interrupt");
        }
        return {};                                        // :185  ← 不起播，等 Idle
    }
    auto config = request.config;
    start_playlist(std::move(request.urls), config, allow_gap_idle_before_start);   // :189  ← Idle 态才走这里
    return {};
}

// :228-240  function_stop()
pause_requested_ = false;
clear_pending_interrupt_playback();      // :233  ← 外层补 Stop 会把新歌请求清掉
cancel_playlist_scheduled_task();
if (!playback_iface_ || !playback_iface_->stop()) { … }

// :523-556  on_playback_event(new_state)
bool should_process_pending_interrupt_idle =
    (new_state == AudioPlayState::Idle) && stop_for_pending_interrupt_ && pending_interrupt_request_.has_value();
…
} else if (new_state == AudioPlayState::Idle) {
    pause_requested_ = false;
    if (stop_for_pending_interrupt_) {
        start_pending_interrupt_playback_after_idle();    // :554  ← 唯一能起播新歌的入口
        return;
    }
}
```

### 底层缺陷（`managed_components/chmorgan__esp-audio-player/audio_player.cpp`）

`aplay()` 的解码循环收到 STOP：

```cpp
// :283-319
do {
    if (pdPASS =*** xQueuePeek(i->event_queue, &audio_event, 0)) {
        if (AUDIO_PLAYER_REQUEST_PAUSE == audio_event.type) {
            xQueueReceive(i->event_queue, &audio_event, 0);
            set_state(i, AUDIO_PLAYER_STATE_PAUSE);                    // :290
            while(1) {
                xQueuePeek(i->event_queue, &audio_event, portMAX_DELAY);   // :293 暂停中阻塞等
                if ((PLAY != type) && (STOP != type) && (RESUME != type)) {
                    xQueueReceive(i->event_queue, &audio_event, 0);
                } else break;                                          // :301 STOP → 跳出
            }
            if (AUDIO_PLAYER_REQUEST_RESUME == audio_event.type) {
                xQueueReceive(i->event_queue, &audio_event, 0);
                continue;                                              // :307 RESUME 在此被正确处理
            }
        }
        if ((AUDIO_PLAYER_REQUEST_STOP == audio_event.type) ||
            (AUDIO_PLAYER_REQUEST_PLAY == audio_event.type)) {
            ret = ESP_OK;
            goto clean_up;                    // :314  ★ 不 xQueueReceive 消费该事件
        } else { xQueueReceive(…); continue; }
    }
    set_state(i, AUDIO_PLAYER_STATE_PLAYING);                          // :321
    … decode / write …
} while (true);

clean_up:                                     // :391
    return ret;                               // :392  ★★ 无 set_state(IDLE)、无任何回调
}
```

**`aplay()` 全函数（`:247-393`）内只有 3 处状态/回调点**（已逐行核对，无遗漏）：

| 行 | 内容 |
|---|---|
| `:279` | `dispatch_callback(i, AUDIO_PLAYER_CALLBACK_EVENT_UNKNOWN_FILE_TYPE)` |
| `:290` | `set_state(i, AUDIO_PLAYER_STATE_PAUSE)` |
| `:321` | `set_state(i, AUDIO_PLAYER_STATE_PLAYING)` |

**没有任何 IDLE 迁移。**

回到 `audio_task` 外层循环：

```cpp
// :399-438
while (true) {
    while(true) {
        int delay = (i->state == AUDIO_PLAYER_STATE_PLAYING) ? 0 : portMAX_DELAY;   // :407 ★ state 仍 PAUSE ⇒ 永久阻塞
        int retval = xQueuePeek(i->event_queue, &audio_event, delay);               // :409
        if (pdPASS =*** retval) {
            xQueueReceive(i->event_queue, &audio_event, 0);                         // :411 消费残留 STOP
            if (AUDIO_PLAYER_REQUEST_PLAY == audio_event.type) {                    // :414
                if (i->state == AUDIO_PLAYER_STATE_PLAYING) dispatch_callback(COMPLETED_PLAYING_NEXT);
                else set_state(i, AUDIO_PLAYER_STATE_PLAYING);                      // :418 ★ 唯一救活路径
                break;
            } else if (SHUTDOWN_THREAD == audio_event.type) { … }                   // :422
            else { /* ignore other events when not playing */ }                     // :429-431 ★ STOP/RESUME 被忽略
        } else {
            if (i->state == AUDIO_PLAYER_STATE_PLAYING) set_state(i, AUDIO_PLAYER_STATE_IDLE);  // :434-435 ★ 只在 PLAYING 才迁 IDLE
        }
    }
    …
    ret_val = aplay(i, io);                                                         // :444/448
    …
}
```

### 结论

**状态永久卡在 `AUDIO_PLAYER_STATE_PAUSE`（枚举值 2），`Idle` 回调永不发出** ⇒ 服务 `:554` 的 `start_pending_interrupt_playback_after_idle()` 永不执行 ⇒ 无 `play_playlist_url_at_index` ⇒ 无声。**36.7 秒空白完全解释，且会永久卡下去（不是超时问题）。**

**附带发现（推翻我此前的归因）**：
- **`Resume` 在卡死态也无效**：RESUME 只在 `aplay` 内循环 `:305-308` 被处理，而 `aplay` 已返回；外层 `:429-431` 忽略它。⇒ `240890` 的 Resume **什么也没做**。「Resume 搅乱底层使 Idle 永不到来」这个归因**错误，正式撤回**——Idle 不来是底层缺陷，与 Resume 无关。
- **唯一能救活的是 `PLAY` 事件**（`:414-421`）。
- **正常播完没问题**：解码自然结束走 `:387 break` → `clean_up` → state 仍 `PLAYING` → 外层 `delay=0` → 队列空 → `:434` `set_state(IDLE)` ✓。
- **`PLAY` 在 PAUSE 态也能救活**：内循环 `:301` break → `:311` PLAY → `clean_up`（state 仍 PAUSE）→ 外层 peek 立即拿到 PLAY → `:411` 消费 → `:418` `set_state(PLAYING)` → break → 重新 `aplay` ✓。

**外审质疑①成立**：外层再补异步 `Stop` 走同一条死路（`function_stop()` → 同一个 `audio_player_stop()`）；更糟的是 `:233` `clear_pending_interrupt_playback()` 会**把晴天请求直接清掉**。原主修方案确认无效且有害。

## 0.2 `music-fix5.log` 完整上下文

### `204152` 前后（原始行 356-373，全文照录）

```
356:I (202193) XiaoZhi: [agent_xiaozhi.cpp:1006] (on_chat_event) : Chat role: 1, text: % search_music...
357:I (203734) XiaoZhi: [agent_xiaozhi.cpp:1006] (on_chat_event) : Chat role: 1, text: % Custom.self.music.search_and_download...
358:I (203735) ESP_XIAOZHI_CHAT: Received MCP method: tools/call
359:I (203735) ESP_XIAOZHI_CHAT: Received MCP message: 145 bytes
360:I (203736) music_svc: MCP self.music.search_and_download(晴天 周杰伦)
361:I (203850) hal_glue: mic_loop diag: fed=2880 errs=0 paused=0
362:I (204152) music_backend: [DIAG] svc Play(interrupt=1,only_if_idle=0) url=file:///sdcard/music/晴天 - 周杰伦.mp3
363:I (204203) music_svc: Album cover ready: 晴天 - 周杰伦 (slot=0, jpg=81427B, dma_free=56223B)
364:I (204219) music_svc: I2S TX underrun diag: total=32094 delta=4791 lvgl_ticks=28 (playing)
365:I (205045) XiaoZhi: [agent_xiaozhi.cpp:1025] (on_chat_event) : Chat emoji: happy
366:I (205162) ESP_XIAOZHI_UDP: UDP RTT: 61.411 ms
367:I (205249) XiaoZhi: [agent_xiaozhi.cpp:1006] (on_chat_event) : Chat role: 1, text: 好嘞，
368:I (205271) smoke08: heartbeat: internal DMA free=72715 largest=65536
369:I (205291) board_codec: TTS output ready: vol=64
370:I (206026) XiaoZhi: [agent_xiaozhi.cpp:1006] (on_chat_event) : Chat role: 1, text: 正在播放《晴天》！
371:wakenet9s_tts2h8v2_你好小智_3_0.630_0.635 reset threshold
372:wakenet9l_tts1h8_你好小智_3_0.631_0.635 reset threshold
373:I (207712) XiaozhiAudio: Wake word threshold restored
```

### `240800-241500`（原始行 391-398，全文照录）

```
391:I (240873) AgentMgr: [base.cpp:1004] (start_audio_encoder) : AFE WakeEnd: suspended(false), listening(true), speaking(false), chat_mode(HalfDuplex)
392:I (240875) AgentMgr: [base.cpp:0656] (do_general_action) : Agent do 'Sleep' running
393:I (240889) XiaoZhi: [agent_xiaozhi.cpp:0904] (on_agent_event) : audio channel closed
394:I (240889) AgentMgr: [base.cpp:0694] (do_general_action) : Agent do 'Sleep' finished
395:I (240890) music_backend: [DIAG] svc Resume (svc=ok)
396:I (240891) smoke08: Agent Slept: resumed local AudioPlayback
397:I (241219) music_svc: I2S TX underrun diag: total=38990 delta=1000 lvgl_ticks=151 (playing)
398:I (244810) hal_glue: mic_loop diag: fed=3520 errs=0 paused=0
```

### 对照：彩虹成功链（原始行 285-290）

```
285:I (152373) music_backend: [DIAG] svc Play(interrupt=1,only_if_idle=0) url=file:///sdcard/music/彩虹 - 周杰伦.mp3
286:I (152377) SvcAudio: [audio_playback.cpp:0342] (play_playlist_url_at_index) : Playing [loop 1/1, url 1/1]: file:///sdcard/music/彩虹 - 周杰伦.mp3
287:I (152399) board_audio: opening file '/sdcard/music/彩虹 - 周杰伦.mp3'
288:I (152400) board_audio: Playing '/sdcard/music/彩虹 - 周杰伦.mp3'
289:I (152400) hal_glue: Playback play file /sdcard/music/彩虹 - 周杰伦.mp3 -> ESP_OK
290:I (152408) music_backend: [DIAG] PlayStateChanged <- 'Playing'
```

### 判定

- `204152` 之后 **`SvcAudio` / `board_audio` / `hal_glue Playback` 三个 tag 全部零输出**直到抓包结束。**无错误码、无警告、无状态拒收日志**。
- 晴天在**第一环（`svc Play`）之后就断链**；彩虹六环齐全。
- ⚠️ **取证限定（必须说明，影响结论强度）**：`BROOKESIA_LOGD` **实际没有输出**——全日志零 `Params: url`，**连成功执行的彩虹也没有**。所以 `CONFIG_BROOKESIA_UTILS_LOG_LEVEL=1`(DEBUG) + `CONFIG_BROOKESIA_SERVICE_AUDIO_ENABLE_DEBUG_LOG=y` **对该模块未真正生效**（疑似只门控编译期宏，运行时级别仍 INFO）。
  ⇒ **不能用「无 LOGD」推断 `function_play` 未被调用**。本报告的断链判据改用 **LOGI 级的 `play_playlist_url_at_index`**（彩虹有、晴天无），这条是硬的。
  ⇒ 服务内部 `play_state_` / `pause_requested_` / `stop_for_pending_interrupt_` 的**确切值仍未直接读到**，0.1 的机制推导由代码 + LOGI 断链反证，**非直证**。要直证需开 TRACE 级。
- **TTS 占用输出通道不是拒收原因**：`205291 TTS output ready: vol=64` 说明当时 TTS 在用输出，但彩虹那次 Play（`152373`）同样在 TTS 期间（`153701` 才出 TTS 文本）却成功。差别只在**服务态 Idle vs Paused**。
- `240873 AFE WakeEnd` → `240875 Sleep` 是 **agent 自身空闲收尾**，不是我们触发（我们那条 `TTS finished …` 日志在 `207712` 之后没出现）⇒ 34 秒干等成立。

## 0.3 两条本地播放入口的延迟机制（外审质疑②成立）

| 入口 | 推迟到 Slept？ | 机制与行号 |
|---|---|---|
| **`mcp_play_local`** | ✅ 是 | `in_xz_turn = s_xz_paused_music`；为真则只写 `s_xz_pending = PendingXzAction::PLAY_LOCAL` + `s_xz_pending_idx = match`，**不调 `playLocalIndex`**；由 `onXiaozhiTurnFinished()`（`:2801`，Slept 触发）消费 |
| **`search_and_download` 本地捷径** | ❌ **否** | `mcp_search_and_download`（`:2878`）在 `:2905` 置 `s_xz_triggered_dl=true` 后**无条件** `startDownloadAndPlayNetTrack(0)`；捷径（`:2351-2363`）命中后**直接 `play_local_internal(local_match_idx, …)`**，**完全不看 `s_xz_paused_music`**，且 fix4 后在 `:2359` 提前清 `s_xz_triggered_dl`，`:2362` return |
| **下载完成起播** | ✅ 有门控 | `:2279` `bool voice_hold = (s_xz_paused_music \|\| s_voice_suspended_music)`；为真 → `s_xz_pending = PLAY_LOCAL` + `s_xz_pending_idx = saved_idx`（`:2281-2282`），否则 `start_now=true` → `:2298-2301` `prepare_codec_for_music()` + `svc_play_url(file://…)` |
| 电台开播 | ✅ 有门控 | `:2618` `voice_hold = (s_xz_paused_music \|\| s_voice_suspended_music \|\| job->gen != s_stream_gen \|\| !s_service_ready)` |

`mcp_play_local` 关键片段：

```cpp
bool in_xz_turn = false;
xSemaphoreTake(s_mtx, portMAX_DELAY);
s_req_switch_tab = 0;
in_xz_turn = s_xz_paused_music;
if (in_xz_turn) {
    s_xz_pending = PendingXzAction::PLAY_LOCAL;
    s_xz_pending_idx = match;
}
xSemaphoreGive(s_mtx);
if (!in_xz_turn) playLocalIndex(match);
```

`playLocalIndex` 只是薄封装：`return play_local_internal(idx, "", true);`

**⇒ 捷径是唯一绕过 `voice_hold` 的入口。** fix4 走 `play_local`（推迟到 Slept，`200682` Play）、fix5 走捷径（轮内 Awake 态 `204152` 直接 Play）——**两轮踩的是同一个底层缺陷的两个不同触发面，不是两个独立 bug**。外审「路径分裂」判断成立。

## 0.4 `Paused → 切新歌` 的合法底层操作序列

| 序列 | 可行性 | 依据 |
|---|---|---|
| `Stop` → 等 `Idle` | ❌ **死路** | `clean_up` 不迁状态（0.1）；且 `function_stop():233` 会清掉 pending 请求 |
| `Resume`（卡死态下） | ❌ 被忽略 | `audio_task:429-431`「ignore other events when not playing」 |
| **直接 `PLAY`** | ✅ 底层能救活 | `:414-421` → `:418` `set_state(PLAYING)` → break → 重新 `aplay`。**但服务在 Paused 态不发 PLAY**（走 pending 分支） |
| **`Resume` → 等 `Playing` 事件 → `Stop` → 等 `Idle` 事件 → `Play`** | ✅ 推导可行，**unverified（未上板实测）** | Resume 在 `aplay` 内循环 `:305-308` 被正确处理 → `:321` `set_state(PLAYING)` → 服务收 `Playing` ⇒ `play_state_=Playing`；此时 Stop → `clean_up` → state==PLAYING ⇒ 外层 `:434` `set_state(IDLE)` ✓ ⇒ 服务收 `Idle` ⇒ 再 `Play(interrupt)` 时 `should_stop_paused_playback=false` → `:189` `start_playlist` 直路 ✓ |

**结论：Brookesia 服务本身没有 bug**，是它依赖的底层 `esp-audio-player` 在「PAUSE 态收到 STOP」时不发 `Idle`。我们要么**绕开**（让服务在 Play 前不处于 Paused），要么**修底层**（走 `patches/` 幂等托管）。

**正常下载路径为什么历史上能work**：第一轮服务态是 `Idle`（无歌在播），`should_stop_paused_playback=false` ⇒ 直接 `start_playlist` ⇒ 发 PLAY ⇒ 成功。**不是「靠网络下载耗时白嫖等待窗」**——第二轮若走下载路径，`:2390` 的 `Stop` 同样会把底层卡在 PAUSE，下载完成后 `svc_play_url` 仍撞 pending 分支 ⇒ **下载路径在第二轮同样会失败**（此推论 unverified，本轮未实测下载路径的第二轮）。

---

# Step 1 · 第 4 轮改动设计（草案，**等放行再动代码**）

## ⚠️ 外审方案缺的必需一环

方向 1-3 把起播统一推迟到 Slept，**但 Slept 时服务仍是 `Paused`**（Awake 时 Pause 的，且没有任何事件把它带出来）。所以消费 pending 时 `Play(interrupt=1)` **照样撞同一个死锁**。

**必须补方向 5，否则第 4 轮必然再失败。**

## 改动清单（精确文件 / 函数 / 行号）

| # | 文件 / 函数 | 改动 | 对应方向 |
|---|---|---|---|
| **5** | **`patches/0004-esp-audio-player-stop-from-pause-idle.patch`** + `scripts/patch-deps.sh` | **根治底层**（**2026-12-04 已实测命中，勿再改**）：补丁实际落在 `audio_player.cpp` **`audio_task` 外层事件循环**的非播放分支 —— 在末尾 `else { // ignore other events when not playing }` 之前新增 `else if (AUDIO_PLAYER_REQUEST_STOP == audio_event.type)`，其中 `if (i->state == AUDIO_PLAYER_STATE_PAUSE) set_state(i, AUDIO_PLAYER_STATE_IDLE);`（补丁 hunk `@@ -426,6 +426,19 @@`）。**为何落点在外层**：`aplay()` 内层用 `xQueuePeek` 取事件、**不消费** STOP，停止请求会留到外层循环被本补丁消费；若把判断塞进 `aplay()` 内部则永远等不到该事件。约 13 行 | **已落地** |
| 1a | `music_backend_08.cpp` `startDownloadAndPlayNetTrack` 捷径（`:2351-2363`） | 命中时**不再直接 `play_local_internal`**；若 `s_xz_paused_music` 为真 → 写 `s_xz_pending=PLAY_LOCAL` + `s_xz_pending_idx=local_match_idx`，与 `mcp_play_local` 完全同构；为假才直接播 | 方向 1 |
| 1b | 同上 `:2341` / `:2359` / `:2415` | **摘除 fix4 加的 3 处 `s_xz_triggered_dl = false`**（改由方向 3 的回合级锁存接管，**禁止轮内清零**） | 方向 3 |
| 2 | `main.cpp` Slept 分支（`:304-320`） | 严格互斥二选一：有 pending 音乐命令 → 只让 `on_agent_voice_state(false)` 消费执行，**绝不 Resume**；无 pending 且 `g_music_was_paused_for_turn` → 才 Resume。**摘除 fix5 的 `&& !had_pending` 写法**，改用 3 的锁存标志 | 方向 2 |
| 3a | `main.cpp` Awake（`:294-303`） | 锁存 `g_music_was_paused_for_turn = g_local_playing.load()`。现有 `g_paused_by_voice` 语义已等价，建议**改名统一**而非新增第三个标志 | 方向 3 |
| 3b | `music_backend_08.cpp` 新增 `s_music_action_this_turn` + 导出 `hasMusicActionThisTurn()`；`music_player_08.cpp/.hpp` 加薄封装 | 任意音乐控制 MCP 命中即置位（`search_and_download` / `play_local` / `play_radio` / `control`）；**仅在 `onXiaozhiTurnFinished()`（`:2801`）末尾清零**，轮内/捷径一律不清 | 方向 3 |
| 3c | `main.cpp` Sleep 判据（`:335-340`） | 改为 `(g_music_was_paused_for_turn && g_user_spoke_after_agent) \|\| music_player_08::has_music_action_this_turn()`；**不再用瞬态 `g_local_playing` 与 `has_pending_voice_action()`** | 方向 3 |
| 4 | — | **电音本轮不动**，`request_mute` 相关代码保持现状 | 方向 4 |
| 6 | `sdkconfig.defaults` / `sdkconfig` | **保留 DEBUG 开关到验收通过**；建议同时开 `CONFIG_BROOKESIA_UTILS_LOG_LEVEL_TRACE=y`（本轮已证明 DEBUG 拿不到 `Params:`/`TRACE_GUARD`，第 4 轮若要直证服务内部状态必须 TRACE） | 取证需要 |
| 7 | `main.cpp` / `music_backend_08.cpp` | **保留** fixB 的 per-turn 门控（`g_agent_spoke_this_turn` / `g_user_spoke_after_agent`）与 fix4 的 Slept UI 态 `else` 分支（`:310-315`） | 外审裁定 1 |

## 方向 5 的两个候选（待裁定）

### 5B（推荐）：底层补丁

```c
/* audio_player.cpp:311-314 原代码 */
if ((AUDIO_PLAYER_REQUEST_STOP == audio_event.type) ||
    (AUDIO_PLAYER_REQUEST_PLAY == audio_event.type)) {
    ret = ESP_OK;
    goto clean_up;
}

/* 拟改为 */
if (AUDIO_PLAYER_REQUEST_STOP == audio_event.type) {
    xQueueReceive(i->event_queue, &audio_event, 0);          /* 消费掉，原代码漏了 */
    if (i->state == AUDIO_PLAYER_STATE_PAUSE) {
        set_state(i, AUDIO_PLAYER_STATE_IDLE);               /* PAUSE 态补迁 IDLE，发回调 */
    }
    ret = ESP_OK;
    goto clean_up;
}
if (AUDIO_PLAYER_REQUEST_PLAY == audio_event.type) {
    ret = ESP_OK;
    goto clean_up;                                           /* PLAY 支保持原样 */
}
```

- **优点**：改 ~5 行、根治所有入口（本地捷径 / play_local / 下载完成 / 电台）、不需要在我们层引入阻塞等待或额外状态机。
- **安全性论证**：`state==PLAYING` 时**不动**（仍由外层 `:434` 迁 IDLE，保持 `COMPLETED_PLAYING_NEXT` 语义不变）；只在 `state==PAUSE` 时补迁，正是缺陷态。PLAY 支不改 ⇒ 不会多发 Idle ⇒ 不触发 auto-next。
- **代价**：动 managed 组件，须按 AGENTS.md 走 `patches/NNNN-*.patch` + `scripts/patch-deps.sh` 幂等托管（现有 3 处补丁之后追加第 4 处）；长久之计是向上游 `chmorgan/esp-audio-player` 提 issue/PR。
- **风险**：`set_state(IDLE)` 会同步 dispatch 回调 → `glue_audio.cpp:178-182` → 服务 `on_playback_event(Idle)`，**回调上下文是音频解码任务**，需确认服务在该上下文里 `start_pending_interrupt_playback_after_idle()` → `start_playlist` → `audio_player_play()` 不会自死锁（`xQueueSend` 到同一队列，深度 4，非阻塞 ⇒ 推导安全，**unverified**）。

### 5A：不动底层，我们层插解暂停序列

`svc_play_url` 前置：若服务态为 Paused → `Resume` → 等 `Playing` 事件（带超时）→ `Stop` → 等 `Idle` 事件（带超时）→ 再 `Play`。

- **优点**：不碰 managed 组件。
- **代价**：需服务态缓存（可由 `onPlaybackStateChanged` 维护 `s_paused`）+ 两次带超时的异步等待；**严禁在 LVGL 线程阻塞**（AGENTS.md 红线），必须放后台任务或改异步状态机 ⇒ 实现复杂度与竞态面明显更大；序列本身 **unverified**。

## 验收判据（第 4 轮）

第二轮点歌后必须出现**完整六环**：

1. `[DIAG] svc Play(interrupt=1,…) url=…新歌`
2. **`SvcAudio: [audio_playback.cpp:0342] (play_playlist_url_at_index) : Playing … 新歌`** ← 本轮断链点
3. `board_audio: opening file '…'`
4. `board_audio: Playing '…'` + `hal_glue: Playback play file … -> ESP_OK`
5. `[DIAG] PlayStateChanged <- 'Playing'`
6. `Applied volume: 64` + `I2S TX underrun diag … delta=0`（起播尖峰后收敛到 0）

并且：
- `TTS finished … returning agent to Slept` **只在 MCP 音乐动作之后**出现，不在问候语之后
- **无 34 秒干等**（TTS 结束到 Sleep 应在秒级）
- 内部 DMA 稳态 `free ≥ 60 KB`、`largest ≥ 32 KB`
- 零 panic / abort / assert

## 本轮明确不做

- 不改任何代码、不编译、不烧录、不回滚仓库（外审指令）
- 不整块 `git checkout` 丢弃 3 个未提交文件、不提交
- 不处理起播电音（方向 4 剥离）
- 不建 IDF v6.1.2 盯发布 cron
- 不跑 Vault 同步 / 双审计 / NAS 备份

---

# 导出范围声明

## 已导出（本文含）

- Step 0 四项查证的完整结论，含逐层调用链、关键代码原文片段、精确行号
- 底层缺陷的完整机制推导（`clean_up` 无状态迁移 → 外层 `portMAX_DELAY` 阻塞 → STOP/RESUME 被忽略 → IDLE 永不发）
- `music-fix5.log` 三段原始日志照录（204152 前后、240800-241500、彩虹成功链对照）
- 两条本地入口 + 下载完成 + 电台共 4 个起播入口的延迟机制对照
- `Paused → 切新歌` 四种序列的可行性判定与依据
- 第 4 轮改动清单（8 项，精确文件/函数/行号）+ 方向 5 两候选的完整权衡与拟改代码
- 验收判据六环 + 本轮明确不做清单
- 正式撤回的错误归因（「Resume 搅乱底层」）

## 有意不导（及原因）

- **Part 1 依赖审计与 A 批升级的全部细节**：已在前一份文档 `2026-12-04-deps-audit-and-music-round2-debug.md` 完整导出并获外审签收，本文不重复。
- **fixB / fix4 / fix5 三轮的逐轮改动明细**：同上，已在前一份文档 §2.2；本文只引用其结论与需摘除/保留的部分。
- **其余 4 个非生产工程的审计明细**：用户明确只关注生产主线。
- **历史旧日志**（`~/workspace/qq-*.log`、`smoke-serial-v*.log` 等约 150 个）：非本轮产物。

## 漏掉的 / 未取证的（显式标注）

| 项 | 状态 | 影响 |
|---|---|---|
| 服务内部 `play_state_` / `pause_requested_` / `stop_for_pending_interrupt_` 的**确切值** | **未直证**。DEBUG 级实测未生效（全日志零 `Params: url`，连成功的彩虹也没有）；机制由代码 + LOGI 断链反证 | 要直证需开 `BROOKESIA_UTILS_LOG_LEVEL_TRACE`，第 4 轮建议一并开 |
| `Resume → Playing → Stop → Idle → Play` 序列 | **unverified**（纯代码推导，未上板） | 5A 方案的前提，未实测 |
| 5B 补丁后回调上下文是否自死锁 | **unverified**（推导安全：`xQueueSend` 非阻塞、队列深度 4） | 5B 的主要风险点，需上板验证 |
| 第二轮走**下载路径**（非本地捷径）是否同样失败 | **unverified**（本轮两次复现都命中本地捷径） | 影响「根治所有入口」的断言强度 |
| `PLAY` 在 PAUSE 态救活后是否残留旧 `fp`/解码器状态 | **未查证**（`clean_up` 后 `:461-462` 会 `fclose`/`close`，推导干净） | 5B 的次要风险 |
| 长期不进 Slept 对后续唤醒转发的影响 | **unverified**（`base.cpp:996` 检查 `Slept` 就绪） | 方向 3 修好干等后应消失 |
| 起播电音（`request_mute` 无 PCM 流动时能否生效） | **未查证**，本轮按方向 4 剥离 | 留待下一轮 |
| UI 语音态卡 Listening 的屏幕实证 | **未截图对比**（代码路径确证 + 症状吻合） | fix4 的 D2 修复效果需屏幕确认 |

---

# 附录 · 关键代码位置索引（本轮新增/核实）

| 主题 | 位置 |
|---|---|
| 服务 `function_play` | `managed_components/espressif__brookesia_service_audio/src/audio_playback.cpp:80-97` |
| 服务 `submit_playback_request` | 同上 `:133-161` |
| **服务 interrupt 延迟起播分支** | 同上 **`:164-192`**（判据 `:168`，挂 pending `:177-178`，`stop()` `:181`，提前 return `:185`，直路 `:189`） |
| 服务 `function_pause` / `function_resume` / `function_stop` | 同上 `:195-208` / `:211-225` / `:228-240`（**`:233` 清 pending**） |
| 服务 `start_pending_interrupt_playback_after_idle` | 同上 `:280-292` |
| 服务实际起播日志点（LOGI，断链判据） | 同上 **`:342`**（`BROOKESIA_LOGI` 宏 invocation 行，运行时日志显示 `audio_playback.cpp:0342`；格式串在 `:343`）`play_playlist_url_at_index` |
| 服务 `on_playback_event` / Idle→起播 pending | 同上 `:523-556`（**`:554`**） |
| 服务 `on_start` 注册底层回调 | 同上 `:37-52` |
| glue `Playback::player_cb`（事件→PlayState 映射） | `components/hal_glue/glue_audio.cpp:162-185` |
| glue `Playback::pause/resume/stop` | 同上 **`:263-265`** |
| glue `Playback::play`（本地文件分支） | 同上 `:187-262`（`:255-256` `board_player_play_file` + LOGI） |
| board 层注册回调 / 播放 | `components/board/src/board_audio.c:194`（`audio_callback`）、`:218`（register）、`:278-320`（`board_player_play_file`，`:284` opening file、`:309` Playing、`:311` `audio_player_play`） |
| **底层 `aplay()` 解码循环** | `managed_components/chmorgan__esp-audio-player/audio_player.cpp:247-393` |
| 底层 PAUSE 内循环 / RESUME 处理 | 同上 `:292-303` / `:305-308` |
| **底层 STOP\|\|PLAY → clean_up（漏消费事件）** | 同上 **`:311-314`** |
| **底层 `clean_up:` 无状态迁移（真因）** | 同上 **`:391-393`** |
| 底层 `audio_task` 外层循环 / delay 判据 | 同上 `:399-438`（**`:407`** delay、**`:414-421`** PLAY 救活、**`:429-431`** 忽略其它事件、**`:434-435`** 只在 PLAYING 迁 IDLE） |
| 底层 `set_state` / `dispatch_callback` | 同上 `:175-197` |
| 底层 `audio_send_event`（非阻塞、深度 4） | 同上 `:467-477`、`:554` |
| 底层 `audio_instance_stop/pause/resume` | 同上 `:490-515` |
| 底层 legacy 全局 API / `g_instance` | 同上 `:648-673`、`:110`、`:681` |
| 状态枚举（IDLE=0, PLAYING=1, PAUSE=2, SHUTDOWN=3） | `managed_components/chmorgan__esp-audio-player/include/audio_player.h:62-66` |
| `mcp_play_local`（推迟到 Slept 的正例） | `components/music_player_08/music_backend_08.cpp:2963`（`in_xz_turn = s_xz_paused_music` 段） |
| `mcp_search_and_download` | 同上 `:2878`（置标志 `:2905`） |
| **本地捷径（绕过 voice_hold）** | 同上 **`:2351-2363`**（`:2359` 提前清零、`:2362` return） |
| `play_local_internal` | 同上 `:1757` |
| `playLocalIndex` | 同上 `:1796`（薄封装 → `play_local_internal`） |
| `onXiaozhiTurnFinished` | 同上 `:2801` |
| `hasPendingXzAction` | 同上 `:2792-2799`（`:2796` 或上 `s_xz_triggered_dl`） |
| 下载完成 `voice_hold` | 同上 `:2279-2304` |
| 电台 `voice_hold` | 同上 `:2618` |
| 正常路径 mute + Stop | 同上 `:2389` / `:2390` |
| `PendingXzAction` 枚举 | 同上 `:636-646` |
| Sleep 判据（现行） | `main/main.cpp:335-340`（订阅 `:325`） |
| Slept 分支 / Resume / UI 态 | `main/main.cpp:304-320` |
| Awake 分支 / Pause / `g_paused_by_voice` | `main/main.cpp:294-303` |
| `g_local_playing` 真实来源 | `main/main.cpp:258-280` |

# 附录 · 取证命令（只读，可复跑）

```bash
# 底层缺陷三处关键行
sed -n '283,320p;391,393p;399,438p' \
  firmware/tablet-os/managed_components/chmorgan__esp-audio-player/audio_player.cpp

# aplay 全函数内的状态/回调点（应只有 3 处）
awk 'NR>=247 && NR<=393 && /set_state|dispatch_callback/ {print NR": "$0}' \
  firmware/tablet-os/managed_components/chmorgan__esp-audio-player/audio_player.cpp

# 服务 interrupt 分支与 Idle→起播
sed -n '164,192p;228,240p;523,556p' \
  firmware/tablet-os/managed_components/espressif__brookesia_service_audio/src/audio_playback.cpp

# 日志断链判据（LOGI 级，彩虹有、晴天无）
grep -an "play_playlist_url_at_index" ~/workspace/music-fix5.log
grep -anE "SvcAudio|board_audio|hal_glue: Playback" ~/workspace/music-fix5.log

# DEBUG 级是否真生效（应为空 ⇒ 未生效）
grep -anE "Params: url|Params: urls" ~/workspace/music-fix5.log
```

---

## 下一轮待办（2026-12-04 外审裁定：本轮不动，不扩大范围）

1. **电台流 `unknown file type` 后自动连跳本地**
   - 实测：`276960 Play 电台 http://lhttp-hw.qtfm.cn/live/1260/64k.mp3` → `278409 Playing` → `278904 E audio: unknown file type, cleaning up` → `278908 Idle` → `287784 svc Play 彩虹`（8.9 s 后）→ `293562 svc Play 后会无期`（又 5.8 s）。
   - 第二次复现 `449781/452856/453075/453078` 却**没有**自动切 ⇒ 行为不一致。
   - 归属：**非本轮引入**（`unknown file type` 来自底层 `audio_player.cpp:279`；电台起播路径改前改后都在 `svc_play_url` 后立刻清 suppress）。
   - **unverified**：`293562` 那次中间**无 Idle 事件**却起了新歌 ⇒ 不是 auto-next（Idle 驱动），是另一条入口调了 `svc_play_url`，根因未查。
   - 另需查：`s_src_kind=RADIO` 为何能满足只含 `LOCAL`/`NET_STREAM_DL` 的 auto-next 判据。

2. **`507006` 一次无来源的 `svc Stop` + `(playing)` 标签疑似陈旧**
   - 实测：`498743 Idle` 之后 8.3 s 出现 `507006 svc Stop`（无 Chat role、无 MCP 调用），随后 `507833 underrun diag delta=2880 (playing)`，但**全程无 `svc Play`**，到 `536519 Sleep` 都无误起播。
   - 疑点：`s_playing` 与实际静音态不符；Stop 的发起方未定位。
   - **unverified**，根因未查。

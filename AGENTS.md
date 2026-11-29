# AGENTS.md · ESP32-P4 平板开发库入口

> 面向所有接入本仓库的智能体与开发者。完整项目文档、组件基线、硬件踩坑表与里程碑记录见知识库：
> - `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/DEV-GUIDE.md`
> - `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/manifest.md`
> - `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/hermes-terminal-app.md`
> - `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/music-player-app.md`
> - `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/firmware-components.md`

---

## 1. 真实代码仓与源码地图

- **工程总仓 (`~/workspace/esp32p4-touch-lcd-7`, `master`)**：IDF 环境脚本（`scripts/env.sh`）、编译/补丁/烧录/备份脚手架、原型（`docs/hermes-terminal-proto.html`、`docs/music-player-current-ui.html`）。
- **现役固件仓 (`~/workspace/esp32p4-touch-lcd-7/upstream/board-repo`, 分支 `gulong/hermes-cockpit`)**：主工程在 `examples/factory/brookesia/`（勿改上游 `main`）：
  - **Hermes 座舱**：`components/hermes_terminal/`（`hermes_terminal.cpp`、`google_pinyin_engine.cpp`）+ `components/libgooglepinyin/`
  - **MusicPlayer 音乐电台**：`components/MusicPlayer/`（`MusicPlayer.cpp`、`music_backend.cpp`、`music_xiaozhi.cpp`）+ `components/XiaozhiApp/`（`XiaozhiDeveloperTools.cpp`、`XiaozhiAudioProcessor.cpp`）
  - **共享底座**：`components/board/`（`board_audio.c`、`board_codec.c`、`board_font.c`、`board_wifi.c`）
- **主机桥接仓 (`~/workspace/hermes-voice-bridge`, `main`)**：`:8643` systemd user socket 激活桥接服务（`bridge.py` + `cards.json` + `music_service.py`）。

---

## 2. 标准 6 步开发与运维命令

```bash
# 1. 编译现役座舱固件（IDF v5.5.6 + patch-cockpit-deps.sh 3 处补丁 + 密钥 0 泄漏扫描）
bash ~/workspace/esp32p4-touch-lcd-7/scripts/build-cockpit.sh

# 2. 仅烧录 0x200000 app 槽（默认 esptool @flash_app_args；加 --idf 回退 idf.py）
bash ~/workspace/esp32p4-touch-lcd-7/scripts/flash-cockpit.sh

# 3. 改完主机 bridge.py / cards.json 后热更新（平板免重烧）
~/workspace/hermes-voice-bridge/.venv/bin/python -m py_compile ~/workspace/hermes-voice-bridge/bridge.py
systemctl --user restart hermes-voice-bridge.service
curl -fsS http://127.0.0.1:8643/health

# 4. 串口（2000000 bps /dev/ttyACM0）与网络验收
ping -c 5 192.168.5.49

# 5. 提交三仓与同步 Vault 后，一键备份三仓 git bundle + 最新 3 档固件到 NAS
bash ~/workspace/esp32p4-touch-lcd-7/scripts/backup-to-nas.sh
```

**NAS 换机全量恢复源码**：
```bash
git clone /mnt/nas/nas/nas/linux/esp32p4-backup/git-bundles/esp32p4-touch-lcd-7.bundle ~/workspace/esp32p4-touch-lcd-7
git clone /mnt/nas/nas/nas/linux/esp32p4-backup/git-bundles/board-repo.bundle ~/workspace/esp32p4-touch-lcd-7/upstream/board-repo
git -C ~/workspace/esp32p4-touch-lcd-7/upstream/board-repo checkout gulong/hermes-cockpit
git clone /mnt/nas/nas/nas/linux/esp32p4-backup/git-bundles/hermes-voice-bridge.bundle ~/workspace/hermes-voice-bridge
```

---

## 3. 核心红线

1. **硬件与补丁**：ESP32-P4 **rev v3.2** + 7 寸 **ILI9881C**（`720×1280`）+ **GT9271** + **ES8311/ES7210**；3 处仓外补丁由 `scripts/patch-cockpit-deps.sh` 在编译前自动校验/应用（`ppa_srm.c` DIG-734、`dev_lcd_touch_sub_i2c.c` 50ms、`periph_i2s.c` DMA 6→12）。
2. **禁止密钥进 `.bin`**：`API_SERVER_KEY` / `DASHSCOPE_API_KEY` 仅留 `~/.hermes/.env`，板端开机经局域网白名单 `/config` 注入 NVS；每次编译必确认 `Secret scan: 0 hits (OK)`。
3. **禁止改 `partitions.csv` 或碰 `nvs`/`storage`/`dict` 分区**：`factory` `10 MB`，30px 中文字体走 `board_font.c` 共享 SPIFFS `font.bin`，词典 `dict_pinyin.dat` 放 `0x1200000` `dict` 分区并用 `esp_partition_read` 读入 PSRAM（Quad Flash `esp_partition_mmap` 有 16 MB 门禁），`gp_ime_init()` 初始化后注销 `/ime` VFS 释放拷贝。
4. **LVGL 9.6 线程安全**：禁止在后台 FreeRTOS 任务调用 `lv_*`，全部经状态/快照字段交由主线程 `lv_timer` 节流刷新。
5. **PSRAM 任务栈与安全回收**：大栈工作任务统一经 `board_psram_task_create()` 创建，退出调 `board_psram_task_exit()` 交 `psram_reaper_task` 回收（禁止直接 `vTaskDeleteWithCaps(NULL)`）；PSRAM 栈任务严禁碰关 cache 的 flash 操作（AFE 拆除走内部 RAM 栈 `afe_teardown_task`）。
6. **48 kHz 全双工共享总线与硬件 JPEG**：`board_audio_is_duplex_48k_mode()` 生效期间严禁调用 `board_codec_dev_stop()`（仅纯 `own_codec` 16 kHz 模式允许）；音频输出绑 core 1；封面必须走硬件 JPEG `esp_driver_jpeg` + 64B 对齐 PSRAM `setvbuf`（禁 `esp_new_jpeg` 软解打穿内部 DMA 池）。
7. **Wi-Fi 低延迟与桥接保护**：`board_wifi.c` 每次 `STA_GOT_IP` 异步通过 `wifi_ps_off_task` 设 `WIFI_PS_NONE` 并巡检兜底；短接口 `8–10s` 超时且解耦同步锁；`bridge.py` 强制 `ALLOWED_CLIENT_IPS`、线程局部 Session、`Content-Length` 守卫与 `_in_flight` 保护。
8. **内部 DMA 内存余量**：partial draw buffer 硬编码内部 RAM，adapter 0.8.0 起按旋转后逻辑宽 1280 分配（0.7.9 按面板宽 720），`buffer_height 50` 单块 128KB 挤干内部 DMA 池 ⇒ `esp-aes` TLS 描述符分配必败、MusicPlayer 云连接永久 CONNECTING（音频/显示全正常）。现役钉住 `disp_cfg.profile.buffer_height = 25`（64KB，`44ed757`）；新增内部 RAM 大户前插桩 `heap_caps_get_free_size/largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA)` 定量；串口签名 `esp-aes: Failed to allocate memory for the array of DMA descriptors`，「正在连接」卡死先抓 2Mbps 串口。
9. **回写规范**：里程碑完成后先本地提交各代码仓，归档 `.bin` + `SHA256SUMS` 至 `~/workspace/firmware-archive/`，再同步知识库并跑通 `vault_audit_v2.py --live` 与 `vault-link-audit.py --all --strict` 后提交 Vault（不在 Vault 复制源码），最后执行 `scripts/backup-to-nas.sh`。

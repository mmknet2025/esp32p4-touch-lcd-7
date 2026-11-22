# AGENTS.md · ESP32-P4 平板开发库入口

> 面向所有接入本仓库的智能体与开发者。完整项目文档、硬件踩坑表与里程碑记录见知识库：
> `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/DEV-GUIDE.md`、`manifest.md`、`hermes-terminal-app.md` 与 `music-player-app.md`。

## 1. 仓库分工

- **本仓 (`~/workspace/esp32p4-touch-lcd-7`, `master`)**：环境脚本、编译/烧录脚手架、LVGL 基线与文档。
- **现役座舱固件仓 (`upstream/board-repo`, 分支 `gulong/hermes-cockpit`)**：Brookesia 7 寸横屏 Hermes 座舱固件，核心组件在 `examples/factory/brookesia/components/hermes_terminal/hermes_terminal.cpp`（勿改动上游 `main`）。
- **主机桥接仓 (`~/workspace/hermes-voice-bridge`, `main`)**：`:8643` systemd socket 激活桥接服务（`bridge.py` + `cards.json`）。

## 2. 一键命令

```bash
# 编译现役座舱固件 + 自动扫描密钥 0 泄漏
bash scripts/build-cockpit.sh

# 烧录到平板（自动检查 /dev/ttyACM0 并切 dialout 组）
bash scripts/flash-cockpit.sh
```

## 3. 核心红线

1. 芯片为 **ESP32-P4 rev v3.2** + 7 寸 **ILI9881C**（`720×1280`）+ **GT9271** 触摸 + **ES8311/ES7210** 音频。
2. **禁止密钥进 `.bin`**（`API_SERVER_KEY` / `DASHSCOPE_API_KEY` 仅留 `~/.hermes/.env`，板端经局域网白名单 `/config` 注入 NVS）。
3. `factory` 分区 `10 MB`（现役约 `8.2 MB`，剩余 `22%`），大字体放 SPIFFS，全拼词典 `dict_pinyin.dat` 放独立 `dict` 分区（`0x1200000`，2 MB）；**Quad Flash 运行时 `esp_partition_mmap` 有 16 MB（24-bit）门禁**，超过 `0x1000000` 的分区必须用 `esp_partition_read` 读入 PSRAM，禁止 `mmap`。
4. 禁止在非 LVGL 主线程调用 `lv_*`；所有跨线程 UI 更新经状态变量交由 `lv_timer` 刷新。
5. **Wi-Fi 低延迟、超时分级与 SDIO/语音红线**：`board_wifi.c` 每次 `STA_GOT_IP` 异步调 `esp_wifi_set_ps(WIFI_PS_NONE)` 且 `hermes_terminal.cpp` 按 `esp_wifi_get_ps()` 巡检兜底（禁一次性静态锁死）；短接口默认 `8–10s` 超时、后台同步用独立 `s_sync_busy`（禁占 `s_busy`）；严禁在高频 `lv_timer` 调同步 `esp_wifi_sta_get_ap_info()`（须节流 ≥10s 且避开活跃期）；录音结束须立即 `board_codec_dev_stop()`，弃流用 `SO_LINGER{1,0}` 发 TCP RST。
6. 指令舱支持 2×3 最多 6 张动态卡（主机 `~/workspace/hermes-voice-bridge/cards.json` 热更新，含「完全升级」「知识库审计」）；里程碑完成后先提交代码仓，再回写 `~/Gulong_Vault/40_Projects/ESP32-P4-WIFI6-Touch-LCD-7/manifest.md`、`DEV-GUIDE.md` 与 `~/Gulong_Vault/log.md`（不在 Vault 复制整份源码）。

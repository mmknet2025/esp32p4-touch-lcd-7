# managed_components 与 IDF 本地补丁（由 scripts/patch-deps.sh 幂等托管）

现役工程 `firmware/tablet-os/` 的 `managed_components` 被 gitignore，新检出或重新拉取组件后运行 `bash scripts/patch-deps.sh`（`scripts/build.sh` 会自动先执行）即可幂等校验并应用全部 **5 处必需补丁**：

1. **`0001-agent_manager-reconfigure-decoder-rate.patch`（v2）**
   - 组件：`espressif__brookesia_agent_manager`（`base.hpp`）
   - 内容：`protected` 助手 `reconfigure_decoder_rate(uint32_t)`，仅在有效采样率与变化时调整 `audio_config_.decoder.general.sample_rate`，并检查 `is_decoder_running()` 后再 `stop/start_audio_decoder`，避免空指针/无效句柄风险。
   - 重放：`cd firmware/tablet-os && git apply patches/0001-agent_manager-reconfigure-decoder-rate.patch`（或由 `scripts/patch-deps.sh` 自动托管）。

2. **`0004-esp-audio-player-pause-to-stop-idle.patch`**
   - 组件：`chmorgan__esp-audio-player`
   - 内容：允许处于 `PAUSE` 状态时调用 `audio_player_stop()` 直接切回 `IDLE` 并触发状态回调。

3. **内联补丁 A：`dev_lcd_touch_sub_i2c.c`（GT911/GT9271 I2C 50 ms 超时）**
   - 组件：`espressif__esp_board_manager`
   - 内容：将 `transaction_timeout_ms <= 0` 修正为 `50`，防止触摸 I2C 无限期等待阻塞 LVGL。

4. **内联补丁 B：`periph_i2s.c`（I2S TX DMA 描述符 6→12）**
   - 组件：`espressif__esp_board_manager`
   - 内容：将 TX DMA 描述符数由 6 扩至 12（30 ms→60 ms 余量），抑制高负载下的 I2S 欠载。

5. **IDF v6.1.1 补丁：`$IDF_PATH/components/esp_driver_ppa/src/ppa_srm.c`（`espressif/esp-idf#19462`）**
   - 内容：将 `block_h_aligned < 12` 边界判断修复为 `<= 12`，解决 12×128-bit FIFO 边界下 `bypass_mb_order` 漏判导致的偶发 PPA SRM 硬件挂死。

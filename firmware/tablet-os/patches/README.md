# managed_components 本地补丁（managed_components 被 gitignore，新检出需重放）

## 0001-agent_manager-reconfigure-decoder-rate.patch
- 组件：espressif__brookesia_agent_manager（base.hpp）
- 内容：protected 助手 `reconfigure_decoder_rate(uint32_t)`，改 audio_config_.decoder.general.sample_rate + stop/start_audio_decoder。
- 用途：TTS decoder 按云端协商采样率（24k）动态重配；agent_xiaozhi AUDIO_CHANNEL_OPENED 调用。
- 原因：audio_config_/start_audio_decoder/stop_audio_decoder 在 Base 是 private，派生类需 protected 助手访问。
- 重放：`cd examples/smoke/brookesia08-smoke && git apply patches/0001-agent_manager-reconfigure-decoder-rate.patch`
  （或 `patch -p1 < patches/0001-...patch`；若组件版本变动致上下文偏移，按 patch 内容手工插入 protected 段）。
- 长期宜向上游提 issue 请求公开 decoder 重配接口，一劳永逸。

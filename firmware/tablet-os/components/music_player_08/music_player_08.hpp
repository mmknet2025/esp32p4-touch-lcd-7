#pragma once

#include <functional>
#include <string>

namespace music_player_08 {

void init_service();
bool register_mcp_tools();
void on_audio_playback_state_changed(const std::string &state);
void on_agent_voice_state(bool voice_active);
void set_voice_ducking(bool enabled);
bool has_pending_voice_action();
bool has_music_action_this_turn();

// 以下在 LVGL 锁/线程内调用（懒创建 + show/hide 不销毁）
void set_callbacks(std::function<void()> on_to_mini,
                   std::function<void()> on_minimize,
                   std::function<void()> on_close);
bool show();
void hide();
void close_and_stop();
bool is_visible();
bool is_running();

// 供桌面小音乐卡 / 控制中心联动调用
void toggle_play_pause();
void play_next();
void play_prev();
void set_volume(int vol);
void set_brightness(int pct);
bool get_now_playing(bool &playing, std::string &title, std::string &artist);
bool get_cover_art(uint32_t &rev, const uint8_t *&rgb565, int &w, int &h, int *out_slot = nullptr);
void release_shell_cover_slot();

}  // namespace music_player_08

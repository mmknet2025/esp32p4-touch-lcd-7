#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include "lvgl.h"

namespace ui_shell {

enum class VoiceState {
    Booting,
    Slept,
    Listening,
    Speaking,
    LocalPlaying,
};

struct Actions {
    std::function<void()> on_open_hermes;
    std::function<void()> on_open_music;
    std::function<void()> on_go_home;
    std::function<void()> on_wake_or_interrupt;
    std::function<void()> on_sleep;
    std::function<void(int)> on_volume_change;
    std::function<void()> on_media_prev;
    std::function<void()> on_media_toggle;
    std::function<void()> on_media_next;
    std::function<void(bool)> on_mic_mute_toggle;
    std::function<void(bool)> on_ducking_toggle;
    std::function<void(bool)> on_chime_toggle;
};

bool init(lv_display_t *disp, const lv_font_t *zh_font, Actions actions);

void set_boot_status(const std::string &text);
void set_voice_state(VoiceState state);
void set_caption(const std::string &prefix, const std::string &text);
void set_emote(const std::string &emote);
void set_playback_state(const std::string &state);
void set_dma_stats(uint32_t free_bytes, uint32_t largest_bytes);
void set_now_playing(bool playing, const std::string &title, const std::string &artist);
void set_app_running(bool hermes_running, bool music_running);
void set_mini_music_visible(bool visible);
void show_toast(const std::string &msg);
void sync_music_cover(const uint8_t *src_rgb565, int src_w, int src_h);
void flush_pending_actions();

}  // namespace ui_shell

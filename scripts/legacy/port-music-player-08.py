#!/usr/bin/env python3
"""[DEPRECATED / 历史一次性迁移脚本，已完成迁移至 firmware/tablet-os/components/music_player_08/]
Port production MusicPlayer to brookesia08-smoke components/music_player_08/."""

from pathlib import Path
import re

REPO = Path("/home/mmknet/workspace/esp32p4-touch-lcd-7/upstream/board-repo")
SRC_DIR = REPO / "examples/factory/brookesia/components/MusicPlayer"
DST_DIR = REPO / "examples/smoke/brookesia08-smoke/components/music_player_08"


def port_backend():
    txt = (SRC_DIR / "music_backend.cpp").read_text(encoding="utf-8")

    # 1. Replace includes
    txt = txt.replace('#include "music_backend.hpp"\n#include "music_xiaozhi.hpp"',
                      '#include "music_backend_08.hpp"\n#include "brookesia/service_manager.hpp"\n#include "brookesia/service_helper/media/audio.hpp"\n#include "brookesia/agent_xiaozhi.hpp"\n#include "brookesia/mcp_utils/mcp_utils.hpp"')

    # 2. Remove unused music_xz calls & audio_player_* direct calls
    txt = txt.replace("    music_xz::setMusicPlaying(active);\n", "")
    txt = txt.replace("    music_xz::suspendHardware(true);\n", "")
    txt = txt.replace("    music_xz::suspendHardware(false);\n", "")
    txt = txt.replace("    music_xz::start();\n", "")
    txt = txt.replace("    music_xz::stop();\n", "")
    txt = txt.replace("    board_music_register_voice_hook(on_external_voice_hook);\n", "")
    txt = txt.replace("    board_music_register_mcp_ops(&get_music_mcp_ops());\n", "")
    txt = txt.replace("    board_music_register_voice_hook(nullptr);\n", "")
    txt = txt.replace("    board_music_register_mcp_ops(nullptr);\n", "")
    txt = txt.replace("    board_player_restore_music_fs();\n", "")

    # 3. Inject 0.8 AudioPlayback service helpers right before sync_global_now_playing_locked or namespace music_svc
    svc_helpers = '''
using namespace esp_brookesia;

static bool svc_play_url(const std::string &url)
{
    auto &sm = service::ServiceManager::get_instance();
    auto svc = sm.get_service(std::string(service::helper::Audio::PLAYBACK_NAME));
    if (!svc) {
        ESP_LOGW("music_backend", "AudioPlayback service unavailable");
        return false;
    }
    boost::json::object cfg;
    cfg["interrupt"] = true;
    cfg["only_if_idle"] = false;
    boost::json::object params;
    params["Url"] = url;
    params["Config"] = cfg;
    svc->call_function_async("Play", params);
    return true;
}

static void svc_simple_ctrl(const char *fn)
{
    auto &sm = service::ServiceManager::get_instance();
    auto svc = sm.get_service(std::string(service::helper::Audio::PLAYBACK_NAME));
    if (svc) svc->call_function_async(fn, boost::json::object{});
}

static void svc_set_volume(int vol)
{
    auto &sm = service::ServiceManager::get_instance();
    auto svc = sm.get_service(std::string(service::helper::Audio::PLAYBACK_NAME));
    if (svc) {
        boost::json::object params;
        params["Volume"] = static_cast<double>(vol);
        svc->call_function_async("SetVolume", params);
    }
}
'''
    txt = txt.replace("namespace music_svc {", svc_helpers + "\nnamespace music_svc {", 1)

    # 4. Remove s_voice_state / s_voice_hint / s_ai_caption / s_xz_badge / s_voice_stop_req
    for pattern in [
        r"static VoiceState s_voice_state[^\n]*\n",
        r"static std::string s_voice_hint[^\n]*\n",
        r"static std::string s_ai_caption[^\n]*\n",
        r"static std::string s_xz_badge[^\n]*\n",
        r"static std::atomic<bool> s_voice_stop_req[^\n]*\n",
    ]:
        txt = re.sub(pattern, "", txt)

    # 5. Replace init/shutdown board_player calls
    txt = txt.replace(
        "    esp_err_t ret = board_player_init();\n"
        "    if (ret != ESP_OK) {\n"
        "        ESP_LOGE(TAG, \"board_player_init failed: %s\", esp_err_to_name(ret));\n"
        "        return false;\n"
        "    }",
        "    /* AudioPlayback service owns board_player_init() in Brookesia 0.8 */"
    )
    txt = txt.replace("    board_player_register_callback(on_audio_player_cb, nullptr);\n", "")
    txt = txt.replace("    audio_player_stop();\n", "    svc_simple_ctrl(\"Stop\");\n")
    txt = txt.replace("    audio_player_pause();\n", "    svc_simple_ctrl(\"Pause\");\n")
    txt = txt.replace("    audio_player_resume();\n", "    svc_simple_ctrl(\"Resume\");\n")
    txt = txt.replace("    board_player_del();\n", "")
    txt = txt.replace("    board_codec_dev_stop();\n", "")

    # 6. Replace background_monitor_task internal stack with PSRAM stack
    txt = txt.replace(
        'xTaskCreate(background_monitor_task, "music_mon", 8192, nullptr, 4, &s_adv_task);',
        'board_psram_task_create(background_monitor_task, "music_mon", 8192, nullptr, 4, &s_adv_task, tskNO_AFFINITY);'
    )

    # 7. Replace play_local_internal board_player_play_file with svc_play_url("file://" + t.path)
    txt = txt.replace(
        "    prepare_codec_for_music();\n    esp_err_t ret = board_player_play_file(t.path.c_str());",
        "    prepare_codec_for_music();\n    esp_err_t ret = svc_play_url(std::string(\"file://\") + t.path) ? ESP_OK : ESP_FAIL;"
    )

    # 8. Replace togglePlayPause audio_player_get_state() with s_playing / s_paused state machine
    old_toggle = """void togglePlayPause()
{
    if (!s_service_ready) return;
    audio_player_state_t st = audio_player_get_state();
    if (st == AUDIO_PLAYER_STATE_PLAYING) {
        svc_simple_ctrl("Pause");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_paused = true;
        s_playing = false;
        sync_global_now_playing_locked();
        xSemaphoreGive(s_mtx);
    } else if (st == AUDIO_PLAYER_STATE_PAUSE) {
        prepare_codec_for_music();
        svc_simple_ctrl("Resume");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_paused = false;
        s_playing = true;
        sync_global_now_playing_locked();
        xSemaphoreGive(s_mtx);
    } else {"""
    new_toggle = """void togglePlayPause()
{
    if (!s_service_ready) return;
    bool cur_play = false, cur_pause = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    cur_play = s_playing;
    cur_pause = s_paused;
    xSemaphoreGive(s_mtx);
    if (cur_play && !cur_pause) {
        svc_simple_ctrl("Pause");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_paused = true;
        s_playing = false;
        sync_global_now_playing_locked();
        xSemaphoreGive(s_mtx);
    } else if (cur_pause) {
        prepare_codec_for_music();
        svc_simple_ctrl("Resume");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_paused = false;
        s_playing = true;
        sync_global_now_playing_locked();
        xSemaphoreGive(s_mtx);
    } else {"""
    assert old_toggle in txt, "old_toggle not found"
    txt = txt.replace(old_toggle, new_toggle, 1)

    # 9. Replace suspend_music_for_voice / resume_music_after_voice audio_player_get_state calls
    txt = txt.replace(
        "    was_playing = (audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING) || (s_playing && !s_paused);",
        "    was_playing = (s_playing && !s_paused);"
    )
    txt = re.sub(
        r"\s*for \(int i = 0; i < 15 && audio_player_get_state\(\) == AUDIO_PLAYER_STATE_PLAYING; \+\+i\) \{\s*vTaskDelay\(pdMS_TO_TICKS\(10\)\);\s*\}",
        "",
        txt
    )
    old_resume_blk = """    if (should_resume) {
        audio_player_state_t st = audio_player_get_state();
        if (st == AUDIO_PLAYER_STATE_PAUSE) {
            svc_simple_ctrl("Resume");
            if (kind == SourceKind::RADIO && !radio_id.empty()) {
                vTaskDelay(pdMS_TO_TICKS(150));
                if (s_radio_task_handle == nullptr ||
                    audio_player_get_state() != AUDIO_PLAYER_STATE_PLAYING) {
                    playRadioById(radio_id);
                }
            }
        } else if (st != AUDIO_PLAYER_STATE_PLAYING) {
            if (kind == SourceKind::RADIO && !radio_id.empty()) {
                playRadioById(radio_id);
            } else if (kind == SourceKind::LOCAL && local_idx >= 0) {
                play_local_internal(local_idx, "", true);
            }
        }
    }"""
    new_resume_blk = """    if (should_resume) {
        svc_simple_ctrl("Resume");
    }"""
    assert old_resume_blk in txt, "old_resume_blk not found"
    txt = txt.replace(old_resume_blk, new_resume_blk, 1)

    # 10. Replace board_player_play_stream in dl_play_worker_task with deferred playback after download via file://
    txt = txt.replace(
        "esp_err_t pr = board_player_play_stream(vfp, job->track.display.c_str());",
        "esp_err_t pr = ESP_FAIL; fclose(vfp); /* 0.8 plays saved file cleanly after download */"
    )
    txt = txt.replace(
        "esp_err_t pr = board_player_play_stream(vfp, job->st.name.c_str());",
        "esp_err_t pr = svc_play_url(job->st.url) ? ESP_OK : ESP_FAIL; fclose(vfp);"
    )
    # Also in dl_play_worker_task, after download finishes & saved_local, start AudioPlayback on file://save_path
    old_dl_done = 'push_toast_locked("已存 TF 卡：" + job->track.title, true);'
    new_dl_done = 'push_toast_locked("已存 TF 卡：" + job->track.title, true);\n            svc_play_url(std::string("file://") + save_path);'
    if old_dl_done in txt:
        txt = txt.replace(old_dl_done, new_dl_done, 1)

    # 11. Replace toggleVoiceCapture / stopVoiceCapture + remove voice snapshot fields
    txt = txt.replace(
        "void toggleVoiceCapture()\n{\n    if (!s_service_ready) return;\n    music_xz::triggerManualTalk();\n}\n\nvoid stopVoiceCapture() { s_voice_stop_req = true; }",
        "void onAgentVoiceState(bool voice_active)\n{\n    on_external_voice_hook(voice_active);\n}"
    )
    txt = re.sub(
        r"\s*snap\.voice_state = s_voice_state;\s*snap\.voice_hint = s_voice_hint;\s*snap\.ai_caption = s_ai_caption;\s*snap\.xz_badge = s_xz_badge;",
        "",
        txt
    )
    txt = txt.replace("    s_xz_badge.clear();\n", "")

    # 12. Add onPlaybackStateChanged & registerMcpTools at end of namespace music_svc
    old_ops = """static const board_music_mcp_ops_t &get_music_mcp_ops()
{
    static const board_music_mcp_ops_t ops = {
        .search_and_download = mcp_search_and_download,
        .play_radio = mcp_play_radio,
        .play_local = mcp_play_local,
        .control = mcp_control,
        .list_local = mcp_list_local,
    };
    return ops;
}"""
    new_ops = """void onPlaybackStateChanged(const std::string &state)
{
    if (!s_mtx) return;
    if (state == "Playing") {
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_playing = true;
            s_paused = false;
            sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
        }
    } else if (state == "Paused") {
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_paused = true;
            s_playing = false;
            sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
        }
    } else if (state == "Idle") {
        bool should_adv = false;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            uint32_t elapsed = board_audio_get_played_ms();
            if (elapsed >= 3000) s_fast_fail_streak = 0;
            if (!s_suppress_auto_next && !s_voice_suspended_music && s_service_ready &&
                (s_src_kind == SourceKind::LOCAL || s_src_kind == SourceKind::NET_STREAM_DL)) {
                if (elapsed < 2000) {
                    s_fast_fail_streak++;
                    if (s_fast_fail_streak < 2) should_adv = true;
                } else {
                    should_adv = true;
                }
            }
            s_playing = false;
            s_paused = false;
            sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
        }
        if (should_adv && s_adv_sem) xSemaphoreGive(s_adv_sem);
    }
}

static std::string extract_str_param(const service::FunctionParameterMap &params, const char *key)
{
    auto it = params.find(key);
    if (it == params.end()) return "";
    if (const auto *s = std::get_if<std::string>(&it->second)) return *s;
    return "";
}

static service::FunctionResult custom_mcp_search_cb(service::FunctionParameterMap &&params)
{
    char buf[256] = "";
    bool ok = mcp_search_and_download(extract_str_param(params, "query").c_str(), buf, sizeof(buf));
    return service::FunctionResult{ .success = ok, .error_message = ok ? "" : buf, .data = std::string(buf) };
}

static service::FunctionResult custom_mcp_radio_cb(service::FunctionParameterMap &&params)
{
    char buf[256] = "";
    bool ok = mcp_play_radio(extract_str_param(params, "station").c_str(), buf, sizeof(buf));
    return service::FunctionResult{ .success = ok, .error_message = ok ? "" : buf, .data = std::string(buf) };
}

static service::FunctionResult custom_mcp_local_cb(service::FunctionParameterMap &&params)
{
    char buf[256] = "";
    bool ok = mcp_play_local(extract_str_param(params, "query").c_str(), buf, sizeof(buf));
    return service::FunctionResult{ .success = ok, .error_message = ok ? "" : buf, .data = std::string(buf) };
}

static service::FunctionResult custom_mcp_ctrl_cb(service::FunctionParameterMap &&params)
{
    char buf[256] = "";
    bool ok = mcp_control(extract_str_param(params, "action").c_str(), buf, sizeof(buf));
    return service::FunctionResult{ .success = ok, .error_message = ok ? "" : buf, .data = std::string(buf) };
}

static service::FunctionResult custom_mcp_list_cb(service::FunctionParameterMap &&)
{
    char buf[512] = "";
    bool ok = mcp_list_local(buf, sizeof(buf));
    return service::FunctionResult{ .success = ok, .error_message = ok ? "" : buf, .data = std::string(buf) };
}

bool registerMcpTools()
{
    std::vector<mcp_utils::CustomTool> tools;
    tools.push_back(mcp_utils::CustomTool{
        .schema = {
            .name = "self.music.search_and_download",
            .description = "Search online music by song title or artist, save MP3 to TF card /sdcard/music, and start playing.",
            .parameters = { { .name = "query", .description = "Song title or artist", .type = service::FunctionValueType::String } },
        },
        .callback = custom_mcp_search_cb,
    });
    tools.push_back(mcp_utils::CustomTool{
        .schema = {
            .name = "self.music.play_radio",
            .description = "Play a live Chinese FM music radio station.",
            .parameters = { { .name = "station", .description = "Radio station name", .type = service::FunctionValueType::String } },
        },
        .callback = custom_mcp_radio_cb,
    });
    tools.push_back(mcp_utils::CustomTool{
        .schema = {
            .name = "self.music.play_local",
            .description = "Play a local song stored on /sdcard/music matching keyword.",
            .parameters = { { .name = "query", .description = "Keyword or empty for first", .type = service::FunctionValueType::String } },
        },
        .callback = custom_mcp_local_cb,
    });
    tools.push_back(mcp_utils::CustomTool{
        .schema = {
            .name = "self.music.control",
            .description = "Control music playback: next, prev, pause, resume, stop.",
            .parameters = { { .name = "action", .description = "Action name", .type = service::FunctionValueType::String } },
        },
        .callback = custom_mcp_ctrl_cb,
    });
    tools.push_back(mcp_utils::CustomTool{
        .schema = {
            .name = "self.music.list_local",
            .description = "List songs stored on /sdcard/music.",
            .parameters = {},
        },
        .callback = custom_mcp_list_cb,
    });

    auto &xz = agent::XiaoZhi::get_instance();
    service::FunctionParameterMap p;
    p["Tools"] = BROOKESIA_DESCRIBE_TO_JSON(tools).as_array();
    auto res = xz.call_function_sync("AddMCP_ToolsWithCustomFunction", p, 15000);
    ESP_LOGI(TAG, "Register 5 self.music.* MCP tools: success=%d err=%s",
             res.success, res.error_message.c_str());
    return res.success;
}"""
    assert old_ops in txt, "old_ops not found"
    txt = txt.replace(old_ops, new_ops, 1)

    # Also update setVolume to notify AudioPlayback if available
    txt = txt.replace(
        "void setVolume(int vol)\n{\n    vol = std::clamp(vol, 0, 100);\n    s_volume = vol;\n    board_codec_volume_set(vol, nullptr);\n    board_codec_request_mute(vol == 0);\n}",
        "void setVolume(int vol)\n{\n    vol = std::clamp(vol, 0, 100);\n    s_volume = vol;\n    board_codec_volume_set(vol, nullptr);\n    board_codec_request_mute(vol == 0);\n    svc_set_volume(vol);\n}"
    )

    # Remove unused on_audio_player_cb and on_external_voice_hook forward ref issues if any
    # Clean unused s_voice_* in consumeUiEvents/etc.
    txt = txt.replace("s_xz_badge = \"小智待命\";\n", "")

    (DST_DIR / "music_backend_08.cpp").write_text(txt, encoding="utf-8")
    print("Generated music_backend_08.cpp")


def port_ui():
    txt = (SRC_DIR / "MusicPlayer.cpp").read_text(encoding="utf-8")

    # 1. Replace includes & declarations
    txt = txt.replace('#include "MusicPlayer.hpp"\n', '#include "music_player_08.hpp"\n#include "music_backend_08.hpp"\n#include "assets/visionos_assets.h"\n')
    txt = txt.replace('#include "esp_brookesia.hpp"\n', '#include "lvgl.h"\n')
    txt = txt.replace('#include "esp_lib_utils.h"\n', '')
    txt = txt.replace('LV_IMG_DECLARE(img_app_musicplayer);\n', '')

    # 2. VisionOS Pure-White Liquid Glass Palette
    old_pal = """static inline lv_color_t C_EMERALD()    { return lv_color_hex(0x2EE58A); }
static inline lv_color_t C_CORAL()      { return lv_color_hex(0xFF5B54); }
static inline lv_color_t C_CYAN()       { return lv_color_hex(0x9BE8FF); }
static inline lv_color_t C_AMBER()      { return lv_color_hex(0xFBBF24); }
static inline lv_color_t C_GLASS_DARK() { return lv_color_hex(0x0C1614); }
static inline lv_color_t C_WHITE()      { return lv_color_hex(0xFFFFFF); }
static inline lv_color_t C_TEXT_PRI()   { return lv_color_hex(0xF4FAF7); }
static inline lv_color_t C_TEXT_SEC()   { return lv_color_hex(0xC2D9D0); }
static inline lv_color_t C_TEXT_MUTE()  { return lv_color_hex(0x8FA9A0); }"""
    new_pal = """static inline lv_color_t C_EMERALD()    { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_CORAL()      { return lv_color_hex(0xE11D48); }
static inline lv_color_t C_CYAN()       { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_AMBER()      { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_GLASS_DARK() { return lv_color_hex(0xFFFFFF); }
static inline lv_color_t C_WHITE()      { return lv_color_hex(0xFFFFFF); }
static inline lv_color_t C_TEXT_PRI()   { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_TEXT_SEC()   { return lv_color_hex(0x334155); }
static inline lv_color_t C_TEXT_MUTE()  { return lv_color_hex(0x475569); }"""
    assert old_pal in txt, "old_pal not found"
    txt = txt.replace(old_pal, new_pal, 1)

    # 3. Inline MusicPlayer class definition from MusicPlayer.hpp (without phone::App!)
    hpp_txt = (SRC_DIR / "MusicPlayer.hpp").read_text(encoding="utf-8")
    # Extract class body
    m = re.search(r"class MusicPlayer : public systems::phone::App \{(.*?)private:(.*?)\};", hpp_txt, re.S)
    assert m, "MusicPlayer class not found in MusicPlayer.hpp"
    class_def = f"""namespace {{
class MusicPlayer {{
public:
    static MusicPlayer *requestInstance() {{
        static MusicPlayer inst;
        return &inst;
    }}
    MusicPlayer() = default;
    ~MusicPlayer() {{ close(); }}

    bool show();
    void hide(bool is_close = false);
    bool isVisible() const {{ return root_ && !lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN); }}
    bool isRunning() const {{ return running_; }}
    void setCallbacks(std::function<void()> on_to_mini, std::function<void()> on_min, std::function<void()> on_cls) {{
        on_to_mini_cb_ = std::move(on_to_mini);
        on_min_cb_ = std::move(on_min);
        on_cls_cb_ = std::move(on_cls);
    }}

    bool run(void);
    bool back(void);
    bool close(void);
    bool pause(void);
    bool resume(void);

private:
    lv_obj_t *root_ = nullptr;
    bool running_ = false;
    std::function<void()> on_to_mini_cb_;
    std::function<void()> on_min_cb_;
    std::function<void()> on_cls_cb_;
{m.group(2)}
}};
}} // namespace
"""
    txt = txt.replace("namespace esp_brookesia::apps {", class_def + "\nnamespace {", 1)
    # Remove old constructor/requestInstance/init/deinit/REGISTER_PLUGIN
    txt = re.sub(r"MusicPlayer \*MusicPlayer::_instance = nullptr;\s*MusicPlayer \*MusicPlayer::requestInstance[\s\S]*?bool MusicPlayer::deinit\(\) \{ return close\(\); \}", "", txt)
    txt = re.sub(r"ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR\([\s\S]*?\}\)\s*", "", txt)

    # 4. Update run(), show(), hide(), buildUi() root_
    txt = txt.replace("buildUi(lv_scr_act());", "root_ = lv_obj_create(lv_scr_act());\n    lv_obj_remove_style_all(root_);\n    lv_obj_set_size(root_, 1280, 720);\n    lv_obj_clear_flag(root_, LV_OBJ_FLAG_SCROLLABLE);\n    buildUi(root_);")
    txt = txt.replace(
        "bool MusicPlayer::back(void)\n{\n    if (search_modal_ && !lv_obj_has_flag(search_modal_, LV_OBJ_FLAG_HIDDEN)) {\n        closeSearchModal();\n        return true;\n    }\n    if (auto *ctx = getSystemContext()) {\n        return ctx->sendNavigateEvent(systems::base::Manager::NavigateType::HOME);\n    }\n    return notifyCoreClosed();\n}",
        """bool MusicPlayer::show(void)
{
    running_ = true;
    if (!root_) return run();
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(root_);
    return resume();
}

void MusicPlayer::hide(bool is_close)
{
    if (search_modal_) lv_obj_add_flag(search_modal_, LV_OBJ_FLAG_HIDDEN);
    pause();
    if (root_) lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    if (is_close) {
        running_ = false;
        music_svc::shutdown();
        if (on_cls_cb_) on_cls_cb_();
    } else {
        if (on_min_cb_) on_min_cb_();
    }
}

bool MusicPlayer::back(void)
{
    if (search_modal_ && !lv_obj_has_flag(search_modal_, LV_OBJ_FLAG_HIDDEN)) {
        closeSearchModal();
        return true;
    }
    hide(false);
    return true;
}"""
    )

    # 5. VisionOS Backdrop & Pure-White Glass Container
    txt = txt.replace("lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B2615), 0);", "lv_obj_set_style_bg_color(scr, lv_color_hex(0xC8D6E2), 0);")
    txt = txt.replace("lv_obj_set_style_bg_grad_color(scr, lv_color_hex(0x071912), 0);", "lv_obj_set_style_bg_grad_color(scr, lv_color_hex(0xEADFD2), 0);")
    txt = txt.replace("add_orb(40,  -40, 440, 0x4CE670, 95);", "add_orb(40,  -40, 440, 0xFFFFFF, 90);")
    txt = txt.replace("add_orb(780, -80, 480, 0x3EC8F5, 72);", "add_orb(780, -80, 480, 0xE0F2FE, 80);")
    txt = txt.replace("add_orb(860, 340, 460, 0x3DD96B, 85);", "add_orb(860, 340, 460, 0xFFFFFF, 72);")
    txt = txt.replace("add_orb(240, 430, 420, 0x22964A, 90);", "add_orb(240, 430, 420, 0xF5E2CC, 85);")
    txt = txt.replace("make_glass(scr, C_GLASS_DARK(), 168, C_WHITE(), LV_OPA_TRANSP, 0, 0);", "make_glass(scr, C_WHITE(), 136, C_WHITE(), 210, 0, 1);")

    # 6. Full-width search pill (480x62) & REMOVE standalone voice_btn_
    txt = txt.replace("lv_obj_set_size(search_pill, 406, 62);", "lv_obj_set_size(search_pill, 480, 62);\n    lv_obj_set_style_bg_opa(search_pill, 165, 0);\n    lv_obj_set_style_border_opa(search_pill, 220, 0);")
    voice_btn_block = """    voice_btn_ = make_glass(left_col, C_EMERALD(), LV_OPA_COVER, C_WHITE(), 90, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(voice_btn_, 62, 62);
    lv_obj_set_pos(voice_btn_, 418, 0);
    lv_obj_add_flag(voice_btn_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(voice_btn_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(voice_btn_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(voice_btn_, 4, 0);
    static constexpr int BASE_WAVE_H[5] = { 12, 22, 32, 22, 12 };
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *bar = make_glass(voice_btn_, lv_color_hex(0x062816), LV_OPA_COVER,
                                   C_WHITE(), LV_OPA_TRANSP, 2, 0);
        lv_obj_set_size(bar, 4, BASE_WAVE_H[i]);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        voice_bars_[i] = bar;
    }
    lv_obj_add_event_cb(voice_btn_, [](lv_event_t *e) {
        (void)e;
        music_svc::toggleVoiceCapture();
    }, LV_EVENT_CLICKED, nullptr);"""
    assert voice_btn_block in txt, "voice_btn_block not found"
    txt = txt.replace(voice_btn_block, "    voice_btn_ = nullptr;", 1)

    # 7. Hide standalone xz_badge_pill_ on cover card (managed by system-level XiaoZhi)
    txt = txt.replace(
        "    xz_badge_lbl_ = lv_label_create(xz_badge_pill_);",
        "    lv_obj_add_flag(xz_badge_pill_, LV_OBJ_FLAG_HIDDEN);\n    xz_badge_lbl_ = lv_label_create(xz_badge_pill_);"
    )
    txt = txt.replace("std::string sb = snap.xz_badge.empty() ? \"小智待命\" : snap.xz_badge;", "std::string sb = \"\";")

    # 8. Minimize & Close buttons on top-right header
    old_min_cb = """        auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
        if (auto *ctx = self->getSystemContext()) {
            ctx->sendNavigateEvent(systems::base::Manager::NavigateType::HOME);
        }"""
    assert old_min_cb in txt, "old_min_cb not found"
    txt = txt.replace(old_min_cb, "        static_cast<MusicPlayer *>(lv_event_get_user_data(e))->hide(false);", 1)
    txt = txt.replace("static_cast<MusicPlayer *>(lv_event_get_user_data(e))->notifyCoreClosed();",
                      "static_cast<MusicPlayer *>(lv_event_get_user_data(e))->hide(true);")
    txt = txt.replace("lv_obj_set_style_text_color(min_l, C_WHITE(), 0);", "lv_obj_set_style_text_color(min_l, C_TEXT_PRI(), 0);")
    txt = txt.replace("lv_obj_set_style_text_color(cls_l, C_WHITE(), 0);", "lv_obj_set_style_text_color(cls_l, C_TEXT_PRI(), 0);")

    # 9. Bottom-right corner button -> PiP Mini Card toggle (using ico_pip_toggle!)
    old_corner = """    /* 最右下角联动图标按钮：本地/网络显示音乐符号 ♪，电台页面切换为电台符号 */
    corner_mode_btn_ = make_ctrl(690, LV_SYMBOL_AUDIO, false, &corner_mode_lbl_);
    lv_obj_set_style_text_color(corner_mode_lbl_, C_EMERALD(), 0);
    lv_obj_add_event_cb(corner_mode_btn_, [](lv_event_t *e) {
        auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
        self->switchTab(self->active_tab_ == 2 ? 0 : 2);
    }, LV_EVENT_CLICKED, this);"""
    new_corner = """    /* 最右下角图标按钮：单击切换为桌面小音乐卡 */
    corner_mode_btn_ = make_glass(tbar, C_WHITE(), 165, C_WHITE(), 210, 14, 1);
    lv_obj_set_size(corner_mode_btn_, 50, 50);
    lv_obj_set_pos(corner_mode_btn_, 690, 12);
    lv_obj_add_flag(corner_mode_btn_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *pip_ico = lv_image_create(corner_mode_btn_);
    lv_image_set_src(pip_ico, &ico_pip_toggle);
    lv_obj_center(pip_ico);
    lv_obj_set_style_image_recolor(pip_ico, C_TEXT_PRI(), 0);
    lv_obj_set_style_image_recolor_opa(pip_ico, LV_OPA_COVER, 0);
    lv_obj_clear_flag(pip_ico, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(corner_mode_btn_, [](lv_event_t *e) {
        auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
        if (self->on_to_mini_cb_) {
            self->hide(false);
            self->on_to_mini_cb_();
        }
    }, LV_EVENT_CLICKED, this);"""
    assert old_corner in txt, "old_corner not found"
    txt = txt.replace(old_corner, new_corner, 1)

    # Disable updateCornerModeIcon overwriting pip_ico
    txt = txt.replace("if (!corner_mode_lbl_) return;", "return;")

    # 10. Remove voice_state / ai_toast handling from onUiTick() (handled by global system XiaoZhi)
    txt = re.sub(r"if \(snap\.voice_state != \(music_svc::VoiceState\)last_voice_state_\) \{[\s\S]*?last_ai_visible_ = show_ai;\s*\}", "", txt)
    txt = txt.replace("if (snap.voice_state == music_svc::VoiceState::LISTENING && voice_btn_) {", "if (false) {")

    # 11. High-contrast tab tiles (solid white active vs smoked dark inactive)
    old_tab_style = """            lv_obj_set_style_bg_color(tab_tiles_[i], on ? C_EMERALD() : C_WHITE(), 0);
            lv_obj_set_style_bg_opa(tab_tiles_[i], on ? 62 : 24, 0);
            lv_obj_set_style_border_color(tab_tiles_[i], on ? C_EMERALD() : C_WHITE(), 0);
            lv_obj_set_style_border_opa(tab_tiles_[i], on ? 150 : 28, 0);"""
    new_tab_style = """            lv_obj_set_style_bg_color(tab_tiles_[i], on ? C_WHITE() : C_TEXT_PRI(), 0);
            lv_obj_set_style_bg_opa(tab_tiles_[i], on ? LV_OPA_COVER : 86, 0);
            lv_obj_set_style_border_color(tab_tiles_[i], C_WHITE(), 0);
            lv_obj_set_style_border_opa(tab_tiles_[i], on ? LV_OPA_COVER : 96, 0);"""
    assert old_tab_style in txt, "old_tab_style not found"
    txt = txt.replace(old_tab_style, new_tab_style, 1)
    txt = txt.replace("lv_obj_set_style_text_color(tab_icos_[i], on ? C_EMERALD() : C_TEXT_SEC(), 0);",
                      "lv_obj_set_style_text_color(tab_icos_[i], on ? C_TEXT_PRI() : C_WHITE(), 0);")
    txt = txt.replace("lv_obj_set_style_text_color(tab_lbls_[i], on ? C_EMERALD() : C_TEXT_SEC(), 0);",
                      "lv_obj_set_style_text_color(tab_lbls_[i], on ? C_TEXT_PRI() : C_WHITE(), 0);")

    # 12. Append public music_player_08 namespace wrapper
    wrapper = """
namespace music_player_08 {

void init_service() { music_svc::init(); }
bool register_mcp_tools() { return music_svc::registerMcpTools(); }
void on_audio_playback_state_changed(const std::string &state) { music_svc::onPlaybackStateChanged(state); }
void on_agent_voice_state(bool voice_active) { music_svc::onAgentVoiceState(voice_active); }

void set_callbacks(std::function<void()> on_to_mini,
                   std::function<void()> on_minimize,
                   std::function<void()> on_close)
{
    MusicPlayer::requestInstance()->setCallbacks(std::move(on_to_mini), std::move(on_minimize), std::move(on_close));
}

bool show() { return MusicPlayer::requestInstance()->show(); }
void hide() { MusicPlayer::requestInstance()->hide(false); }
void close_and_stop() { MusicPlayer::requestInstance()->hide(true); }
bool is_visible() { return MusicPlayer::requestInstance()->isVisible(); }
bool is_running() { return MusicPlayer::requestInstance()->isRunning(); }

void toggle_play_pause() { music_svc::togglePlayPause(); }
void play_next() { music_svc::playNext(); }
void play_prev() { music_svc::playPrev(); }
void set_volume(int vol) { music_svc::setVolume(vol); }
void set_brightness(int pct) { music_svc::setBrightness(pct); }
bool get_now_playing(bool &playing, std::string &title, std::string &artist)
{
    auto snap = music_svc::getSnapshot();
    playing = snap.playing;
    title = snap.now_title;
    artist = snap.now_artist;
    return !title.empty();
}

}  // namespace music_player_08
"""
    txt += wrapper
    (DST_DIR / "music_player_08.cpp").write_text(txt, encoding="utf-8")
    print("Generated music_player_08.cpp")


if __name__ == "__main__":
    port_backend()
    port_ui()

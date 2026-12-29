// Brookesia 0.8 服务层真机冒烟入口（Phase 2 Step 2b）
// 链路：board 初始化 → WiFi → ServiceManager（audio/storage/sntp/agent_manager 自动注册）
//       → 目标 agent = XiaoZhi（esp_xiaozhi 0.2.0）→ MCP 工具暴露播放服务函数
// 验收三项：① 激活/会话/音频通话 ② 唤醒打断播放+恢复 ③ MCP 语音分发
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_sntp.h"
#include <time.h>
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "board.h"
#include "board_display.h"
#include "board_font.h"

static_assert(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL == 0,
              "libgooglepinyin relies on CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0 to stay in PSRAM");

#include "brookesia/service_manager.hpp"
#include "brookesia/agent_manager/manager.hpp"
#include "brookesia/agent_xiaozhi.hpp"
#include "brookesia/service_helper/media/audio.hpp"
#include "glue_audio.hpp"
#include "hermes_terminal_08.hpp"
#include "music_player_08.hpp"
#include "ui_shell.hpp"
#include "fb_server.hpp"

extern "C" void glue_encoder_set_voice(bool);
extern "C" void glue_encoder_set_wake(bool);
extern "C" void glue_encoder_set_paused(bool);
extern "C" void glue_set_user_mic_muted(bool);
extern "C" void glue_set_chime_enabled(bool);

static const char *TAG = "smoke08";

using namespace esp_brookesia;

static void wait_wifi(int timeout_s)
{
    for (int i = 0; i < timeout_s * 2; ++i) {
        if (board_wifi_service_is_connected()) {
            ESP_LOGI(TAG, "WiFi connected after %d ms", i * 500);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    ESP_LOGW(TAG, "WiFi not connected within %d s (继续，云端会话将失败)", timeout_s);
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "=== brookesia08-smoke (IDF 6.1.1 + 0.8 service stack + esp_xiaozhi 0.2.0) ===");
    glue::anchor();  // 拉入胶水层插件注册对象

    // 0. 先初始化显示与触摸（GT911 与面板共用复位，必须在 i2c_master/codec 之前）
    lv_display_t *disp = board_display_start();
    if (disp) {
        board_display_backlight_off();
    } else {
        ESP_LOGW(TAG, "board_display_start failed, continue headless");
    }

    // 1. NVS
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    // 2. 存储（尽力而为）
    board_spiffs_mount();
    board_sdcard_mount();

    // 2a. 在内部 RAM 栈预加载 Hermes NVS 配置与 Google Pinyin dict 分区（禁止 LVGL PSRAM 栈写/读 Flash）
    hermes_terminal_08::preload_flash_assets();

    // 2b. 在 app_main 内部 RAM 栈预加载中文字体，再创建极简主屏并点亮 GPIO26 背光（default_percent=0）
    auto &mgr = agent::Manager::get_instance();
    static std::atomic<bool> g_agent_speaking{false};
    if (disp) {
        const lv_font_t *zh_font = board_get_shared_puhui_30_font();
        hermes_terminal_08::set_on_minimize_callback([]() {
            ui_shell::set_app_running(hermes_terminal_08::is_running(), music_player_08::is_running());
        });
        hermes_terminal_08::set_on_close_callback([]() {
            ui_shell::set_app_running(false, music_player_08::is_running());
        });
        hermes_terminal_08::set_on_open_music_callback([]() {
            if (hermes_terminal_08::is_visible()) hermes_terminal_08::hide();
            ui_shell::set_mini_music_visible(false);
            music_player_08::show();
            ui_shell::set_app_running(hermes_terminal_08::is_running(), true);
        });
        hermes_terminal_08::set_on_volume_change_callback([](int vol) {
            music_player_08::set_volume(vol);
        });
        music_player_08::set_callbacks(
            []() {
                ui_shell::set_mini_music_visible(true);
                ui_shell::set_app_running(hermes_terminal_08::is_running(), music_player_08::is_running());
            },
            []() {
                ui_shell::set_app_running(hermes_terminal_08::is_running(), music_player_08::is_running());
            },
            []() {
                ui_shell::set_mini_music_visible(false);
                ui_shell::set_now_playing(false, "未在播放", "点击打开音乐");
                ui_shell::set_app_running(hermes_terminal_08::is_running(), false);
            });
        ui_shell::Actions ui_actions{
            .on_open_hermes = []() {
                if (music_player_08::is_visible()) music_player_08::hide();
                hermes_terminal_08::show();
                ui_shell::set_app_running(true, music_player_08::is_running());
            },
            .on_open_music = []() {
                if (hermes_terminal_08::is_visible()) hermes_terminal_08::hide();
                ui_shell::set_mini_music_visible(false);
                music_player_08::show();
                ui_shell::set_app_running(hermes_terminal_08::is_running(), true);
            },
            .on_go_home = []() {
                if (hermes_terminal_08::is_visible()) hermes_terminal_08::hide();
                if (music_player_08::is_visible()) music_player_08::hide();
                ui_shell::set_app_running(hermes_terminal_08::is_running(), music_player_08::is_running());
            },
            .on_wake_or_interrupt = [&mgr]() {
                if (g_agent_speaking.load()) {
                    mgr.call_function_async("InterruptSpeaking", boost::json::object{});
                } else {
                    mgr.call_function_async("TriggerGeneralAction", boost::json::object{{"Action", "WakeUp"}});
                }
            },
            .on_sleep = [&mgr]() {
                mgr.call_function_async("TriggerGeneralAction", boost::json::object{{"Action", "Sleep"}});
            },
            .on_volume_change = [](int vol) {
                music_player_08::set_volume(vol);
            },
            .on_media_prev = []() { music_player_08::play_prev(); },
            .on_media_toggle = []() { music_player_08::toggle_play_pause(); },
            .on_media_next = []() { music_player_08::play_next(); },
            .on_mic_mute_toggle = [](bool muted) {
                glue_set_user_mic_muted(muted);
            },
            .on_ducking_toggle = [](bool on) {
                music_player_08::set_voice_ducking(on);
            },
            .on_chime_toggle = [](bool on) {
                glue_set_chime_enabled(on);
            },
        };
        if (ui_shell::init(disp, zh_font, std::move(ui_actions))) {
            vTaskDelay(pdMS_TO_TICKS(150));
            board_display_brightness_set(80);
            ESP_LOGI(TAG, "Display & backlight (80%%) enabled");
        }
    }

    // 3. 音频总线（ES8311 + ES7210，胶水层的后端）
    ui_shell::set_boot_status("正在初始化音频与 Wi-Fi...");
    ESP_ERROR_CHECK(board_codec_init());
    board_codec_volume_set(80, nullptr);

    // 4. WiFi（esp_wifi_service profile 从 NVS 读凭据）
    ESP_ERROR_CHECK(board_wifi_service_init());
    wait_wifi(30);
    fb_server::start(8080);

    // 4b. 系统时间同步（TLS 证书校验需要；顺带设置东八区供顶栏时钟显示）
    setenv("TZ", "CST-8", 1);
    tzset();
    if (board_wifi_service_is_connected()) {
        ui_shell::set_boot_status("正在同步时间...");
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, "ntp.aliyun.com");
        esp_sntp_setservername(1, "pool.ntp.org");
        esp_sntp_init();
        for (int i = 0; i < 20 && esp_sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED; ++i) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        time_t now = time(nullptr);
        ESP_LOGI(TAG, "SNTP sync status=%d now=%ld", esp_sntp_get_sync_status(), (long)now);
    }

    // 5. 服务管理器（插件自动注册：audio playback/encoder/decoder + storage + sntp + agent_manager）
    auto &sm = service::ServiceManager::get_instance();
    if (!sm.init() || !sm.start()) {
        ESP_LOGE(TAG, "ServiceManager init/start failed");
        return;
    }
    ESP_LOGI(TAG, "ServiceManager running");
    vTaskDelay(pdMS_TO_TICKS(2000));  // 等服务状态机就绪

    ui_shell::set_boot_status("正在启动服务与小智...");
    // 6. 绑定启动 AgentManager（RAII 绑定保持服务运行），再设目标 agent = XiaoZhi
    static auto mgr_binding = sm.bind("AgentManager");  // 静态生命周期，保持绑定
    static auto playback_binding = sm.bind("AudioPlayback");  // MCP 播放工具需要服务在运行
    for (int i = 0; i < 60 && !mgr.is_running(); ++i) vTaskDelay(pdMS_TO_TICKS(1000));
    ESP_LOGI(TAG, "AgentManager running=%d", mgr.is_running());
    service::FunctionParameterMap p1;
    p1["Name"] = std::string("XiaoZhi");
    auto r1 = mgr.call_function_sync("SetTargetAgent", p1, 15000);
    ESP_LOGI(TAG, "SetTargetAgent(XiaoZhi): success=%d err=%s",
             r1.success, r1.error_message.c_str());

    // 6a. HalfDuplex 聊天模式（唤醒→对话流程已验证；RealTime 的唤醒转发要求 Slept 态，不适配小智唤醒词流程）
    service::FunctionParameterMap pm;
    pm["Mode"] = std::string("HalfDuplex");
    auto rm = mgr.call_function_sync("SetChatMode", pm, 10000);
    ESP_LOGI(TAG, "SetChatMode(HalfDuplex): success=%d err=%s", rm.success, rm.error_message.c_str());

    // 6b. 激活目标 agent（启动 XiaoZhi 服务，但不先 Start 云端会话）
    service::FunctionParameterMap pa;
    pa["Action"] = std::string("Activate");
    auto ra = mgr.call_function_sync("TriggerGeneralAction", pa, 60000);
    ESP_LOGI(TAG, "TriggerGeneralAction(Activate): success=%d err=%s",
             ra.success, ra.error_message.c_str());

    // 7. 等 XiaoZhi 服务激活就绪后、Start 会话之前注册全部 MCP 工具（对齐官方 chatbot 顺序，避免首轮漏工具）
    auto &xz = agent::XiaoZhi::get_instance();
    for (int i = 0; i < 90 && !xz.is_running(); ++i) vTaskDelay(pdMS_TO_TICKS(1000));
    ESP_LOGI(TAG, "XiaoZhi service running=%d", xz.is_running());
    std::string playback_svc(service::helper::Audio::PLAYBACK_NAME);
    service::FunctionParameterMap p2;
    p2["ServiceName"] = playback_svc;
    p2["FunctionNames"] = boost::json::array{};
    bool mcp_ok = false;
    for (int i = 0; i < 5 && !mcp_ok; ++i) {
        auto r2 = xz.call_function_sync("AddMCP_ToolsWithServiceFunction", p2, 15000);
        ESP_LOGI(TAG, "AddMCP_ToolsWithServiceFunction(%s): success=%d err=%s",
                 playback_svc.c_str(), r2.success, r2.error_message.c_str());
        mcp_ok = r2.success;
        if (!mcp_ok) vTaskDelay(pdMS_TO_TICKS(3000));
    }

    music_player_08::init_service();
    music_player_08::register_mcp_tools();

    // 6c. 启动会话（云端连接 + 唤醒监听）
    service::FunctionParameterMap ps;
    ps["Action"] = std::string("Start");
    auto rs = mgr.call_function_sync("TriggerGeneralAction", ps, 60000);
    ESP_LOGI(TAG, "TriggerGeneralAction(Start): success=%d err=%s",
             rs.success, rs.error_message.c_str());

    // 6d. 进入 Slept 态（唤醒事件转发要求 Slept；否则首次唤醒被状态机吞掉）
    service::FunctionParameterMap pz;
    pz["Action"] = std::string("Sleep");
    auto rz = mgr.call_function_sync("TriggerGeneralAction", pz, 15000);
    ESP_LOGI(TAG, "TriggerGeneralAction(Sleep): success=%d err=%s", rz.success, rz.error_message.c_str());

    // 7b. 本地 AudioPlayback 与 AgentManager 联动 + 语音 UI 快照更新（异步/无阻塞）
    static std::atomic<bool> g_local_playing{false};
    // 本轮对话门控：只有「小智先开口之后用户再说的话」才算有效输入。
    // 唤醒词转写本身也会发 UserSpeakingTextGot（agent_xiaozhi.cpp:1016），且早于问候语，
    // 故不能一见用户文本就放行 Sleep，否则问候语后的第一个 TTS 句间停顿就会掐断对话。
    static std::atomic<bool> g_agent_spoke_this_turn{false};
    static std::atomic<bool> g_user_spoke_after_agent{false};
    static std::atomic<bool> g_agent_stopped{false};
    static service::EventSignalConnection playback_state_conn;
    static service::EventSignalConnection agent_general_conn;
    static service::EventSignalConnection agent_speaking_conn;
    static service::EventSignalConnection agent_listening_conn;
    static service::EventSignalConnection agent_text_conn;
    static service::EventSignalConnection user_text_conn;
    static service::EventSignalConnection agent_emote_conn;

    auto playback_svc_ptr = sm.get_service(playback_svc);
    if (playback_svc_ptr) {
        playback_state_conn = playback_svc_ptr->subscribe_event(
            "PlayStateChanged",
            [](const std::string &, const service::EventItemMap &items) {
                auto it = items.find("State");
                if (it == items.end()) return;
                const auto *state = std::get_if<std::string>(&it->second);
                if (!state) return;
                ui_shell::set_playback_state(*state);
                music_player_08::on_audio_playback_state_changed(*state);
                bool np_playing = false;
                std::string np_title, np_artist;
                music_player_08::get_now_playing(np_playing, np_title, np_artist);
                ui_shell::set_now_playing(np_playing || (*state == "Playing"), np_title, np_artist);
                if (*state == "Playing") {
                    g_local_playing.store(true);
                    ui_shell::set_voice_state(ui_shell::VoiceState::LocalPlaying);
                    if (!music_player_08::is_visible()) {
                        ui_shell::set_mini_music_visible(true);
                        ui_shell::set_app_running(hermes_terminal_08::is_running(), true);
                    }
                } else if (*state == "Paused") {
                    g_local_playing.store(false);
                } else if (*state == "Idle") {
                    g_local_playing.store(false);
                    ui_shell::set_voice_state(ui_shell::VoiceState::Slept);
                }
            });
    }
    agent_general_conn = mgr.subscribe_event(
        "GeneralEventHappened",
        [](const std::string &, const service::EventItemMap &items) {
            auto it = items.find("Event");
            if (it == items.end()) return;
            const auto *ev = std::get_if<std::string>(&it->second);
            if (!ev) return;
            if (*ev == "Started") {
                g_agent_stopped.store(false);
            } else if (*ev == "Stopped") {
                g_agent_stopped.store(true);
                g_agent_speaking.store(false);
                music_player_08::on_agent_voice_state(false);
                ui_shell::set_voice_state(g_local_playing.load() ? ui_shell::VoiceState::LocalPlaying
                                                                 : ui_shell::VoiceState::Slept);
            } else if (*ev == "Awake") {
                g_agent_stopped.store(false);
                g_agent_spoke_this_turn.store(false);
                g_user_spoke_after_agent.store(false);
                ui_shell::set_voice_state(ui_shell::VoiceState::Listening);
                /* Pause/Resume 统一收口到 music_backend（suspendForXiaozhi / onXiaozhiTurnFinished）：
                   它查底层 audio_player_get_state() 真实状态，比 main 的瞬态 g_local_playing 准确。
                   main 不再另发一套，消灭双头 Pause / 双头 Resume 与两套标志生命周期脱节。 */
                music_player_08::on_agent_voice_state(true);
            } else if (*ev == "Slept") {
                g_agent_stopped.store(false);
                /* Resume 的唯一控制点在 music_backend::onXiaozhiTurnFinished()，三重门控：
                   无 pending 动作 && 本轮无播控动作 && 底层仍处 PAUSE。
                   main 只负责通知会话结束与 UI 落态，不再另发 Resume（消灭双头与口径打架）。 */
                music_player_08::on_agent_voice_state(false);
                ui_shell::set_voice_state(g_local_playing.load() ? ui_shell::VoiceState::LocalPlaying
                                                                 : ui_shell::VoiceState::Slept);
            }
        });
    agent_speaking_conn = mgr.subscribe_event(
        "SpeakingStatusChanged",
        [&mgr](const std::string &, const service::EventItemMap &items) {
            auto it = items.find("IsSpeaking");
            if (it == items.end()) return;
            const auto *is_speaking = std::get_if<bool>(&it->second);
            if (!is_speaking) return;
            g_agent_speaking.store(*is_speaking);
            if (*is_speaking) {
                g_agent_spoke_this_turn.store(true);
                ui_shell::set_voice_state(ui_shell::VoiceState::Speaking);
            } else if (music_player_08::has_music_action_this_turn()) {
                /* 修正#2：只有本轮命中过「播控/点歌类」MCP 才主动 Sleep。
                   不用瞬态 g_local_playing，也不用会在轮内清零的 has_pending_voice_action()。
                   纯查询(list_local)/闲聊/多轮查歌不触发，交由后续指令或 AFE WakeEnd 收尾，
                   避免「有哪些歌 → 要播哪一首」的多轮被掐断。 */
                mgr.call_function_async("TriggerGeneralAction", boost::json::object{{"Action", "Sleep"}});
                ESP_LOGI(TAG, "TTS finished with music action this turn (local_playing=%d user_spoke_after_agent=%d): returning agent to Slept",
                         (int)g_local_playing.load(), (int)g_user_spoke_after_agent.load());
            }
        });
    agent_listening_conn = mgr.subscribe_event(
        "ListeningStatusChanged",
        [](const std::string &, const service::EventItemMap &items) {
            auto it = items.find("IsListening");
            if (it == items.end()) return;
            const auto *is_listening = std::get_if<bool>(&it->second);
            if (!is_listening) return;
            if (*is_listening && !g_agent_speaking.load()) {
                ui_shell::set_voice_state(ui_shell::VoiceState::Listening);
            }
        });
    agent_text_conn = mgr.subscribe_event(
        "AgentSpeakingTextGot",
        [](const std::string &, const service::EventItemMap &items) {
            auto it = items.find("Text");
            if (it == items.end()) return;
            if (const auto *t = std::get_if<std::string>(&it->second)) {
                g_agent_spoke_this_turn.store(true);
                ui_shell::set_caption("小智：", *t);
            }
        });
    user_text_conn = mgr.subscribe_event(
        "UserSpeakingTextGot",
        [](const std::string &, const service::EventItemMap &items) {
            auto it = items.find("Text");
            if (it == items.end()) return;
            if (const auto *t = std::get_if<std::string>(&it->second)) {
                // 唤醒词转写早于小智问候语，此时 g_agent_spoke_this_turn 仍为 false，不计入本轮有效输入。
                if (g_agent_spoke_this_turn.load()) {
                    g_user_spoke_after_agent.store(true);
                }
                ui_shell::set_caption("我：", *t);
            }
        });
    agent_emote_conn = mgr.subscribe_event(
        "EmoteGot",
        [](const std::string &, const service::EventItemMap &items) {
            auto it = items.find("Emote");
            if (it == items.end()) return;
            if (const auto *e = std::get_if<std::string>(&it->second)) {
                ui_shell::set_emote(*e);
            }
        });

    ui_shell::set_voice_state(ui_shell::VoiceState::Slept);
    ui_shell::set_caption("系统：", "就绪，请说「你好小智」唤醒");
    ESP_LOGI(TAG, "=== 冒烟就绪：说「你好小智」唤醒；语音指令可触发 MCP 播放工具 ===");

    // 8. 心跳 + 内部 DMA 余量监控 + 延后 NVS 落盘 + 专辑封面同步
    int tick = 0;
    int wifi_offline_ticks = 0;
    int agent_stopped_ticks = 0;
    uint32_t last_cov_rev = 0;
    bool last_np_playing = false;
    std::string last_np_title, last_np_artist;
    while (true) {
        hermes_terminal_08::flush_pending_nvs();
        ui_shell::flush_pending_actions();
        if (board_wifi_service_is_enabled() && !board_wifi_service_is_connected()) {
            if (++wifi_offline_ticks >= 300) {
                wifi_offline_ticks = 0;
                ESP_LOGW(TAG, "Wi-Fi offline >30s, requesting selector reeval");
                board_wifi_service_request_reeval();
            }
        } else {
            wifi_offline_ticks = 0;
        }
        if (g_agent_stopped.load() && board_wifi_service_is_connected()) {
            if (++agent_stopped_ticks >= 150) {
                agent_stopped_ticks = 0;
                ESP_LOGW(TAG, "XiaoZhi agent stopped while Wi-Fi online, attempting Start -> Sleep recovery");
                auto rs2 = mgr.call_function_sync("TriggerGeneralAction", boost::json::object{{"Action", "Start"}}, 15000);
                if (rs2.success) {
                    mgr.call_function_async("TriggerGeneralAction", boost::json::object{{"Action", "Sleep"}});
                }
            }
        } else {
            agent_stopped_ticks = 0;
        }
        if (tick % 3 == 0) {
            uint32_t cov_rev = 0;
            const uint8_t *cov_px = nullptr;
            int cov_w = 0, cov_h = 0;
            bool has_cov = music_player_08::get_cover_art(cov_rev, cov_px, cov_w, cov_h);
            if (cov_rev != last_cov_rev) {
                last_cov_rev = cov_rev;
                ui_shell::sync_music_cover(has_cov ? cov_px : nullptr, cov_w, cov_h);
            }
            music_player_08::release_shell_cover_slot();
            bool np_playing = false;
            std::string np_title, np_artist;
            music_player_08::get_now_playing(np_playing, np_title, np_artist);
            if (np_playing != last_np_playing || np_title != last_np_title || np_artist != last_np_artist) {
                last_np_playing = np_playing;
                last_np_title = np_title;
                last_np_artist = np_artist;
                ui_shell::set_now_playing(np_playing, np_title, np_artist);
            }
        }
        if (tick % 150 == 0) {
            uint32_t dma_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            uint32_t dma_largest = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            ui_shell::set_dma_stats(dma_free, dma_largest);
            ESP_LOGI(TAG, "heartbeat: internal DMA free=%u largest=%u",
                     (unsigned)dma_free, (unsigned)dma_largest);
        }
        ++tick;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

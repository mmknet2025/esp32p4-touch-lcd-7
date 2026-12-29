#include "ui_shell.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <vector>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "board_audio.h"
#include "board_display.h"
#include "board_wifi.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "assets/visionos_assets.h"
#include "glass_ime_08.hpp"

LV_FONT_DECLARE(font_puhui_20_4);

static const lv_font_t *get_zh_20_font(const lv_font_t *full_zh_fallback)
{
    static lv_font_t s_zh_20;
    static lv_font_t s_m20_fb;
    static bool ready = false;
    if (!ready) {
        std::memcpy(&s_m20_fb, &lv_font_montserrat_20, sizeof(lv_font_t));
        s_m20_fb.fallback = full_zh_fallback;
        std::memcpy(&s_zh_20, &font_puhui_20_4, sizeof(lv_font_t));
        s_zh_20.fallback = &s_m20_fb;
        ready = true;
    }
    return &s_zh_20;
}

namespace ui_shell {
namespace {

static const char *TAG = "ui_shell";

struct WifiApEntry {
    std::string ssid;
    int8_t rssi = -100;
    wifi_auth_mode_t authmode = WIFI_AUTH_OPEN;
    bool is_saved = false;
    std::string saved_pass;
};

enum class WeatherIcon : uint8_t {
    Sun = 0,
    Moon,
    Partly,
    Cloud,
    Rain,
    Snow,
};

static const lv_image_dsc_t *weather_icon_dsc(WeatherIcon icon)
{
    switch (icon) {
    case WeatherIcon::Sun:    return &ico_cc_sun;
    case WeatherIcon::Moon:   return &ico_wx_moon;
    case WeatherIcon::Partly: return &ico_wx_partly;
    case WeatherIcon::Rain:   return &ico_wx_rain;
    case WeatherIcon::Snow:   return &ico_wx_snow;
    case WeatherIcon::Cloud:
    default:                  return &ico_wx_cloud;
    }
}

struct UiSnapshot {
    std::mutex mtx;
    bool dirty = true;
    VoiceState voice_state = VoiceState::Booting;
    std::string boot_status = "正在初始化系统...";
    std::string caption = "等待启动语音服务...";
    std::string emote;
    std::string playback_state = "Idle";
    bool playing = false;
    std::string track_title = "未在播放";
    std::string track_artist = "点击打开音乐";
    bool hermes_running = false;
    bool music_running = false;
    bool mini_music_dirty = false;
    bool mini_music_visible = false;
    bool toast_dirty = false;
    std::string toast_msg;
    uint32_t dma_free = 0;
    uint32_t dma_largest = 0;
    bool wifi_scan_raw_dirty = false;
    bool wifi_scan_dirty = false;
    esp_err_t wifi_scan_err = ESP_OK;
    std::vector<WifiApEntry> wifi_raw_aps;
    std::vector<WifiApEntry> wifi_aps;
    bool pending_wifi_connect = false;
    std::string pending_wifi_ssid;
    std::string pending_wifi_pwd;
    bool cover_dirty = false;
    bool cover_has_art = false;
    uint8_t cover_slot = 0;
    bool weather_dirty = false;
    std::string weather_temp = "--°";
    std::string weather_summary = "南京 · 正在获取天气...";
    WeatherIcon weather_icon = WeatherIcon::Cloud;
};

struct UiWidgets {
    const lv_font_t *zh_font = nullptr;
    Actions actions;

    // Wallpaper & Clock
    lv_obj_t *wp_img = nullptr;
    lv_obj_t *wp_grad = nullptr;
    int wp_idx = 0;
    lv_obj_t *clock_lbl = nullptr;
    char last_clock[8] = "--:--";
    lv_obj_t *date_lbl = nullptr;
    char last_date[32] = "";
    lv_obj_t *weather_ico = nullptr;
    lv_obj_t *weather_temp_lbl = nullptr;
    std::string weather_summary = "南京 · 正在获取天气...";
    int64_t last_weather_ok_us = 0;

    // Left Dock (on lv_layer_top)
    lv_obj_t *grab_l_bar = nullptr;
    lv_obj_t *left_dock = nullptr;
    lv_obj_t *dock_hermes_dot = nullptr;
    lv_obj_t *dock_music_dot = nullptr;
    bool dock_open = true;
    int dock_timeout_sec = 8;
    int64_t dock_close_us = 0;

    // Control Center (on lv_layer_top)
    lv_obj_t *cc_backdrop = nullptr;
    lv_obj_t *cc_panel = nullptr;
    lv_obj_t *cc_wifi_ssid = nullptr;
    lv_obj_t *cc_btn_hw = nullptr;
    lv_obj_t *cc_btn_mic = nullptr;
    lv_obj_t *cc_mic_ico = nullptr;
    lv_obj_t *cc_main_row = nullptr;
    lv_obj_t *cc_hw_view = nullptr;
    lv_obj_t *cc_hw_dma_lbl = nullptr;
    lv_obj_t *cc_hw_psram_lbl = nullptr;
    lv_obj_t *cc_hw_wifi_lbl = nullptr;
    lv_obj_t *cc_toggles[6] = {};
    lv_obj_t *cc_toggle_icos[6] = {};
    lv_obj_t *cc_mini_title = nullptr;
    lv_obj_t *cc_mini_artist = nullptr;
    lv_obj_t *cc_play_ico = nullptr;
    lv_obj_t *cc_bri_slider = nullptr;
    lv_obj_t *cc_bri_lbl = nullptr;
    lv_obj_t *cc_vol_slider = nullptr;
    lv_obj_t *cc_vol_lbl = nullptr;
    bool cc_open = false;
    bool cc_hw_flip = false;
    bool cc_wifi_flip = false;
    int64_t cc_close_us = 0;
    lv_obj_t *cc_wifi_view = nullptr;
    lv_obj_t *cc_wifi_list = nullptr;
    lv_obj_t *cc_wifi_status = nullptr;

    // Mini Music Card (on scr)
    lv_obj_t *mini_card = nullptr;
    lv_obj_t *mini_cov_img = nullptr;
    lv_obj_t *mini_title = nullptr;
    lv_obj_t *mini_artist = nullptr;
    lv_obj_t *mini_play_ico = nullptr;
    lv_obj_t *cc_cov_img = nullptr;
    lv_image_dsc_t mini_cov_dsc{};
    lv_image_dsc_t cc_cov_dsc{};
    /* 3 槽轮转：写侧永远跳过「正在被 LVGL 显示」的槽，保证显示中的缓冲不被覆盖
       （2 槽时交替写会改写正在渲染的那块 → 半张封面 / 撕裂）。 */
    uint8_t *mini_cov_buf[3] = {};
    uint8_t *cc_cov_buf[3] = {};
    std::atomic<uint8_t> active_cover_slot{0};   /* 写侧 publish：最近一次写完的槽 */
    std::atomic<uint8_t> cover_read_slot{0};     /* 读侧 publish：LVGL 当前显示中的槽 */
    bool mini_visible = false;

    // Bottom XiaoZhi Voice Capsule (on lv_layer_top, hidden in Slept/LocalPlaying)
    lv_obj_t *voice_pill = nullptr;
    lv_obj_t *voice_dot = nullptr;
    lv_obj_t *voice_lbl = nullptr;

    // Toast & Sleep Curtain (on lv_layer_top)
    lv_obj_t *toast_pill = nullptr;
    lv_obj_t *toast_lbl = nullptr;
    int64_t toast_hide_us = 0;
    lv_obj_t *sleep_curtain = nullptr;

    // System Toggles
    int brightness = 80;
    int volume = 80;
    bool muted = false;
    bool mic_muted = false;
    bool chime_on = true;
    bool ducking_on = true;
    bool glow_on = false;
    int pre_sleep_brightness = 80;
    int64_t last_vol_commit_us = 0;
    int pending_vol = -1;

    lv_timer_t *refresh_timer = nullptr;
};

UiSnapshot g_snap;
UiWidgets g_ui;
static TaskHandle_t g_wx_task = nullptr;
static std::atomic<bool> g_wx_toast_on_done{false};

struct WxHttpBuf {
    char *buf = nullptr;
    size_t len = 0;
    size_t cap = 0;
    bool truncated = false;
};

static esp_err_t wx_http_event_cb(esp_http_client_event_t *evt)
{
    if (!evt || evt->event_id != HTTP_EVENT_ON_DATA || !evt->data || evt->data_len <= 0) {
        return ESP_OK;
    }
    auto *ctx = static_cast<WxHttpBuf *>(evt->user_data);
    if (!ctx || !ctx->buf || ctx->cap <= 1) return ESP_OK;
    size_t avail = ctx->cap - 1 - ctx->len;
    size_t copy_n = static_cast<size_t>(evt->data_len);
    if (copy_n > avail) {
        copy_n = avail;
        ctx->truncated = true;
    }
    if (copy_n > 0) {
        std::memcpy(ctx->buf + ctx->len, evt->data, copy_n);
        ctx->len += copy_n;
        ctx->buf[ctx->len] = '\0';
    }
    return ESP_OK;
}

static bool wx_http_get(const char *url, WxHttpBuf *out)
{
    if (!url || !out || !out->buf || out->cap <= 1) return false;
    out->len = 0;
    out->truncated = false;
    out->buf[0] = '\0';

    esp_http_client_config_t cfg{};
    cfg.url = url;
    cfg.timeout_ms = 6000;
    cfg.buffer_size = 1024;
    cfg.buffer_size_tx = 512;
    cfg.event_handler = wx_http_event_cb;
    cfg.user_data = out;

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_http_client_set_header(cli, "Connection", "close");
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);
    return (err == ESP_OK && status == 200 && out->len > 0 && !out->truncated);
}

static void map_wmo_code(int code, bool is_day, const char **desc_out, WeatherIcon *ico_out)
{
    switch (code) {
    case 0:
        *desc_out = "晴";
        *ico_out = is_day ? WeatherIcon::Sun : WeatherIcon::Moon;
        return;
    case 1:
        *desc_out = "少云";
        *ico_out = is_day ? WeatherIcon::Sun : WeatherIcon::Moon;
        return;
    case 2:
        *desc_out = "多云";
        *ico_out = WeatherIcon::Partly;
        return;
    case 3:
        *desc_out = "阴";
        *ico_out = WeatherIcon::Cloud;
        return;
    case 45:
    case 48:
        *desc_out = "雾";
        *ico_out = WeatherIcon::Cloud;
        return;
    case 51:
    case 53:
    case 55:
    case 56:
    case 57:
        *desc_out = "毛毛雨";
        *ico_out = WeatherIcon::Rain;
        return;
    case 61:
    case 80:
        *desc_out = "小雨";
        *ico_out = WeatherIcon::Rain;
        return;
    case 63:
    case 81:
        *desc_out = "中雨";
        *ico_out = WeatherIcon::Rain;
        return;
    case 65:
    case 66:
    case 67:
    case 82:
        *desc_out = "大雨";
        *ico_out = WeatherIcon::Rain;
        return;
    case 71:
    case 73:
    case 77:
    case 85:
        *desc_out = "小雪";
        *ico_out = WeatherIcon::Snow;
        return;
    case 75:
    case 86:
        *desc_out = "大雪";
        *ico_out = WeatherIcon::Snow;
        return;
    case 95:
    case 96:
    case 99:
        *desc_out = "雷阵雨";
        *ico_out = WeatherIcon::Rain;
        return;
    default:
        *desc_out = "多云";
        *ico_out = WeatherIcon::Cloud;
        return;
    }
}

static bool parse_open_meteo(const char *json, std::string &temp_out, std::string &summary_out, WeatherIcon &ico_out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    cJSON *t = cur ? cJSON_GetObjectItemCaseSensitive(cur, "temperature_2m") : nullptr;
    cJSON *wc = cur ? cJSON_GetObjectItemCaseSensitive(cur, "weather_code") : nullptr;
    cJSON *dy = cur ? cJSON_GetObjectItemCaseSensitive(cur, "is_day") : nullptr;
    if (!cJSON_IsNumber(t) || !cJSON_IsNumber(wc)) {
        cJSON_Delete(root);
        return false;
    }
    int temp_c = static_cast<int>(std::lround(t->valuedouble));
    int code = wc->valueint;
    bool is_day = !cJSON_IsNumber(dy) || (dy->valueint != 0);
    const char *desc = "多云";
    map_wmo_code(code, is_day, &desc, &ico_out);

    char tb[16];
    char sb[64];
    std::snprintf(tb, sizeof(tb), "%d°", temp_c);
    std::snprintf(sb, sizeof(sb), "南京 · %d° %s", temp_c, desc);
    temp_out = tb;
    summary_out = sb;
    cJSON_Delete(root);
    return true;
}

static bool is_local_daytime()
{
    time_t now = time(nullptr);
    if (now <= 1700000000L) return true;
    struct tm tm_now {};
    localtime_r(&now, &tm_now);
    return (tm_now.tm_hour >= 6 && tm_now.tm_hour < 18);
}

static bool parse_itboy_fallback(const char *json, std::string &temp_out, std::string &summary_out, WeatherIcon &ico_out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "status");
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *wendu = data ? cJSON_GetObjectItemCaseSensitive(data, "wendu") : nullptr;
    if (!cJSON_IsNumber(st) || st->valueint != 200 || !cJSON_IsString(wendu) || !wendu->valuestring) {
        cJSON_Delete(root);
        return false;
    }
    char *endp = nullptr;
    double val = std::strtod(wendu->valuestring, &endp);
    if (endp == wendu->valuestring) {
        cJSON_Delete(root);
        return false;
    }
    int temp_c = static_cast<int>(std::lround(val));
    const char *desc = "多云";
    cJSON *fc = cJSON_GetObjectItemCaseSensitive(data, "forecast");
    cJSON *fc0 = (cJSON_IsArray(fc) && cJSON_GetArraySize(fc) > 0) ? cJSON_GetArrayItem(fc, 0) : nullptr;
    cJSON *tp = fc0 ? cJSON_GetObjectItemCaseSensitive(fc0, "type") : nullptr;
    if (cJSON_IsString(tp) && tp->valuestring && tp->valuestring[0]) {
        desc = tp->valuestring;
    }
    bool day = is_local_daytime();
    if (std::strstr(desc, "雪")) {
        ico_out = WeatherIcon::Snow;
    } else if (std::strstr(desc, "雨") || std::strstr(desc, "雷")) {
        ico_out = WeatherIcon::Rain;
    } else if (std::strstr(desc, "晴")) {
        ico_out = day ? WeatherIcon::Sun : WeatherIcon::Moon;
    } else if (std::strstr(desc, "多云")) {
        ico_out = WeatherIcon::Partly;
    } else {
        ico_out = WeatherIcon::Cloud;
    }
    char tb[16];
    char sb[64];
    std::snprintf(tb, sizeof(tb), "%d°", temp_c);
    std::snprintf(sb, sizeof(sb), "南京 · %d° %s", temp_c, desc);
    temp_out = tb;
    summary_out = sb;
    cJSON_Delete(root);
    return true;
}

static void request_weather_refresh(bool show_toast_on_done)
{
    if (show_toast_on_done) g_wx_toast_on_done.store(true);
    if (g_wx_task) xTaskNotifyGive(g_wx_task);
}

static void weather_sync_task(void *)
{
    constexpr size_t kBufCap = 16384;
    static const char *kOpenMeteoUrl =
        "http://api.open-meteo.com/v1/forecast?latitude=32.0603&longitude=118.7969"
        "&current=temperature_2m,weather_code,is_day&timezone=Asia%2FShanghai";
    static const char *kItboyUrl =
        "http://t.weather.itboy.net/api/weather/city/101190101";

    WxHttpBuf rx;
    rx.cap = kBufCap;
    rx.buf = static_cast<char *>(heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rx.buf) {
        ESP_LOGE(TAG, "wx_sync: PSRAM alloc failed");
        g_wx_task = nullptr;
        board_psram_task_exit();
        return;
    }

    while (true) {
        while (!board_wifi_service_is_connected()) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        }
        std::string temp_str, summary_str;
        WeatherIcon ico = WeatherIcon::Cloud;
        const char *src_name = nullptr;
        bool ok = false;

        if (wx_http_get(kOpenMeteoUrl, &rx) && parse_open_meteo(rx.buf, temp_str, summary_str, ico)) {
            src_name = "open-meteo";
            ok = true;
        } else if (wx_http_get(kItboyUrl, &rx) && parse_itboy_fallback(rx.buf, temp_str, summary_str, ico)) {
            src_name = "itboy";
            ok = true;
        }

        if (ok) {
            ESP_LOGI(TAG, "Weather synced (%s): %s", src_name, summary_str.c_str());
            bool want_toast = g_wx_toast_on_done.exchange(false);
            {
                std::lock_guard<std::mutex> lock(g_snap.mtx);
                g_snap.weather_temp = temp_str;
                g_snap.weather_summary = summary_str;
                g_snap.weather_icon = ico;
                g_snap.weather_dirty = true;
                if (want_toast) {
                    g_snap.toast_msg = summary_str;
                    g_snap.toast_dirty = true;
                }
            }
        } else {
            ESP_LOGW(TAG, "Weather sync failed (open-meteo & itboy)");
            if (g_wx_toast_on_done.exchange(false)) {
                std::lock_guard<std::mutex> lock(g_snap.mtx);
                g_snap.toast_msg = "南京天气获取失败，稍后重试";
                g_snap.toast_dirty = true;
            }
        }

        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ok ? 1800000 : 60000));
    }
}

static inline lv_color_t ink_dark() { return lv_color_hex(0x0F172A); }
static inline lv_color_t ink_sec()  { return lv_color_hex(0x334155); }
static inline lv_color_t ink_white(){ return lv_color_hex(0xFFFFFF); }

static lv_obj_t *make_vision_glass(lv_obj_t *parent, int radius, lv_opa_t bg_opa = 128)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, ink_white(), 0);
    lv_obj_set_style_bg_opa(obj, bg_opa, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, ink_white(), 0);
    lv_obj_set_style_border_opa(obj, 224, 0);
    lv_obj_set_style_shadow_width(obj, 22, 0);
    lv_obj_set_style_shadow_opa(obj, 28, 0);
    lv_obj_set_style_shadow_color(obj, lv_color_hex(0x0F1C2D), 0);
    lv_obj_set_style_shadow_offset_y(obj, 8, 0);
    return obj;
}

static void show_toast_lvgl(const char *msg)
{
    if (!g_ui.toast_pill || !g_ui.toast_lbl) return;
    lv_label_set_text(g_ui.toast_lbl, msg);
    lv_obj_clear_flag(g_ui.toast_pill, LV_OBJ_FLAG_HIDDEN);
    g_ui.toast_hide_us = esp_timer_get_time() + 1800000LL;
}

static void apply_toggle_style(lv_obj_t *btn, lv_obj_t *ico, bool on)
{
    if (!btn) return;
    if (on) {
        lv_obj_set_style_bg_color(btn, ink_white(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(btn, ink_white(), 0);
        lv_obj_set_style_border_opa(btn, LV_OPA_COVER, 0);
        if (ico) {
            lv_obj_set_style_image_recolor(ico, ink_dark(), 0);
            lv_obj_set_style_image_recolor_opa(ico, LV_OPA_COVER, 0);
        }
    } else {
        lv_obj_set_style_bg_color(btn, ink_dark(), 0);
        lv_obj_set_style_bg_opa(btn, 108, 0);
        lv_obj_set_style_border_color(btn, ink_white(), 0);
        lv_obj_set_style_border_opa(btn, 96, 0);
        if (ico) {
            lv_obj_set_style_image_recolor(ico, ink_white(), 0);
            lv_obj_set_style_image_recolor_opa(ico, LV_OPA_COVER, 0);
        }
    }
}

static void set_dock_open(bool open)
{
    g_ui.dock_open = open;
    if (!g_ui.left_dock) return;
    if (open) {
        if (g_ui.grab_l_bar) lv_obj_add_flag(g_ui.grab_l_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(g_ui.left_dock, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_ui.left_dock);
        g_ui.dock_close_us = esp_timer_get_time() + (int64_t)g_ui.dock_timeout_sec * 1000000LL;
    } else {
        lv_obj_add_flag(g_ui.left_dock, LV_OBJ_FLAG_HIDDEN);
        if (g_ui.grab_l_bar) lv_obj_clear_flag(g_ui.grab_l_bar, LV_OBJ_FLAG_HIDDEN);
        g_ui.dock_close_us = 0;
    }
}

static void cc_wifi_scan_done_cb(esp_err_t err, uint16_t ap_count, const wifi_ap_record_t *ap_records, void *)
{
    std::vector<WifiApEntry> list;
    if (err == ESP_OK && ap_records) {
        for (uint16_t i = 0; i < ap_count; ++i) {
            const char *raw = reinterpret_cast<const char *>(ap_records[i].ssid);
            if (!raw || !raw[0]) continue;
            std::string ssid(raw);
            bool dup = false;
            for (auto &e : list) {
                if (e.ssid == ssid) {
                    if (ap_records[i].rssi > e.rssi) {
                        e.rssi = ap_records[i].rssi;
                        e.authmode = ap_records[i].authmode;
                    }
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                list.push_back({std::move(ssid), ap_records[i].rssi, ap_records[i].authmode, false, ""});
            }
        }
        std::sort(list.begin(), list.end(), [](const WifiApEntry &a, const WifiApEntry &b) {
            return a.rssi > b.rssi;
        });
        if (list.size() > 16) list.resize(16);
    }
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.wifi_scan_err = err;
    g_snap.wifi_raw_aps = std::move(list);
    g_snap.wifi_scan_raw_dirty = true;
}

static void start_cc_wifi_scan()
{
    if (g_ui.cc_wifi_status) lv_label_set_text(g_ui.cc_wifi_status, "正在扫描附近 Wi-Fi...");
    auto handle = board_wifi_service_get_scan_handle();
    if (!handle || esp_wifi_service_scan_request(handle, nullptr, cc_wifi_scan_done_cb, nullptr) != ESP_OK) {
        if (g_ui.cc_wifi_status) lv_label_set_text(g_ui.cc_wifi_status, "Wi-Fi 扫描忙，请稍后重试");
    }
}

static void sync_cc_sliders();

static void set_cc_open(bool open)
{
    g_ui.cc_open = open;
    if (!g_ui.cc_panel || !g_ui.cc_backdrop) return;
    if (open) {
        board_wifi_link_t link{};
        board_wifi_service_get_link(&link);
        if (g_ui.cc_wifi_ssid) {
            lv_label_set_text(g_ui.cc_wifi_ssid, link.ssid[0] ? link.ssid : "未连接");
        }
        int cur_b = board_display_brightness_get();
        if (cur_b >= 5 && cur_b <= 100) g_ui.brightness = cur_b;
        int cur_v = board_codec_volume_get();
        if (cur_v >= 0 && cur_v <= 100) g_ui.volume = cur_v;
        sync_cc_sliders();
        lv_obj_clear_flag(g_ui.cc_backdrop, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(g_ui.cc_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_ui.cc_backdrop);
        lv_obj_move_foreground(g_ui.cc_panel);
        g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
    } else {
        lv_obj_add_flag(g_ui.cc_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(g_ui.cc_backdrop, LV_OBJ_FLAG_HIDDEN);
        g_ui.cc_close_us = 0;
        if (g_ui.cc_hw_flip) {
            g_ui.cc_hw_flip = false;
            if (g_ui.cc_hw_view) lv_obj_add_flag(g_ui.cc_hw_view, LV_OBJ_FLAG_HIDDEN);
            apply_toggle_style(g_ui.cc_btn_hw, static_cast<lv_obj_t *>(lv_obj_get_user_data(g_ui.cc_btn_hw)), false);
        }
        if (g_ui.cc_wifi_flip) {
            g_ui.cc_wifi_flip = false;
            if (g_ui.cc_wifi_view) lv_obj_add_flag(g_ui.cc_wifi_view, LV_OBJ_FLAG_HIDDEN);
        }
        if (g_ui.cc_main_row) lv_obj_clear_flag(g_ui.cc_main_row, LV_OBJ_FLAG_HIDDEN);
    }
}

static void cycle_wallpaper()
{
    g_ui.wp_idx = (g_ui.wp_idx + 1) % 3;
    if (g_ui.wp_idx == 0) {
        if (g_ui.wp_img) lv_obj_clear_flag(g_ui.wp_img, LV_OBJ_FLAG_HIDDEN);
        if (g_ui.wp_grad) lv_obj_add_flag(g_ui.wp_grad, LV_OBJ_FLAG_HIDDEN);
        show_toast_lvgl("壁纸：晨雾雪湖");
    } else if (g_ui.wp_idx == 1) {
        if (g_ui.wp_img) lv_obj_add_flag(g_ui.wp_img, LV_OBJ_FLAG_HIDDEN);
        if (g_ui.wp_grad) {
            lv_obj_set_style_bg_color(g_ui.wp_grad, lv_color_hex(0xBCCFD9), 0);
            lv_obj_set_style_bg_grad_color(g_ui.wp_grad, lv_color_hex(0x7B94A6), 0);
            lv_obj_clear_flag(g_ui.wp_grad, LV_OBJ_FLAG_HIDDEN);
        }
        show_toast_lvgl("壁纸：静谧冰峡");
    } else {
        if (g_ui.wp_img) lv_obj_add_flag(g_ui.wp_img, LV_OBJ_FLAG_HIDDEN);
        if (g_ui.wp_grad) {
            lv_obj_set_style_bg_color(g_ui.wp_grad, lv_color_hex(0xCFD8E3), 0);
            lv_obj_set_style_bg_grad_color(g_ui.wp_grad, lv_color_hex(0xE8D8C8), 0);
            lv_obj_clear_flag(g_ui.wp_grad, LV_OBJ_FLAG_HIDDEN);
        }
        show_toast_lvgl("壁纸：暖雾晨曦");
    }
}

static void sync_cc_sliders()
{
    if (g_ui.cc_bri_slider) lv_slider_set_value(g_ui.cc_bri_slider, g_ui.brightness, LV_ANIM_OFF);
    if (g_ui.cc_bri_lbl) {
        char b[16];
        std::snprintf(b, sizeof(b), "%d%%", g_ui.brightness);
        lv_label_set_text(g_ui.cc_bri_lbl, b);
    }
    int v = g_ui.muted ? 0 : g_ui.volume;
    if (g_ui.cc_vol_slider) lv_slider_set_value(g_ui.cc_vol_slider, v, LV_ANIM_OFF);
    if (g_ui.cc_vol_lbl) {
        char b[16];
        std::snprintf(b, sizeof(b), "%d%%", v);
        lv_label_set_text(g_ui.cc_vol_lbl, b);
    }
    apply_toggle_style(g_ui.cc_toggles[2], g_ui.cc_toggle_icos[2], g_ui.muted);
}

static lv_color_t voice_dot_color(VoiceState st)
{
    switch (st) {
    case VoiceState::Booting:      return lv_color_hex(0xF59E0B);
    case VoiceState::Listening:    return lv_color_hex(0x10B981);
    case VoiceState::Speaking:     return lv_color_hex(0x6366F1);
    default:                       return lv_color_hex(0x64748B);
    }
}

static void refresh_timer_cb(lv_timer_t *)
{
    int64_t now_us = esp_timer_get_time();

    // 1. Auto-hide Dock, Control Center, Toast
    bool pwd_open = glass_ime_08::is_open();
    if (g_ui.dock_open && g_ui.dock_close_us > 0 && now_us >= g_ui.dock_close_us) {
        set_dock_open(false);
    }
    if (g_ui.cc_open && !pwd_open && g_ui.cc_close_us > 0 && now_us >= g_ui.cc_close_us) {
        set_cc_open(false);
    }
    if (g_ui.toast_hide_us > 0 && now_us >= g_ui.toast_hide_us) {
        g_ui.toast_hide_us = 0;
        if (g_ui.toast_pill) lv_obj_add_flag(g_ui.toast_pill, LV_OBJ_FLAG_HIDDEN);
    }

    // Refresh Wi-Fi status label while Control Center is open
    static int64_t s_last_wifi_poll_us = 0;
    if (g_ui.cc_open && g_ui.cc_wifi_ssid && (now_us - s_last_wifi_poll_us) >= 1000000LL) {
        s_last_wifi_poll_us = now_us;
        board_wifi_link_t link{};
        board_wifi_service_get_link(&link);
        if (link.state == BOARD_WIFI_LINK_GOT_IP && link.ssid[0]) {
            lv_label_set_text(g_ui.cc_wifi_ssid, link.ssid);
        } else if ((link.state == BOARD_WIFI_LINK_CONNECTING || link.state == BOARD_WIFI_LINK_ASSOCIATED) && link.ssid[0]) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), "连接中: %s", link.ssid);
            lv_label_set_text(g_ui.cc_wifi_ssid, buf);
        } else {
            lv_label_set_text(g_ui.cc_wifi_ssid, "未连接");
        }
    }

    // 2. Debounced volume commit (protects Codec I2C from slider flood)
    if (g_ui.pending_vol >= 0 && (now_us - g_ui.last_vol_commit_us) >= 90000LL) {
        int v = g_ui.pending_vol;
        g_ui.pending_vol = -1;
        g_ui.last_vol_commit_us = now_us;
        if (g_ui.actions.on_volume_change) g_ui.actions.on_volume_change(v);
    }

    // 3. Clock & Date
    time_t now = time(nullptr);
    if (now > 1700000000L && g_ui.clock_lbl) {
        struct tm tm_now {};
        localtime_r(&now, &tm_now);
        char clk[8];
        std::snprintf(clk, sizeof(clk), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
        if (std::strcmp(clk, g_ui.last_clock) != 0) {
            std::snprintf(g_ui.last_clock, sizeof(g_ui.last_clock), "%s", clk);
            lv_label_set_text(g_ui.clock_lbl, clk);
        }
        if (g_ui.date_lbl) {
            static const char *const WDAYS[7] = {
                "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
            };
            char dt[32];
            int wd = (tm_now.tm_wday >= 0 && tm_now.tm_wday < 7) ? tm_now.tm_wday : 0;
            std::snprintf(dt, sizeof(dt), "%d月%d日 %s", tm_now.tm_mon + 1, tm_now.tm_mday, WDAYS[wd]);
            if (std::strcmp(dt, g_ui.last_date) != 0) {
                std::snprintf(g_ui.last_date, sizeof(g_ui.last_date), "%s", dt);
                lv_label_set_text(g_ui.date_lbl, dt);
            }
        }
    }

    // 4. Snapshot sync
    VoiceState vs;
    std::string boot_st, cap, emo, trk_title, trk_artist, toast_msg;
    bool playing = false, hermes_run = false, music_run = false;
    bool mini_dirty = false, mini_vis = true, toast_dirty = false;
    bool wifi_dirty = false;
    bool cover_dirty = false, cover_has_art = false;
    uint8_t cover_slot = 0;
    bool wx_dirty = false;
    std::string wx_temp, wx_summary;
    WeatherIcon wx_icon = WeatherIcon::Cloud;
    esp_err_t wifi_err = ESP_OK;
    std::vector<WifiApEntry> wifi_aps;
    uint32_t dma_free = 0, dma_largest = 0;
    {
        std::lock_guard<std::mutex> lock(g_snap.mtx);
        if (!g_snap.dirty && !g_snap.mini_music_dirty && !g_snap.toast_dirty &&
            !g_snap.wifi_scan_dirty && !g_snap.cover_dirty && !g_snap.weather_dirty) return;
        g_snap.dirty = false;
        vs = g_snap.voice_state;
        boot_st = g_snap.boot_status;
        cap = g_snap.caption;
        emo = g_snap.emote;
        playing = g_snap.playing;
        trk_title = g_snap.track_title;
        trk_artist = g_snap.track_artist;
        hermes_run = g_snap.hermes_running;
        music_run = g_snap.music_running;
        mini_dirty = g_snap.mini_music_dirty;
        mini_vis = g_snap.mini_music_visible;
        g_snap.mini_music_dirty = false;
        toast_dirty = g_snap.toast_dirty;
        toast_msg = g_snap.toast_msg;
        g_snap.toast_dirty = false;
        wifi_dirty = g_snap.wifi_scan_dirty;
        wifi_err = g_snap.wifi_scan_err;
        if (wifi_dirty) wifi_aps = std::move(g_snap.wifi_aps);
        g_snap.wifi_scan_dirty = false;
        cover_dirty = g_snap.cover_dirty;
        cover_has_art = g_snap.cover_has_art;
        cover_slot = g_snap.cover_slot;
        if (cover_dirty && cover_has_art) {
            /* 在持 g_snap.mtx 内原子登记读槽，消灭锁外登记的时间窗 */
            g_ui.cover_read_slot.store(cover_slot, std::memory_order_release);
        }
        g_snap.cover_dirty = false;
        wx_dirty = g_snap.weather_dirty;
        if (wx_dirty) {
            wx_temp = g_snap.weather_temp;
            wx_summary = g_snap.weather_summary;
            wx_icon = g_snap.weather_icon;
            g_snap.weather_dirty = false;
        }
        dma_free = g_snap.dma_free;
        dma_largest = g_snap.dma_largest;
    }

    if (wifi_dirty && g_ui.cc_wifi_list) {
        lv_obj_clean(g_ui.cc_wifi_list);
        if (wifi_err != ESP_OK) {
            if (g_ui.cc_wifi_status) lv_label_set_text(g_ui.cc_wifi_status, "扫描失败，请点刷新重试");
        } else if (wifi_aps.empty()) {
            if (g_ui.cc_wifi_status) lv_label_set_text(g_ui.cc_wifi_status, "未扫描到附近 Wi-Fi");
        } else {
            if (g_ui.cc_wifi_status) {
                char sb[48];
                std::snprintf(sb, sizeof(sb), "附近 Wi-Fi（%u 个）· 点击切换", (unsigned)wifi_aps.size());
                lv_label_set_text(g_ui.cc_wifi_status, sb);
            }
            board_wifi_link_t link{};
            board_wifi_service_get_link(&link);
            for (const auto &ap : wifi_aps) {
                bool is_cur = (link.state == BOARD_WIFI_LINK_GOT_IP && std::strcmp(link.ssid, ap.ssid.c_str()) == 0);
                bool is_saved = ap.is_saved;
                bool is_open = (ap.authmode == WIFI_AUTH_OPEN);

                lv_obj_t *row = make_vision_glass(g_ui.cc_wifi_list, 14, is_cur ? 235 : 150);
                lv_obj_set_size(row, 560, 42);
                lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);

                lv_obj_t *sl = lv_label_create(row);
                lv_label_set_text(sl, ap.ssid.c_str());
                lv_label_set_long_mode(sl, LV_LABEL_LONG_MODE_DOTS);
                lv_obj_set_width(sl, 360);
                lv_obj_align(sl, LV_ALIGN_LEFT_MID, 14, 0);
                lv_obj_set_style_text_font(sl, g_ui.zh_font, 0);
                lv_obj_set_style_text_color(sl, ink_dark(), 0);

                lv_obj_t *rl = lv_label_create(row);
                char rb[40];
                if (is_cur) std::snprintf(rb, sizeof(rb), "已连接");
                else if (is_saved) std::snprintf(rb, sizeof(rb), "已保存 · %d dBm", (int)ap.rssi);
                else if (is_open) std::snprintf(rb, sizeof(rb), "开放 · %d dBm", (int)ap.rssi);
                else std::snprintf(rb, sizeof(rb), "%d dBm · 需密码", (int)ap.rssi);
                lv_label_set_text(rl, rb);
                lv_obj_align(rl, LV_ALIGN_RIGHT_MID, -14, 0);
                lv_obj_set_style_text_font(rl, g_ui.zh_font, 0);
                lv_obj_set_style_text_color(rl, is_cur ? lv_color_hex(0x059669) : ink_sec(), 0);

                if (!is_cur) {
                    struct ApClickCtx {
                        std::string ssid;
                        std::string saved_pass;
                        bool direct;
                    };
                    auto *ctx = new ApClickCtx{
                        ap.ssid,
                        is_saved ? ap.saved_pass : std::string(),
                        is_saved || is_open
                    };
                    lv_obj_add_event_cb(row, [](lv_event_t *e) {
                        lv_event_code_t code = lv_event_get_code(e);
                        auto *c = static_cast<ApClickCtx *>(lv_event_get_user_data(e));
                        if (code == LV_EVENT_DELETE) { delete c; return; }
                        if (code != LV_EVENT_CLICKED) return;
                        g_ui.cc_close_us = esp_timer_get_time() + 45000000LL;
                        if (c->direct) {
                            {
                                std::lock_guard<std::mutex> lock(g_snap.mtx);
                                g_snap.pending_wifi_ssid = c->ssid;
                                g_snap.pending_wifi_pwd = c->saved_pass;
                                g_snap.pending_wifi_connect = true;
                            }
                            if (g_ui.cc_wifi_status) {
                                std::string msg = "正在切换至 " + c->ssid + "...";
                                lv_label_set_text(g_ui.cc_wifi_status, msg.c_str());
                            }
                        } else {
                            std::string ssid_copy = c->ssid;
                            std::string tag = "Wi-Fi · " + ssid_copy;
                            glass_ime_08::OpenConfig cfg;
                            cfg.mode = glass_ime_08::Mode::WifiPassword;
                            cfg.mode_tag = tag.c_str();
                            cfg.placeholder = "输入 Wi-Fi 密码...";
                            cfg.submit_label = "连接";
                            cfg.on_submit = [ssid_copy](const std::string &pwd) {
                                {
                                    std::lock_guard<std::mutex> lock(g_snap.mtx);
                                    g_snap.pending_wifi_ssid = ssid_copy;
                                    g_snap.pending_wifi_pwd = pwd;
                                    g_snap.pending_wifi_connect = true;
                                }
                                if (g_ui.cc_wifi_status) {
                                    std::string msg = "正在连接 " + ssid_copy + "...";
                                    lv_label_set_text(g_ui.cc_wifi_status, msg.c_str());
                                }
                                g_ui.cc_close_us = esp_timer_get_time() + 45000000LL;
                            };
                            glass_ime_08::open(cfg);
                        }
                    }, LV_EVENT_ALL, ctx);
                }
            }
        }
    }

    if (toast_dirty && !toast_msg.empty()) {
        show_toast_lvgl(toast_msg.c_str());
    }

    if (wx_dirty) {
        if (g_ui.weather_temp_lbl) lv_label_set_text(g_ui.weather_temp_lbl, wx_temp.c_str());
        if (g_ui.weather_ico) lv_image_set_src(g_ui.weather_ico, weather_icon_dsc(wx_icon));
        g_ui.weather_summary = wx_summary;
        g_ui.last_weather_ok_us = now_us;
    }

    if (mini_dirty && g_ui.mini_card) {
        g_ui.mini_visible = mini_vis;
        if (mini_vis) lv_obj_clear_flag(g_ui.mini_card, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_ui.mini_card, LV_OBJ_FLAG_HIDDEN);
    }

    if (cover_dirty) {
        if (cover_has_art && cover_slot < 3 && g_ui.mini_cov_buf[cover_slot] && g_ui.cc_cov_buf[cover_slot]) {
            if (g_ui.mini_cov_img) {
                std::memset(&g_ui.mini_cov_dsc, 0, sizeof(g_ui.mini_cov_dsc));
                g_ui.mini_cov_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
                g_ui.mini_cov_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
                g_ui.mini_cov_dsc.header.w = 96;
                g_ui.mini_cov_dsc.header.h = 96;
                g_ui.mini_cov_dsc.header.stride = 96 * 2;
                g_ui.mini_cov_dsc.data_size = 96 * 96 * 2;
                g_ui.mini_cov_dsc.data = g_ui.mini_cov_buf[cover_slot];
                lv_image_set_src(g_ui.mini_cov_img, &g_ui.mini_cov_dsc);
                lv_obj_clear_flag(g_ui.mini_cov_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_invalidate(g_ui.mini_cov_img);
            }
            if (g_ui.cc_cov_img) {
                std::memset(&g_ui.cc_cov_dsc, 0, sizeof(g_ui.cc_cov_dsc));
                g_ui.cc_cov_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
                g_ui.cc_cov_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
                g_ui.cc_cov_dsc.header.w = 52;
                g_ui.cc_cov_dsc.header.h = 52;
                g_ui.cc_cov_dsc.header.stride = 52 * 2;
                g_ui.cc_cov_dsc.data_size = 52 * 52 * 2;
                g_ui.cc_cov_dsc.data = g_ui.cc_cov_buf[cover_slot];
                lv_image_set_src(g_ui.cc_cov_img, &g_ui.cc_cov_dsc);
                lv_obj_clear_flag(g_ui.cc_cov_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_invalidate(g_ui.cc_cov_img);
            }
        } else {
            if (g_ui.mini_cov_img) {
                lv_image_set_src(g_ui.mini_cov_img, nullptr);
                lv_obj_add_flag(g_ui.mini_cov_img, LV_OBJ_FLAG_HIDDEN);
            }
            if (g_ui.cc_cov_img) {
                lv_image_set_src(g_ui.cc_cov_img, nullptr);
                lv_obj_add_flag(g_ui.cc_cov_img, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    // Running indicator dots in Left Dock
    if (g_ui.dock_hermes_dot) {
        if (hermes_run) lv_obj_clear_flag(g_ui.dock_hermes_dot, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_ui.dock_hermes_dot, LV_OBJ_FLAG_HIDDEN);
    }
    if (g_ui.dock_music_dot) {
        if (music_run) lv_obj_clear_flag(g_ui.dock_music_dot, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_ui.dock_music_dot, LV_OBJ_FLAG_HIDDEN);
    }

    // Mini Music Card + Control Center Media Tile
    if (g_ui.mini_title) lv_label_set_text(g_ui.mini_title, trk_title.c_str());
    if (g_ui.mini_artist) lv_label_set_text(g_ui.mini_artist, trk_artist.c_str());
    if (g_ui.cc_mini_title) lv_label_set_text(g_ui.cc_mini_title, trk_title.c_str());
    if (g_ui.cc_mini_artist) lv_label_set_text(g_ui.cc_mini_artist, trk_artist.c_str());
    const lv_image_dsc_t *p_ico = playing ? &ico_media_pause : &ico_media_play;
    if (g_ui.mini_play_ico) lv_image_set_src(g_ui.mini_play_ico, p_ico);
    if (g_ui.cc_play_ico) lv_image_set_src(g_ui.cc_play_ico, p_ico);

    // System-Level XiaoZhi Voice Capsule (HIDDEN in Booting / Slept / LocalPlaying standby)
    if (g_ui.voice_pill) {
        bool show_voice = (vs == VoiceState::Listening || vs == VoiceState::Speaking);
        if (!show_voice) {
            lv_obj_add_flag(g_ui.voice_pill, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(g_ui.voice_pill, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(g_ui.voice_pill);
            if (g_ui.voice_dot) lv_obj_set_style_bg_color(g_ui.voice_dot, voice_dot_color(vs), 0);
            if (g_ui.voice_lbl) {
                std::string txt;
                if (vs == VoiceState::Booting && !boot_st.empty()) txt = boot_st;
                else if (vs == VoiceState::Listening && cap.empty()) txt = "小智正在聆听，请说…";
                else txt = !emo.empty() ? ("[" + emo + "] " + cap) : cap;
                lv_label_set_text(g_ui.voice_lbl, txt.c_str());
            }
        }
    }

    // Hardware telemetry view
    if (g_ui.cc_hw_dma_lbl && dma_free > 0) {
        char dbuf[48];
        std::snprintf(dbuf, sizeof(dbuf), "DMA 空闲 %uK / 最大块 %uK",
                      (unsigned)(dma_free / 1024), (unsigned)(dma_largest / 1024));
        lv_label_set_text(g_ui.cc_hw_dma_lbl, dbuf);
    }
    if (g_ui.cc_hw_psram_lbl) {
        size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        char pbuf[48];
        std::snprintf(pbuf, sizeof(pbuf), "PSRAM 剩余 %.1f MB · LVGL 9.6", psram_free / (1024.0 * 1024.0));
        lv_label_set_text(g_ui.cc_hw_psram_lbl, pbuf);
    }
    if (g_ui.cc_hw_wifi_lbl) {
        board_wifi_link_t link{};
        board_wifi_service_get_link(&link);
        char wbuf[64];
        std::snprintf(wbuf, sizeof(wbuf), "Wi-Fi：%s", link.ssid[0] ? link.ssid : "未连接");
        lv_label_set_text(g_ui.cc_hw_wifi_lbl, wbuf);
    }
}

static lv_obj_t *make_icon_btn(lv_obj_t *parent, int w, int h, int radius,
                               const lv_image_dsc_t *dsc, lv_obj_t **ico_out)
{
    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, w, h);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(btn, ink_white(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, 72, LV_STATE_PRESSED);
    lv_obj_t *ico = lv_image_create(btn);
    lv_image_set_src(ico, dsc);
    lv_obj_center(ico);
    lv_obj_clear_flag(ico, LV_OBJ_FLAG_CLICKABLE);
    if (ico_out) *ico_out = ico;
    return btn;
}

}  // namespace

/* LVGL 显示锁的极简 RAII：init() 里任何提前 return / 异常路径都自动解锁，
   避免一次早退就让 LVGL 任务永久死锁（原实现从 715 行持锁到 1418 行，全靠人工配对）。 */
struct DisplayLockGuard {
    bool locked = false;
    explicit DisplayLockGuard(int32_t timeout_ms) { locked = board_display_lock(timeout_ms); }
    ~DisplayLockGuard() { if (locked) board_display_unlock(); }
    DisplayLockGuard(const DisplayLockGuard &) = delete;
    DisplayLockGuard &operator=(const DisplayLockGuard &) = delete;
    bool ok() const { return locked; }
};

bool init(lv_display_t *disp, const lv_font_t *zh_font, Actions actions)
{
    if (!disp) return false;
    DisplayLockGuard display_lock(-1);
    if (!display_lock.ok()) {
        ESP_LOGE(TAG, "Failed to lock LVGL display");
        return false;
    }

    g_ui.zh_font = get_zh_20_font(zh_font);
    g_ui.actions = std::move(actions);

    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, 1280, 720);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xC8D6E2), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, [](lv_event_t *e) {
        if (lv_event_get_target(e) != lv_event_get_current_target(e)) return;
        if (g_ui.dock_open) {
            set_dock_open(false);
        }
    }, LV_EVENT_CLICKED, nullptr);

    // 1. Wallpaper Layer (snowlake_v12 RGB565 in Flash + 2 Nordic gradient fallbacks)
    g_ui.wp_grad = lv_obj_create(scr);
    lv_obj_remove_style_all(g_ui.wp_grad);
    lv_obj_set_size(g_ui.wp_grad, 1280, 720);
    lv_obj_set_style_bg_opa(g_ui.wp_grad, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_dir(g_ui.wp_grad, LV_GRAD_DIR_VER, 0);
    lv_obj_add_flag(g_ui.wp_grad, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(g_ui.wp_grad, LV_OBJ_FLAG_CLICKABLE);

    g_ui.wp_img = lv_image_create(scr);
    lv_image_set_src(g_ui.wp_img, &wp_snowlake_v12_dsc);
    lv_obj_set_pos(g_ui.wp_img, 0, 0);
    lv_obj_clear_flag(g_ui.wp_img, LV_OBJ_FLAG_CLICKABLE);

    // 2. Top-Right Right-Aligned Flex Column (Clock + 28px Date/Weekday + 36px Weather)
    lv_obj_t *tr_col = lv_obj_create(scr);
    lv_obj_remove_style_all(tr_col);
    lv_obj_set_size(tr_col, 380, LV_SIZE_CONTENT);
    lv_obj_align(tr_col, LV_ALIGN_TOP_RIGHT, -46, 28);
    lv_obj_clear_flag(tr_col, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_flex_flow(tr_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tr_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_row(tr_col, 14, 0);

    g_ui.clock_lbl = lv_label_create(tr_col);
    lv_label_set_text(g_ui.clock_lbl, "18:58");
    lv_obj_set_style_text_font(g_ui.clock_lbl, &font_clock_thin_84, 0);
    lv_obj_set_style_text_color(g_ui.clock_lbl, ink_white(), 0);

    g_ui.date_lbl = lv_label_create(tr_col);
    lv_label_set_text(g_ui.date_lbl, "");
    lv_obj_set_style_text_font(g_ui.date_lbl, &font_date_28, 0);
    lv_obj_set_style_text_color(g_ui.date_lbl, ink_white(), 0);
    lv_obj_set_style_text_opa(g_ui.date_lbl, 240, 0);

    lv_obj_t *w_row = lv_obj_create(tr_col);
    lv_obj_remove_style_all(w_row);
    lv_obj_set_size(w_row, LV_SIZE_CONTENT, 34);
    lv_obj_clear_flag(w_row, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_flex_flow(w_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(w_row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(w_row, 8, 0);
    g_ui.weather_ico = lv_image_create(w_row);
    lv_image_set_src(g_ui.weather_ico, &ico_wx_cloud);
    g_ui.weather_temp_lbl = lv_label_create(w_row);
    lv_label_set_text(g_ui.weather_temp_lbl, "--°");
    lv_obj_set_style_text_font(g_ui.weather_temp_lbl, &font_temp_36, 0);
    lv_obj_set_style_text_color(g_ui.weather_temp_lbl, ink_white(), 0);

    // 3. Bottom-Right Compact Mini Music Card (344x124, right=-36, bottom=-30, hidden on boot)
    g_ui.mini_card = make_vision_glass(scr, 24, 134);
    lv_obj_set_size(g_ui.mini_card, 344, 124);
    lv_obj_align(g_ui.mini_card, LV_ALIGN_BOTTOM_RIGHT, -36, -30);
    lv_obj_add_flag(g_ui.mini_card, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *cov = lv_obj_create(g_ui.mini_card);
    lv_obj_remove_style_all(cov);
    lv_obj_set_size(cov, 96, 96);
    lv_obj_set_pos(cov, 14, 14);
    lv_obj_set_style_radius(cov, 16, 0);
    lv_obj_set_style_clip_corner(cov, true, 0);
    lv_obj_set_style_bg_color(cov, lv_color_hex(0x8DA4B8), 0);
    lv_obj_set_style_bg_grad_color(cov, lv_color_hex(0x516475), 0);
    lv_obj_set_style_bg_grad_dir(cov, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(cov, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cov, 1, 0);
    lv_obj_set_style_border_color(cov, ink_white(), 0);
    lv_obj_set_style_border_opa(cov, 140, 0);
    lv_obj_clear_flag(cov, LV_OBJ_FLAG_SCROLLABLE);

    g_ui.mini_cov_img = lv_image_create(cov);
    lv_obj_set_size(g_ui.mini_cov_img, 96, 96);
    lv_obj_set_pos(g_ui.mini_cov_img, 0, 0);
    lv_obj_set_style_radius(g_ui.mini_cov_img, 16, 0);
    lv_obj_set_style_clip_corner(g_ui.mini_cov_img, true, 0);
    lv_obj_clear_flag(g_ui.mini_cov_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_ui.mini_cov_img, LV_OBJ_FLAG_HIDDEN);

    g_ui.mini_title = lv_label_create(g_ui.mini_card);
    lv_label_set_text(g_ui.mini_title, "未在播放");
    lv_label_set_long_mode(g_ui.mini_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.mini_title, 172);
    lv_obj_set_pos(g_ui.mini_title, 122, 16);
    lv_obj_set_style_text_font(g_ui.mini_title, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.mini_title, ink_dark(), 0);

    g_ui.mini_artist = lv_label_create(g_ui.mini_card);
    lv_label_set_text(g_ui.mini_artist, "点击打开音乐");
    lv_label_set_long_mode(g_ui.mini_artist, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.mini_artist, 206);
    lv_obj_set_pos(g_ui.mini_artist, 122, 46);
    lv_obj_set_style_text_font(g_ui.mini_artist, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.mini_artist, ink_sec(), 0);

    // Top-right unified Note icon button on Mini Music Card -> opens Full Music App
    lv_obj_t *pip_ico = nullptr;
    lv_obj_t *pip_btn = make_icon_btn(g_ui.mini_card, 32, 32, 16, &ico_pip_toggle, &pip_ico);
    lv_obj_set_pos(pip_btn, 300, 12);
    lv_obj_set_style_bg_color(pip_btn, ink_white(), 0);
    lv_obj_set_style_bg_opa(pip_btn, 140, 0);
    lv_obj_set_style_image_recolor(pip_ico, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(pip_ico, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(pip_btn, [](lv_event_t *) {
        if (g_ui.actions.on_open_music) g_ui.actions.on_open_music();
    }, LV_EVENT_CLICKED, nullptr);

    // Prev / Play-Pause / Next on Mini Music Card
    lv_obj_t *m_prev_ico = nullptr, *m_next_ico = nullptr;
    lv_obj_t *m_prev = make_icon_btn(g_ui.mini_card, 36, 36, 18, &ico_media_prev, &m_prev_ico);
    lv_obj_set_pos(m_prev, 122, 76);
    lv_obj_set_style_image_recolor(m_prev_ico, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(m_prev_ico, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(m_prev, [](lv_event_t *) {
        if (g_ui.actions.on_media_prev) g_ui.actions.on_media_prev();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *m_play = make_icon_btn(g_ui.mini_card, 40, 40, 20, &ico_media_play, &g_ui.mini_play_ico);
    lv_obj_set_pos(m_play, 174, 74);
    lv_obj_set_style_bg_color(m_play, ink_white(), 0);
    lv_obj_set_style_bg_opa(m_play, 220, 0);
    lv_obj_set_style_image_recolor(g_ui.mini_play_ico, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(g_ui.mini_play_ico, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(m_play, [](lv_event_t *) {
        if (g_ui.actions.on_media_toggle) g_ui.actions.on_media_toggle();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *m_next = make_icon_btn(g_ui.mini_card, 36, 36, 18, &ico_media_next, &m_next_ico);
    lv_obj_set_pos(m_next, 228, 76);
    lv_obj_set_style_image_recolor(m_next_ico, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(m_next_ico, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(m_next, [](lv_event_t *) {
        if (g_ui.actions.on_media_next) g_ui.actions.on_media_next();
    }, LV_EVENT_CLICKED, nullptr);

    // 4. Top-Layer Global Shell Controls (persist above fullscreen apps!)
    lv_obj_t *top = lv_layer_top();

    // Left-edge invisible touch grabber + pill indicator
    lv_obj_t *grab_l = lv_obj_create(top);
    lv_obj_remove_style_all(grab_l);
    lv_obj_set_size(grab_l, 26, 320);
    lv_obj_set_pos(grab_l, 0, 200);
    lv_obj_add_flag(grab_l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *grab_l_bar = lv_obj_create(grab_l);
    lv_obj_remove_style_all(grab_l_bar);
    lv_obj_set_size(grab_l_bar, 4, 64);
    lv_obj_set_pos(grab_l_bar, 8, 128);
    lv_obj_set_style_radius(grab_l_bar, 2, 0);
    lv_obj_set_style_bg_color(grab_l_bar, ink_white(), 0);
    lv_obj_set_style_bg_opa(grab_l_bar, 130, 0);
    lv_obj_add_flag(grab_l_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(grab_l_bar, LV_OBJ_FLAG_CLICKABLE);
    g_ui.grab_l_bar = grab_l_bar;
    lv_obj_add_event_cb(grab_l, [](lv_event_t *) {
        set_dock_open(!g_ui.dock_open);
    }, LV_EVENT_CLICKED, nullptr);

    // Top-edge invisible touch grabber (no stray visible bar on boot)
    lv_obj_t *grab_t = lv_obj_create(top);
    lv_obj_remove_style_all(grab_t);
    lv_obj_set_size(grab_t, 380, 36);
    lv_obj_set_pos(grab_t, 450, 0);
    lv_obj_add_flag(grab_t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(grab_t, [](lv_event_t *) {
        set_cc_open(!g_ui.cc_open);
    }, LV_EVENT_CLICKED, nullptr);

    // Left Vertical Spatial Glass Dock (88x442, x=46, y=139, radius=44)
    g_ui.left_dock = make_vision_glass(top, 44, 112);
    lv_obj_set_size(g_ui.left_dock, 88, 442);
    lv_obj_set_pos(g_ui.left_dock, 46, 139);
    lv_obj_set_style_pad_ver(g_ui.left_dock, 22, 0);
    lv_obj_set_flex_flow(g_ui.left_dock, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(g_ui.left_dock, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    const lv_image_dsc_t *dock_icons[5] = {
        &ico_dock_weather, &ico_dock_wallpaper, &ico_dock_hermes, &ico_dock_music, &ico_dock_home
    };
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *b = make_icon_btn(g_ui.left_dock, 68, 68, 34, dock_icons[i], nullptr);
        if (i == 2 || i == 3) {
            lv_obj_t *dot = lv_obj_create(b);
            lv_obj_remove_style_all(dot);
            lv_obj_set_size(dot, 6, 6);
            lv_obj_align(dot, LV_ALIGN_LEFT_MID, 3, 0);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, ink_white(), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
            if (i == 2) g_ui.dock_hermes_dot = dot;
            else g_ui.dock_music_dot = dot;
        }
        lv_obj_set_user_data(b, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(static_cast<lv_obj_t *>(lv_event_get_current_target(e)))));
            set_dock_open(true);  // reset auto-hide timer
            if (idx == 0) {
                show_toast_lvgl(g_ui.weather_summary.c_str());
                if (g_ui.last_weather_ok_us == 0 ||
                    (esp_timer_get_time() - g_ui.last_weather_ok_us) > 60LL * 1000000LL) {
                    request_weather_refresh(true);
                }
            } else if (idx == 1) {
                cycle_wallpaper();
            } else if (idx == 2) {
                set_dock_open(false);
                if (g_ui.actions.on_open_hermes) g_ui.actions.on_open_hermes();
            } else if (idx == 3) {
                set_dock_open(false);
                if (g_ui.actions.on_open_music) g_ui.actions.on_open_music();
            } else if (idx == 4) {
                set_cc_open(false);
                set_dock_open(false);
                if (g_ui.actions.on_go_home) g_ui.actions.on_go_home();
            }
        }, LV_EVENT_CLICKED, nullptr);
    }
    set_dock_open(true);

    // Control Center Outside-Tap Dismiss Backdrop
    g_ui.cc_backdrop = lv_obj_create(top);
    lv_obj_remove_style_all(g_ui.cc_backdrop);
    lv_obj_set_size(g_ui.cc_backdrop, 1280, 720);
    lv_obj_add_flag(g_ui.cc_backdrop, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));
    lv_obj_add_event_cb(g_ui.cc_backdrop, [](lv_event_t *) {
        set_cc_open(false);
    }, LV_EVENT_CLICKED, nullptr);

    // Unified Pure-White Liquid Glass Control Center (656x332, x=312, y=24, radius=32)
    g_ui.cc_panel = make_vision_glass(top, 32, 148);
    lv_obj_set_size(g_ui.cc_panel, 656, 332);
    lv_obj_set_pos(g_ui.cc_panel, 312, 24);
    lv_obj_add_flag(g_ui.cc_panel, LV_OBJ_FLAG_HIDDEN);

    // CC Top Row: Wi-Fi Capsule + 3 Circular Buttons
    lv_obj_t *wifi_cap = lv_obj_create(g_ui.cc_panel);
    lv_obj_remove_style_all(wifi_cap);
    lv_obj_set_size(wifi_cap, 368, 60);
    lv_obj_set_pos(wifi_cap, 22, 18);
    lv_obj_set_style_radius(wifi_cap, 30, 0);
    lv_obj_set_style_bg_color(wifi_cap, ink_white(), 0);
    lv_obj_set_style_bg_opa(wifi_cap, 128, 0);
    lv_obj_set_style_border_width(wifi_cap, 1, 0);
    lv_obj_set_style_border_color(wifi_cap, ink_white(), 0);
    lv_obj_set_style_border_opa(wifi_cap, 190, 0);
    lv_obj_clear_flag(wifi_cap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(wifi_cap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(wifi_cap, [](lv_event_t *) {
        g_ui.cc_wifi_flip = !g_ui.cc_wifi_flip;
        if (g_ui.cc_wifi_flip) {
            if (g_ui.cc_hw_flip) {
                g_ui.cc_hw_flip = false;
                if (g_ui.cc_hw_view) lv_obj_add_flag(g_ui.cc_hw_view, LV_OBJ_FLAG_HIDDEN);
                apply_toggle_style(g_ui.cc_btn_hw, static_cast<lv_obj_t *>(lv_obj_get_user_data(g_ui.cc_btn_hw)), false);
            }
            if (g_ui.cc_main_row) lv_obj_add_flag(g_ui.cc_main_row, LV_OBJ_FLAG_HIDDEN);
            if (g_ui.cc_wifi_view) lv_obj_clear_flag(g_ui.cc_wifi_view, LV_OBJ_FLAG_HIDDEN);
            start_cc_wifi_scan();
            g_ui.cc_close_us = esp_timer_get_time() + 45000000LL;
        } else {
            if (g_ui.cc_wifi_view) lv_obj_add_flag(g_ui.cc_wifi_view, LV_OBJ_FLAG_HIDDEN);
            if (g_ui.cc_main_row) lv_obj_clear_flag(g_ui.cc_main_row, LV_OBJ_FLAG_HIDDEN);
            g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
        }
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *w_badge = lv_obj_create(wifi_cap);
    lv_obj_remove_style_all(w_badge);
    lv_obj_set_size(w_badge, 46, 46);
    lv_obj_set_pos(w_badge, 7, 7);
    lv_obj_set_style_radius(w_badge, 23, 0);
    lv_obj_set_style_bg_color(w_badge, ink_white(), 0);
    lv_obj_set_style_bg_opa(w_badge, LV_OPA_COVER, 0);
    lv_obj_clear_flag(w_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *w_ico = lv_image_create(w_badge);
    lv_image_set_src(w_ico, &ico_cc_wifi);
    lv_obj_center(w_ico);
    lv_obj_set_style_image_recolor(w_ico, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(w_ico, LV_OPA_COVER, 0);
    lv_obj_clear_flag(w_ico, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *w_title = lv_label_create(wifi_cap);
    lv_label_set_text(w_title, "Wi-Fi");
    lv_obj_set_pos(w_title, 66, 18);
    lv_obj_set_style_text_font(w_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(w_title, ink_dark(), 0);

    g_ui.cc_wifi_ssid = lv_label_create(wifi_cap);
    lv_label_set_text(g_ui.cc_wifi_ssid, "连接中...");
    lv_label_set_long_mode(g_ui.cc_wifi_ssid, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.cc_wifi_ssid, 184);
    lv_obj_set_pos(g_ui.cc_wifi_ssid, 134, 18);
    lv_obj_set_style_text_font(g_ui.cc_wifi_ssid, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.cc_wifi_ssid, ink_sec(), 0);

    lv_obj_t *w_chev = lv_label_create(wifi_cap);
    lv_label_set_text(w_chev, LV_SYMBOL_RIGHT);
    lv_obj_align(w_chev, LV_ALIGN_RIGHT_MID, -16, 0);
    lv_obj_set_style_text_font(w_chev, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(w_chev, ink_sec(), 0);

    // 3 Quick Circular Buttons (HW, Wallpaper, Mic)
    lv_obj_t *hw_ico = nullptr, *wp_ico = nullptr;
    g_ui.cc_btn_hw = make_icon_btn(g_ui.cc_panel, 58, 58, 29, &ico_cc_hw, &hw_ico);
    lv_obj_set_pos(g_ui.cc_btn_hw, 426, 19);
    lv_obj_set_style_border_width(g_ui.cc_btn_hw, 1, 0);
    apply_toggle_style(g_ui.cc_btn_hw, hw_ico, false);
    lv_obj_set_user_data(g_ui.cc_btn_hw, hw_ico);
    lv_obj_add_event_cb(g_ui.cc_btn_hw, [](lv_event_t *) {
        g_ui.cc_hw_flip = !g_ui.cc_hw_flip;
        auto *ico = static_cast<lv_obj_t *>(lv_obj_get_user_data(g_ui.cc_btn_hw));
        apply_toggle_style(g_ui.cc_btn_hw, ico, g_ui.cc_hw_flip);
        if (g_ui.cc_hw_flip) {
            if (g_ui.cc_wifi_flip) {
                g_ui.cc_wifi_flip = false;
                if (g_ui.cc_wifi_view) lv_obj_add_flag(g_ui.cc_wifi_view, LV_OBJ_FLAG_HIDDEN);
            }
            if (g_ui.cc_main_row) lv_obj_add_flag(g_ui.cc_main_row, LV_OBJ_FLAG_HIDDEN);
            if (g_ui.cc_hw_view) lv_obj_clear_flag(g_ui.cc_hw_view, LV_OBJ_FLAG_HIDDEN);
        } else {
            if (g_ui.cc_hw_view) lv_obj_add_flag(g_ui.cc_hw_view, LV_OBJ_FLAG_HIDDEN);
            if (g_ui.cc_main_row) lv_obj_clear_flag(g_ui.cc_main_row, LV_OBJ_FLAG_HIDDEN);
        }
        g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_wp = make_icon_btn(g_ui.cc_panel, 58, 58, 29, &ico_cc_wp, &wp_ico);
    lv_obj_set_pos(btn_wp, 498, 19);
    lv_obj_set_style_border_width(btn_wp, 1, 0);
    apply_toggle_style(btn_wp, wp_ico, false);
    lv_obj_add_event_cb(btn_wp, [](lv_event_t *) {
        cycle_wallpaper();
        g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
    }, LV_EVENT_CLICKED, nullptr);

    g_ui.cc_btn_mic = make_icon_btn(g_ui.cc_panel, 58, 58, 29, &ico_cc_mic, &g_ui.cc_mic_ico);
    lv_obj_set_pos(g_ui.cc_btn_mic, 570, 19);
    lv_obj_set_style_border_width(g_ui.cc_btn_mic, 1, 0);
    apply_toggle_style(g_ui.cc_btn_mic, g_ui.cc_mic_ico, false);
    lv_obj_add_event_cb(g_ui.cc_btn_mic, [](lv_event_t *) {
        g_ui.mic_muted = !g_ui.mic_muted;
        lv_image_set_src(g_ui.cc_mic_ico, g_ui.mic_muted ? &ico_cc_mic_off : &ico_cc_mic);
        apply_toggle_style(g_ui.cc_btn_mic, g_ui.cc_mic_ico, g_ui.mic_muted);
        if (g_ui.actions.on_mic_mute_toggle) g_ui.actions.on_mic_mute_toggle(g_ui.mic_muted);
        show_toast_lvgl(g_ui.mic_muted ? "麦克风已静音" : "麦克风已开启");
    }, LV_EVENT_CLICKED, nullptr);

    // CC Main Row (3x2 Toggles | Synced Mini Media | Dual Energy Pillars)
    g_ui.cc_main_row = lv_obj_create(g_ui.cc_panel);
    lv_obj_remove_style_all(g_ui.cc_main_row);
    lv_obj_set_size(g_ui.cc_main_row, 612, 224);
    lv_obj_set_pos(g_ui.cc_main_row, 22, 92);
    lv_obj_clear_flag(g_ui.cc_main_row, LV_OBJ_FLAG_SCROLLABLE);

    // 3x2 Toggles
    const lv_image_dsc_t *tog_icos[6] = {
        &ico_cc_chime, &ico_cc_duck, &ico_cc_mute, &ico_cc_sleep, &ico_cc_timer, &ico_cc_glow
    };
    const bool tog_init[6] = { true, true, false, false, false, false };
    for (int i = 0; i < 6; ++i) {
        int col = i % 2;
        int row = i / 2;
        lv_obj_t *tb = make_icon_btn(g_ui.cc_main_row, 78, 66, 22, tog_icos[i], &g_ui.cc_toggle_icos[i]);
        lv_obj_set_pos(tb, col * 90, row * 78);
        lv_obj_set_style_border_width(tb, 1, 0);
        apply_toggle_style(tb, g_ui.cc_toggle_icos[i], tog_init[i]);
        g_ui.cc_toggles[i] = tb;
        lv_obj_set_user_data(tb, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(tb, [](lv_event_t *e) {
            int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(static_cast<lv_obj_t *>(lv_event_get_current_target(e)))));
            g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
            if (idx == 0) {
                g_ui.chime_on = !g_ui.chime_on;
                apply_toggle_style(g_ui.cc_toggles[0], g_ui.cc_toggle_icos[0], g_ui.chime_on);
                if (g_ui.actions.on_chime_toggle) g_ui.actions.on_chime_toggle(g_ui.chime_on);
                show_toast_lvgl(g_ui.chime_on ? "唤醒音：开" : "唤醒音：关");
            } else if (idx == 1) {
                g_ui.ducking_on = !g_ui.ducking_on;
                apply_toggle_style(g_ui.cc_toggles[1], g_ui.cc_toggle_icos[1], g_ui.ducking_on);
                if (g_ui.actions.on_ducking_toggle) g_ui.actions.on_ducking_toggle(g_ui.ducking_on);
                show_toast_lvgl(g_ui.ducking_on ? "语音避让：开" : "语音避让：关");
            } else if (idx == 2) {
                g_ui.muted = !g_ui.muted;
                sync_cc_sliders();
                if (g_ui.actions.on_volume_change) g_ui.actions.on_volume_change(g_ui.muted ? 0 : g_ui.volume);
                show_toast_lvgl(g_ui.muted ? "已静音" : "已恢复音量");
            } else if (idx == 3) {
                set_cc_open(false);
                set_dock_open(false);
                if (g_ui.sleep_curtain) {
                    g_ui.pre_sleep_brightness = (g_ui.brightness > 5) ? g_ui.brightness : 80;
                    board_display_brightness_set(5);
                    lv_obj_clear_flag(g_ui.sleep_curtain, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_move_foreground(g_ui.sleep_curtain);
                    /* 真正进入睡眠：只拉黑幕布而不通知 agent，会导致屏幕黑了麦克风仍在收。
                       on_sleep 内部是 call_function_async，不阻塞 LVGL。 */
                    if (g_ui.actions.on_sleep) g_ui.actions.on_sleep();
                }
            } else if (idx == 4) {
                if (g_ui.dock_timeout_sec == 5) g_ui.dock_timeout_sec = 8;
                else if (g_ui.dock_timeout_sec == 8) g_ui.dock_timeout_sec = 15;
                else g_ui.dock_timeout_sec = 5;
                char msg[40];
                std::snprintf(msg, sizeof(msg), "侧栏自动收起：%d 秒", g_ui.dock_timeout_sec);
                show_toast_lvgl(msg);
            } else if (idx == 5) {
                g_ui.glow_on = !g_ui.glow_on;
                apply_toggle_style(g_ui.cc_toggles[5], g_ui.cc_toggle_icos[5], g_ui.glow_on);
                lv_opa_t bd_o = g_ui.glow_on ? 255 : 224;
                lv_opa_t bg_o = g_ui.glow_on ? 156 : 128;
                if (g_ui.cc_panel) {
                    lv_obj_set_style_border_opa(g_ui.cc_panel, bd_o, 0);
                    lv_obj_set_style_bg_opa(g_ui.cc_panel, bg_o, 0);
                }
                if (g_ui.left_dock) {
                    lv_obj_set_style_border_opa(g_ui.left_dock, bd_o, 0);
                    lv_obj_set_style_bg_opa(g_ui.left_dock, bg_o, 0);
                }
                show_toast_lvgl(g_ui.glow_on ? "高光透亮：增强" : "高光透亮：标准");
            }
        }, LV_EVENT_CLICKED, nullptr);
    }

    // Center Mini Media Tile inside Control Center
    lv_obj_t *cc_media = make_vision_glass(g_ui.cc_main_row, 24, 118);
    lv_obj_set_size(cc_media, 250, 222);
    lv_obj_set_pos(cc_media, 186, 0);
    lv_obj_add_flag(cc_media, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(cc_media, [](lv_event_t *) {
        set_cc_open(false);
        if (g_ui.actions.on_open_music) g_ui.actions.on_open_music();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *cc_m_thumb = lv_obj_create(cc_media);
    lv_obj_remove_style_all(cc_m_thumb);
    lv_obj_set_size(cc_m_thumb, 52, 52);
    lv_obj_set_pos(cc_m_thumb, 18, 22);
    lv_obj_set_style_radius(cc_m_thumb, 14, 0);
    lv_obj_set_style_clip_corner(cc_m_thumb, true, 0);
    lv_obj_set_style_bg_color(cc_m_thumb, lv_color_hex(0x8DA4B8), 0);
    lv_obj_set_style_bg_opa(cc_m_thumb, LV_OPA_COVER, 0);
    lv_obj_clear_flag(cc_m_thumb, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));

    g_ui.cc_cov_img = lv_image_create(cc_m_thumb);
    lv_obj_set_size(g_ui.cc_cov_img, 52, 52);
    lv_obj_set_pos(g_ui.cc_cov_img, 0, 0);
    lv_obj_set_style_radius(g_ui.cc_cov_img, 14, 0);
    lv_obj_set_style_clip_corner(g_ui.cc_cov_img, true, 0);
    lv_obj_clear_flag(g_ui.cc_cov_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_ui.cc_cov_img, LV_OBJ_FLAG_HIDDEN);

    g_ui.cc_mini_title = lv_label_create(cc_media);
    lv_label_set_text(g_ui.cc_mini_title, "未在播放");
    lv_label_set_long_mode(g_ui.cc_mini_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.cc_mini_title, 148);
    lv_obj_set_pos(g_ui.cc_mini_title, 82, 22);
    lv_obj_set_style_text_font(g_ui.cc_mini_title, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.cc_mini_title, ink_dark(), 0);

    g_ui.cc_mini_artist = lv_label_create(cc_media);
    lv_label_set_text(g_ui.cc_mini_artist, "点击打开音乐");
    lv_label_set_long_mode(g_ui.cc_mini_artist, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.cc_mini_artist, 148);
    lv_obj_set_pos(g_ui.cc_mini_artist, 82, 54);
    lv_obj_set_style_text_font(g_ui.cc_mini_artist, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.cc_mini_artist, ink_sec(), 0);

    lv_obj_t *c_prev_i = nullptr, *c_next_i = nullptr;
    lv_obj_t *c_prev = make_icon_btn(cc_media, 44, 44, 22, &ico_media_prev, &c_prev_i);
    lv_obj_set_pos(c_prev, 28, 142);
    lv_obj_set_style_image_recolor(c_prev_i, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(c_prev_i, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(c_prev, [](lv_event_t *) {
        if (g_ui.actions.on_media_prev) g_ui.actions.on_media_prev();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *c_play = make_icon_btn(cc_media, 52, 52, 26, &ico_media_play, &g_ui.cc_play_ico);
    lv_obj_set_pos(c_play, 99, 138);
    lv_obj_set_style_bg_color(c_play, ink_white(), 0);
    lv_obj_set_style_bg_opa(c_play, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(g_ui.cc_play_ico, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(g_ui.cc_play_ico, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(c_play, [](lv_event_t *) {
        if (g_ui.actions.on_media_toggle) g_ui.actions.on_media_toggle();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *c_next = make_icon_btn(cc_media, 44, 44, 22, &ico_media_next, &c_next_i);
    lv_obj_set_pos(c_next, 178, 142);
    lv_obj_set_style_image_recolor(c_next_i, ink_dark(), 0);
    lv_obj_set_style_image_recolor_opa(c_next_i, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(c_next, [](lv_event_t *) {
        if (g_ui.actions.on_media_next) g_ui.actions.on_media_next();
    }, LV_EVENT_CLICKED, nullptr);

    // Right: Dual Vertical Radiant White Energy Pillars (Brightness & Volume)
    auto make_pillar = [&](int x, int init_val, const lv_image_dsc_t *ico_dsc,
                           lv_obj_t **slider_out, lv_obj_t **val_lbl_out) {
        lv_obj_t *sl = lv_slider_create(g_ui.cc_main_row);
        lv_obj_set_size(sl, 74, 222);
        lv_obj_set_pos(sl, x, 0);
        lv_slider_set_range(sl, (ico_dsc == &ico_cc_sun) ? 12 : 0, 100);
        lv_slider_set_value(sl, init_val, LV_ANIM_OFF);
        lv_obj_remove_style(sl, nullptr, LV_PART_KNOB);
        lv_obj_set_style_radius(sl, 24, LV_PART_MAIN);
        lv_obj_set_style_bg_color(sl, ink_dark(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(sl, 108, LV_PART_MAIN);
        lv_obj_set_style_border_width(sl, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(sl, ink_white(), LV_PART_MAIN);
        lv_obj_set_style_border_opa(sl, 120, LV_PART_MAIN);
        lv_obj_set_style_radius(sl, 24, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(sl, ink_white(), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(sl, 240, LV_PART_INDICATOR);

        lv_obj_t *lbl = lv_label_create(sl);
        lv_label_set_text_fmt(lbl, "%d%%", init_val);
        lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, 12);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, ink_white(), 0);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *ico = lv_image_create(sl);
        lv_image_set_src(ico, ico_dsc);
        lv_obj_align(ico, LV_ALIGN_BOTTOM_MID, 0, -14);
        lv_obj_set_style_image_recolor(ico, ink_dark(), 0);
        lv_obj_set_style_image_recolor_opa(ico, LV_OPA_COVER, 0);
        lv_obj_clear_flag(ico, LV_OBJ_FLAG_CLICKABLE);

        *slider_out = sl;
        *val_lbl_out = lbl;
        return sl;
    };

    lv_obj_t *bri_sl = make_pillar(452, g_ui.brightness, &ico_cc_sun, &g_ui.cc_bri_slider, &g_ui.cc_bri_lbl);
    lv_obj_add_event_cb(bri_sl, [](lv_event_t *e) {
        g_ui.brightness = lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_current_target(e)));
        board_display_brightness_set(g_ui.brightness);
        sync_cc_sliders();
        g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
    }, LV_EVENT_VALUE_CHANGED, nullptr);

    lv_obj_t *vol_sl = make_pillar(538, g_ui.volume, &ico_cc_vol, &g_ui.cc_vol_slider, &g_ui.cc_vol_lbl);
    lv_obj_add_event_cb(vol_sl, [](lv_event_t *e) {
        int val = lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_current_target(e)));
        g_ui.volume = val;
        g_ui.muted = (val == 0);
        sync_cc_sliders();
        g_ui.pending_vol = val;
        g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
    }, LV_EVENT_VALUE_CHANGED, nullptr);

    // Hardware Telemetry Flip View inside Control Center
    g_ui.cc_hw_view = make_vision_glass(g_ui.cc_panel, 22, 130);
    lv_obj_set_size(g_ui.cc_hw_view, 612, 224);
    lv_obj_set_pos(g_ui.cc_hw_view, 22, 92);
    lv_obj_set_style_pad_all(g_ui.cc_hw_view, 22, 0);
    lv_obj_set_flex_flow(g_ui.cc_hw_view, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(g_ui.cc_hw_view, 14, 0);
    lv_obj_add_flag(g_ui.cc_hw_view, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *hw_t = lv_label_create(g_ui.cc_hw_view);
    lv_label_set_text(hw_t, "ESP32-P4 实时硬件遥测");
    lv_obj_set_style_text_font(hw_t, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(hw_t, ink_dark(), 0);

    g_ui.cc_hw_dma_lbl = lv_label_create(g_ui.cc_hw_view);
    lv_label_set_text(g_ui.cc_hw_dma_lbl, "DMA 空闲 -- / 最大块 --");
    lv_obj_set_style_text_font(g_ui.cc_hw_dma_lbl, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.cc_hw_dma_lbl, ink_sec(), 0);

    g_ui.cc_hw_psram_lbl = lv_label_create(g_ui.cc_hw_view);
    lv_label_set_text(g_ui.cc_hw_psram_lbl, "PSRAM 剩余 -- · LVGL 9.6");
    lv_obj_set_style_text_font(g_ui.cc_hw_psram_lbl, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.cc_hw_psram_lbl, ink_sec(), 0);

    g_ui.cc_hw_wifi_lbl = lv_label_create(g_ui.cc_hw_view);
    lv_label_set_text(g_ui.cc_hw_wifi_lbl, "Wi-Fi：正在检查");
    lv_obj_set_style_text_font(g_ui.cc_hw_wifi_lbl, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.cc_hw_wifi_lbl, ink_sec(), 0);

    // Wi-Fi Switcher Flip View inside Control Center
    g_ui.cc_wifi_view = make_vision_glass(g_ui.cc_panel, 22, 130);
    lv_obj_set_size(g_ui.cc_wifi_view, 612, 224);
    lv_obj_set_pos(g_ui.cc_wifi_view, 22, 92);
    lv_obj_set_style_pad_all(g_ui.cc_wifi_view, 14, 0);
    lv_obj_add_flag(g_ui.cc_wifi_view, LV_OBJ_FLAG_HIDDEN);

    g_ui.cc_wifi_status = lv_label_create(g_ui.cc_wifi_view);
    lv_label_set_text(g_ui.cc_wifi_status, "附近 Wi-Fi");
    lv_label_set_long_mode(g_ui.cc_wifi_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.cc_wifi_status, 380);
    lv_obj_set_pos(g_ui.cc_wifi_status, 6, 4);
    lv_obj_set_style_text_font(g_ui.cc_wifi_status, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.cc_wifi_status, ink_dark(), 0);

    lv_obj_t *w_ref = make_vision_glass(g_ui.cc_wifi_view, 14, 200);
    lv_obj_set_size(w_ref, 76, 30);
    lv_obj_set_pos(w_ref, 412, 0);
    lv_obj_add_flag(w_ref, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *w_ref_l = lv_label_create(w_ref);
    lv_label_set_text(w_ref_l, "刷新");
    lv_obj_center(w_ref_l);
    lv_obj_set_style_text_font(w_ref_l, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(w_ref_l, ink_dark(), 0);
    lv_obj_add_event_cb(w_ref, [](lv_event_t *) {
        g_ui.cc_close_us = esp_timer_get_time() + 45000000LL;
        start_cc_wifi_scan();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *w_bak = make_vision_glass(g_ui.cc_wifi_view, 14, 200);
    lv_obj_set_size(w_bak, 76, 30);
    lv_obj_set_pos(w_bak, 498, 0);
    lv_obj_add_flag(w_bak, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *w_bak_l = lv_label_create(w_bak);
    lv_label_set_text(w_bak_l, "返回");
    lv_obj_center(w_bak_l);
    lv_obj_set_style_text_font(w_bak_l, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(w_bak_l, ink_dark(), 0);
    lv_obj_add_event_cb(w_bak, [](lv_event_t *) {
        g_ui.cc_wifi_flip = false;
        if (g_ui.cc_wifi_view) lv_obj_add_flag(g_ui.cc_wifi_view, LV_OBJ_FLAG_HIDDEN);
        if (g_ui.cc_main_row) lv_obj_clear_flag(g_ui.cc_main_row, LV_OBJ_FLAG_HIDDEN);
        g_ui.cc_close_us = esp_timer_get_time() + 20000000LL;
    }, LV_EVENT_CLICKED, nullptr);

    g_ui.cc_wifi_list = lv_obj_create(g_ui.cc_wifi_view);
    lv_obj_remove_style_all(g_ui.cc_wifi_list);
    lv_obj_set_size(g_ui.cc_wifi_list, 580, 154);
    lv_obj_set_pos(g_ui.cc_wifi_list, 2, 38);
    lv_obj_set_flex_flow(g_ui.cc_wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(g_ui.cc_wifi_list, 6, 0);
    lv_obj_set_scroll_dir(g_ui.cc_wifi_list, LV_DIR_VER);

    // Wi-Fi 密码输入已统一复用共享紧凑浮层 glass_ime_08

    // 5. Bottom-Center System-Level XiaoZhi Voice Capsule (HIDDEN in Booting/Slept/LocalPlaying)
    g_ui.voice_pill = make_vision_glass(top, 24, 215);
    lv_obj_set_size(g_ui.voice_pill, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_min_width(g_ui.voice_pill, 160, 0);
    lv_obj_set_style_max_width(g_ui.voice_pill, 860, 0);
    lv_obj_align(g_ui.voice_pill, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_set_style_pad_hor(g_ui.voice_pill, 22, 0);
    lv_obj_set_style_pad_ver(g_ui.voice_pill, 10, 0);
    lv_obj_set_flex_flow(g_ui.voice_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g_ui.voice_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(g_ui.voice_pill, 12, 0);
    lv_obj_add_flag(g_ui.voice_pill, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));
    lv_obj_add_event_cb(g_ui.voice_pill, [](lv_event_t *) {
        if (g_ui.actions.on_wake_or_interrupt) g_ui.actions.on_wake_or_interrupt();
    }, LV_EVENT_CLICKED, nullptr);

    g_ui.voice_dot = lv_obj_create(g_ui.voice_pill);
    lv_obj_remove_style_all(g_ui.voice_dot);
    lv_obj_set_size(g_ui.voice_dot, 10, 10);
    lv_obj_set_style_radius(g_ui.voice_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(g_ui.voice_dot, voice_dot_color(VoiceState::Booting), 0);
    lv_obj_set_style_bg_opa(g_ui.voice_dot, LV_OPA_COVER, 0);

    g_ui.voice_lbl = lv_label_create(g_ui.voice_pill);
    lv_label_set_text(g_ui.voice_lbl, "正在初始化系统...");
    lv_label_set_long_mode(g_ui.voice_lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.voice_lbl, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(g_ui.voice_lbl, 780, 0);
    lv_obj_set_style_text_font(g_ui.voice_lbl, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.voice_lbl, ink_dark(), 0);

    // 6. Transient Top-Center Toast Pill
    g_ui.toast_pill = make_vision_glass(top, 21, 215);
    lv_obj_set_size(g_ui.toast_pill, LV_SIZE_CONTENT, 42);
    lv_obj_set_style_max_width(g_ui.toast_pill, 640, 0);
    lv_obj_align(g_ui.toast_pill, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_style_pad_hor(g_ui.toast_pill, 20, 0);
    lv_obj_set_flex_flow(g_ui.toast_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g_ui.toast_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(g_ui.toast_pill, LV_OBJ_FLAG_HIDDEN);
    g_ui.toast_lbl = lv_label_create(g_ui.toast_pill);
    lv_label_set_text(g_ui.toast_lbl, "");
    lv_label_set_long_mode(g_ui.toast_lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(g_ui.toast_lbl, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(g_ui.toast_lbl, 580, 0);
    lv_obj_set_style_text_font(g_ui.toast_lbl, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(g_ui.toast_lbl, ink_dark(), 0);

    // 7. Full-Screen Sleep Curtain (tap to wake)
    g_ui.sleep_curtain = lv_obj_create(top);
    lv_obj_remove_style_all(g_ui.sleep_curtain);
    lv_obj_set_size(g_ui.sleep_curtain, 1280, 720);
    lv_obj_set_style_bg_color(g_ui.sleep_curtain, lv_color_hex(0x04080E), 0);
    lv_obj_set_style_bg_opa(g_ui.sleep_curtain, 240, 0);
    lv_obj_add_flag(g_ui.sleep_curtain, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));
    lv_obj_t *slp_lbl = lv_label_create(g_ui.sleep_curtain);
    lv_label_set_text(slp_lbl, "轻触屏幕唤醒");
    lv_obj_center(slp_lbl);
    lv_obj_set_style_text_font(slp_lbl, g_ui.zh_font, 0);
    lv_obj_set_style_text_color(slp_lbl, ink_white(), 0);
    lv_obj_set_style_text_opa(slp_lbl, 150, 0);
    lv_obj_add_event_cb(g_ui.sleep_curtain, [](lv_event_t *) {
        lv_obj_add_flag(g_ui.sleep_curtain, LV_OBJ_FLAG_HIDDEN);
        board_display_brightness_set(g_ui.pre_sleep_brightness);
        /* 触屏唤醒必须同步拉起语音：否则幕布消失但 agent 仍停在 Sleep，用户对屏说话无响应 */
        if (g_ui.actions.on_wake_or_interrupt) g_ui.actions.on_wake_or_interrupt();
    }, LV_EVENT_CLICKED, nullptr);

    g_ui.refresh_timer = lv_timer_create(refresh_timer_cb, 100, nullptr);
    if (!g_wx_task) {
        BaseType_t rc = board_psram_task_create(weather_sync_task, "wx_sync", 16384, nullptr, 3, &g_wx_task, 0);
        if (rc != pdPASS) {
            g_wx_task = nullptr;
            ESP_LOGW(TAG, "Failed to start wx_sync task");
        }
    }
    /* 锁由 DisplayLockGuard 在函数返回时自动释放（原先此处手工 board_display_unlock()） */
    ESP_LOGI(TAG, "VisionOS ui_shell initialized (zh_font=%s)", zh_font ? "puhui30" : "montserrat24");
    return true;
}

void set_boot_status(const std::string &text)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.boot_status = text;
    g_snap.dirty = true;
}

void set_voice_state(VoiceState state)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.voice_state = state;
    g_snap.dirty = true;
}

void set_caption(const std::string &prefix, const std::string &text)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.caption = prefix + text;
    g_snap.dirty = true;
}

void set_emote(const std::string &emote)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.emote = emote;
    g_snap.dirty = true;
}

void set_playback_state(const std::string &state)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.playback_state = state;
    g_snap.dirty = true;
}

void set_dma_stats(uint32_t free_bytes, uint32_t largest_bytes)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.dma_free = free_bytes;
    g_snap.dma_largest = largest_bytes;
    g_snap.dirty = true;
}

void set_now_playing(bool playing, const std::string &title, const std::string &artist)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.playing = playing;
    if (!title.empty()) g_snap.track_title = title;
    if (!artist.empty()) g_snap.track_artist = artist;
    g_snap.dirty = true;
}

void set_app_running(bool hermes_running, bool music_running)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.hermes_running = hermes_running;
    g_snap.music_running = music_running;
    g_snap.dirty = true;
}

void set_mini_music_visible(bool visible)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.mini_music_visible = visible;
    g_snap.mini_music_dirty = true;
}

void show_toast(const std::string &msg)
{
    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.toast_msg = msg;
    g_snap.toast_dirty = true;
}

static void downsample_square_rgb565(const uint16_t *src, int sw, int sh, uint16_t *dst, int dw)
{
    int side = std::min(sw, sh);
    int sx0 = (sw - side) / 2;
    int sy0 = (sh - side) / 2;
    for (int y = 0; y < dw; ++y) {
        int sy = sy0 + (y * side) / dw;
        const uint16_t *srow = src + sy * sw;
        uint16_t *drow = dst + y * dw;
        for (int x = 0; x < dw; ++x) {
            int sx = sx0 + (x * side) / dw;
            drow[x] = srow[sx];
        }
    }
}

void sync_music_cover(const uint8_t *src_rgb565, int src_w, int src_h)
{
    if (!src_rgb565 || src_w <= 0 || src_h <= 0) {
        std::lock_guard<std::mutex> lock(g_snap.mtx);
        g_snap.cover_has_art = false;
        g_snap.cover_dirty = true;
        return;
    }
    /* 选一个既不等于「当前显示槽」也不等于「读侧登记槽」的缓冲：
       三槽轮转让这两者之外永远有第三块可写，显示中的像素不会被 app_main 改写。 */
    const uint8_t cur = g_ui.active_cover_slot.load(std::memory_order_relaxed);
    const uint8_t reading = g_ui.cover_read_slot.load(std::memory_order_acquire);
    uint8_t next = static_cast<uint8_t>((cur + 1) % 3);
    while (next == reading || next == cur) {
        next = static_cast<uint8_t>((next + 1) % 3);
    }
    if (!g_ui.mini_cov_buf[next]) {
        g_ui.mini_cov_buf[next] = static_cast<uint8_t *>(
            heap_caps_aligned_alloc(16, 96 * 96 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!g_ui.cc_cov_buf[next]) {
        g_ui.cc_cov_buf[next] = static_cast<uint8_t *>(
            heap_caps_aligned_alloc(16, 52 * 52 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!g_ui.mini_cov_buf[next] || !g_ui.cc_cov_buf[next]) return;

    const auto *src16 = reinterpret_cast<const uint16_t *>(src_rgb565);
    downsample_square_rgb565(src16, src_w, src_h, reinterpret_cast<uint16_t *>(g_ui.mini_cov_buf[next]), 96);
    downsample_square_rgb565(src16, src_w, src_h, reinterpret_cast<uint16_t *>(g_ui.cc_cov_buf[next]), 52);
    g_ui.active_cover_slot = next;

    std::lock_guard<std::mutex> lock(g_snap.mtx);
    g_snap.cover_slot = next;
    g_snap.cover_has_art = true;
    g_snap.cover_dirty = true;
}

void flush_pending_actions()
{
    std::vector<WifiApEntry> raw_aps;
    bool has_raw = false;
    bool has_conn = false;
    std::string ssid, pwd;
    {
        std::lock_guard<std::mutex> lock(g_snap.mtx);
        if (g_snap.wifi_scan_raw_dirty) {
            raw_aps = std::move(g_snap.wifi_raw_aps);
            g_snap.wifi_scan_raw_dirty = false;
            has_raw = true;
        }
        if (g_snap.pending_wifi_connect) {
            ssid = std::move(g_snap.pending_wifi_ssid);
            pwd = std::move(g_snap.pending_wifi_pwd);
            g_snap.pending_wifi_connect = false;
            g_snap.pending_wifi_ssid.clear();
            g_snap.pending_wifi_pwd.clear();
            has_conn = true;
        }
    }

    if (has_raw) {
        auto pm = board_wifi_service_get_profile_manager();
        for (auto &ap : raw_aps) {
            esp_wifi_service_profile_t prof{};
            if (pm && esp_wifi_service_profile_mgr_get(pm, ap.ssid.c_str(), &prof) == ESP_OK) {
                ap.is_saved = true;
                ap.saved_pass = prof.password;
            }
        }
        std::lock_guard<std::mutex> lock(g_snap.mtx);
        g_snap.wifi_aps = std::move(raw_aps);
        g_snap.wifi_scan_dirty = true;
    }

    if (has_conn && !ssid.empty()) {
        ESP_LOGI(TAG, "Wi-Fi connect request: ssid=%s", ssid.c_str());
        board_wifi_service_request_connect(ssid.c_str(), pwd.c_str(), 1, 0);
    }
}

}  // namespace ui_shell

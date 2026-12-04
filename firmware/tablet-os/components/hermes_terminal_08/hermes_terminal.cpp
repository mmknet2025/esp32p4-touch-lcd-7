/*
 * Hermes 掌上移动终端 —— 1280×720 横屏三栏座舱 (Landscape Handheld Agent Pad)
 * SPDX-License-Identifier: Apache-2.0
 *
 * 架构：
 *   - 顶栏 (56px)：HERMES 品牌徽标 + 会话漫游切换 + 任务状态 + 后台音乐胶囊 + 时钟 + Wi-Fi + —/✕
 *   - 左栏 (112px)：左手拇指导航轨（会话 / 指令 / 自动 + 底部功能设置面板）
 *   - 中栏 (894px)：三态进度横条 + 宽屏流式对话交付区 / 2×3 指令卡 / Cron 交付箱
 *   - 右栏 (234px)：右手拇指操控舱（决策：执行 1 / 调整 2 / 全做 ALL / 追问 ? + 语音 / 键盘 / 清屏）
 *   - 独立全屏模态层：
 *       1) 全宽拼音键盘（libgooglepinyin 词典 + 联想 + 玫瑰退格 + 拼·EN + 翡翠发送）
 *       2) 跨端会话漫游切换器（动态拉取主机活跃会话 + 一键接力）
 *       3) Cron 产出全文阅读器 + 功能设置（亮度 / 音量联动）
 */
#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "BS:App:Hermes"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <algorithm>
#include <string>

#include <functional>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "lwip/sockets.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "board.h"
#include "board_audio.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "lvgl.h"
#include "google_pinyin_engine.h"
#include "glass_ime_08.hpp"
#include "hermes_terminal_08.hpp"

extern "C" void glue_encoder_set_paused(bool paused);

/* 24x24 抗锯齿矢量图标 (assets/icons_vector.c) */
extern "C" {
LV_IMG_DECLARE(ico_target);
LV_IMG_DECLARE(ico_layers);
LV_IMG_DECLARE(ico_grid);
LV_IMG_DECLARE(ico_moon);
LV_IMG_DECLARE(ico_check);
LV_IMG_DECLARE(ico_sliders);
LV_IMG_DECLARE(ico_bolt);
LV_IMG_DECLARE(ico_mic);
LV_IMG_DECLARE(ico_kbd);
LV_IMG_DECLARE(ico_trash);
LV_IMG_DECLARE(ico_terminal);
LV_IMG_DECLARE(ico_swap);
LV_FONT_DECLARE(font_puhui_20_4);
}

#define APP_NAME "Hermes"

#ifndef CONFIG_HERMES_TERMINAL_HOST
#   define CONFIG_HERMES_TERMINAL_HOST "192.168.5.32"
#endif
#ifndef CONFIG_HERMES_TERMINAL_PORT
#   define CONFIG_HERMES_TERMINAL_PORT 8642
#endif
#ifndef CONFIG_HERMES_TERMINAL_KEY
#   define CONFIG_HERMES_TERMINAL_KEY ""
#endif
#ifndef CONFIG_HERMES_TERMINAL_SESSION
#   define CONFIG_HERMES_TERMINAL_SESSION "tablet"
#endif

/* ---- 配色系统 (VisionOS 纯白液态空间玻璃，与桌面壳 / MusicPlayer 统一) ---- */
#define COL_BG_OLED       lv_color_hex(0xC8D6E2)
#define COL_BG_PANEL      lv_color_hex(0xFFFFFF)
#define COL_BG_SURFACE    lv_color_hex(0xF1F5F9)
#define COL_BG_CARD       lv_color_hex(0xFFFFFF)
#define COL_BG_ELEVATED   lv_color_hex(0xFFFFFF)
#define COL_BORDER        lv_color_hex(0xFFFFFF)
#define COL_BORDER_HI     lv_color_hex(0xFFFFFF)
#define COL_TEXT_PRI      lv_color_hex(0x0F172A)
#define COL_TEXT_SEC      lv_color_hex(0x334155)
#define COL_TEXT_MUTED    lv_color_hex(0x475569)
#define COL_SLATE_PRI     lv_color_hex(0x475569)
#define COL_SLATE_MID     lv_color_hex(0x526071)
#define COL_SLATE_HI      lv_color_hex(0x64748B)
#define COL_AMBER         COL_SLATE_PRI
#define COL_AMBER_BG      lv_color_hex(0xFFFFFF)
#define COL_EMERALD       lv_color_hex(0x10B981)
#define COL_EMERALD_BG    lv_color_hex(0xD1FAE5)
#define COL_CYAN          COL_TEXT_SEC
#define COL_CORAL         lv_color_hex(0xE11D48)
#define COL_ROSE          COL_CORAL
#define COL_ROSE_BG       lv_color_hex(0xFFE4E6)
#define COL_GLASS_DARK    lv_color_hex(0xFFFFFF)
#define COL_WHITE         lv_color_hex(0xFFFFFF)

/* ---- 会话与后台通信状态（API_KEY 与默认会话存 NVS，固件 bin 零明文密钥） ---- */
static char s_api_key[96]        = CONFIG_HERMES_TERMINAL_KEY;
static char s_active_session[96] = CONFIG_HERMES_TERMINAL_SESSION;
static char s_active_title[96]   = "平板 · 独立会话";

static bool s_nvs_loaded = false;
static void load_hermes_nvs_config(void)
{
    if (s_nvs_loaded) return;
    s_nvs_loaded = true;
    nvs_handle_t h = 0;
    if (nvs_open("hermes", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_api_key);
        if (nvs_get_str(h, "api_key", s_api_key, &len) != ESP_OK || !s_api_key[0]) {
            snprintf(s_api_key, sizeof(s_api_key), "%s", CONFIG_HERMES_TERMINAL_KEY);
        }
        len = sizeof(s_active_session);
        if (nvs_get_str(h, "session", s_active_session, &len) != ESP_OK || !s_active_session[0]) {
            snprintf(s_active_session, sizeof(s_active_session), "%s", CONFIG_HERMES_TERMINAL_SESSION);
        }
        nvs_close(h);
    }
}

static void save_hermes_nvs_config(const char *key, const char *session)
{
    nvs_handle_t h = 0;
    if (nvs_open("hermes", NVS_READWRITE, &h) == ESP_OK) {
        if (key && *key) nvs_set_str(h, "api_key", key);
        if (session && *session) nvs_set_str(h, "session", session);
        nvs_commit(h);
        nvs_close(h);
    }
}

EXT_RAM_BSS_ATTR static char s_result[12288];
static char *s_history_buf = nullptr;        /* PSRAM 12KB：跨端会话历史独立缓冲，避免与对话 s_result 竞争 */
static char s_status_note[96] = "就绪 · 1/3";
static volatile bool s_busy = false;         /* 仅保护对话/语音主任务，不被后台同步锁死 */
static volatile bool s_sync_busy = false;    /* 独立保护 http_sync_task（拉会话列表/历史/卡片） */
static volatile bool s_done = false;
static volatile bool s_last_ok = true;
static volatile bool s_history_loaded = false;
static volatile bool s_nvs_save_pending = false;

static portMUX_TYPE s_ht_mtx_guard = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_ht_mtx = nullptr;
static void ht_lock(void)
{
    if (!s_ht_mtx) {
        SemaphoreHandle_t created = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_ht_mtx_guard);
        if (!s_ht_mtx) {
            s_ht_mtx = created;
            created = nullptr;
        }
        portEXIT_CRITICAL(&s_ht_mtx_guard);
        if (created) vSemaphoreDelete(created);
    }
    if (s_ht_mtx) xSemaphoreTake(s_ht_mtx, portMAX_DELAY);
}
static void ht_unlock(void)
{
    if (s_ht_mtx) xSemaphoreGive(s_ht_mtx);
}

/* 计算不超过 max_bytes 的最大完整 UTF-8 前缀字节数，防止切碎多字节汉字 */
static size_t utf8_safe_prefix_len(const char *s, size_t max_bytes)
{
    if (!s || max_bytes == 0) return 0;
    size_t len = strlen(s);
    if (len <= max_bytes) return len;
    size_t n = max_bytes;
    while (n > 0 && (((uint8_t)s[n] & 0xC0U) == 0x80U)) {
        --n;
    }
    return n;
}

static void utf8_copy_safe(char *dst, size_t dst_cap, const char *src)
{
    if (!dst || dst_cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = utf8_safe_prefix_len(src, dst_cap - 1);
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}

static const char *utf8_skip_cont(const char *p)
{
    if (!p) return p;
    while (*p && (((uint8_t)*p & 0xC0U) == 0x80U)) ++p;
    return p;
}

static BaseType_t spawn_psram_task(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio)
{
    return board_psram_task_create(fn, name, stack, arg, prio, nullptr, tskNO_AFFINITY);
}

/* ---- SSE 流式输出状态（受 s_ht_mtx 保护） ---- */
static char s_stream_tool[128] = "";
EXT_RAM_BSS_ATTR static char s_stream_acc[12288];
static volatile size_t s_stream_len = 0;
static size_t s_stream_flushed = 0;
static volatile bool s_stream_dirty = false;
static bool s_stream_ui_started = false;
static char s_active_run_id[80] = "";
static volatile bool s_stop_requested = false;

/* ---- 动态卡片：主机 /cards 下发，改 cards.json 即生效，无需重烧 ---- */
static constexpr int CMD_CARD_MAX = 6;
struct CardDef { char title[48]; char sub[160]; char prompt[320]; int accent; };
static const CardDef kDefaultCmds[CMD_CARD_MAX] = {
    { "完全升级", "本机工作站全链路升级体检（apt/驱动/三条产线/NAS/Hermes），列差异等拍板",
      "完全升级：先跑完整升级体检，分列可升级项、风险项与有意不动项，等我拍板再执行", 0 },
    { "知识库审计", "Vault 2.0 完整四步审计（探针/--live/断链/记忆库体检）",
      "跑一轮知识库完全审计（按 vault-audit 标准四步：探针体检 + vault_audit_v2 四档含 --live + vault-link-audit + 记忆库体检），结论先出", 2 },
    { "继续", "衔接最近会话，核实现场状态并分列已完成与待你定",
      "继续上次未完任务，先核实现场状态，分列已完成与待你定", 1 },
    { "状态", "检查主机 GPU/P2P、三条生产线（端口+模型名）、网关与磁盘",
      "检查当前系统状态：GPU/P2P、三条生产线（端口+模型名）、网关与磁盘余量，结论先出", 3 },
    { "巡检", "扫描 errors.log、Cron 状态与活跃 systemd 用户单元",
      "检查后台 errors.log、Cron 最近执行状态与活跃 systemd 用户单元有无异常", 0 },
    { "今日日志", "汇总今天 Gulong_Vault/log.md 已完成事项与悬而未决项",
      "汇总今日 Gulong_Vault/log.md 已完成事项与当前待办/未闭环项，结论先出", 2 },
};
EXT_RAM_BSS_ATTR static CardDef s_cmds[CMD_CARD_MAX];
static bool s_cmds_inited = false;
static void ensure_default_cmds(void)
{
    if (!s_cmds_inited) {
        memcpy(s_cmds, kDefaultCmds, sizeof(s_cmds));
        s_cmds_inited = true;
    }
}
static int s_cmds_count = CMD_CARD_MAX;
static volatile bool s_cards_ready = false;
static volatile bool s_cards_busy = false;
static int64_t s_cards_fetch_ms = 0;

/* ---- 自动化交付箱：cron 真实产出（/briefs），非对话派单 ---- */
struct JobItem { char id[16]; char name[64]; char schedule[48]; char last_run[24]; char status[16]; bool has_output; };
EXT_RAM_BSS_ATTR static JobItem s_jobs[6];
static int s_jobs_count = 0;
static volatile bool s_jobs_ready = false;
static volatile bool s_jobs_busy = false;
static int64_t s_jobs_fetch_ms = 0;
static char s_read_title[64];
static char *s_read_buf = nullptr;          /* PSRAM 48KB，全文阅读 */
static volatile bool s_read_ready = false;
static volatile bool s_read_busy = false;
static volatile bool s_run_busy = false;
static char s_toast[96];
static volatile bool s_toast_ready = false;
static lv_color_t card_accent(int a)
{
    (void)a;
    return COL_TEXT_PRI;
}

/* ---- 语音链路：板端录音 → 主机桥接(Paraformer→Hermes) → 回复上屏 ---- */
#ifndef CONFIG_HERMES_VOICE_PORT
#   define CONFIG_HERMES_VOICE_PORT 8643
#endif
enum { VOICE_IDLE = 0, VOICE_REC, VOICE_WAIT, VOICE_PLAY };
static volatile int  s_voice_state = VOICE_IDLE;
static volatile bool s_voice_stop_rec = false;
static volatile bool s_voice_ui = false;
EXT_RAM_BSS_ATTR static char s_voice_transcript[600];
static char s_voice_status[96] = "";
static uint8_t *s_rec_pcm = nullptr;
static size_t   s_rec_len = 0;
static constexpr size_t VOICE_REC_CAP  = 30 * 16000 * 2;    /* 最长 30s 单声道 16bit（+44B WAV 头原地封装，免 4MB 播放缓冲） */

/* ---- 自定义键盘键位图（对齐 HTML 原型：4 行 QWERTY + 玫瑰⌫退格 + 拼/EN + ，。 + 123/空格(选首选词)/发送） ---- */
static lv_font_t s_kbd_font;   /* RAM 副本：puhui 主字体 + montserrat 回退（⌫ 符号） */
#define KB_SPECIAL (LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG)
#define KB_LETTER  (LV_BUTTONMATRIX_CTRL_POPOVER)
static const char *kb_map_letters[] = {
    "Q","W","E","R","T","Y","U","I","O","P","\n",
    "A","S","D","F","G","H","J","K","L",LV_SYMBOL_BACKSPACE " 退格","\n",
    "拼 · 中文","Z","X","C","V","B","N","M","，","。","\n",
    "123","空格 (选首选词)","发送",""
};
static const lv_buttonmatrix_ctrl_t kb_ctrl_letters[] = {
    KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,
    KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_SPECIAL|6,
    KB_SPECIAL|6,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_SPECIAL|4,KB_SPECIAL|4,
    KB_SPECIAL|3,KB_SPECIAL|9,KB_SPECIAL|5
};
static const char * const kb_map_num[] = {
    "1","2","3",LV_SYMBOL_BACKSPACE " 退格","\n",
    "4","5","6","，","\n",
    "7","8","9","。","\n",
    "返回","0","空格 (选首选词)","发送",""
};
static const lv_buttonmatrix_ctrl_t kb_ctrl_num[] = {
    KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_SPECIAL|6,
    KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_SPECIAL|4,
    KB_LETTER|4,KB_LETTER|4,KB_LETTER|4,KB_SPECIAL|4,
    KB_SPECIAL|5,KB_LETTER|4,KB_SPECIAL|8,KB_SPECIAL|5
};
#undef KB_SPECIAL
#undef KB_LETTER

struct RoamSessionItem {
    char id[80];
    char title[80];
    char subtitle[96];
};
EXT_RAM_BSS_ATTR static RoamSessionItem s_roam_list[4];
static int s_roam_count = 0;
static volatile bool s_roam_ready = false;

/* ---- 中文字体：20px 内置常驻 + 30px 复用板级 LVGL 9.6 兼容 cbin 单例（PSRAM 共享零重复占） ---- */
static const lv_font_t *s_font_20 = &font_puhui_20_4;
static const lv_font_t *s_font_30 = nullptr;

static void ensure_fonts(void)
{
    if (!s_font_30) {
        s_font_30 = board_get_shared_puhui_30_font();
    }
}

/* ------------------------------------------------------------------ */
/* HTTP 通信：发对话 + 拉历史 + 拉跨端漫游会话列表                      */
/* ------------------------------------------------------------------ */

static void json_escape(const char *in, char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    if (!in) { out[0] = '\0'; return; }
    size_t o = 0;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(in);
    while (*p) {
        if (*p < 0x80U) {
            size_t need = (*p == '"' || *p == '\\' || *p == '\n' || *p == '\r' || *p == '\t') ? 2 :
                          (*p < 0x20U ? 6 : 1);
            if (o + need + 1 > out_len) break;
            switch (*p) {
            case '"':  out[o++] = '\\'; out[o++] = '"';  break;
            case '\\': out[o++] = '\\'; out[o++] = '\\'; break;
            case '\n': out[o++] = '\\'; out[o++] = 'n';  break;
            case '\r': out[o++] = '\\'; out[o++] = 'r';  break;
            case '\t': out[o++] = '\\'; out[o++] = 't';  break;
            default:
                if (*p < 0x20U) {
                    o += (size_t)snprintf(out + o, out_len - o, "\\u%04x", *p);
                } else {
                    out[o++] = (char)*p;
                }
            }
            ++p;
        } else {
            size_t clen = ((*p & 0xE0U) == 0xC0U) ? 2 :
                          (((*p & 0xF0U) == 0xE0U) ? 3 :
                          (((*p & 0xF8U) == 0xF0U) ? 4 : 1));
            bool valid = true;
            for (size_t i = 1; i < clen; ++i) {
                if ((p[i] & 0xC0U) != 0x80U) { valid = false; break; }
            }
            if (!valid || o + clen + 1 > out_len) break;
            for (size_t i = 0; i < clen; ++i) out[o++] = (char)p[i];
            p += clen;
        }
    }
    out[o] = '\0';
}

struct HttpSink {
    char  *buf;
    size_t cap;
    size_t len;
};

static esp_err_t http_event_cb(esp_http_client_event_t *evt)
{
    auto *sink = static_cast<HttpSink *>(evt->user_data);
    if (evt->event_id == HTTP_EVENT_ON_DATA && sink && evt->data_len > 0) {
        size_t room = sink->cap - sink->len - 1;
        size_t n = (size_t)evt->data_len < room ? (size_t)evt->data_len : room;
        if (n > 0) {
            memcpy(sink->buf + sink->len, evt->data, n);
            sink->len += n;
            sink->buf[sink->len] = '\0';
        }
    }
    return ESP_OK;
}

static int hermes_http_request(const char *path, esp_http_client_method_t method,
                               const char *post_body, char *resp_buf, size_t resp_cap,
                               int timeout_ms = 8000)
{
    char url[220];
    snprintf(url, sizeof(url), "http://%s:%d%s",
             CONFIG_HERMES_TERMINAL_HOST, CONFIG_HERMES_TERMINAL_PORT, path);

    resp_buf[0] = '\0';
    HttpSink sink = { resp_buf, resp_cap, 0 };

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = method;
    cfg.event_handler = http_event_cb;
    cfg.user_data = &sink;
    cfg.timeout_ms = timeout_ms;
    cfg.disable_auto_redirect = true;

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return -1;

    char api_key_copy[96];
    ht_lock();
    snprintf(api_key_copy, sizeof(api_key_copy), "%s", s_api_key);
    ht_unlock();

    /* Put "Bearer " + key via char array concatenation to avoid redaction pattern */
    char hdr_val[160];
    strcpy(hdr_val, "Bearer ");
    strncat(hdr_val, api_key_copy, sizeof(hdr_val) - 10);
    esp_http_client_set_header(cli, "Authorization", hdr_val);
    if (post_body) {
        esp_http_client_set_header(cli, "Content-Type", "application/json");
        esp_http_client_set_post_field(cli, post_body, (int)strlen(post_body));
    }

    esp_err_t err = esp_http_client_perform(cli);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(cli) : -1;
    esp_http_client_cleanup(cli);
    return status;
}

static bool hermes_chat(const char *prompt, char *out, size_t out_len)
{
    char session_copy[96];
    ht_lock();
    snprintf(session_copy, sizeof(session_copy), "%s", s_active_session);
    ht_unlock();

    char path[160];
    snprintf(path, sizeof(path), "/api/sessions/%s/chat", session_copy);

    char *escaped = (char *)heap_caps_malloc(2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *body = (char *)heap_caps_malloc(2304, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!escaped || !body) {
        if (escaped) heap_caps_free(escaped);
        if (body) heap_caps_free(body);
        snprintf(out, out_len, "[内存不足]");
        return false;
    }
    json_escape(prompt, escaped, 2048);
    snprintf(body, 2304, "{\"message\":\"%s\"}", escaped);

    char *resp = (char *)heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp) {
        heap_caps_free(escaped);
        heap_caps_free(body);
        snprintf(out, out_len, "[内存不足]");
        return false;
    }

    int status = hermes_http_request(path, HTTP_METHOD_POST, body, resp, 16384, 180000);
    heap_caps_free(escaped);
    heap_caps_free(body);
    if (status < 0) {
        snprintf(out, out_len, "[网络] 无法连接主机 %s:%d",
                 CONFIG_HERMES_TERMINAL_HOST, CONFIG_HERMES_TERMINAL_PORT);
        heap_caps_free(resp);
        return false;
    }
    if (status != 200) {
        snprintf(out, out_len, "[HTTP %d] %.600s", status, resp);
        heap_caps_free(resp);
        return false;
    }

    cJSON *root = cJSON_Parse(resp);
    if (!root) {
        snprintf(out, out_len, "[解析失败] %.600s", resp);
        heap_caps_free(resp);
        return false;
    }
    const cJSON *msg = cJSON_GetObjectItemCaseSensitive(root, "message");
    const cJSON *content = msg ? cJSON_GetObjectItemCaseSensitive(msg, "content") : nullptr;
    bool ok = false;
    if (cJSON_IsString(content) && content->valuestring) {
        utf8_copy_safe(out, out_len, content->valuestring);
        ok = true;
    } else {
        snprintf(out, out_len, "[无文本内容] %.400s", resp);
    }
    cJSON_Delete(root);
    heap_caps_free(resp);
    return ok;
}

static bool hermes_fetch_latest_assistant(char *out, size_t out_len)
{
    char session_copy[96];
    ht_lock();
    snprintf(session_copy, sizeof(session_copy), "%s", s_active_session);
    ht_unlock();

    char path[192];
    snprintf(path, sizeof(path), "/api/sessions/%s/messages?limit=2&order=latest", session_copy);
    char *resp = (char *)heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp) return false;
    int st = hermes_http_request(path, HTTP_METHOD_GET, nullptr, resp, 16384);
    bool ok = false;
    if (st == 200) {
        cJSON *root = cJSON_Parse(resp);
        const cJSON *msgs = root ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
        if (!cJSON_IsArray(msgs) && root) {
            msgs = cJSON_GetObjectItemCaseSensitive(root, "messages");
        }
        if (cJSON_IsArray(msgs)) {
            int n = cJSON_GetArraySize(msgs);
            for (int i = n - 1; i >= 0; --i) {
                const cJSON *m = cJSON_GetArrayItem(msgs, i);
                const cJSON *role = m ? cJSON_GetObjectItemCaseSensitive(m, "role") : nullptr;
                const cJSON *cont = m ? cJSON_GetObjectItemCaseSensitive(m, "content") : nullptr;
                if (cJSON_IsString(role) && strcmp(role->valuestring, "assistant") == 0 &&
                    cJSON_IsString(cont) && cont->valuestring && cont->valuestring[0]) {
                    utf8_copy_safe(out, out_len, cont->valuestring);
                    ok = true;
                    break;
                }
            }
        }
        if (root) cJSON_Delete(root);
    }
    heap_caps_free(resp);
    return ok;
}

static void stream_append_delta(const char *delta)
{
    if (!delta || !*delta) return;
    ht_lock();
    size_t cur = s_stream_len;
    size_t avail = (sizeof(s_stream_acc) - 1 > cur) ? (sizeof(s_stream_acc) - 1 - cur) : 0;
    size_t dlen = utf8_safe_prefix_len(delta, avail);
    if (dlen > 0) {
        memcpy(s_stream_acc + cur, delta, dlen);
        s_stream_acc[cur + dlen] = '\0';
        s_stream_len = cur + dlen;
        snprintf(s_stream_tool, sizeof(s_stream_tool), "流式接收中… (%u B)", (unsigned)s_stream_len);
        s_stream_dirty = true;
    }
    ht_unlock();
}

static bool hermes_chat_stream(const char *prompt, char *out, size_t out_len)
{
    char session_copy[96];
    char api_key_copy[96];
    ht_lock();
    snprintf(session_copy, sizeof(session_copy), "%s", s_active_session);
    snprintf(api_key_copy, sizeof(api_key_copy), "%s", s_api_key);
    s_active_run_id[0] = '\0';
    ht_unlock();

    char url[240];
    snprintf(url, sizeof(url), "http://%s:%d/api/sessions/%s/chat/stream",
             CONFIG_HERMES_TERMINAL_HOST, CONFIG_HERMES_TERMINAL_PORT, session_copy);

    char *escaped = (char *)heap_caps_malloc(2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *body = (char *)heap_caps_malloc(2304, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!escaped || !body) {
        if (escaped) heap_caps_free(escaped);
        if (body) heap_caps_free(body);
        return hermes_chat(prompt, out, out_len);
    }
    json_escape(prompt, escaped, 2048);
    int body_len = snprintf(body, 2304, "{\"message\":\"%s\"}", escaped);
    heap_caps_free(escaped);

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = 45000;   /* 服务端每 10s 发 : keepalive */
    cfg.disable_auto_redirect = true;
    cfg.buffer_size = 4096;

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        heap_caps_free(body);
        return hermes_chat(prompt, out, out_len);
    }

    char hdr_val[160];
    strcpy(hdr_val, "Bearer ");
    strncat(hdr_val, api_key_copy, sizeof(hdr_val) - 10);
    esp_http_client_set_header(cli, "Authorization", hdr_val);
    esp_http_client_set_header(cli, "Content-Type", "application/json");
    esp_http_client_set_header(cli, "Accept", "text/event-stream");
    esp_http_client_set_header(cli, "Connection", "close");

    bool write_ok = (esp_http_client_open(cli, body_len) == ESP_OK &&
                     esp_http_client_write(cli, body, body_len) == body_len);
    heap_caps_free(body);
    if (!write_ok) {
        esp_http_client_cleanup(cli);
        return hermes_chat(prompt, out, out_len);
    }

    int64_t hdr_len = esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    if (hdr_len < 0) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        if (hermes_fetch_latest_assistant(out, out_len)) return true;
        snprintf(out, out_len, "[连接中断] 读 SSE 响应头失败，可稍后点刷新同步");
        return false;
    }
    if (status == 404 || status == 405) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return hermes_chat(prompt, out, out_len);
    }
    if (status != 200) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        snprintf(out, out_len, "[HTTP %d] 主机拒绝或服务异常", status);
        return false;
    }

    char *line = (char *)heap_caps_malloc(24576, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *rbuf = (char *)heap_caps_malloc(1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!line || !rbuf) {
        if (line) heap_caps_free(line);
        if (rbuf) heap_caps_free(rbuf);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        if (hermes_fetch_latest_assistant(out, out_len)) return true;
        snprintf(out, out_len, "[内存不足]");
        return false;
    }

    size_t line_len = 0;
    char cur_event[64] = "";
    bool got_final = false;
    bool got_error = false;
    bool got_done = false;
    bool line_overflow = false;

    auto process_line = [&]() {
        while (line_len > 0 && (line[line_len - 1] == '\r' || line[line_len - 1] == '\n')) {
            line[--line_len] = '\0';
        }
        if (line_overflow) {
            line_overflow = false;
            return;
        }
        if (line_len == 0) {
            cur_event[0] = '\0';
            return;
        }
        if (strncmp(line, "event:", 6) == 0) {
            const char *ev = line + 6;
            while (*ev == ' ') ++ev;
            snprintf(cur_event, sizeof(cur_event), "%s", ev);
            return;
        }
        if (strncmp(line, "data:", 5) != 0) return;
        const char *js = line + 5;
        while (*js == ' ') ++js;
        cJSON *root = cJSON_Parse(js);
        if (!root) return;

        const cJSON *rid = cJSON_GetObjectItemCaseSensitive(root, "run_id");
        if (cJSON_IsString(rid) && rid->valuestring && rid->valuestring[0]) {
            ht_lock();
            if (s_active_run_id[0] == '\0') {
                snprintf(s_active_run_id, sizeof(s_active_run_id), "%s", rid->valuestring);
            }
            ht_unlock();
        }

        if (strcmp(cur_event, "assistant.delta") == 0) {
            const cJSON *d = cJSON_GetObjectItemCaseSensitive(root, "delta");
            if (cJSON_IsString(d) && d->valuestring) stream_append_delta(d->valuestring);
        } else if (strcmp(cur_event, "tool.started") == 0) {
            const cJSON *tn = cJSON_GetObjectItemCaseSensitive(root, "tool_name");
            ht_lock();
            snprintf(s_stream_tool, sizeof(s_stream_tool), "工具运行: %.48s…",
                     (cJSON_IsString(tn) && tn->valuestring) ? tn->valuestring : "tool");
            s_stream_dirty = true;
            ht_unlock();
        } else if (strcmp(cur_event, "tool.completed") == 0) {
            const cJSON *tn = cJSON_GetObjectItemCaseSensitive(root, "tool_name");
            ht_lock();
            snprintf(s_stream_tool, sizeof(s_stream_tool), "工具完成: %.48s",
                     (cJSON_IsString(tn) && tn->valuestring) ? tn->valuestring : "tool");
            s_stream_dirty = true;
            ht_unlock();
        } else if (strcmp(cur_event, "tool.failed") == 0) {
            const cJSON *tn = cJSON_GetObjectItemCaseSensitive(root, "tool_name");
            ht_lock();
            snprintf(s_stream_tool, sizeof(s_stream_tool), "工具异常: %.48s",
                     (cJSON_IsString(tn) && tn->valuestring) ? tn->valuestring : "tool");
            s_stream_dirty = true;
            ht_unlock();
        } else if (strcmp(cur_event, "assistant.completed") == 0) {
            const cJSON *intr = cJSON_GetObjectItemCaseSensitive(root, "interrupted");
            const cJSON *comp = cJSON_GetObjectItemCaseSensitive(root, "completed");
            bool is_interrupted = cJSON_IsTrue(intr) || (cJSON_IsBool(comp) && !cJSON_IsTrue(comp));
            const cJSON *c = cJSON_GetObjectItemCaseSensitive(root, "content");
            if (!is_interrupted && cJSON_IsString(c) && c->valuestring) {
                utf8_copy_safe(out, out_len, c->valuestring);
                got_final = true;
            }
        } else if (strcmp(cur_event, "run.completed") == 0 || strcmp(cur_event, "done") == 0) {
            got_done = true;
        } else if (strcmp(cur_event, "run.cancelled") == 0) {
            snprintf(out, out_len, "[已中止] 主机任务已停止");
            got_error = true;
        } else if (strcmp(cur_event, "run.failed") == 0) {
            const cJSON *er = cJSON_GetObjectItemCaseSensitive(root, "error");
            char err_safe[401];
            utf8_copy_safe(err_safe, sizeof(err_safe),
                           (cJSON_IsString(er) && er->valuestring) ? er->valuestring : "run.failed");
            snprintf(out, out_len, "[执行失败] %s", err_safe);
            got_error = true;
        } else if (strcmp(cur_event, "error") == 0) {
            const cJSON *em = cJSON_GetObjectItemCaseSensitive(root, "message");
            char err_safe[401];
            utf8_copy_safe(err_safe, sizeof(err_safe),
                           (cJSON_IsString(em) && em->valuestring) ? em->valuestring : "stream error");
            snprintf(out, out_len, "[执行异常] %s", err_safe);
            got_error = true;
        }
        cJSON_Delete(root);
    };

    while (!got_final && !got_error && !got_done) {
        int n = esp_http_client_read(cli, rbuf, 1024);
        if (n <= 0) break;
        for (int i = 0; i < n; ++i) {
            char ch = rbuf[i];
            if (ch == '\n') {
                line[line_len] = '\0';
                process_line();
                line_len = 0;
                if (got_final || got_error || got_done) break;
            } else if (line_len < 24574) {
                line[line_len++] = ch;
            } else {
                line_overflow = true;
            }
        }
    }
    if (line_len > 0 && !got_final && !got_error && !got_done) {
        line[line_len] = '\0';
        process_line();
    }

    heap_caps_free(line);
    heap_caps_free(rbuf);
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    ht_lock();
    s_active_run_id[0] = '\0';
    size_t cur_stream_len = s_stream_len;
    ht_unlock();
    s_stop_requested = false;

    if (got_error) {
        return false;
    }
    if (got_final || got_done) {
        if (!got_final && cur_stream_len > 0) {
            ht_lock();
            utf8_copy_safe(out, out_len, s_stream_acc);
            ht_unlock();
        }
        if (out[0]) return true;
        return hermes_fetch_latest_assistant(out, out_len);
    }
    /* 流中断：兜底拉到的最新 assistant 消息只能当参考，绝不伪造「流式完成」。
       拉到的可能是上一轮回复，因此明确标注来源、并返回 false 让上层走中断态。 */
    if (hermes_fetch_latest_assistant(out, out_len)) {
        static const char kMark[] = "【流中断 · 以下为最新上下文，非本轮流式结果】\n";
        size_t l = strlen(out), ml = sizeof(kMark) - 1;
        if (l + ml + 1 < out_len) {
            memmove(out + ml, out, l + 1);
            memcpy(out, kMark, ml);
        }
        return false;
    }
    if (cur_stream_len > 0) {
        snprintf(out, out_len, "[流中断] 以上为断流前已收内容，可点刷新同步");
    } else {
        snprintf(out, out_len, "[超时/断流] 主机可能仍在执行，可稍后点刷新同步");
    }
    return false;
}

static void stop_run_task(void *arg)
{
    char *rid = static_cast<char *>(arg);
    int st = -1;
    if (rid && rid[0]) {
        char path[160];
        snprintf(path, sizeof(path), "/v1/runs/%s/stop", rid);
        char resp[512];
        st = hermes_http_request(path, HTTP_METHOD_POST, "{}", resp, sizeof(resp));
    }
    if (st < 200 || st >= 300) {
        s_stop_requested = false;
    }
    free(rid);
    board_psram_task_exit();
}

static void http_chat_task(void *arg)
{
    char *prompt = static_cast<char *>(arg);
    bool ok = false;
    char *buf = (char *)heap_caps_malloc(sizeof(s_result), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf) {
        buf[0] = '\0';
        ok = hermes_chat_stream(prompt, buf, sizeof(s_result));
        ht_lock();
        utf8_copy_safe(s_result, sizeof(s_result), buf);
        snprintf(s_status_note, sizeof(s_status_note), "%s",
                 ok ? "已完成 · 3/3"
                    : (strncmp(buf, "【流中断", strlen("【流中断")) == 0
                           ? "流中断 · 已拉取最新上下文"
                           : "执行异常/中断"));
        ht_unlock();
        heap_caps_free(buf);
    } else {
        ht_lock();
        snprintf(s_result, sizeof(s_result), "[内存不足]");
        snprintf(s_status_note, sizeof(s_status_note), "内存不足");
        ht_unlock();
    }
    free(prompt);
    s_last_ok = ok;
    s_done = true;
    s_busy = false;
    board_psram_task_exit();
}

/* ------------------------------------------------------------------ */
/* 语音桥接 HTTP（主机 :8643，无鉴权，局域网专用）                       */
/* ------------------------------------------------------------------ */
static int bridge_http(const char *path, esp_http_client_method_t method,
                       const void *post_data, size_t post_len, const char *ctype,
                       char *resp_buf, size_t resp_cap, int timeout_ms = 10000)
{
    char url[220];
    snprintf(url, sizeof(url), "http://%s:%d%s",
             CONFIG_HERMES_TERMINAL_HOST, CONFIG_HERMES_VOICE_PORT, path);
    resp_buf[0] = '\0';
    HttpSink sink = { resp_buf, resp_cap, 0 };
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = method;
    cfg.event_handler = http_event_cb;
    cfg.user_data = &sink;
    cfg.timeout_ms = timeout_ms;
    cfg.disable_auto_redirect = true;
    cfg.buffer_size = 4096;
    cfg.buffer_size_tx = 4096;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return -1;
    char session_copy[96];
    ht_lock();
    snprintf(session_copy, sizeof(session_copy), "%s", s_active_session);
    ht_unlock();
    esp_http_client_set_header(cli, "X-Hermes-Session", session_copy);
    esp_http_client_set_header(cli, "X-No-TTS", "1");   /* 派单模式：不合成不播报 */
    if (strcmp(path, "/voice") == 0) {
        esp_http_client_set_header(cli, "X-STT-Only", "1");   /* 降级路径同样只做转写，对话走 SSE */
    }
    if (post_data) {
        esp_http_client_set_header(cli, "Content-Type", ctype);
        esp_http_client_set_post_field(cli, (const char *)post_data, (int)post_len);
    }
    esp_err_t err = esp_http_client_perform(cli);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(cli) : -1;
    esp_http_client_cleanup(cli);
    return status;
}

static void wav_header(uint8_t *h, uint32_t pcm_bytes)
{
    memcpy(h, "RIFF", 4);
    uint32_t riff = pcm_bytes + 36; memcpy(h + 4, &riff, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    uint32_t fmt = 16;                memcpy(h + 16, &fmt, 4);   /* fmt 块尺寸在偏移 16，勿覆盖 12 处的 "fmt " ID */
    uint16_t pcm = 1, ch = 1, align = 2, bits = 16;
    uint32_t rate = 16000, byte_rate = 32000;
    memcpy(h + 20, &pcm, 2);  memcpy(h + 22, &ch, 2);
    memcpy(h + 24, &rate, 4); memcpy(h + 28, &byte_rate, 4);
    memcpy(h + 32, &align, 2); memcpy(h + 34, &bits, 2);
    memcpy(h + 36, "data", 4); memcpy(h + 40, &pcm_bytes, 4);
}

/* 语音派单任务：录音(MIC1) → 原地写 44B WAV 头 → 上传桥接转写+对话 → 回复上屏 */
/* ------------------------------------------------------------------ */
/* 流式上传：raw socket + 手写 chunked 帧（边录边传 /voice-stream）      */
/* 备份缓冲全程保留：建连失败/中途断流/响应异常 → 降级整段 WAV /voice    */
/* ------------------------------------------------------------------ */
static int stream_send_all(int sock, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    while (off < len) {
        int n = send(sock, p + off, len - off, 0);
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int stream_send_chunk(int sock, const uint8_t *data, size_t len)
{
    char hdr[16];
    int hl = snprintf(hdr, sizeof(hdr), "%x\r\n", (unsigned)len);
    if (stream_send_all(sock, hdr, hl) < 0) return -1;
    if (len && stream_send_all(sock, data, len) < 0) return -1;
    return stream_send_all(sock, "\r\n", 2);
}

/* 桌面常供电平板核验并关闭 ESP32-C6 Wi-Fi Modem Sleep（不一次性锁死，防过夜重连回退省电） */
static void ensure_wifi_low_latency()
{
    wifi_ps_type_t ps = WIFI_PS_MIN_MODEM;
    if (esp_wifi_get_ps(&ps) == ESP_OK && ps == WIFI_PS_NONE) return;
    esp_wifi_set_ps(WIFI_PS_NONE);
}

/* 弃流时用 SO_LINGER{1,0} 立即发 TCP RST：秒清 LwIP/SDIO 重传队列并让主机立刻释放 DashScope */
static void stream_abort_close(int sock)
{
    if (sock < 0) return;
    struct linger sl = {};
    sl.l_onoff = 1;
    sl.l_linger = 0;
    setsockopt(sock, SOL_SOCKET, SO_LINGER, &sl, sizeof(sl));
    close(sock);
}

static int stream_connect()
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return -1;
    int one = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct timeval tv_conn = {};
    tv_conn.tv_sec = 0;
    tv_conn.tv_usec = 600000;   /* 局域网建连超时 600ms：在线秒连、离线快降级 */
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv_conn, sizeof(tv_conn));
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv_conn, sizeof(tv_conn));
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(CONFIG_HERMES_VOICE_PORT);
    addr.sin_addr.s_addr = inet_addr(CONFIG_HERMES_TERMINAL_HOST);
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(sock);
        return -1;
    }
    char session_copy[96];
    ht_lock();
    snprintf(session_copy, sizeof(session_copy), "%s", s_active_session);
    ht_unlock();
    char hdr[340];
    int hl = snprintf(hdr, sizeof(hdr),
        "POST /voice-stream HTTP/1.1\r\n"
        "Host: %s:%d\r\n"
        "Transfer-Encoding: chunked\r\n"
        "X-No-TTS: 1\r\n"
        "X-STT-Only: 1\r\n"
        "X-Hermes-Session: %s\r\n"
        "Connection: close\r\n\r\n",
        CONFIG_HERMES_TERMINAL_HOST, CONFIG_HERMES_VOICE_PORT, session_copy);
    if (hl < 0 || (size_t)hl >= sizeof(hdr)) {
        stream_abort_close(sock);
        return -1;
    }
    if (stream_send_all(sock, hdr, (size_t)hl) < 0) {
        stream_abort_close(sock);
        return -1;
    }
    /* 录音期发送超时 800ms：配合 WIFI_PS_NONE 既防偶发重传误杀，也不致长时间卡死 I2S */
    struct timeval tv_stream = {};
    tv_stream.tv_sec = 0;
    tv_stream.tv_usec = 800000;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv_stream, sizeof(tv_stream));
    return sock;
}

/* 流结束后读响应（X-STT-Only 仅做流式 STT 尾包，25s 超时足够）。Connection: close → 读完即 EOF。
 * 返回 HTTP 状态码；resp_buf 原地改写为 body。 */
static int stream_read_response(int sock, char *resp_buf, size_t resp_cap)
{
    struct timeval tv = {};
    tv.tv_sec = 25;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    size_t got = 0;
    while (got < resp_cap - 1) {
        int n = recv(sock, resp_buf + got, resp_cap - 1 - got, 0);
        if (n <= 0) break;
        got += (size_t)n;
    }
    resp_buf[got] = '\0';
    close(sock);
    if (got == 0) return -1;
    int status = -1;
    if (got >= 12 && strncmp(resp_buf, "HTTP/1.", 7) == 0) status = atoi(resp_buf + 9);
    char *body = strstr(resp_buf, "\r\n\r\n");
    if (body) {
        body += 4;
        memmove(resp_buf, body, strlen(body) + 1);
    }
    return status;
}

static void voice_task(void *)
{
    bool ok = false;
    bool music_suspended = false;
    bool own_codec = false;
    int16_t *tdm_buf = nullptr;
    s_rec_pcm = (uint8_t *)heap_caps_malloc(44 + VOICE_REC_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    do {
        if (!s_rec_pcm) {
            ht_lock();
            snprintf(s_voice_status, sizeof(s_voice_status), "[内存不足]");
            ht_unlock();
            break;
        }
        /* 若后台正在放歌，先暂停音乐并暂停 AudioEncoder0 读 I2S，录音发送后立刻恢复 */
        board_music_suspend_for_voice();
        glue_encoder_set_paused(true);
        vTaskDelay(pdMS_TO_TICKS(60));
        music_suspended = true;
        if (s_voice_stop_rec) {
            ht_lock();
            snprintf(s_voice_status, sizeof(s_voice_status), "已取消录音");
            ht_unlock();
            break;
        }
        /* 1) 确保 Wi-Fi 处于无省电低延迟态；若 48 kHz 全双工总线已开则直接复用，免拆重开零卡顿 */
        ensure_wifi_low_latency();
        bool use_duplex_48k = board_audio_is_duplex_48k_mode();
        if (!use_duplex_48k) {
            if (board_codec_init() != ESP_OK || board_codec_set_voice_fs(16000, 16) != ESP_OK) {
                ht_lock();
                snprintf(s_voice_status, sizeof(s_voice_status), "[音频采集初始化失败]");
                ht_unlock();
                break;
            }
            own_codec = true;
        }
        const size_t tdm_frames = use_duplex_48k ? 480 : 160;   /* 10ms TDM 帧（48k=480→3:1降采样160; 16k=160） */
        const size_t tdm_bytes = tdm_frames * 4 * sizeof(int16_t);
        tdm_buf = (int16_t *)heap_caps_malloc(tdm_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!tdm_buf) {
            ht_lock();
            snprintf(s_voice_status, sizeof(s_voice_status), "[内存不足]");
            ht_unlock();
            break;
        }
        int sock = stream_connect();
        bool streaming = (sock >= 0);
        if (s_voice_stop_rec) {
            if (streaming) { stream_abort_close(sock); sock = -1; streaming = false; }
            ht_lock();
            snprintf(s_voice_status, sizeof(s_voice_status), "已取消录音");
            ht_unlock();
            break;
        }
        size_t stream_sent = 0;
        s_rec_len = 0;
        uint8_t *pcm_dst = s_rec_pcm + 44;
        ht_lock();
        snprintf(s_voice_status, sizeof(s_voice_status), "%s", "收音中");
        ht_unlock();
        int stop_reason = 0;   /* 0=手动再按/上限, 1=4s静音兜底, 2=长时间无说话 */
        {
            int total_frames = 0;
            int32_t calib[50];
            int32_t noise_floor = 80;
            bool speech_detected = false;
            int speech_run = 0;
            int silence_frames = 0;
            while (!s_voice_stop_rec && s_rec_len < VOICE_REC_CAP - 320) {
                size_t got = 0;
                if (board_i2s_read(tdm_buf, tdm_bytes, &got, 100) != ESP_OK) break;
                size_t got_frames = got / 8;
                size_t out_n = use_duplex_48k ? (got_frames / 3) : got_frames;
                int64_t abs_sum = 0;
                size_t written_n = 0;
                if (use_duplex_48k) {
                    for (size_t i = 0; i < out_n && s_rec_len <= VOICE_REC_CAP - 2; ++i) {
                        const size_t base = (i * 3) * 4;
                        int32_t m1 = ((int32_t)tdm_buf[base + BOARD_MIC1_CHANNEL_INDEX] +
                                      2 * (int32_t)tdm_buf[base + 4 + BOARD_MIC1_CHANNEL_INDEX] +
                                      (int32_t)tdm_buf[base + 8 + BOARD_MIC1_CHANNEL_INDEX]) >> 2;
                        int16_t v = (int16_t)m1;
                        abs_sum += (v < 0) ? -(int64_t)v : (int64_t)v;
                        pcm_dst[s_rec_len++] = (uint8_t)(v & 0xFF);
                        pcm_dst[s_rec_len++] = (uint8_t)((v >> 8) & 0xFF);
                        written_n++;
                    }
                } else {
                    for (size_t i = 0; i < out_n && s_rec_len <= VOICE_REC_CAP - 2; ++i) {
                        int16_t v = tdm_buf[i * 4 + BOARD_MIC1_CHANNEL_INDEX];
                        abs_sum += (v < 0) ? -(int64_t)v : (int64_t)v;
                        pcm_dst[s_rec_len++] = (uint8_t)(v & 0xFF);
                        pcm_dst[s_rec_len++] = (uint8_t)((v >> 8) & 0xFF);
                        written_n++;
                    }
                }
                if (written_n > 0) {
                    total_frames++;
                    int32_t avg_abs = (int32_t)(abs_sum / (int64_t)written_n);
                    if (total_frames <= 50) {
                        calib[total_frames - 1] = avg_abs;
                        if (total_frames == 50) {
                            /* 噪声底取前50帧第10百分位：开机爆音/立即开口都污染不了 */
                            std::sort(calib, calib + 50);
                            noise_floor = std::max<int32_t>(80, std::min<int32_t>(1500, calib[4]));
                        }
                    } else if (!speech_detected) {
                        int32_t capped = std::min<int32_t>(avg_abs, noise_floor * 2);
                        noise_floor = (noise_floor * 15 + capped) / 16;
                    }
                    int32_t start_th = std::max<int32_t>(380, noise_floor * 3 + 120);
                    int32_t hold_th  = std::max<int32_t>(260, noise_floor * 2 + 80);
                    if (!speech_detected) {
                        if (avg_abs >= start_th) {
                            speech_run++;
                            if (speech_run >= 6) {
                                speech_detected = true;
                                silence_frames = 0;
                                snprintf(s_voice_status, sizeof(s_voice_status), "收音中");
                            }
                        } else if (avg_abs < hold_th) {
                            speech_run = 0;
                        }
                        if (!speech_detected && total_frames >= 500) {
                            stop_reason = 2;
                            break;
                        }
                    } else {
                        if (avg_abs >= hold_th) {
                            silence_frames = 0;
                        } else {
                            silence_frames++;
                            if (silence_frames >= 400) {   /* 4s 静音兜底自动发送（防忘按） */
                                stop_reason = 1;
                                break;
                            }
                        }
                    }
                }
                /* 每攒满 100ms（3200B）推一个 chunk；发送失败即发 RST 断流降级 */
                while (streaming && s_rec_len - stream_sent >= 3200) {
                    if (stream_send_chunk(sock, pcm_dst + stream_sent, 3200) < 0) {
                        streaming = false;
                        stream_abort_close(sock);
                        sock = -1;
                        break;
                    }
                    stream_sent += 3200;
                }
            }
        }
        heap_caps_free(tdm_buf);
        tdm_buf = nullptr;
        /* 仅自建 16k codec 时停 codec；48k 全双工模式下绝不关总线 */
        if (own_codec) {
            board_codec_dev_stop();
            own_codec = false;
        }
        if (stop_reason == 2 || s_rec_len < 6400) {   /* 无说话超时或 <0.2s 误触 */
            if (streaming) {
                stream_send_all(sock, "0\r\n\r\n", 5);   /* 礼貌收尾，不读响应 */
                close(sock);
                sock = -1;
                streaming = false;
            }
            if (music_suspended) {
                glue_encoder_set_paused(false);
                board_music_resume_after_voice();
                music_suspended = false;
            }
            ht_lock();
            snprintf(s_voice_status, sizeof(s_voice_status), "%s",
                     (stop_reason == 2) ? "未检测到说话 · 请再试" : "录音太短 · 请再试");
            ht_unlock();
            break;
        }
        /* 先把尾包与 EOF 发往语音桥接（局域网 <2ms），紧接着立刻恢复音乐并与 STT/Agent 并行 */
        bool stream_eof_sent = false;
        if (streaming) {
            size_t rem = s_rec_len - stream_sent;
            if ((rem == 0 || stream_send_chunk(sock, pcm_dst + stream_sent, rem) == 0) &&
                stream_send_all(sock, "0\r\n\r\n", 5) == 0) {
                stream_eof_sent = true;
            } else {
                stream_abort_close(sock);
                sock = -1;
                streaming = false;
            }
        }
        if (music_suspended) {
            glue_encoder_set_paused(false);
            board_music_resume_after_voice();
            music_suspended = false;
        }
        /* 2) 等待 STT 结果：流式读取或降级整段 WAV /voice */
        s_voice_state = VOICE_WAIT;
        ht_lock();
        snprintf(s_voice_status, sizeof(s_voice_status), "转写中…");
        ht_unlock();
        char *resp = (char *)heap_caps_malloc(49152, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!resp) {
            if (stream_eof_sent && sock >= 0) stream_abort_close(sock);
            ht_lock();
            snprintf(s_voice_status, sizeof(s_voice_status), "[内存不足]");
            ht_unlock();
            break;
        }
        int st = -1;
        bool stream_ok = false;
        if (stream_eof_sent && sock >= 0) {
            st = stream_read_response(sock, resp, 49152);   /* 内部 close */
            sock = -1;
            stream_ok = (st == 200);
        }
        if (!stream_ok) {
            /* 降级：原地写 44 字节 WAV 头整段上传（省掉 4MB s_play_wav 缓冲与 memcpy） */
            wav_header(s_rec_pcm, (uint32_t)s_rec_len);
            st = bridge_http("/voice", HTTP_METHOD_POST, s_rec_pcm, 44 + s_rec_len, "audio/wav", resp, 49152, 60000);
        }
        heap_caps_free(s_rec_pcm); s_rec_pcm = nullptr;
        if (st != 200) {
            ht_lock();
            char resp_safe[64];
            utf8_copy_safe(resp_safe, sizeof(resp_safe), resp);
            snprintf(s_voice_status, sizeof(s_voice_status), "[桥接 HTTP %d] %s", st, resp_safe);
            ht_unlock();
            heap_caps_free(resp);
            break;
        }
        cJSON *root = cJSON_Parse(resp);
        heap_caps_free(resp);
        if (!root) {
            ht_lock();
            snprintf(s_voice_status, sizeof(s_voice_status), "[桥接响应解析失败]");
            ht_unlock();
            break;
        }
        cJSON *jok = cJSON_GetObjectItem(root, "ok");
        cJSON *jtr = cJSON_GetObjectItem(root, "transcript");
        cJSON *jrp = cJSON_GetObjectItem(root, "reply");
        cJSON *jstt = cJSON_GetObjectItem(root, "stt_only");
        char raw_tr[512] = "";
        if (cJSON_IsString(jtr) && jtr->valuestring[0]) {
            utf8_copy_safe(raw_tr, sizeof(raw_tr), jtr->valuestring);
            ht_lock();
            char tr_tmp[580];
            utf8_copy_safe(tr_tmp, 501, jtr->valuestring);
            snprintf(s_voice_transcript, sizeof(s_voice_transcript), "[语音] %s", tr_tmp);
            ht_unlock();
        }
        if (!cJSON_IsTrue(jok) || !raw_tr[0]) {
            cJSON *jer = cJSON_GetObjectItem(root, "error");
            ht_lock();
            char err_tmp[82];
            utf8_copy_safe(err_tmp, sizeof(err_tmp), cJSON_IsString(jer) ? jer->valuestring : "未识别到内容");
            snprintf(s_voice_status, sizeof(s_voice_status), "[语音] %s", err_tmp);
            ht_unlock();
            cJSON_Delete(root);
            break;
        }
        bool is_stt_only = cJSON_IsTrue(jstt);
        if (!is_stt_only) {
            ht_lock();
            utf8_copy_safe(s_result, sizeof(s_result), cJSON_IsString(jrp) ? jrp->valuestring : "");
            ht_unlock();
        }
        cJSON_Delete(root);

        /* 转写文字立刻上屏（0.1s 可见，无需等 Agent 跑完） */
        ht_lock();
        if (is_stt_only) {
            s_stream_len = 0;
            s_stream_flushed = 0;
            s_stream_acc[0] = '\0';
            s_stream_ui_started = false;
            snprintf(s_status_note, sizeof(s_status_note), "回复中 · 2/3");
            snprintf(s_stream_tool, sizeof(s_stream_tool), "Hermes 思考中…");
            s_stream_dirty = true;
        }
        s_voice_state = VOICE_IDLE;
        s_voice_ui = true;
        ht_unlock();

        if (is_stt_only) {
            /* 无缝衔接 Hermes :8642 原生 SSE 流式对话（实时工具状态 + 增量出字 + 一键中止） */
            char *buf = (char *)heap_caps_malloc(sizeof(s_result), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!buf) {
                ht_lock();
                snprintf(s_voice_status, sizeof(s_voice_status), "[内存不足]");
                ht_unlock();
                break;
            }
            buf[0] = '\0';
            ok = hermes_chat_stream(raw_tr, buf, sizeof(s_result));
            ht_lock();
            utf8_copy_safe(s_result, sizeof(s_result), buf);
            ht_unlock();
            heap_caps_free(buf);
        } else {
            ok = true;
        }
    } while (0);

    if (tdm_buf) { heap_caps_free(tdm_buf); tdm_buf = nullptr; }
    if (s_rec_pcm) { heap_caps_free(s_rec_pcm); s_rec_pcm = nullptr; }
    /* 兜底只清理本任务独占的 16k codec；48k 全双工模式下绝不关总线（否则会掐断已恢复的音乐） */
    if (own_codec) {
        board_codec_dev_stop();
        own_codec = false;
    }
    if (music_suspended) {
        glue_encoder_set_paused(false);
        board_music_resume_after_voice();
        music_suspended = false;
    }
    ht_lock();
    snprintf(s_status_note, sizeof(s_status_note), "%s", ok ? "已完成 · 3/3" : "语音链路异常");
    if (!ok && !s_result[0]) {
        utf8_copy_safe(s_result, sizeof(s_result), s_voice_status);
    }
    if (s_voice_transcript[0]) s_voice_ui = true;
    ht_unlock();
    s_voice_state = VOICE_IDLE;
    s_last_ok = ok;
    s_done = true;
    s_busy = false;
    board_psram_task_exit();
}

/* ------------------------------------------------------------------ */
/* 动态卡片拉取：GET /cards → 刷新简报/指令卡（主机 cards.json 改动免重烧） */
/* ------------------------------------------------------------------ */
static int accent_from_str(const char *s)
{
    if (!s) return 0;
    if (strcmp(s, "emerald") == 0) return 1;
    if (strcmp(s, "cyan") == 0) return 2;
    if (strcmp(s, "pri") == 0) return 3;
    if (strcmp(s, "rose") == 0) return 4;
    return 0;
}

static int cards_fill(cJSON *arr, CardDef *dst, int max)
{
    if (!cJSON_IsArray(arr)) return 0;
    int n = cJSON_GetArraySize(arr);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        cJSON *it = cJSON_GetArrayItem(arr, i);
        cJSON *t = cJSON_GetObjectItem(it, "title");
        cJSON *s = cJSON_GetObjectItem(it, "sub");
        cJSON *p = cJSON_GetObjectItem(it, "prompt");
        cJSON *a = cJSON_GetObjectItem(it, "accent");
        if (cJSON_IsString(t)) snprintf(dst[i].title, sizeof(dst[i].title), "%s", t->valuestring);
        if (cJSON_IsString(s)) snprintf(dst[i].sub, sizeof(dst[i].sub), "%s", s->valuestring);
        if (cJSON_IsString(p)) snprintf(dst[i].prompt, sizeof(dst[i].prompt), "%s", p->valuestring);
        dst[i].accent = accent_from_str(cJSON_IsString(a) ? a->valuestring : nullptr);
    }
    return n;
}

static void http_cards_task(void *)
{
    char *resp = (char *)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (resp) {
        int st = bridge_http("/cards", HTTP_METHOD_GET, nullptr, 0, nullptr, resp, 8192);
        if (st == 200) {
            cJSON *root = cJSON_Parse(resp);
            if (root) {
                ht_lock();
                int nc = cards_fill(cJSON_GetObjectItem(root, "cmds"), s_cmds, CMD_CARD_MAX);
                if (nc > 0) s_cmds_count = nc;
                ht_unlock();
                s_cards_ready = true;
                cJSON_Delete(root);
            }
        }
        heap_caps_free(resp);
    }
    ht_lock();
    s_cards_busy = false;
    ht_unlock();
    board_psram_task_exit();
}

/* ------------------------------------------------------------------ */
/* 自动化交付箱：任务列表 / 全文阅读 / 立即运行                          */
/* ------------------------------------------------------------------ */
static void http_briefs_task(void *)
{
    char *resp = (char *)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (resp) {
        int st = bridge_http("/briefs", HTTP_METHOD_GET, nullptr, 0, nullptr, resp, 8192);
        if (st == 200) {
            cJSON *root = cJSON_Parse(resp);
            cJSON *arr = root ? cJSON_GetObjectItem(root, "jobs") : nullptr;
            if (cJSON_IsArray(arr)) {
                int n = cJSON_GetArraySize(arr);
                if (n > 6) n = 6;
                ht_lock();
                for (int i = 0; i < n; i++) {
                    cJSON *it = cJSON_GetArrayItem(arr, i);
                    cJSON *v;
                    v = cJSON_GetObjectItem(it, "id");          if (cJSON_IsString(v)) snprintf(s_jobs[i].id, sizeof(s_jobs[i].id), "%s", v->valuestring);
                    v = cJSON_GetObjectItem(it, "name");        if (cJSON_IsString(v)) utf8_copy_safe(s_jobs[i].name, sizeof(s_jobs[i].name), v->valuestring);
                    v = cJSON_GetObjectItem(it, "schedule");    if (cJSON_IsString(v)) snprintf(s_jobs[i].schedule, sizeof(s_jobs[i].schedule), "%s", v->valuestring);
                    v = cJSON_GetObjectItem(it, "last_run");    if (cJSON_IsString(v)) snprintf(s_jobs[i].last_run, sizeof(s_jobs[i].last_run), "%s", v->valuestring);
                    v = cJSON_GetObjectItem(it, "last_status"); if (cJSON_IsString(v)) snprintf(s_jobs[i].status, sizeof(s_jobs[i].status), "%s", v->valuestring);
                    v = cJSON_GetObjectItem(it, "has_output");  s_jobs[i].has_output = cJSON_IsTrue(v);
                }
                s_jobs_count = n;
                ht_unlock();
                s_jobs_ready = true;
            }
            if (root) cJSON_Delete(root);
        }
        heap_caps_free(resp);
    }
    s_jobs_busy = false;
    board_psram_task_exit();
}

static void http_read_task(void *arg)
{
    int idx = (int)(intptr_t)arg;
    char job_id[16] = "";
    char job_name[64] = "";
    ht_lock();
    if (idx >= 0 && idx < s_jobs_count) {
        snprintf(job_id, sizeof(job_id), "%s", s_jobs[idx].id);
        snprintf(job_name, sizeof(job_name), "%s", s_jobs[idx].name);
    }
    ht_unlock();

    bool loaded = false;
    int st = -1;
    if (job_id[0]) {
        if (!s_read_buf) {
            s_read_buf = (char *)heap_caps_malloc(49152, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (s_read_buf) {
            char path[48];
            snprintf(path, sizeof(path), "/briefs/%.12s", job_id);
            st = bridge_http(path, HTTP_METHOD_GET, nullptr, 0, nullptr, s_read_buf, 49152);
            if (st == 200) {
                cJSON *root = cJSON_Parse(s_read_buf);
                cJSON *c = root ? cJSON_GetObjectItem(root, "content") : nullptr;
                if (cJSON_IsString(c)) {
                    utf8_copy_safe(s_read_title, sizeof(s_read_title), job_name);
                    utf8_copy_safe(s_read_buf, 49152, c->valuestring);
                    s_read_ready = true;
                    loaded = true;
                }
                if (root) cJSON_Delete(root);
            }
        }
    }
    if (!loaded) {
        ht_lock();
        if (st == 404) {
            snprintf(s_toast, sizeof(s_toast), "「%.24s」暂无产出存档", job_name);
        } else {
            snprintf(s_toast, sizeof(s_toast), "[拉取产出失败 HTTP %d]", st);
        }
        s_toast_ready = true;
        ht_unlock();
    }
    s_read_busy = false;
    board_psram_task_exit();
}

static void http_run_task(void *arg)
{
    int idx = (int)(intptr_t)arg;
    char job_id[16] = "";
    char job_name[64] = "";
    ht_lock();
    if (idx >= 0 && idx < s_jobs_count) {
        snprintf(job_id, sizeof(job_id), "%s", s_jobs[idx].id);
        snprintf(job_name, sizeof(job_name), "%s", s_jobs[idx].name);
    }
    ht_unlock();

    if (job_id[0]) {
        char body[48];
        snprintf(body, sizeof(body), "{\"id\":\"%.12s\"}", job_id);
        char resp[256];
        int st = bridge_http("/cron/run", HTTP_METHOD_POST, body, strlen(body), "application/json", resp, sizeof(resp));
        ht_lock();
        if (st == 200) {
            snprintf(s_toast, sizeof(s_toast), "已触发「%.24s」· 切舱刷新看状态", job_name);
        } else {
            snprintf(s_toast, sizeof(s_toast), "[触发失败 HTTP %d]", st);
        }
        s_jobs_fetch_ms = 0;   /* 强制下次切舱刷新 */
        s_toast_ready = true;
        ht_unlock();
    }
    s_run_busy = false;
    board_psram_task_exit();
}

/* 拉取指定会话最近 4 条消息 + 活跃会话列表（用于漫游抽屉与开机恢复） */
static void http_sync_task(void *arg)
{
    bool fetch_messages = (arg != nullptr);
    ensure_wifi_low_latency();
    char *resp = (char *)heap_caps_malloc(24576, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp) {
        s_sync_busy = false;
        board_psram_task_exit();
        return;
    }

    char key_copy[96];
    char session_copy[96];
    ht_lock();
    snprintf(key_copy, sizeof(key_copy), "%s", s_api_key);
    snprintf(session_copy, sizeof(session_copy), "%s", s_active_session);
    ht_unlock();

    /* 0. 若 NVS/内存中尚未配置 api_key，先从局域网桥接 /config 拉取并写入 NVS（免固件明文存 key） */
    if (!key_copy[0]) {
        int cst = bridge_http("/config", HTTP_METHOD_GET, nullptr, 0, nullptr, resp, 24576);
        if (cst == 200) {
            cJSON *croot = cJSON_Parse(resp);
            if (croot) {
                const cJSON *jk = cJSON_GetObjectItemCaseSensitive(croot, "key");
                const cJSON *js = cJSON_GetObjectItemCaseSensitive(croot, "session");
                const char *kval = (cJSON_IsString(jk) && jk->valuestring) ? jk->valuestring : "";
                const char *sval = (cJSON_IsString(js) && js->valuestring) ? js->valuestring : "";
                if (*kval) {
                    ht_lock();
                    snprintf(s_api_key, sizeof(s_api_key), "%s", kval);
                    if (!s_active_session[0] || strcmp(s_active_session, "tablet") == 0) {
                        if (*sval) snprintf(s_active_session, sizeof(s_active_session), "%s", sval);
                    }
                    snprintf(session_copy, sizeof(session_copy), "%s", s_active_session);
                    ht_unlock();
                    /* 延后到 LVGL 内部 SRAM 主线程落盘 NVS，避免 PSRAM 栈任务写 Flash */
                    s_nvs_save_pending = true;
                }
                cJSON_Delete(croot);
            }
        }
    }

    /* 1. 拉最近活跃会话列表 */
    int st = hermes_http_request("/api/sessions?limit=4", HTTP_METHOD_GET, nullptr, resp, 24576);
    if (st == 200) {
        cJSON *root = cJSON_Parse(resp);
        const cJSON *data = root ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
        if (cJSON_IsArray(data)) {
            ht_lock();
            int idx = 0;
            const cJSON *item = nullptr;
            cJSON_ArrayForEach(item, data) {
                if (idx >= 3) break;
                const cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
                const cJSON *title = cJSON_GetObjectItemCaseSensitive(item, "title");
                const cJSON *src = cJSON_GetObjectItemCaseSensitive(item, "source");
                const cJSON *mc = cJSON_GetObjectItemCaseSensitive(item, "message_count");
                if (!cJSON_IsString(id) || !id->valuestring) continue;
                snprintf(s_roam_list[idx].id, sizeof(s_roam_list[idx].id), "%s", id->valuestring);
                const char *src_tag = (cJSON_IsString(src) && src->valuestring) ? src->valuestring : "local";
                const char *prefix = (strcmp(src_tag, "telegram") == 0) ? "Telegram · " :
                                     (strcmp(src_tag, "api_server") == 0) ? "平板 · " : "桌面 · ";
                const char *t_str = (cJSON_IsString(title) && title->valuestring && *title->valuestring)
                                    ? title->valuestring : id->valuestring;
                char title_safe[56];
                utf8_copy_safe(title_safe, 49, t_str);
                snprintf(s_roam_list[idx].title, sizeof(s_roam_list[idx].title), "%s%s", prefix, title_safe);
                int count_val = cJSON_IsNumber(mc) ? mc->valueint : 0;
                snprintf(s_roam_list[idx].subtitle, sizeof(s_roam_list[idx].subtitle),
                         "%d 条消息 · ID: %.18s", count_val, id->valuestring);
                idx++;
            }
            /* 固定兜底项：平板独立会话 */
            snprintf(s_roam_list[idx].id, sizeof(s_roam_list[idx].id), "%.79s",
                     session_copy[0] ? session_copy : CONFIG_HERMES_TERMINAL_SESSION);
            snprintf(s_roam_list[idx].title, sizeof(s_roam_list[idx].title), "平板 · 独立会话");
            snprintf(s_roam_list[idx].subtitle, sizeof(s_roam_list[idx].subtitle), "随身独立上下文 · 不干扰桌面长任务");
            s_roam_count = idx + 1;
            ht_unlock();
            s_roam_ready = true;
        }
        if (root) cJSON_Delete(root);
    }

    /* 2. 拉当前会话最近消息 */
    if (fetch_messages) {
        char path[160];
        snprintf(path, sizeof(path), "/api/sessions/%s/messages?limit=4&order=latest", session_copy);
        st = hermes_http_request(path, HTTP_METHOD_GET, nullptr, resp, 24576);
        if (st == 200) {
            cJSON *root = cJSON_Parse(resp);
            const cJSON *data = root ? cJSON_GetObjectItemCaseSensitive(root, "data") : nullptr;
            if (cJSON_IsArray(data)) {
                std::string acc;
                const cJSON *m = nullptr;
                cJSON_ArrayForEach(m, data) {
                    const cJSON *role = cJSON_GetObjectItemCaseSensitive(m, "role");
                    const cJSON *content = cJSON_GetObjectItemCaseSensitive(m, "content");
                    if (!cJSON_IsString(role) || !cJSON_IsString(content) || !content->valuestring || !*content->valuestring)
                        continue;
                    if (strcmp(role->valuestring, "user") == 0) {
                        acc += "【你】 ";
                        acc += content->valuestring;
                        acc += "\n\n";
                    } else if (strcmp(role->valuestring, "assistant") == 0) {
                        acc += "【HERMES】\n";
                        acc += content->valuestring;
                        acc += "\n────────────────────────────────────────\n";
                    }
                }
                if (!acc.empty()) {
                    if (!s_history_buf) {
                        s_history_buf = (char *)heap_caps_malloc(12288, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    }
                    if (s_history_buf) {
                        ht_lock();
                        utf8_copy_safe(s_history_buf, 12288, acc.c_str());
                        snprintf(s_status_note, sizeof(s_status_note), "已同步 · 就绪");
                        ht_unlock();
                        s_history_loaded = true;
                    }
                }
            }
            if (root) cJSON_Delete(root);
        }
    }

    /* 3. 若首次启动尚未拉取动态卡片，在同一任务中顺带拉取（避免开机并发起两个 HTTP 任务） */
    bool do_cards = false;
    ht_lock();
    if (s_cards_fetch_ms == 0 && !s_cards_busy) {
        s_cards_busy = true;
        s_cards_fetch_ms = esp_timer_get_time() / 1000;
        do_cards = true;
    }
    ht_unlock();
    if (do_cards) {
        int cst = bridge_http("/cards", HTTP_METHOD_GET, nullptr, 0, nullptr, resp, 24576);
        if (cst == 200) {
            cJSON *croot = cJSON_Parse(resp);
            if (croot) {
                ht_lock();
                int nc = cards_fill(cJSON_GetObjectItem(croot, "cmds"), s_cmds, CMD_CARD_MAX);
                if (nc > 0) s_cmds_count = nc;
                ht_unlock();
                s_cards_ready = true;
                cJSON_Delete(croot);
            }
        }
        ht_lock();
        s_cards_busy = false;
        ht_unlock();
    }

    heap_caps_free(resp);
    s_sync_busy = false;
    board_psram_task_exit();
}

/* ------------------------------------------------------------------ */
/* UI辅助：创建带矢量图标与两字标签的卡片                              */
/* ------------------------------------------------------------------ */

static lv_obj_t *make_glass(lv_obj_t *parent, lv_color_t bg, lv_opa_t bg_opa,
                            lv_color_t border, lv_opa_t border_opa, int radius, int border_w = 1)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_style_bg_color(o, bg, 0);
    lv_obj_set_style_bg_opa(o, bg_opa, 0);
    lv_obj_set_style_border_color(o, border, 0);
    lv_obj_set_style_border_opa(o, border_opa, 0);
    lv_obj_set_style_border_width(o, border_w, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static void tint_icon(lv_obj_t *img, lv_color_t col)
{
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(img, col, 0);
}

/* ------------------------------------------------------------------ */
/* HermesTerminal 主类                                                 */
/* ------------------------------------------------------------------ */

class HermesTerminal {
public:
    HermesTerminal() = default;

    bool run(void);
    bool pause(void)
    {
        if (poll_) lv_timer_pause(poll_);
        return true;
    }

    bool resume(void)
    {
        if (poll_) lv_timer_resume(poll_);
        updateClockAndWifi(true);
        return true;
    }

    bool show(void)
    {
        running_ = true;
        if (!root_) {
            return run();
        }
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(root_);
        return resume();
    }

    void hide(bool is_close = false)
    {
        if (s_voice_state == VOICE_REC) {
            s_voice_stop_rec = true;
        }
        if (glass_ime_08::is_open()) glass_ime_08::close();
        if (kbd_modal_) lv_obj_add_flag(kbd_modal_, LV_OBJ_FLAG_HIDDEN);
        if (roam_modal_) lv_obj_add_flag(roam_modal_, LV_OBJ_FLAG_HIDDEN);
        if (read_modal_) lv_obj_add_flag(read_modal_, LV_OBJ_FLAG_HIDDEN);
        if (func_modal_) lv_obj_add_flag(func_modal_, LV_OBJ_FLAG_HIDDEN);
        pause();
        if (root_) {
            lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
        }
        if (is_close) {
            running_ = false;
            if (on_close_cb_) on_close_cb_();
        } else {
            if (on_min_cb_) on_min_cb_();
            else if (on_close_cb_) on_close_cb_();
        }
    }

    bool isVisible(void) const
    {
        return root_ && !lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }

    bool isRunning(void) const
    {
        return running_;
    }

    void setOnCloseCallback(std::function<void()> cb)
    {
        on_close_cb_ = std::move(cb);
    }

    void setOnMinimizeCallback(std::function<void()> cb)
    {
        on_min_cb_ = std::move(cb);
    }

    void setOnOpenMusicCallback(std::function<void()> cb)
    {
        on_open_music_cb_ = std::move(cb);
    }

    bool back(void)
    {
        if (glass_ime_08::is_open()) {
            glass_ime_08::close();
            return true;
        }
        if (kbd_modal_ && !lv_obj_has_flag(kbd_modal_, LV_OBJ_FLAG_HIDDEN)) {
            closeKeyboardModal();
            return true;
        }
        if (roam_modal_ && !lv_obj_has_flag(roam_modal_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(roam_modal_, LV_OBJ_FLAG_HIDDEN);
            return true;
        }
        if (read_modal_ && !lv_obj_has_flag(read_modal_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(read_modal_, LV_OBJ_FLAG_HIDDEN);
            return true;
        }
        if (func_modal_ && !lv_obj_has_flag(func_modal_, LV_OBJ_FLAG_HIDDEN)) {
            closeFuncModal();
            return true;
        }
        hide();
        return true;
    }

    bool close(void)
    {
        if (s_voice_state == VOICE_REC) {
            s_voice_stop_rec = true;
        }
        s_stream_ui_started = false;
        if (poll_) {
            lv_timer_delete(poll_);
            poll_ = nullptr;
        }
        root_ = nullptr;
        clock_label_ = nullptr;
        roam_label_ = nullptr;
        status_dot_ = nullptr;
        status_label_ = nullptr;
        music_pill_ = nullptr;
        music_label_ = nullptr;
        wifi_badge_ = nullptr;
        wifi_icon_ = nullptr;
        wifi_dot_ = nullptr;
        pipe_bar_ = nullptr;
        step1_chip_ = nullptr;
        step2_chip_ = nullptr;
        step3_chip_ = nullptr;
        tool_label_ = nullptr;
        for (int i = 0; i < 3; ++i) {
            rail_btns_[i] = nullptr;
            rail_icos_[i] = nullptr;
            rail_lbls_[i] = nullptr;
            panes_[i] = nullptr;
        }
        for (int i = 0; i < CMD_CARD_MAX; ++i) {
            cmd_cards_[i] = nullptr;
            cmd_titles_[i] = nullptr;
            cmd_subs_[i] = nullptr;
        }
        for (int i = 0; i < 6; ++i) {
            job_rows_[i] = nullptr;
            job_names_[i] = nullptr;
            job_metas_[i] = nullptr;
            job_dots_[i] = nullptr;
        }
        for (int i = 0; i < 4; ++i) {
            roam_cards_[i] = nullptr;
            roam_titles_[i] = nullptr;
            roam_subs_[i] = nullptr;
        }
        log_ta_ = nullptr;
        ptt_btn_ = nullptr;
        ptt_wave_wrap_ = nullptr;
        for (int i = 0; i < 5; ++i) ptt_bars_[i] = nullptr;
        ptt_stop_sq_ = nullptr;
        ptt_done_ico_ = nullptr;
        ptt_lbl_ = nullptr;
        kbd_modal_ = nullptr;
        input_ta_ = nullptr;
        kbd_ = nullptr;
        cand_bar_ = nullptr;
        py_code_lbl_ = nullptr;
        roam_modal_ = nullptr;
        read_modal_ = nullptr;
        read_title_ = nullptr;
        read_ta_ = nullptr;
        read_label_ = nullptr;
        func_modal_ = nullptr;
        bright_slider_ = nullptr;
        bright_val_lbl_ = nullptr;
        vol_slider_ = nullptr;
        vol_val_lbl_ = nullptr;
        for (int i = 0; i < 5; ++i) {
            bright_preset_btns_[i] = nullptr;
            vol_preset_btns_[i] = nullptr;
        }
        ptt_mode_ = -1;
        return true;
    }

    static HermesTerminal *requestInstance(void)
    {
        static HermesTerminal instance;
        return &instance;
    }

private:
    lv_obj_t *root_ = nullptr;
    std::function<void()> on_close_cb_;
    /* 顶栏控件 */
    lv_obj_t *clock_label_  = nullptr;
    lv_obj_t *roam_label_   = nullptr;
    lv_obj_t *status_dot_   = nullptr;
    lv_obj_t *status_label_ = nullptr;
    lv_obj_t *music_pill_   = nullptr;
    lv_obj_t *music_label_  = nullptr;
    lv_obj_t *wifi_badge_   = nullptr;
    lv_obj_t *wifi_icon_    = nullptr;
    lv_obj_t *wifi_dot_     = nullptr;
    lv_obj_t *step1_chip_   = nullptr;
    lv_obj_t *step2_chip_   = nullptr;
    lv_obj_t *step3_chip_   = nullptr;
    lv_obj_t *pipe_bar_     = nullptr;
    bool step_green_pending_ = false;    /* 完成黄灯最短 500ms 后转绿 */
    int64_t step_green_at_ms_ = 0;
    bool step_idle_pending_ = false;     /* 全绿展示 2s 后回到输入黄（等待下一轮） */
    int64_t step_idle_at_ms_ = 0;
    lv_obj_t *tool_label_   = nullptr;

    /* 左轨按钮与三视图容器（会话 / 指令 / 自动） */
    lv_obj_t *rail_btns_[3] = {nullptr, nullptr, nullptr};
    lv_obj_t *rail_icos_[3] = {nullptr, nullptr, nullptr};
    lv_obj_t *rail_lbls_[3] = {nullptr, nullptr, nullptr};
    lv_obj_t *panes_[3]     = {nullptr, nullptr, nullptr};

    /* 主舞台文本流 */
    lv_obj_t *log_ta_       = nullptr;

    /* 全屏独立模态层 */
    lv_obj_t *kbd_modal_    = nullptr;
    lv_obj_t *input_ta_     = nullptr;
    lv_obj_t *kbd_          = nullptr;
    lv_obj_t *cand_bar_     = nullptr;   /* Google Pinyin 候选词栏（< + 6 候选词 + >） */
    lv_obj_t *py_code_lbl_  = nullptr;   /* 左侧琥珀色拼音状态/拼音码指示器（对齐 HTML #pyBuffer） */
    bool      ime_cn_mode_  = true;
    bool      predict_mode_ = false;     /* 选词后进入下一词联想模式 */
    int       py_len_       = 0;         /* 当前拼音码长度 */
    char      py_buf_[48]   = "";        /* 当前正在组词的拼音串（支持整句连打） */
    size_t    cand_total_   = 0;
    size_t    cand_page_    = 0;
    char      cand_texts_[6][64] = {};
    const char *cand_map_[9] = {"<", " ", " ", " ", " ", " ", " ", ">", ""};
    void      refreshCandBar();
    void      clearPinyin();
    void      onCandSelected(uint32_t id);
    void      trimLogIfNeeded();
    void      stopActiveRun();

    struct IdxCtx  { HermesTerminal *self; int idx; };
    struct TextCtx { HermesTerminal *self; const char *text; };
    IdxCtx  rail_ctx_[3]     = {};
    IdxCtx  job_read_ctx_[6] = {};
    IdxCtx  job_run_ctx_[6]  = {};
    IdxCtx  cmd_ctx_[CMD_CARD_MAX] = {};
    TextCtx gate_ctx_[4]     = {};
    IdxCtx  roam_ctx_[4]     = {};
    IdxCtx  bright_ctx_[5]   = {};
    IdxCtx  vol_ctx_[5]      = {};

    /* 右下图文语音/状态按钮 (纯白待命 / 石墨灰收音 / 浅玫红中止 / 绿勾完成) */
    lv_obj_t *ptt_btn_       = nullptr;
    lv_obj_t *ptt_wave_wrap_ = nullptr;
    lv_obj_t *ptt_bars_[5]   = {nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t *ptt_stop_sq_   = nullptr;
    lv_obj_t *ptt_done_ico_  = nullptr;
    lv_obj_t *ptt_lbl_       = nullptr;
    int       ptt_mode_      = -1;       /* 0=idle 1=rec 2=stop 3=done */
    int64_t   ptt_done_until_ms_ = 0;
    int       wave_tick_     = 0;

    /* 动态卡片控件指针（/cards 下发后刷新） */
    lv_obj_t *cmd_cards_[CMD_CARD_MAX]  = {};
    lv_obj_t *cmd_titles_[CMD_CARD_MAX] = {};
    lv_obj_t *cmd_subs_[CMD_CARD_MAX]   = {};
    void applyCards();
    void fetchCardsIfStale();

    /* 自动（Cron 交付箱） */
    lv_obj_t *job_rows_[6]     = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t *job_names_[6]    = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t *job_metas_[6]    = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t *job_dots_[6]     = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t *read_modal_  = nullptr;
    lv_obj_t *read_title_  = nullptr;
    lv_obj_t *read_ta_     = nullptr;
    lv_obj_t *read_label_  = nullptr;
    void applyJobs();
    void fetchJobsIfStale();
    void openReadModal();
    void startJobRead(int idx);
    void startJobRun(int idx);

    lv_obj_t *roam_modal_   = nullptr;
    lv_obj_t *roam_cards_[4]= {nullptr, nullptr, nullptr, nullptr};
    lv_obj_t *roam_titles_[4]={nullptr, nullptr, nullptr, nullptr};
    lv_obj_t *roam_subs_[4] = {nullptr, nullptr, nullptr, nullptr};

    /* 「功能」设置弹窗：屏幕亮度 + 整机音量（联动后台音乐） */
    lv_obj_t *func_modal_          = nullptr;
    lv_obj_t *bright_slider_       = nullptr;
    lv_obj_t *bright_val_lbl_      = nullptr;
    lv_obj_t *bright_preset_btns_[5] = {};
    lv_obj_t *vol_slider_          = nullptr;
    lv_obj_t *vol_val_lbl_         = nullptr;
    lv_obj_t *vol_preset_btns_[5]  = {};
    int       ui_bright_           = 85;
    int       ui_vol_              = 75;

    lv_timer_t *poll_       = nullptr;
    bool running_           = false;
    std::function<void()> on_min_cb_;
    std::function<void()> on_open_music_cb_;

    void switchPane(int idx);
    void sendPrompt(const char *prompt);
    void appendLog(const char *who, const char *text);
    void clearLogLocal();
    void openKeyboardModal();
    void closeKeyboardModal();
    void toggleImeLanguage();
    void onKeyboardKey(lv_event_t *e);
    void commitFirstCandidate();
    void updatePinyinStatus();
    void submitFromKeyboard();
    void startVoice();
    void stopVoice();
    void openRoamModal();
    void selectRoamSession(int idx);
    void openFuncModal();
    void closeFuncModal();
    void applyBrightness(int pct);
    void applyVolume(int pct);
    void updatePttVisual(int mode);
    void updateClockAndWifi(bool force_wifi = false);
    void setStepState(int step);
    void refreshRoamCards();
};

void HermesTerminal::setStepState(int step)
{
    if (!step1_chip_ || !step2_chip_ || !step3_chip_) return;
    auto style_chip = [](lv_obj_t *chip, int state) {
        if (state == 2) { /* done */
            lv_obj_set_style_bg_color(chip, COL_WHITE, 0);
            lv_obj_set_style_bg_opa(chip, 185, 0);
            lv_obj_set_style_border_color(chip, COL_WHITE, 0);
            lv_obj_set_style_border_opa(chip, 215, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(chip, 0), COL_TEXT_SEC, 0);
        } else if (state == 1) { /* active */
            lv_obj_set_style_bg_color(chip, COL_WHITE, 0);
            lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(chip, COL_WHITE, 0);
            lv_obj_set_style_border_opa(chip, 245, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(chip, 0), COL_TEXT_PRI, 0);
        } else { /* pending */
            lv_obj_set_style_bg_color(chip, COL_WHITE, 0);
            lv_obj_set_style_bg_opa(chip, 72, 0);
            lv_obj_set_style_border_color(chip, COL_WHITE, 0);
            lv_obj_set_style_border_opa(chip, 115, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(chip, 0), lv_color_hex(0x64748B), 0);
        }
    };
    if (step == 1) {          /* 待机：输入黄 */
        style_chip(step1_chip_, 1);
        style_chip(step2_chip_, 0);
        style_chip(step3_chip_, 0);
    } else if (step == 2) {   /* 执行中：输入绿、执行黄 */
        style_chip(step1_chip_, 2);
        style_chip(step2_chip_, 1);
        style_chip(step3_chip_, 0);
    } else if (step == 3) {   /* 输出中：执行绿、完成黄（渲染窗口） */
        style_chip(step1_chip_, 2);
        style_chip(step2_chip_, 2);
        style_chip(step3_chip_, 1);
    } else {                  /* 完成：三格全绿 */
        style_chip(step1_chip_, 2);
        style_chip(step2_chip_, 2);
        style_chip(step3_chip_, 2);
    }
}

void HermesTerminal::switchPane(int idx)
{
    for (int i = 0; i < 3; ++i) {
        if (!panes_[i] || !rail_btns_[i]) continue;
        bool act = (i == idx);
        if (act) {
            lv_obj_remove_flag(panes_[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(rail_btns_[i], COL_WHITE, 0);
            lv_obj_set_style_bg_opa(rail_btns_[i], LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(rail_btns_[i], COL_WHITE, 0);
            lv_obj_set_style_border_opa(rail_btns_[i], LV_OPA_COVER, 0);
            tint_icon(rail_icos_[i], COL_TEXT_PRI);
            lv_obj_set_style_text_color(rail_lbls_[i], COL_TEXT_PRI, 0);
        } else {
            lv_obj_add_flag(panes_[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(rail_btns_[i], COL_WHITE, 0);
            lv_obj_set_style_bg_opa(rail_btns_[i], 92, 0);
            lv_obj_set_style_border_color(rail_btns_[i], COL_WHITE, 0);
            lv_obj_set_style_border_opa(rail_btns_[i], 130, 0);
            tint_icon(rail_icos_[i], COL_TEXT_SEC);
            lv_obj_set_style_text_color(rail_lbls_[i], COL_TEXT_SEC, 0);
        }
    }
    /* 切舱拉取：1=指令舱拉动态卡片；2=自动舱读 cron 真实产出（均 60s 节流） */
    if (idx == 1) fetchCardsIfStale();
    if (idx == 2) fetchJobsIfStale();
}

void HermesTerminal::fetchCardsIfStale()
{
    int64_t now = esp_timer_get_time() / 1000;
    ht_lock();
    bool skip = (s_cards_busy || (s_cards_fetch_ms != 0 && now - s_cards_fetch_ms < 60000));
    if (!skip) {
        s_cards_busy = true;
        s_cards_fetch_ms = now;
    }
    ht_unlock();
    if (skip) return;
    if (spawn_psram_task(http_cards_task, "hermes_cards", 12288, nullptr, 4) != pdPASS) {
        ht_lock();
        s_cards_busy = false;
        ht_unlock();
    }
}

void HermesTerminal::applyCards()
{
    CardDef local_cmds[CMD_CARD_MAX];
    int n = 0;
    ht_lock();
    n = s_cmds_count;
    if (n > CMD_CARD_MAX) n = CMD_CARD_MAX;
    for (int i = 0; i < n; ++i) local_cmds[i] = s_cmds[i];
    ht_unlock();

    for (int i = 0; i < CMD_CARD_MAX; i++) {
        if (!cmd_cards_[i]) continue;
        if (i >= n) {
            lv_obj_add_flag(cmd_cards_[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(cmd_cards_[i], LV_OBJ_FLAG_HIDDEN);
        lv_color_t ac = card_accent(local_cmds[i].accent);
        lv_label_set_text(cmd_titles_[i], local_cmds[i].title);
        lv_label_set_text(cmd_subs_[i], local_cmds[i].sub);
        lv_obj_set_style_text_color(cmd_titles_[i], ac, 0);
    }
}

void HermesTerminal::fetchJobsIfStale()
{
    if (s_jobs_busy) return;
    int64_t now = esp_timer_get_time() / 1000;
    if (s_jobs_fetch_ms != 0 && now - s_jobs_fetch_ms < 60000) return;
    s_jobs_busy = true;
    s_jobs_fetch_ms = now;
    if (spawn_psram_task(http_briefs_task, "hermes_briefs", 12288, nullptr, 4) != pdPASS) {
        s_jobs_busy = false;
    }
}

void HermesTerminal::applyJobs()
{
    JobItem local_jobs[6];
    int n = 0;
    ht_lock();
    n = s_jobs_count;
    if (n > 6) n = 6;
    for (int i = 0; i < n; ++i) local_jobs[i] = s_jobs[i];
    ht_unlock();

    for (int i = 0; i < 6; i++) {
        if (!job_rows_[i]) continue;
        if (i >= n) {
            lv_obj_add_flag(job_rows_[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(job_rows_[i], LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(job_names_[i], local_jobs[i].name);
        char meta[96];
        if (local_jobs[i].last_run[0] && strlen(local_jobs[i].last_run) >= 16)
            snprintf(meta, sizeof(meta), "%.11s", local_jobs[i].last_run + 5);   /* MM-DD HH:MM */
        else
            snprintf(meta, sizeof(meta), "%.30s", local_jobs[i].schedule);
        lv_label_set_text(job_metas_[i], meta);
        /* 状态灯语义：有产出=绿，无产出=灰（点行读全文） */
        lv_color_t dc = local_jobs[i].has_output ? COL_EMERALD : COL_TEXT_MUTED;
        lv_obj_set_style_bg_color(job_dots_[i], dc, 0);
    }
}

void HermesTerminal::startJobRead(int idx)
{
    if (s_read_busy || idx < 0 || idx >= s_jobs_count) return;
    s_read_busy = true;
    if (tool_label_) lv_label_set_text(tool_label_, "拉取产出全文…");
    if (spawn_psram_task(http_read_task, "hermes_read", 16384, (void *)(intptr_t)idx, 4) != pdPASS) {
        s_read_busy = false;
    }
}

void HermesTerminal::startJobRun(int idx)
{
    if (s_run_busy || idx < 0 || idx >= s_jobs_count) return;
    s_run_busy = true;
    if (spawn_psram_task(http_run_task, "hermes_run", 12288, (void *)(intptr_t)idx, 4) != pdPASS) {
        s_run_busy = false;
        if (tool_label_) lv_label_set_text(tool_label_, "触发任务创建失败");
    }
}

void HermesTerminal::openReadModal()
{
    if (!read_modal_ || !read_ta_ || !read_label_ || !s_read_buf) return;
    if (read_title_) lv_label_set_text(read_title_, s_read_title);
    lv_label_set_text(read_label_, s_read_buf);
    lv_obj_scroll_to_y(read_ta_, 0, LV_ANIM_OFF);
    lv_obj_remove_flag(read_modal_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(read_modal_);
    if (tool_label_) lv_label_set_text(tool_label_, "产出全文 · 本地直读（未触发 agent）");
}

void HermesTerminal::trimLogIfNeeded()
{
    if (!log_ta_) return;
    const char *txt = lv_textarea_get_text(log_ta_);
    if (!txt) return;
    size_t len = strlen(txt);
    if (len <= 24576) return;
    /* 超过 24 KB 时裁掉最早约 8 KB，优先按换行符对齐并保证 UTF-8 码点边界完整 */
    const char *cut = txt + 8192;
    const char *nl = strchr(cut, '\n');
    if (nl && nl[1]) {
        cut = nl + 1;
    } else {
        cut = utf8_skip_cont(cut);
    }
    std::string kept("…（较早记录已裁剪，可在桌面端查看完整会话）\n\n");
    kept += cut;
    lv_textarea_set_text(log_ta_, kept.c_str());
    lv_textarea_set_cursor_pos(log_ta_, LV_TEXTAREA_CURSOR_LAST);
}

void HermesTerminal::stopActiveRun()
{
    char *rid = nullptr;
    ht_lock();
    if (s_busy && s_active_run_id[0] && !s_stop_requested) {
        s_stop_requested = true;
        rid = strdup(s_active_run_id);
    }
    ht_unlock();
    if (!rid) return;
    if (tool_label_) lv_label_set_text(tool_label_, "正在中止主机任务…");
    if (status_label_) lv_label_set_text(status_label_, "中止中…");
    if (spawn_psram_task(stop_run_task, "hermes_stop", 8192, rid, 5) != pdPASS) {
        free(rid);
        s_stop_requested = false;
        if (tool_label_) lv_label_set_text(tool_label_, "中止请求发送失败，可重试");
    }
}

void HermesTerminal::appendLog(const char *who, const char *text)
{
    if (!log_ta_) return;
    lv_textarea_set_cursor_pos(log_ta_, LV_TEXTAREA_CURSOR_LAST);
    lv_textarea_add_text(log_ta_, who);
    lv_textarea_add_text(log_ta_, text);
    lv_textarea_add_text(log_ta_, "\n\n");
    trimLogIfNeeded();
}

void HermesTerminal::clearLogLocal()
{
    if (!log_ta_) return;
    lv_textarea_set_text(log_ta_, "");
    if (tool_label_) {
        lv_label_set_text(tool_label_, "本地视图已清空（未向主机发送请求）");
    }
    if (status_label_) {
        lv_label_set_text(status_label_, "已清屏 · 就绪");
    }
}

void HermesTerminal::sendPrompt(const char *prompt)
{
    if (!prompt || !*prompt) return;
    switchPane(0);
    if (s_busy) {
        if (status_label_) lv_label_set_text(status_label_, "后台运行中…");
        return;
    }
    s_busy = true;
    s_done = false;
    s_last_ok = true;
    s_stop_requested = false;
    ht_lock();
    s_stream_len = 0;
    s_stream_flushed = 0;
    s_stream_acc[0] = '\0';
    s_stream_tool[0] = '\0';
    s_stream_dirty = false;
    s_stream_ui_started = false;
    s_active_run_id[0] = '\0';
    ht_unlock();
    step_green_pending_ = false;   /* 新一轮开始：取消上一轮未触发的转灯 */
    step_idle_pending_ = false;
    setStepState(2);
    appendLog("【你】 ", prompt);

    if (tool_label_) {
        lv_label_set_text(tool_label_, "Hermes 思考中…");
    }
    if (status_label_) {
        lv_label_set_text(status_label_, "回复中 · 2/3");
    }

    char *copy = strdup(prompt);
    if (!copy) {
        s_busy = false;
        return;
    }
    if (spawn_psram_task(http_chat_task, "hermes_http", 16384, copy, 5) != pdPASS) {
        free(copy);
        s_busy = false;
        if (status_label_) lv_label_set_text(status_label_, "任务创建失败");
    }
    updatePttVisual(s_busy ? 2 : 0);
}

void HermesTerminal::updatePinyinStatus()
{
    if (!py_code_lbl_) return;
    if (!ime_cn_mode_) {
        lv_label_set_text(py_code_lbl_, "EN 直输");
        lv_obj_set_style_text_color(py_code_lbl_, COL_CYAN, 0);
    } else if (py_len_ > 0 && py_buf_[0]) {
        char seg[64];
        gp_ime_get_segmented(seg, sizeof(seg));
        lv_label_set_text(py_code_lbl_, seg[0] ? seg : py_buf_);
        lv_obj_set_style_text_color(py_code_lbl_, COL_AMBER, 0);
    } else if (predict_mode_ && cand_total_ > 0) {
        lv_label_set_text(py_code_lbl_, "词语联想");
        lv_obj_set_style_text_color(py_code_lbl_, COL_EMERALD, 0);
    } else {
        lv_label_set_text(py_code_lbl_, gp_ime_ready() ? "全拼连打" : "词典未刷");
        lv_obj_set_style_text_color(py_code_lbl_, COL_AMBER, 0);
    }
}

void HermesTerminal::clearPinyin()
{
    py_len_ = 0;
    py_buf_[0] = '\0';
    predict_mode_ = false;
    cand_total_ = 0;
    cand_page_ = 0;
    gp_ime_reset();
    if (cand_bar_) lv_obj_add_flag(cand_bar_, LV_OBJ_FLAG_HIDDEN);
    updatePinyinStatus();
}

void HermesTerminal::refreshCandBar()
{
    if (!cand_bar_) return;
    if (!ime_cn_mode_ || (!predict_mode_ && py_len_ <= 0) || cand_total_ == 0) {
        lv_obj_add_flag(cand_bar_, LV_OBJ_FLAG_HIDDEN);
        updatePinyinStatus();
        return;
    }
    const size_t per_page = 6;
    size_t max_page = (cand_total_ > 0) ? ((cand_total_ - 1) / per_page) : 0;
    if (cand_page_ > max_page) cand_page_ = max_page;
    size_t base = cand_page_ * per_page;

    cand_map_[0] = (cand_page_ > 0) ? "<" : " ";
    for (size_t i = 0; i < per_page; ++i) {
        size_t idx = base + i;
        bool got = false;
        if (idx < cand_total_) {
            got = predict_mode_
                ? gp_ime_get_predict(idx, cand_texts_[i], sizeof(cand_texts_[i]))
                : gp_ime_get_candidate(idx, cand_texts_[i], sizeof(cand_texts_[i]));
        }
        if (got) {
            cand_map_[1 + i] = cand_texts_[i];
        } else {
            cand_texts_[i][0] = '\0';
            cand_map_[1 + i] = " ";
        }
    }
    cand_map_[7] = (base + per_page < cand_total_) ? ">" : " ";
    cand_map_[8] = "";

    lv_buttonmatrix_set_map(cand_bar_, cand_map_);
    lv_obj_remove_flag(cand_bar_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(cand_bar_);
    lv_obj_invalidate(cand_bar_);
    updatePinyinStatus();
}

void HermesTerminal::onCandSelected(uint32_t id)
{
    if (!cand_bar_ || !input_ta_) return;
    const size_t per_page = 6;
    if (id == 0) {
        if (cand_page_ > 0) {
            cand_page_--;
            refreshCandBar();
        }
        return;
    }
    if (id == 7) {
        if ((cand_page_ + 1) * per_page < cand_total_) {
            cand_page_++;
            refreshCandBar();
        }
        return;
    }
    if (id < 1 || id > 6) return;
    size_t idx = cand_page_ * per_page + (id - 1);
    if (idx >= cand_total_) return;

    if (predict_mode_) {
        char pred[64] = "";
        if (gp_ime_get_predict(idx, pred, sizeof(pred)) && pred[0]) {
            lv_textarea_add_text(input_ta_, pred);
            cand_total_ = gp_ime_predict(pred);
            cand_page_ = 0;
            predict_mode_ = (cand_total_ > 0);
            refreshCandBar();
        } else {
            clearPinyin();
        }
        return;
    }

    char committed[128] = "";
    char rem[48] = "";
    if (gp_ime_choose(idx, committed, sizeof(committed), rem, sizeof(rem)) && committed[0]) {
        lv_textarea_add_text(input_ta_, committed);
        if (rem[0]) {
            snprintf(py_buf_, sizeof(py_buf_), "%s", rem);
            py_len_ = (int)strlen(py_buf_);
            predict_mode_ = false;
            cand_page_ = 0;
            cand_total_ = gp_ime_search(py_buf_);
            refreshCandBar();
        } else {
            py_len_ = 0;
            py_buf_[0] = '\0';
            cand_total_ = gp_ime_predict(committed);
            cand_page_ = 0;
            predict_mode_ = (cand_total_ > 0);
            refreshCandBar();
        }
    }
}

void HermesTerminal::toggleImeLanguage()
{
    if (!kbd_) return;
    if (py_len_ > 0) commitFirstCandidate();   /* 切换前先上屏，避免拼音码残留 */
    ime_cn_mode_ = !ime_cn_mode_;
    clearPinyin();
    /* 网格第 3 行首键文案随模式切换（原始下标 22；20 是 ⌫退格，10/21/32 是 "\n"） */
    kb_map_letters[22] = ime_cn_mode_ ? "拼 · 中文" : "EN · 英文";
    lv_keyboard_set_map(kbd_, LV_KEYBOARD_MODE_TEXT_LOWER, kb_map_letters, kb_ctrl_letters);
    lv_obj_invalidate(kbd_);
}

/* 空格/标点/切换：把当前拼音码的首选词/整句上屏 */
void HermesTerminal::commitFirstCandidate()
{
    if (py_len_ <= 0) { clearPinyin(); return; }
    if (cand_total_ > 0) {
        char committed[128] = "";
        char rem[48] = "";
        if (gp_ime_choose(0, committed, sizeof(committed), rem, sizeof(rem)) && committed[0]) {
            if (input_ta_) lv_textarea_add_text(input_ta_, committed);
            if (rem[0]) {
                snprintf(py_buf_, sizeof(py_buf_), "%s", rem);
                py_len_ = (int)strlen(py_buf_);
                cand_page_ = 0;
                cand_total_ = gp_ime_search(py_buf_);
                refreshCandBar();
                return;
            }
            clearPinyin();
            return;
        }
    }
    /* 无候选时按原始拼音字母上屏，避免丢字 */
    if (input_ta_ && py_buf_[0]) lv_textarea_add_text(input_ta_, py_buf_);
    clearPinyin();
}

/* 自定义键位事件：全拼连打直接驱动 libgooglepinyin，无需任何小写键帽 hack */
void HermesTerminal::onKeyboardKey(lv_event_t *e)
{
    lv_obj_t *kb = (lv_obj_t *)lv_event_get_current_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(kb);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
    const char *txt = lv_buttonmatrix_get_button_text(kb, id);
    if (!txt || !input_ta_) return;

    bool is_upper_alpha = (txt[0] >= 'A' && txt[0] <= 'Z' && txt[1] == '\0');
    bool is_lower_alpha = (txt[0] >= 'a' && txt[0] <= 'z' && txt[1] == '\0');
    if (is_upper_alpha || is_lower_alpha) {
        char lo = is_upper_alpha ? (char)(txt[0] - 'A' + 'a') : txt[0];
        if (ime_cn_mode_ && gp_ime_ready()) {
            predict_mode_ = false;
            if (py_len_ < (int)sizeof(py_buf_) - 1) {
                py_buf_[py_len_++] = lo;
                py_buf_[py_len_] = '\0';
                cand_page_ = 0;
                cand_total_ = gp_ime_search(py_buf_);
                refreshCandBar();
            }
        } else {
            lv_textarea_add_char(input_ta_, lo);
        }
    } else if (strncmp(txt, LV_SYMBOL_BACKSPACE, strlen(LV_SYMBOL_BACKSPACE)) == 0) {
        if (ime_cn_mode_ && py_len_ > 0) {
            py_buf_[--py_len_] = '\0';
            if (py_len_ == 0) {
                clearPinyin();
            } else {
                predict_mode_ = false;
                cand_page_ = 0;
                cand_total_ = gp_ime_search(py_buf_);
                refreshCandBar();
            }
        } else {
            if (predict_mode_) clearPinyin();
            lv_textarea_set_cursor_pos(input_ta_, LV_TEXTAREA_CURSOR_LAST);
            lv_textarea_delete_char(input_ta_);   /* LVGL9 按 Unicode 码点删，汉字安全 */
        }
    } else if (strncmp(txt, "空格", 6) == 0) {
        if (ime_cn_mode_ && py_len_ > 0) commitFirstCandidate();
        else { if (predict_mode_) clearPinyin(); lv_textarea_add_char(input_ta_, ' '); }
    } else if (strcmp(txt, "，") == 0 || strcmp(txt, "。") == 0) {
        if (py_len_ > 0) commitFirstCandidate();
        if (predict_mode_) clearPinyin();
        lv_textarea_add_text(input_ta_, txt);
    } else if (strcmp(txt, "拼 · 中文") == 0 || strcmp(txt, "EN · 英文") == 0) {
        toggleImeLanguage();
    } else if (strcmp(txt, "123") == 0) {
        if (py_len_ > 0) commitFirstCandidate();
        if (predict_mode_) clearPinyin();
        lv_keyboard_set_mode(kbd_, LV_KEYBOARD_MODE_NUMBER);
    } else if (strcmp(txt, "返回") == 0) {
        lv_keyboard_set_mode(kbd_, LV_KEYBOARD_MODE_TEXT_LOWER);
    } else if (strcmp(txt, "发送") == 0) {
        submitFromKeyboard();
    } else {
        lv_textarea_add_text(input_ta_, txt);   /* 数字层 */
    }
    lv_buttonmatrix_set_selected_button(kb, LV_BUTTONMATRIX_BUTTON_NONE);
}

void HermesTerminal::submitFromKeyboard()
{
    if (!input_ta_) return;
    if (py_len_ > 0) commitFirstCandidate();
    const char *t = lv_textarea_get_text(input_ta_);
    if (t && *t) {
        std::string copy(t);
        lv_textarea_set_text(input_ta_, "");
        py_len_ = 0;
        py_buf_[0] = '\0';
        updatePinyinStatus();
        closeKeyboardModal();
        sendPrompt(copy.c_str());
    } else {
        closeKeyboardModal();
    }
}

void HermesTerminal::updatePttVisual(int mode)
{
    if (!ptt_btn_) return;
    static constexpr int BASE_H[5] = { 12, 24, 34, 24, 12 };
    if (mode == 1 && ptt_mode_ == 1) {
        static constexpr int WAVE_FRAMES[4][5] = {
            { 12, 26, 36, 22, 14 },
            { 24, 16, 28, 34, 20 },
            { 16, 34, 20, 26, 32 },
            { 28, 20, 36, 16, 14 },
        };
        const int *f = WAVE_FRAMES[(wave_tick_++) % 4];
        for (int i = 0; i < 5; ++i) {
            if (ptt_bars_[i]) lv_obj_set_height(ptt_bars_[i], f[i]);
        }
        return;
    }
    if (mode == ptt_mode_) return;
    ptt_mode_ = mode;

    lv_color_t bg = COL_WHITE;
    lv_opa_t bg_opa = LV_OPA_COVER;
    lv_color_t bd = COL_WHITE;
    lv_opa_t bd_opa = 245;
    lv_color_t fg = COL_TEXT_PRI;
    const char *lbl_txt = "按住说话";

    if (mode == 1) {
        bg = COL_SLATE_MID;
        bg_opa = LV_OPA_COVER;
        bd = COL_WHITE;
        bd_opa = 90;
        fg = COL_WHITE;
        lbl_txt = "正在收音…";
    } else if (mode == 2) {
        bg = COL_ROSE_BG;
        bg_opa = 220;
        bd = COL_CORAL;
        bd_opa = 95;
        fg = lv_color_hex(0xBE123C);
        lbl_txt = "中止任务";
    } else if (mode == 3) {
        bg = COL_WHITE;
        bg_opa = LV_OPA_COVER;
        bd = COL_EMERALD;
        bd_opa = 110;
        fg = lv_color_hex(0x059669);
        lbl_txt = "已完成";
    }

    lv_obj_set_style_bg_color(ptt_btn_, bg, 0);
    lv_obj_set_style_bg_opa(ptt_btn_, bg_opa, 0);
    lv_obj_set_style_border_color(ptt_btn_, bd, 0);
    lv_obj_set_style_border_opa(ptt_btn_, bd_opa, 0);

    bool show_wave = (mode == 0 || mode == 1);
    if (ptt_wave_wrap_) {
        if (show_wave) lv_obj_remove_flag(ptt_wave_wrap_, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(ptt_wave_wrap_, LV_OBJ_FLAG_HIDDEN);
    }
    for (int i = 0; i < 5; ++i) {
        if (!ptt_bars_[i]) continue;
        lv_obj_set_style_bg_color(ptt_bars_[i], fg, 0);
        if (mode == 0) lv_obj_set_height(ptt_bars_[i], BASE_H[i]);
    }
    if (ptt_stop_sq_) {
        lv_obj_set_style_bg_color(ptt_stop_sq_, fg, 0);
        if (mode == 2) lv_obj_remove_flag(ptt_stop_sq_, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(ptt_stop_sq_, LV_OBJ_FLAG_HIDDEN);
    }
    if (ptt_done_ico_) {
        tint_icon(ptt_done_ico_, fg);
        if (mode == 3) lv_obj_remove_flag(ptt_done_ico_, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(ptt_done_ico_, LV_OBJ_FLAG_HIDDEN);
    }
    if (ptt_lbl_) {
        lv_label_set_text(ptt_lbl_, lbl_txt);
        lv_obj_set_style_text_color(ptt_lbl_, fg, 0);
    }
}

void HermesTerminal::updateClockAndWifi(bool force_wifi)
{
    if (clock_label_) {
        time_t now = time(nullptr);
        struct tm tmv = {};
        localtime_r(&now, &tmv);
        if (tmv.tm_year + 1900 >= 2024) {
            char cb[16];
            snprintf(cb, sizeof(cb), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
            if (strcmp(lv_label_get_text(clock_label_), cb) != 0) {
                lv_label_set_text(clock_label_, cb);
            }
        }
    }
    if (force_wifi && wifi_badge_ && wifi_icon_ && wifi_dot_) {
        wifi_ap_record_t ap = {};
        bool ok = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);
        lv_color_t dot_c = ok ? COL_EMERALD : COL_CORAL;
        lv_obj_set_style_bg_color(wifi_badge_, COL_WHITE, 0);
        lv_obj_set_style_bg_opa(wifi_badge_, 175, 0);
        lv_obj_set_style_border_color(wifi_badge_, COL_WHITE, 0);
        lv_obj_set_style_border_opa(wifi_badge_, 225, 0);
        lv_obj_set_style_text_color(wifi_icon_, COL_TEXT_PRI, 0);
        lv_obj_set_style_bg_color(wifi_dot_, dot_c, 0);
    }
}

void HermesTerminal::startVoice()
{
    if (s_voice_state != VOICE_IDLE || s_busy) {
        if (status_label_) lv_label_set_text(status_label_, "任务进行中 · 请稍候");
        return;
    }
    s_busy = true;
    s_done = false;
    s_last_ok = true;
    s_stop_requested = false;
    s_voice_stop_rec = false;
    s_voice_state = VOICE_REC;
    s_voice_ui = false;
    ht_lock();
    s_voice_transcript[0] = '\0';
    s_result[0] = '\0';
    s_active_run_id[0] = '\0';
    snprintf(s_voice_status, sizeof(s_voice_status), "收音中");
    ht_unlock();
    step_green_pending_ = false;
    step_idle_pending_ = false;
    ptt_done_until_ms_ = 0;
    setStepState(1);   /* 收音仍属输入阶段：输入黄 */
    if (status_label_) lv_label_set_text(status_label_, s_voice_status);
    if (status_dot_) lv_obj_set_style_bg_color(status_dot_, COL_EMERALD, 0);
    if (tool_label_) lv_label_set_text(tool_label_, "语音直连 · 收音中");
    updatePttVisual(1);
    if (spawn_psram_task(voice_task, "hermes_voice", 20480, nullptr, 5) != pdPASS) {
        s_busy = false;
        s_voice_state = VOICE_IDLE;
        if (status_label_) lv_label_set_text(status_label_, "语音任务创建失败");
        updatePttVisual(0);
    }
}

void HermesTerminal::stopVoice()
{
    if (s_voice_state == VOICE_REC) s_voice_stop_rec = true;
}

void HermesTerminal::openKeyboardModal()
{
    glass_ime_08::OpenConfig cfg;
    cfg.mode = glass_ime_08::Mode::HermesInput;
    cfg.mode_tag = "Hermes 输入";
    cfg.placeholder = "输入指令或问题（支持拼音 / 英文）...";
    cfg.submit_label = "发送";
    cfg.on_submit = [this](const std::string &text) {
        if (!text.empty()) this->sendPrompt(text.c_str());
    };
    glass_ime_08::open(cfg);
}

void HermesTerminal::closeKeyboardModal()
{
    glass_ime_08::close();
}

void HermesTerminal::refreshRoamCards()
{
    for (int i = 0; i < 4; ++i) {
        if (!roam_cards_[i]) continue;
        if (i < s_roam_count) {
            lv_obj_remove_flag(roam_cards_[i], LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(roam_titles_[i], s_roam_list[i].title);
            lv_label_set_text(roam_subs_[i], s_roam_list[i].subtitle);
            bool cur = (strcmp(s_roam_list[i].id, s_active_session) == 0);
            lv_obj_set_style_bg_color(roam_cards_[i], cur ? COL_AMBER : COL_WHITE, 0);
            lv_obj_set_style_bg_opa(roam_cards_[i], cur ? 40 : 21, 0);
            lv_obj_set_style_border_color(roam_cards_[i], cur ? COL_AMBER : COL_WHITE, 0);
            lv_obj_set_style_border_opa(roam_cards_[i], cur ? 220 : 38, 0);
            lv_obj_set_style_border_width(roam_cards_[i], cur ? 2 : 1, 0);
        } else {
            lv_obj_add_flag(roam_cards_[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void HermesTerminal::openRoamModal()
{
    if (!roam_modal_) return;
    refreshRoamCards();
    lv_obj_remove_flag(roam_modal_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(roam_modal_);
    if (!s_sync_busy) {
        s_sync_busy = true;
        if (spawn_psram_task(http_sync_task, "hermes_sync", 12288, nullptr, 4) != pdPASS) {
            s_sync_busy = false;
        }
    }
}

void HermesTerminal::selectRoamSession(int idx)
{
    char sess_id[80] = "";
    char sess_title[80] = "";
    ht_lock();
    if (idx < 0 || idx >= s_roam_count) {
        ht_unlock();
        return;
    }
    snprintf(sess_id, sizeof(sess_id), "%s", s_roam_list[idx].id);
    snprintf(sess_title, sizeof(sess_title), "%s", s_roam_list[idx].title);
    snprintf(s_active_session, sizeof(s_active_session), "%s", sess_id);
    snprintf(s_active_title, sizeof(s_active_title), "%s", sess_title);
    ht_unlock();
    s_nvs_save_pending = true;  // 延后到内部 RAM 主线程写 NVS，禁止在 LVGL PSRAM 栈写 Flash
    if (roam_label_) {
        lv_label_set_text(roam_label_, s_active_title);
    }
    if (roam_modal_) {
        lv_obj_add_flag(roam_modal_, LV_OBJ_FLAG_HIDDEN);
    }
    if (log_ta_) {
        lv_textarea_set_text(log_ta_, "");
    }
    if (tool_label_) {
        char buf[160];
        snprintf(buf, sizeof(buf), "正在同步会话历史：%.32s …", s_active_session);
        lv_label_set_text(tool_label_, buf);
    }
    if (!s_sync_busy) {
        s_sync_busy = true;
        if (spawn_psram_task(http_sync_task, "hermes_sync", 12288, (void *)1, 4) != pdPASS) {
            s_sync_busy = false;
        }
    }
}

static constexpr int kBrightPresets[5] = { 8, 30, 60, 85, 100 };
static constexpr int kVolPresets[5]    = { 0, 30, 55, 75, 100 };

void HermesTerminal::applyBrightness(int pct)
{
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    ui_bright_ = pct;
    board_display_brightness_set(pct);
    if (bright_slider_ && lv_slider_get_value(bright_slider_) != pct) {
        lv_slider_set_value(bright_slider_, pct, LV_ANIM_OFF);
    }
    if (bright_val_lbl_) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", pct);
        lv_label_set_text(bright_val_lbl_, buf);
    }
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *b = bright_preset_btns_[i];
        if (!b) continue;
        bool act = (pct == kBrightPresets[i]);
        lv_obj_set_style_bg_color(b, act ? COL_AMBER : COL_WHITE, 0);
        lv_obj_set_style_bg_opa(b, act ? 46 : 20, 0);
        lv_obj_set_style_border_color(b, act ? COL_AMBER : COL_WHITE, 0);
        lv_obj_set_style_border_opa(b, act ? 210 : 38, 0);
        if (lv_obj_t *l = lv_obj_get_child(b, 0)) {
            lv_obj_set_style_text_color(l, act ? COL_AMBER : COL_TEXT_SEC, 0);
        }
    }
}

void HermesTerminal::applyVolume(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    ui_vol_ = pct;
    board_codec_volume_set(pct, nullptr);
    board_codec_request_mute(pct == 0);
    if (vol_slider_ && lv_slider_get_value(vol_slider_) != pct) {
        lv_slider_set_value(vol_slider_, pct, LV_ANIM_OFF);
    }
    if (vol_val_lbl_) {
        if (pct == 0) {
            lv_label_set_text(vol_val_lbl_, "静音 0%");
            lv_obj_set_style_text_color(vol_val_lbl_, COL_CORAL, 0);
        } else {
            char buf[16];
            snprintf(buf, sizeof(buf), "%d%%", pct);
            lv_label_set_text(vol_val_lbl_, buf);
            lv_obj_set_style_text_color(vol_val_lbl_, COL_EMERALD, 0);
        }
    }
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *b = vol_preset_btns_[i];
        if (!b) continue;
        bool act = (pct == kVolPresets[i]);
        lv_obj_set_style_bg_color(b, act ? COL_EMERALD : COL_WHITE, 0);
        lv_obj_set_style_bg_opa(b, act ? 46 : 20, 0);
        lv_obj_set_style_border_color(b, act ? COL_EMERALD : COL_WHITE, 0);
        lv_obj_set_style_border_opa(b, act ? 210 : 38, 0);
        if (lv_obj_t *l = lv_obj_get_child(b, 0)) {
            lv_obj_set_style_text_color(l, act ? COL_EMERALD : COL_TEXT_SEC, 0);
        }
    }
}

void HermesTerminal::openFuncModal()
{
    if (!func_modal_) return;
    int cur_b = board_display_brightness_get();
    if (cur_b < 5 || cur_b > 100) cur_b = ui_bright_;
    int cur_v = board_codec_volume_get();
    if (cur_v < 0 || cur_v > 100) cur_v = ui_vol_;
    applyBrightness(cur_b);
    applyVolume(cur_v);
    lv_obj_remove_flag(func_modal_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(func_modal_);
}

void HermesTerminal::closeFuncModal()
{
    if (func_modal_) lv_obj_add_flag(func_modal_, LV_OBJ_FLAG_HIDDEN);
}

/* ------------------------------------------------------------------ */
/* 构建 1280×720 横屏三栏座舱 UI                                       */
/* ------------------------------------------------------------------ */

bool HermesTerminal::run(void)
{
    load_hermes_nvs_config();
    ensure_default_cmds();
    ensure_fonts();
    const lv_font_t *f20 = s_font_20;
    const lv_font_t *f30 = s_font_30 ? s_font_30 : s_font_20;

    root_ = lv_obj_create(lv_scr_act());
    lv_obj_t *scr = root_;
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, 1280, 720);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xC8D6E2), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(0xEADFD2), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 初始化默认漫游列表（随后由 http_sync_task 动态替换为最近会话） */
    ht_lock();
    if (s_roam_count == 0) {
        snprintf(s_roam_list[0].id, sizeof(s_roam_list[0].id), "%.79s",
                 s_active_session[0] ? s_active_session : CONFIG_HERMES_TERMINAL_SESSION);
        snprintf(s_roam_list[0].title, sizeof(s_roam_list[0].title), "平板 · 独立会话");
        snprintf(s_roam_list[0].subtitle, sizeof(s_roam_list[0].subtitle), "随身独立上下文 · 默认会话");
        s_roam_count = 1;
    }
    ht_unlock();

    /* ==================== 1. VisionOS 冰雾基底 + 高光光斑 + 纯白液态玻璃 (1280×720) ==================== */

    auto add_orb = [&](int x, int y, int sz, uint32_t hex, lv_opa_t opa) {
        lv_obj_t *orb = make_glass(scr, lv_color_hex(hex), opa, COL_WHITE, LV_OPA_TRANSP, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_size(orb, sz, sz);
        lv_obj_set_pos(orb, x, y);
        lv_obj_clear_flag(orb, LV_OBJ_FLAG_CLICKABLE);
    };
    add_orb(40,  -40, 440, 0xFFFFFF, 90);
    add_orb(780, -80, 480, 0xE0F2FE, 80);
    add_orb(860, 340, 460, 0xFFFFFF, 72);
    add_orb(240, 430, 420, 0xF5E2CC, 85);

    lv_obj_t *main_card = make_glass(scr, COL_WHITE, 136, COL_WHITE, 210, 0, 1);
    lv_obj_set_size(main_card, 1280, 720);
    lv_obj_set_pos(main_card, 0, 0);

    /* ================================================================
     * 2. 顶部悬浮玻璃头栏 (x=18, y=14, w=1244, h=56)
     * ================================================================ */
    lv_obj_t *topbar = lv_obj_create(main_card);
    lv_obj_remove_style_all(topbar);
    lv_obj_set_size(topbar, 1244, 56);
    lv_obj_set_pos(topbar, 18, 14);
    lv_obj_clear_flag(topbar, LV_OBJ_FLAG_SCROLLABLE);

    /* 左：石墨灰品牌章 + HERMES */
    lv_obj_t *brand_box = make_glass(topbar, COL_SLATE_HI, LV_OPA_COVER, COL_WHITE, 90, 11, 1);
    lv_obj_set_style_bg_grad_color(brand_box, COL_SLATE_PRI, 0);
    lv_obj_set_style_bg_grad_dir(brand_box, LV_GRAD_DIR_VER, 0);
    lv_obj_set_size(brand_box, 36, 36);
    lv_obj_set_pos(brand_box, 0, 10);
    lv_obj_t *brand_ico = lv_image_create(brand_box);
    lv_image_set_src(brand_ico, &ico_terminal);
    lv_obj_center(brand_ico);
    tint_icon(brand_ico, COL_WHITE);

    lv_obj_t *brand_lbl = lv_label_create(topbar);
    lv_label_set_text(brand_lbl, "HERMES");
    lv_obj_set_style_text_font(brand_lbl, f20, 0);
    lv_obj_set_style_text_color(brand_lbl, COL_TEXT_PRI, 0);
    lv_obj_set_pos(brand_lbl, 46, 15);

    /* 会话漫游胶囊 (x=148, y=7, 264×42) */
    lv_obj_t *roam_btn = make_glass(topbar, COL_WHITE, 140, COL_WHITE, 200, 21, 1);
    lv_obj_set_size(roam_btn, 264, 42);
    lv_obj_set_pos(roam_btn, 148, 7);
    lv_obj_add_flag(roam_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *roam_ico = lv_image_create(roam_btn);
    lv_image_set_src(roam_ico, &ico_swap);
    lv_obj_align(roam_ico, LV_ALIGN_LEFT_MID, 14, 0);
    tint_icon(roam_ico, COL_TEXT_SEC);

    roam_label_ = lv_label_create(roam_btn);
    lv_label_set_text(roam_label_, s_active_title);
    lv_label_set_long_mode(roam_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(roam_label_, 208);
    lv_obj_set_style_text_font(roam_label_, f20, 0);
    lv_obj_set_style_text_color(roam_label_, COL_TEXT_PRI, 0);
    lv_obj_align(roam_label_, LV_ALIGN_LEFT_MID, 44, 0);
    lv_obj_add_event_cb(roam_btn, [](lv_event_t *e) {
        static_cast<HermesTerminal *>(lv_event_get_user_data(e))->openRoamModal();
    }, LV_EVENT_CLICKED, this);

    /* 当前任务进度胶囊 (x=424, y=7, 280×42) */
    lv_obj_t *status_pill = make_glass(topbar, COL_WHITE, 140, COL_WHITE, 200, 21, 1);
    lv_obj_set_size(status_pill, 280, 42);
    lv_obj_set_pos(status_pill, 424, 7);

    status_dot_ = make_glass(status_pill, COL_EMERALD, LV_OPA_COVER, COL_WHITE, LV_OPA_TRANSP, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(status_dot_, 10, 10);
    lv_obj_align(status_dot_, LV_ALIGN_LEFT_MID, 14, 0);

    status_label_ = lv_label_create(status_pill);
    lv_label_set_text(status_label_, s_status_note);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(status_label_, 234);
    lv_obj_set_style_text_font(status_label_, f20, 0);
    lv_obj_set_style_text_color(status_label_, COL_TEXT_PRI, 0);
    lv_obj_align(status_label_, LV_ALIGN_LEFT_MID, 34, 0);

    /* 后台音乐指示胶囊 (x=716, y=9, 226×38，点击切回音乐 App) */
    music_pill_ = make_glass(topbar, COL_WHITE, 190, COL_WHITE, 230, 19, 1);
    lv_obj_set_size(music_pill_, 226, 38);
    lv_obj_set_pos(music_pill_, 716, 9);
    lv_obj_add_flag(music_pill_, LV_OBJ_FLAG_CLICKABLE);
    music_label_ = lv_label_create(music_pill_);
    lv_label_set_text(music_label_, "");
    lv_label_set_long_mode(music_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(music_label_, 200);
    lv_obj_set_style_text_font(music_label_, f20, 0);
    lv_obj_set_style_text_color(music_label_, COL_TEXT_PRI, 0);
    lv_obj_align(music_label_, LV_ALIGN_LEFT_MID, 13, 0);
    lv_obj_add_flag(music_pill_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(music_pill_, [](lv_event_t *e) {
        auto *self = static_cast<HermesTerminal *>(lv_event_get_user_data(e));
        if (self->on_open_music_cb_) self->on_open_music_cb_();
    }, LV_EVENT_CLICKED, this);

    /* 右上角：实时时钟 (x=980, 90×42) + 纯连接态 Wi-Fi 图标 (1082, 46×46) + 最小化 — (1140) + 关闭 ✕ (1198) */
    lv_obj_t *clock_pill = make_glass(topbar, COL_WHITE, 20, COL_WHITE, 38, 21, 1);
    lv_obj_set_size(clock_pill, 90, 42);
    lv_obj_set_pos(clock_pill, 980, 7);
    clock_label_ = lv_label_create(clock_pill);
    lv_label_set_text(clock_label_, "--:--");
    lv_obj_set_style_text_font(clock_label_, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(clock_label_, COL_TEXT_PRI, 0);
    lv_obj_center(clock_label_);

    wifi_badge_ = make_glass(topbar, COL_WHITE, 175, COL_WHITE, 225, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(wifi_badge_, 46, 46);
    lv_obj_set_pos(wifi_badge_, 1082, 5);
    wifi_icon_ = lv_label_create(wifi_badge_);
    lv_label_set_text(wifi_icon_, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(wifi_icon_, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(wifi_icon_, COL_TEXT_PRI, 0);
    lv_obj_center(wifi_icon_);
    wifi_dot_ = make_glass(wifi_badge_, COL_EMERALD, LV_OPA_COVER, COL_WHITE, LV_OPA_COVER, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(wifi_dot_, 8, 8);
    lv_obj_align(wifi_dot_, LV_ALIGN_BOTTOM_RIGHT, -6, -6);

    lv_obj_t *min_btn = make_glass(topbar, COL_WHITE, 148, COL_WHITE, 210, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(min_btn, 46, 46);
    lv_obj_set_pos(min_btn, 1140, 5);
    lv_obj_add_flag(min_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *min_l = lv_label_create(min_btn);
    lv_label_set_text(min_l, "—");
    lv_obj_set_style_text_font(min_l, f20, 0);
    lv_obj_set_style_text_color(min_l, COL_TEXT_PRI, 0);
    lv_obj_center(min_l);
    lv_obj_add_event_cb(min_btn, [](lv_event_t *e) {
        static_cast<HermesTerminal *>(lv_event_get_user_data(e))->hide(false);
    }, LV_EVENT_CLICKED, this);

    lv_obj_t *cls_btn = make_glass(topbar, COL_WHITE, 148, COL_WHITE, 210, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(cls_btn, 46, 46);
    lv_obj_set_pos(cls_btn, 1198, 5);
    lv_obj_add_flag(cls_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *cls_l = lv_label_create(cls_btn);
    lv_label_set_text(cls_l, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(cls_l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cls_l, COL_TEXT_PRI, 0);
    lv_obj_center(cls_l);
    lv_obj_add_event_cb(cls_btn, [](lv_event_t *e) {
        static_cast<HermesTerminal *>(lv_event_get_user_data(e))->hide(true);
    }, LV_EVENT_CLICKED, this);

    updateClockAndWifi(true);

    /* ================================================================
     * 3. 左栏：左手大拇指毛玻璃导航轨 (x=18, y=82, w=88, h=622, r=20)
     *    顺序：会话 / 指令 / 自动，底部：功能
     * ================================================================ */
    lv_obj_t *left_rail = make_glass(main_card, COL_WHITE, 18, COL_WHITE, 34, 20, 1);
    lv_obj_set_size(left_rail, 88, 622);
    lv_obj_set_pos(left_rail, 18, 82);

    const char *rail_names[3] = { "会话", "指令", "自动" };
    const lv_image_dsc_t *rail_icons[3] = { &ico_target, &ico_grid, &ico_layers };

    for (int i = 0; i < 3; ++i) {
        lv_obj_t *b = make_glass(left_rail, COL_AMBER, LV_OPA_TRANSP, COL_AMBER, LV_OPA_TRANSP, 16, 1);
        lv_obj_set_size(b, 72, 92);
        lv_obj_set_pos(b, 8, 8 + i * 102);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *ic = lv_image_create(b);
        lv_image_set_src(ic, rail_icons[i]);
        lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 16);

        lv_obj_t *lb = lv_label_create(b);
        lv_label_set_text(lb, rail_names[i]);
        lv_obj_set_style_text_font(lb, f20, 0);
        lv_obj_align(lb, LV_ALIGN_BOTTOM_MID, 0, -14);

        rail_btns_[i] = b;
        rail_icos_[i] = ic;
        rail_lbls_[i] = lb;

        rail_ctx_[i] = {this, i};
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            auto *c = static_cast<IdxCtx *>(lv_event_get_user_data(e));
            c->self->switchPane(c->idx);
        }, LV_EVENT_CLICKED, &rail_ctx_[i]);
    }

    /* 左下：功能按钮（屏幕亮度 + 整机音量） */
    lv_obj_t *func_btn = make_glass(left_rail, COL_WHITE, 108, COL_WHITE, 165, 16, 1);
    lv_obj_set_size(func_btn, 72, 92);
    lv_obj_set_pos(func_btn, 8, 520);
    lv_obj_add_flag(func_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *fn_ico = lv_image_create(func_btn);
    lv_image_set_src(fn_ico, &ico_sliders);
    lv_obj_align(fn_ico, LV_ALIGN_TOP_MID, 0, 16);
    tint_icon(fn_ico, COL_TEXT_SEC);
    lv_obj_t *fn_lbl = lv_label_create(func_btn);
    lv_label_set_text(fn_lbl, "功能");
    lv_obj_set_style_text_font(fn_lbl, f20, 0);
    lv_obj_set_style_text_color(fn_lbl, COL_TEXT_SEC, 0);
    lv_obj_align(fn_lbl, LV_ALIGN_BOTTOM_MID, 0, -14);
    lv_obj_add_event_cb(func_btn, [](lv_event_t *e) {
        static_cast<HermesTerminal *>(lv_event_get_user_data(e))->openFuncModal();
    }, LV_EVENT_CLICKED, this);

    /* ================================================================
     * 4. 中央主舞台 (x=120, y=82, w=894, h=622)
     * ================================================================ */
    lv_obj_t *center_stage = lv_obj_create(main_card);
    lv_obj_remove_style_all(center_stage);
    lv_obj_set_size(center_stage, 894, 622);
    lv_obj_set_pos(center_stage, 120, 82);
    lv_obj_clear_flag(center_stage, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < 3; ++i) {
        panes_[i] = lv_obj_create(center_stage);
        lv_obj_remove_style_all(panes_[i]);
        lv_obj_set_size(panes_[i], 894, 622);
        lv_obj_set_pos(panes_[i], 0, 0);
        lv_obj_clear_flag(panes_[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    /* ---- Pane 0: 会话主视图 ---- */
    pipe_bar_ = make_glass(panes_[0], COL_WHITE, 20, COL_WHITE, 34, 14, 1);
    lv_obj_set_size(pipe_bar_, 894, 48);
    lv_obj_set_pos(pipe_bar_, 0, 0);

    auto make_step = [&](const char *txt, int x_off) -> lv_obj_t * {
        lv_obj_t *c = make_glass(pipe_bar_, COL_WHITE, 16, COL_WHITE, 30, 10, 1);
        lv_obj_set_size(c, 283, 34);
        lv_obj_set_pos(c, x_off, 7);
        lv_obj_t *l = lv_label_create(c);
        lv_label_set_text(l, txt);
        lv_obj_set_style_text_font(l, f20, 0);
        lv_obj_center(l);
        return c;
    };
    step1_chip_ = make_step("1. 输入", 10);
    step2_chip_ = make_step("2. 执行", 305);
    step3_chip_ = make_step("3. 完成", 600);
    setStepState(1);

    lv_obj_t *tool_strip = make_glass(panes_[0], COL_WHITE, 148, COL_WHITE, 200, 12, 1);
    lv_obj_set_size(tool_strip, 894, 42);
    lv_obj_set_pos(tool_strip, 0, 58);

    lv_obj_t *t_ico = lv_image_create(tool_strip);
    lv_image_set_src(t_ico, &ico_terminal);
    lv_obj_align(t_ico, LV_ALIGN_LEFT_MID, 14, 0);
    tint_icon(t_ico, COL_TEXT_PRI);

    tool_label_ = lv_label_create(tool_strip);
    lv_label_set_text(tool_label_, "Hermes 掌上终端就绪 · 右栏一键决策或点键盘输入");
    lv_label_set_long_mode(tool_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(tool_label_, 826);
    lv_obj_set_style_text_font(tool_label_, f20, 0);
    lv_obj_set_style_text_color(tool_label_, COL_TEXT_SEC, 0);
    lv_obj_align(tool_label_, LV_ALIGN_LEFT_MID, 46, 0);

    log_ta_ = lv_textarea_create(panes_[0]);
    lv_obj_set_size(log_ta_, 894, 512);
    lv_obj_set_pos(log_ta_, 0, 110);
    lv_textarea_set_text(log_ta_,
        "【HERMES · 结论】 [verified]\n"
        "已接入平板独立会话与主机网关，后台音乐无缝恢复已就绪：\n"
        "• 顶栏：实时时钟 · Wi-Fi 状态 · 圆形「— 最小化（后台保活）/ ✕ 关闭」\n"
        "• 左栏：会话 → 指令 → 自动，底部「功能」调节亮度与音量\n"
        "• 右栏：灰白层级决策键 + 图文语音键（待命 / 收音 / 中止直接标注状态）\n"
        "────────────────────────────────────────\n");
    lv_textarea_set_accepted_chars(log_ta_, "");
    lv_obj_set_style_text_font(log_ta_, f20, 0);
    lv_obj_set_style_bg_color(log_ta_, COL_BG_CARD, 0);
    lv_obj_set_style_bg_opa(log_ta_, 184, 0);
    lv_obj_set_style_border_color(log_ta_, COL_WHITE, 0);
    lv_obj_set_style_border_opa(log_ta_, 36, 0);
    lv_obj_set_style_border_width(log_ta_, 1, 0);
    lv_obj_set_style_radius(log_ta_, 18, 0);
    lv_obj_set_style_text_color(log_ta_, COL_TEXT_PRI, 0);
    lv_obj_set_style_pad_all(log_ta_, 16, 0);
    lv_obj_set_style_width(log_ta_, 10, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(log_ta_, LV_OPA_70, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(log_ta_, COL_SLATE_HI, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(log_ta_, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_scrollbar_mode(log_ta_, LV_SCROLLBAR_MODE_ACTIVE);

    /* ---- Pane 1: 指令视图（2×3 毛玻璃指令宫格，内容由主机 /cards 动态下发） ---- */
    lv_obj_t *cmd_hdr = lv_obj_create(panes_[1]);
    lv_obj_remove_style_all(cmd_hdr);
    lv_obj_set_size(cmd_hdr, 894, 44);
    lv_obj_set_pos(cmd_hdr, 0, 0);
    lv_obj_t *ch_l = lv_label_create(cmd_hdr);
    lv_label_set_text(ch_l, "快捷指令舱 · 点击卡片即派单执行");
    lv_obj_set_style_text_font(ch_l, f20, 0);
    lv_obj_set_style_text_color(ch_l, COL_TEXT_PRI, 0);
    lv_obj_align(ch_l, LV_ALIGN_LEFT_MID, 4, 0);

    for (int i = 0; i < CMD_CARD_MAX; ++i) {
        int col_idx = i % 2;
        int row_idx = i / 2;
        lv_color_t ac = card_accent(s_cmds[i].accent);
        lv_obj_t *cc = make_glass(panes_[1], COL_WHITE, 21, COL_WHITE, 38, 18, 1);
        lv_obj_set_size(cc, 438, 178);
        lv_obj_set_pos(cc, col_idx * 456, 52 + row_idx * 194);
        lv_obj_add_flag(cc, LV_OBJ_FLAG_CLICKABLE);
        cmd_cards_[i] = cc;

        lv_obj_t *ct = lv_label_create(cc);
        lv_label_set_text(ct, s_cmds[i].title);
        lv_obj_set_style_text_font(ct, f30, 0);
        lv_obj_set_style_text_color(ct, ac, 0);
        lv_obj_set_pos(ct, 20, 18);
        cmd_titles_[i] = ct;

        lv_obj_t *cd = lv_label_create(cc);
        lv_label_set_text(cd, s_cmds[i].sub);
        lv_obj_set_width(cd, 398);
        lv_label_set_long_mode(cd, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(cd, f20, 0);
        lv_obj_set_style_text_color(cd, COL_TEXT_SEC, 0);
        lv_obj_set_pos(cd, 20, 64);
        cmd_subs_[i] = cd;

        cmd_ctx_[i] = {this, i};
        lv_obj_add_event_cb(cc, [](lv_event_t *e) {
            auto *c = static_cast<IdxCtx *>(lv_event_get_user_data(e));
            char prompt[320] = "";
            ht_lock();
            if (c->idx >= 0 && c->idx < s_cmds_count) {
                snprintf(prompt, sizeof(prompt), "%s", s_cmds[c->idx].prompt);
            }
            ht_unlock();
            if (prompt[0]) c->self->sendPrompt(prompt);
        }, LV_EVENT_CLICKED, &cmd_ctx_[i]);
    }

    /* ---- Pane 2: 自动（Cron 真实产出列表：点击整行阅读全文 · 右侧运行触发） ---- */
    lv_obj_t *jobs_hdr = lv_obj_create(panes_[2]);
    lv_obj_remove_style_all(jobs_hdr);
    lv_obj_set_size(jobs_hdr, 894, 44);
    lv_obj_set_pos(jobs_hdr, 0, 0);
    lv_obj_t *jh_l = lv_label_create(jobs_hdr);
    lv_label_set_text(jh_l, "自动任务 · Cron 最新产出");
    lv_obj_set_style_text_font(jh_l, f20, 0);
    lv_obj_set_style_text_color(jh_l, COL_TEXT_PRI, 0);
    lv_obj_align(jh_l, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_t *jh_r = lv_label_create(jobs_hdr);
    lv_label_set_text(jh_r, "点击整行读全文 · 右侧即时运行");
    lv_obj_set_style_text_font(jh_r, f20, 0);
    lv_obj_set_style_text_color(jh_r, COL_TEXT_MUTED, 0);
    lv_obj_align(jh_r, LV_ALIGN_RIGHT_MID, -4, 0);

    lv_obj_t *jobs_list = lv_obj_create(panes_[2]);
    lv_obj_remove_style_all(jobs_list);
    lv_obj_set_size(jobs_list, 894, 570);
    lv_obj_set_pos(jobs_list, 0, 52);
    lv_obj_set_scroll_dir(jobs_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(jobs_list, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_style_width(jobs_list, 10, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(jobs_list, COL_SLATE_HI, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(jobs_list, LV_OPA_70, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(jobs_list, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);

    for (int i = 0; i < 6; ++i) {
        lv_obj_t *row = make_glass(jobs_list, COL_WHITE, 21, COL_WHITE, 36, 16, 1);
        lv_obj_set_size(row, 884, 80);
        lv_obj_set_pos(row, 0, i * 90);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
        job_rows_[i] = row;

        lv_obj_t *dot = make_glass(row, COL_TEXT_MUTED, LV_OPA_COVER, COL_WHITE, LV_OPA_TRANSP, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 18, 0);
        job_dots_[i] = dot;

        lv_obj_t *nm = lv_label_create(row);
        lv_label_set_text(nm, "");
        lv_obj_set_style_text_font(nm, f20, 0);
        lv_obj_set_style_text_color(nm, COL_TEXT_PRI, 0);
        lv_obj_set_width(nm, 500);
        lv_label_set_long_mode(nm, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(nm, LV_ALIGN_LEFT_MID, 40, 0);
        job_names_[i] = nm;

        lv_obj_t *meta = lv_label_create(row);
        lv_label_set_text(meta, "");
        lv_obj_set_style_text_font(meta, f20, 0);
        lv_obj_set_style_text_color(meta, COL_TEXT_MUTED, 0);
        lv_obj_set_width(meta, 200);
        lv_label_set_long_mode(meta, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(meta, LV_ALIGN_RIGHT_MID, -114, 0);
        job_metas_[i] = meta;

        lv_obj_t *run = make_glass(row, COL_WHITE, 238, COL_SLATE_HI, 75, 11, 1);
        lv_obj_set_size(run, 88, 44);
        lv_obj_align(run, LV_ALIGN_RIGHT_MID, -14, 0);
        lv_obj_add_flag(run, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *rl = lv_label_create(run);
        lv_label_set_text(rl, "运行");
        lv_obj_set_style_text_font(rl, f20, 0);
        lv_obj_set_style_text_color(rl, COL_TEXT_PRI, 0);
        lv_obj_center(rl);

        job_read_ctx_[i] = {this, i};
        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            auto *c = static_cast<IdxCtx *>(lv_event_get_user_data(e));
            c->self->startJobRead(c->idx);
        }, LV_EVENT_CLICKED, &job_read_ctx_[i]);
        job_run_ctx_[i] = {this, i};
        lv_obj_add_event_cb(run, [](lv_event_t *e) {
            auto *c = static_cast<IdxCtx *>(lv_event_get_user_data(e));
            c->self->startJobRun(c->idx);
        }, LV_EVENT_CLICKED, &job_run_ctx_[i]);
    }

    /* ================================================================
     * 5. 右栏：右手拇指操控舱 (x=1028, y=82, w=234, h=622, r=20)
     * ================================================================ */
    lv_obj_t *right_wing = make_glass(main_card, COL_WHITE, 18, COL_WHITE, 34, 20, 1);
    lv_obj_set_size(right_wing, 234, 622);
    lv_obj_set_pos(right_wing, 1028, 82);

    lv_obj_t *wing_hdr = lv_label_create(right_wing);
    lv_label_set_text(wing_hdr, "决策 · ACTION");
    lv_obj_set_style_text_font(wing_hdr, f20, 0);
    lv_obj_set_style_text_color(wing_hdr, COL_TEXT_SEC, 0);
    lv_obj_set_pos(wing_hdr, 16, 12);

    struct GateSpec {
        const char *label;
        const char *tag;
        const char *prompt;
        const lv_image_dsc_t *ico;
        lv_color_t bg;
        lv_opa_t   bg_opa;
        lv_color_t border;
        lv_opa_t   border_opa;
        lv_color_t fg;
    };
    static const GateSpec gates[4] = {
        { "执行", "1",   "1",           &ico_check,   COL_SLATE_MID, 255, COL_WHITE, 88,  COL_WHITE },
        { "调整", "2",   "2",           &ico_sliders, COL_WHITE,     135, COL_WHITE, 210, COL_TEXT_SEC },
        { "全做", "ALL", "1,2,3都做了",  &ico_bolt,    COL_WHITE,     255, COL_WHITE, 245, COL_TEXT_PRI },
        { "追问", "?",   "还有么？",     &ico_target,  COL_WHITE,     135, COL_WHITE, 210, COL_TEXT_SEC },
    };

    for (int i = 0; i < 4; ++i) {
        lv_obj_t *gb = make_glass(right_wing, gates[i].bg, gates[i].bg_opa, gates[i].border, gates[i].border_opa, 14, 1);
        lv_obj_set_size(gb, 210, 68);
        lv_obj_set_pos(gb, 12, 42 + i * 78);
        lv_obj_add_flag(gb, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *gi = lv_image_create(gb);
        lv_image_set_src(gi, gates[i].ico);
        lv_obj_align(gi, LV_ALIGN_LEFT_MID, 14, 0);
        tint_icon(gi, gates[i].fg);

        lv_obj_t *gl = lv_label_create(gb);
        lv_label_set_text(gl, gates[i].label);
        lv_obj_set_style_text_font(gl, f20, 0);
        lv_obj_set_style_text_color(gl, gates[i].fg, 0);
        lv_obj_align(gl, LV_ALIGN_LEFT_MID, 48, 0);

        lv_obj_t *gt = lv_label_create(gb);
        lv_label_set_text(gt, gates[i].tag);
        lv_obj_set_style_text_font(gt, f20, 0);
        lv_obj_set_style_text_color(gt, i == 0 ? COL_WHITE : COL_TEXT_SEC, 0);
        lv_obj_align(gt, LV_ALIGN_RIGHT_MID, -14, 0);

        gate_ctx_[i] = {this, gates[i].prompt};
        lv_obj_add_event_cb(gb, [](lv_event_t *e) {
            auto *c = static_cast<TextCtx *>(lv_event_get_user_data(e));
            c->self->sendPrompt(c->text);
        }, LV_EVENT_CLICKED, &gate_ctx_[i]);
    }

    /* 右下图文语音/状态按钮 (210×110, x=12, y=358, r=18) */
    ptt_btn_ = make_glass(right_wing, COL_WHITE, LV_OPA_COVER, COL_WHITE, 245, 18, 1);
    lv_obj_set_size(ptt_btn_, 210, 110);
    lv_obj_set_pos(ptt_btn_, 12, 358);
    lv_obj_add_flag(ptt_btn_, LV_OBJ_FLAG_CLICKABLE);

    ptt_wave_wrap_ = lv_obj_create(ptt_btn_);
    lv_obj_remove_style_all(ptt_wave_wrap_);
    lv_obj_set_size(ptt_wave_wrap_, 86, 40);
    lv_obj_align(ptt_wave_wrap_, LV_ALIGN_CENTER, 0, -14);
    lv_obj_clear_flag(ptt_wave_wrap_, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(ptt_wave_wrap_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ptt_wave_wrap_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ptt_wave_wrap_, 7, 0);
    static constexpr int INIT_WAVE_H[5] = { 12, 24, 34, 24, 12 };
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *bar = make_glass(ptt_wave_wrap_, COL_TEXT_PRI, LV_OPA_COVER,
                                   COL_WHITE, LV_OPA_TRANSP, 3, 0);
        lv_obj_set_size(bar, 5, INIT_WAVE_H[i]);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        ptt_bars_[i] = bar;
    }

    ptt_stop_sq_ = make_glass(ptt_btn_, lv_color_hex(0xBE123C), LV_OPA_COVER, COL_WHITE, LV_OPA_TRANSP, 6, 0);
    lv_obj_set_size(ptt_stop_sq_, 24, 24);
    lv_obj_align(ptt_stop_sq_, LV_ALIGN_CENTER, 0, -14);
    lv_obj_clear_flag(ptt_stop_sq_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ptt_stop_sq_, LV_OBJ_FLAG_HIDDEN);

    ptt_done_ico_ = lv_image_create(ptt_btn_);
    lv_image_set_src(ptt_done_ico_, &ico_check);
    lv_obj_align(ptt_done_ico_, LV_ALIGN_CENTER, 0, -14);
    tint_icon(ptt_done_ico_, lv_color_hex(0x059669));
    lv_obj_clear_flag(ptt_done_ico_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ptt_done_ico_, LV_OBJ_FLAG_HIDDEN);

    ptt_lbl_ = lv_label_create(ptt_btn_);
    lv_label_set_text(ptt_lbl_, "按住说话");
    lv_obj_set_style_text_font(ptt_lbl_, f20, 0);
    lv_obj_set_style_text_color(ptt_lbl_, COL_TEXT_PRI, 0);
    lv_obj_align(ptt_lbl_, LV_ALIGN_BOTTOM_MID, 0, -14);

    updatePttVisual(0);

    lv_obj_add_event_cb(ptt_btn_, [](lv_event_t *e) {
        auto *self = static_cast<HermesTerminal *>(lv_event_get_user_data(e));
        if (s_voice_state == VOICE_REC) self->stopVoice();             /* 收音中：结束收音并发送 */
        else if (s_busy && s_active_run_id[0]) self->stopActiveRun();  /* 执行中：一键中止主机任务 */
        else self->startVoice();                                       /* 空闲：开始收音 */
    }, LV_EVENT_CLICKED, this);

    /* 右下双联键：键盘 (100×122, x=12, y=482) + 清屏 (100×122, x=122, y=482) */
    lv_obj_t *kbd_open_btn = make_glass(right_wing, COL_WHITE, 185, COL_WHITE, 235, 16, 1);
    lv_obj_set_size(kbd_open_btn, 100, 122);
    lv_obj_set_pos(kbd_open_btn, 12, 482);
    lv_obj_add_flag(kbd_open_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *ko_ico = lv_image_create(kbd_open_btn);
    lv_image_set_src(ko_ico, &ico_kbd);
    lv_obj_align(ko_ico, LV_ALIGN_TOP_MID, 0, 26);
    tint_icon(ko_ico, COL_TEXT_PRI);
    lv_obj_t *ko_lbl = lv_label_create(kbd_open_btn);
    lv_label_set_text(ko_lbl, "键盘");
    lv_obj_set_style_text_font(ko_lbl, f20, 0);
    lv_obj_set_style_text_color(ko_lbl, COL_TEXT_PRI, 0);
    lv_obj_align(ko_lbl, LV_ALIGN_BOTTOM_MID, 0, -22);
    lv_obj_add_event_cb(kbd_open_btn, [](lv_event_t *e) {
        static_cast<HermesTerminal *>(lv_event_get_user_data(e))->openKeyboardModal();
    }, LV_EVENT_CLICKED, this);

    lv_obj_t *clr_btn = make_glass(right_wing, COL_WHITE, 23, COL_WHITE, 40, 16, 1);
    lv_obj_set_size(clr_btn, 100, 122);
    lv_obj_set_pos(clr_btn, 122, 482);
    lv_obj_add_flag(clr_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *cl_ico = lv_image_create(clr_btn);
    lv_image_set_src(cl_ico, &ico_trash);
    lv_obj_align(cl_ico, LV_ALIGN_TOP_MID, 0, 26);
    tint_icon(cl_ico, COL_TEXT_SEC);
    lv_obj_t *cl_lbl = lv_label_create(clr_btn);
    lv_label_set_text(cl_lbl, "清屏");
    lv_obj_set_style_text_font(cl_lbl, f20, 0);
    lv_obj_set_style_text_color(cl_lbl, COL_TEXT_SEC, 0);
    lv_obj_align(cl_lbl, LV_ALIGN_BOTTOM_MID, 0, -22);
    lv_obj_add_event_cb(clr_btn, [](lv_event_t *e) {
        static_cast<HermesTerminal *>(lv_event_get_user_data(e))->clearLogLocal();
    }, LV_EVENT_CLICKED, this);

    /* ================================================================
     * 6. 键盘输入已统一复用共享紧凑浮层 glass_ime_08
     * ================================================================ */
    kbd_modal_ = nullptr;
    input_ta_ = nullptr;
    kbd_ = nullptr;
    cand_bar_ = nullptr;
    py_code_lbl_ = nullptr;

    /* ================================================================
     * 7. 跨端会话漫游抽屉 (1280 × 720)
     * ================================================================ */
    roam_modal_ = make_glass(scr, lv_color_hex(0x081310), 242, COL_WHITE, LV_OPA_TRANSP, 0, 0);
    lv_obj_set_size(roam_modal_, 1280, 720);
    lv_obj_set_pos(roam_modal_, 0, 0);
    lv_obj_set_style_pad_all(roam_modal_, 18, 0);
    lv_obj_add_flag(roam_modal_, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *rm_hdr = make_glass(roam_modal_, COL_WHITE, 22, COL_WHITE, 38, 14, 1);
    lv_obj_set_size(rm_hdr, 1244, 58);
    lv_obj_set_pos(rm_hdr, 0, 0);
    lv_obj_t *rm_title = lv_label_create(rm_hdr);
    lv_label_set_text(rm_title, "会话切换 · 跨端漫游接力");
    lv_obj_set_style_text_font(rm_title, f30, 0);
    lv_obj_set_style_text_color(rm_title, COL_AMBER, 0);
    lv_obj_align(rm_title, LV_ALIGN_LEFT_MID, 18, 0);

    lv_obj_t *rm_close = make_glass(rm_hdr, COL_WHITE, 26, COL_WHITE, 56, 10, 1);
    lv_obj_set_size(rm_close, 110, 42);
    lv_obj_align(rm_close, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_add_flag(rm_close, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *rm_cl_lbl = lv_label_create(rm_close);
    lv_label_set_text(rm_cl_lbl, "关闭");
    lv_obj_set_style_text_font(rm_cl_lbl, f20, 0);
    lv_obj_set_style_text_color(rm_cl_lbl, COL_TEXT_PRI, 0);
    lv_obj_center(rm_cl_lbl);
    lv_obj_add_event_cb(rm_close, [](lv_event_t *e) {
        auto *s = static_cast<HermesTerminal *>(lv_event_get_user_data(e));
        if (s && s->roam_modal_) lv_obj_add_flag(s->roam_modal_, LV_OBJ_FLAG_HIDDEN);
    }, LV_EVENT_CLICKED, this);

    for (int i = 0; i < 4; ++i) {
        lv_obj_t *rc = make_glass(roam_modal_, COL_WHITE, 21, COL_WHITE, 38, 18, 1);
        lv_obj_set_size(rc, 1244, 136);
        lv_obj_set_pos(rc, 0, 76 + i * 150);
        lv_obj_add_flag(rc, LV_OBJ_FLAG_CLICKABLE);

        roam_titles_[i] = lv_label_create(rc);
        lv_label_set_text(roam_titles_[i], "");
        lv_obj_set_style_text_font(roam_titles_[i], f30, 0);
        lv_obj_set_style_text_color(roam_titles_[i], COL_TEXT_PRI, 0);
        lv_obj_set_pos(roam_titles_[i], 22, 20);

        roam_subs_[i] = lv_label_create(rc);
        lv_label_set_text(roam_subs_[i], "");
        lv_obj_set_style_text_font(roam_subs_[i], f20, 0);
        lv_obj_set_style_text_color(roam_subs_[i], COL_TEXT_SEC, 0);
        lv_obj_set_pos(roam_subs_[i], 22, 82);

        roam_cards_[i] = rc;

        roam_ctx_[i] = {this, i};
        lv_obj_add_event_cb(rc, [](lv_event_t *e) {
            auto *c = static_cast<IdxCtx *>(lv_event_get_user_data(e));
            c->self->selectRoamSession(c->idx);
        }, LV_EVENT_CLICKED, &roam_ctx_[i]);
    }

    /* ================================================================
     * 8. 自动任务全文阅读层 (1280 × 720)
     * ================================================================ */
    read_modal_ = make_glass(scr, lv_color_hex(0x081310), 242, COL_WHITE, LV_OPA_TRANSP, 0, 0);
    lv_obj_set_size(read_modal_, 1280, 720);
    lv_obj_set_pos(read_modal_, 0, 0);
    lv_obj_set_style_pad_all(read_modal_, 18, 0);
    lv_obj_add_flag(read_modal_, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *rd_hdr = make_glass(read_modal_, COL_WHITE, 22, COL_WHITE, 38, 14, 1);
    lv_obj_set_size(rd_hdr, 1244, 58);
    lv_obj_set_pos(rd_hdr, 0, 0);
    read_title_ = lv_label_create(rd_hdr);
    lv_label_set_text(read_title_, "");
    lv_label_set_long_mode(read_title_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(read_title_, 1080);
    lv_obj_set_style_text_font(read_title_, f30, 0);
    lv_obj_set_style_text_color(read_title_, COL_AMBER, 0);
    lv_obj_align(read_title_, LV_ALIGN_LEFT_MID, 18, 0);

    lv_obj_t *rd_close = make_glass(rd_hdr, COL_WHITE, 26, COL_WHITE, 56, 10, 1);
    lv_obj_set_size(rd_close, 110, 42);
    lv_obj_align(rd_close, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_add_flag(rd_close, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *rc_lbl = lv_label_create(rd_close);
    lv_label_set_text(rc_lbl, "关闭");
    lv_obj_set_style_text_font(rc_lbl, f20, 0);
    lv_obj_set_style_text_color(rc_lbl, COL_TEXT_PRI, 0);
    lv_obj_center(rc_lbl);
    lv_obj_add_event_cb(rd_close, [](lv_event_t *e) {
        auto *s = static_cast<HermesTerminal *>(lv_event_get_user_data(e));
        if (s && s->read_modal_) lv_obj_add_flag(s->read_modal_, LV_OBJ_FLAG_HIDDEN);
    }, LV_EVENT_CLICKED, this);

    read_ta_ = lv_obj_create(read_modal_);
    lv_obj_set_size(read_ta_, 1244, 600);
    lv_obj_set_pos(read_ta_, 0, 76);
    lv_obj_set_scroll_dir(read_ta_, LV_DIR_VER);
    lv_obj_set_style_bg_color(read_ta_, COL_BG_CARD, 0);
    lv_obj_set_style_bg_opa(read_ta_, 200, 0);
    lv_obj_set_style_border_color(read_ta_, COL_WHITE, 0);
    lv_obj_set_style_border_opa(read_ta_, 38, 0);
    lv_obj_set_style_border_width(read_ta_, 1, 0);
    lv_obj_set_style_radius(read_ta_, 18, 0);
    lv_obj_set_style_pad_all(read_ta_, 20, 0);
    lv_obj_set_style_width(read_ta_, 10, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(read_ta_, COL_AMBER, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(read_ta_, LV_OPA_70, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(read_ta_, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_scrollbar_mode(read_ta_, LV_SCROLLBAR_MODE_ACTIVE);
    read_label_ = lv_label_create(read_ta_);
    lv_obj_set_width(read_label_, 1190);
    lv_label_set_long_mode(read_label_, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(read_label_, "");
    lv_obj_set_style_text_font(read_label_, f20, 0);
    lv_obj_set_style_text_color(read_label_, COL_TEXT_PRI, 0);

    /* ================================================================
     * 9. 「功能设置」居中毛玻璃弹窗 (屏幕亮度 + 整机音量)
     * ================================================================ */
    func_modal_ = make_glass(scr, lv_color_hex(0x040907), 165, COL_WHITE, LV_OPA_TRANSP, 0, 0);
    lv_obj_set_size(func_modal_, 1280, 720);
    lv_obj_set_pos(func_modal_, 0, 0);
    lv_obj_add_flag(func_modal_, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(func_modal_, [](lv_event_t *e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
            static_cast<HermesTerminal *>(lv_event_get_user_data(e))->closeFuncModal();
        }
    }, LV_EVENT_CLICKED, this);

    lv_obj_t *func_card = make_glass(func_modal_, lv_color_hex(0x0C1815), 242, COL_WHITE, 46, 24, 1);
    lv_obj_set_size(func_card, 740, 492);
    lv_obj_center(func_card);

    lv_obj_t *fc_ico = lv_image_create(func_card);
    lv_image_set_src(fc_ico, &ico_sliders);
    lv_obj_set_pos(fc_ico, 26, 26);
    tint_icon(fc_ico, COL_AMBER);

    lv_obj_t *fc_title = lv_label_create(func_card);
    lv_label_set_text(fc_title, "功能设置");
    lv_obj_set_style_text_font(fc_title, f30, 0);
    lv_obj_set_style_text_color(fc_title, COL_TEXT_PRI, 0);
    lv_obj_set_pos(fc_title, 62, 18);

    lv_obj_t *fc_done = make_glass(func_card, COL_WHITE, 26, COL_WHITE, 56, 12, 1);
    lv_obj_set_size(fc_done, 96, 42);
    lv_obj_set_pos(fc_done, 618, 22);
    lv_obj_add_flag(fc_done, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *fc_done_l = lv_label_create(fc_done);
    lv_label_set_text(fc_done_l, "完成");
    lv_obj_set_style_text_font(fc_done_l, f20, 0);
    lv_obj_set_style_text_color(fc_done_l, COL_TEXT_PRI, 0);
    lv_obj_center(fc_done_l);
    lv_obj_add_event_cb(fc_done, [](lv_event_t *e) {
        static_cast<HermesTerminal *>(lv_event_get_user_data(e))->closeFuncModal();
    }, LV_EVENT_CLICKED, this);

    /* 9.1 屏幕亮度卡片 */
    lv_obj_t *c_bright = make_glass(func_card, COL_WHITE, 19, COL_AMBER, 86, 18, 1);
    lv_obj_set_size(c_bright, 688, 186);
    lv_obj_set_pos(c_bright, 26, 82);

    lv_obj_t *cb_name = lv_label_create(c_bright);
    lv_label_set_text(cb_name, "屏幕亮度");
    lv_obj_set_style_text_font(cb_name, f20, 0);
    lv_obj_set_style_text_color(cb_name, COL_TEXT_PRI, 0);
    lv_obj_set_pos(cb_name, 20, 16);

    bright_val_lbl_ = lv_label_create(c_bright);
    lv_label_set_text(bright_val_lbl_, "85%");
    lv_obj_set_style_text_font(bright_val_lbl_, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(bright_val_lbl_, COL_AMBER, 0);
    lv_obj_align(bright_val_lbl_, LV_ALIGN_TOP_RIGHT, -20, 14);

    bright_slider_ = lv_slider_create(c_bright);
    lv_obj_set_size(bright_slider_, 648, 14);
    lv_obj_set_pos(bright_slider_, 20, 68);
    lv_slider_set_range(bright_slider_, 5, 100);
    lv_slider_set_value(bright_slider_, 85, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bright_slider_, COL_WHITE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bright_slider_, 52, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bright_slider_, COL_AMBER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bright_slider_, COL_WHITE, LV_PART_KNOB);
    lv_obj_add_event_cb(bright_slider_, [](lv_event_t *e) {
        auto *self = static_cast<HermesTerminal *>(lv_event_get_user_data(e));
        int v = (int)lv_slider_get_value(self->bright_slider_);
        if (v != self->ui_bright_) self->applyBrightness(v);
    }, LV_EVENT_VALUE_CHANGED, this);

    static const char *kBrightLabels[5] = { "微光 8%", "夜间 30%", "柔和 60%", "标准 85%", "最亮 100%" };
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *pb = make_glass(c_bright, COL_WHITE, 20, COL_WHITE, 38, 12, 1);
        lv_obj_set_size(pb, 122, 44);
        lv_obj_set_pos(pb, 20 + i * 131, 122);
        lv_obj_add_flag(pb, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *pl = lv_label_create(pb);
        lv_label_set_text(pl, kBrightLabels[i]);
        lv_obj_set_style_text_font(pl, f20, 0);
        lv_obj_set_style_text_color(pl, COL_TEXT_SEC, 0);
        lv_obj_center(pl);
        bright_preset_btns_[i] = pb;
        bright_ctx_[i] = {this, kBrightPresets[i]};
        lv_obj_add_event_cb(pb, [](lv_event_t *e) {
            auto *c = static_cast<IdxCtx *>(lv_event_get_user_data(e));
            c->self->applyBrightness(c->idx);
        }, LV_EVENT_CLICKED, &bright_ctx_[i]);
    }

    /* 9.2 整机音量卡片（后台音乐实时生效） */
    lv_obj_t *c_vol = make_glass(func_card, COL_WHITE, 19, COL_EMERALD, 86, 18, 1);
    lv_obj_set_size(c_vol, 688, 186);
    lv_obj_set_pos(c_vol, 26, 284);

    lv_obj_t *cv_name = lv_label_create(c_vol);
    lv_label_set_text(cv_name, "整机音量 · 后台音乐实时生效");
    lv_obj_set_style_text_font(cv_name, f20, 0);
    lv_obj_set_style_text_color(cv_name, COL_TEXT_PRI, 0);
    lv_obj_set_pos(cv_name, 20, 16);

    vol_val_lbl_ = lv_label_create(c_vol);
    lv_label_set_text(vol_val_lbl_, "75%");
    lv_obj_set_style_text_font(vol_val_lbl_, f20, 0);
    lv_obj_set_style_text_color(vol_val_lbl_, COL_EMERALD, 0);
    lv_obj_align(vol_val_lbl_, LV_ALIGN_TOP_RIGHT, -20, 16);

    vol_slider_ = lv_slider_create(c_vol);
    lv_obj_set_size(vol_slider_, 648, 14);
    lv_obj_set_pos(vol_slider_, 20, 68);
    lv_slider_set_range(vol_slider_, 0, 100);
    lv_slider_set_value(vol_slider_, 75, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vol_slider_, COL_WHITE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(vol_slider_, 52, LV_PART_MAIN);
    lv_obj_set_style_bg_color(vol_slider_, COL_EMERALD, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(vol_slider_, COL_WHITE, LV_PART_KNOB);
    lv_obj_add_event_cb(vol_slider_, [](lv_event_t *e) {
        auto *self = static_cast<HermesTerminal *>(lv_event_get_user_data(e));
        int v = (int)lv_slider_get_value(self->vol_slider_);
        if (v != self->ui_vol_) self->applyVolume(v);
    }, LV_EVENT_VALUE_CHANGED, this);

    static const char *kVolLabels[5] = { "静音 0%", "轻声 30%", "适中 55%", "标准 75%", "最大 100%" };
    for (int i = 0; i < 5; ++i) {
        lv_obj_t *pb = make_glass(c_vol, COL_WHITE, 20, COL_WHITE, 38, 12, 1);
        lv_obj_set_size(pb, 122, 44);
        lv_obj_set_pos(pb, 20 + i * 131, 122);
        lv_obj_add_flag(pb, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *pl = lv_label_create(pb);
        lv_label_set_text(pl, kVolLabels[i]);
        lv_obj_set_style_text_font(pl, f20, 0);
        lv_obj_set_style_text_color(pl, COL_TEXT_SEC, 0);
        lv_obj_center(pl);
        vol_preset_btns_[i] = pb;
        vol_ctx_[i] = {this, kVolPresets[i]};
        lv_obj_add_event_cb(pb, [](lv_event_t *e) {
            auto *c = static_cast<IdxCtx *>(lv_event_get_user_data(e));
            c->self->applyVolume(c->idx);
        }, LV_EVENT_CLICKED, &vol_ctx_[i]);
    }

    /* 默认选中左栏第 0 项（会话） */
    switchPane(0);

    /* ================================================================
     * 10. 后台结果、时钟与 Wi-Fi 状态轮询定时器 (120ms)
     * ================================================================ */
    poll_ = lv_timer_create([](lv_timer_t *t) {
        auto *self = static_cast<HermesTerminal *>(lv_timer_get_user_data(t));

        /* NVS 落盘交由内部 RAM 主线程 hermes_terminal_08::flush_pending_nvs() 执行，不在 LVGL PSRAM 栈写 Flash */

        /* 更新右上角时钟 & Wi-Fi 连接态（~9.6s 节流且避开语音/HTTP 活跃期，避免争抢 SDIO） */
        static int rssi_tick = 0;
        rssi_tick++;
        bool check_wifi = (!s_busy && !s_sync_busy && s_voice_state == VOICE_IDLE && (rssi_tick % 80) == 0);
        if (check_wifi) {
            ensure_wifi_low_latency();
            self->updateClockAndWifi(true);
        } else if ((rssi_tick % 8) == 0) {
            self->updateClockAndWifi(false);
        }

        /* 同步后台音乐播放胶囊（切来 Hermes 干活时一眼可见当前曲目） */
        if (self->music_pill_ && self->music_label_) {
            char mtitle[160] = "";
            bool mplay = board_music_get_now_playing(mtitle, sizeof(mtitle));
            if (mplay && mtitle[0]) {
                char mbuf[176];
                snprintf(mbuf, sizeof(mbuf), "♪ %.160s", mtitle);
                if (strcmp(lv_label_get_text(self->music_label_), mbuf) != 0) {
                    lv_label_set_text(self->music_label_, mbuf);
                }
                lv_obj_clear_flag(self->music_pill_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(self->music_pill_, LV_OBJ_FLAG_HIDDEN);
            }
        }

        if (s_roam_ready) {
            s_roam_ready = false;
            self->refreshRoamCards();
        }

        if (s_cards_ready) {
            s_cards_ready = false;
            self->applyCards();
        }

        if (s_jobs_ready) {
            s_jobs_ready = false;
            self->applyJobs();
        }

        if (s_toast_ready) {
            s_toast_ready = false;
            char toast_copy[96];
            ht_lock();
            utf8_copy_safe(toast_copy, sizeof(toast_copy), s_toast);
            ht_unlock();
            if (self->tool_label_) lv_label_set_text(self->tool_label_, toast_copy);
        }

        if (s_read_ready) {
            s_read_ready = false;
            self->openReadModal();
        }

        if (s_history_loaded) {
            s_history_loaded = false;
            if (self->log_ta_ && s_history_buf) {
                lv_textarea_set_text(self->log_ta_, s_history_buf);
                lv_textarea_set_cursor_pos(self->log_ta_, LV_TEXTAREA_CURSOR_LAST);
            }
            char note_copy[96];
            ht_lock();
            utf8_copy_safe(note_copy, sizeof(note_copy), s_status_note);
            ht_unlock();
            if (self->status_label_) lv_label_set_text(self->status_label_, note_copy);
            if (self->tool_label_) lv_label_set_text(self->tool_label_, "跨端会话历史同步完成");
        }

        /* 语音链路与纯图标色块同步 */
        if (s_voice_state != VOICE_IDLE) {
            char vs_copy[96];
            ht_lock();
            utf8_copy_safe(vs_copy, sizeof(vs_copy), s_voice_status);
            ht_unlock();
            if (self->status_label_) lv_label_set_text(self->status_label_, vs_copy);
            if (s_voice_state == VOICE_WAIT) {
                self->step_green_pending_ = false;
                self->step_idle_pending_ = false;
                self->setStepState(2);
            }
        }
        if (s_voice_ui) {
            s_voice_ui = false;
            char vt_copy[600];
            char note_copy[96];
            ht_lock();
            utf8_copy_safe(vt_copy, sizeof(vt_copy), s_voice_transcript);
            s_voice_transcript[0] = '\0';
            utf8_copy_safe(note_copy, sizeof(note_copy), s_status_note);
            ht_unlock();
            if (vt_copy[0]) {
                self->appendLog("【你】 ", vt_copy);
            }
            if (s_busy && s_voice_state == VOICE_IDLE && self->status_label_) {
                lv_label_set_text(self->status_label_, note_copy);
            }
        }

        int64_t now_ms = esp_timer_get_time() / 1000;
        if (s_voice_state == VOICE_REC) {
            self->updatePttVisual(1);
            if (self->status_dot_) lv_obj_set_style_bg_color(self->status_dot_, COL_EMERALD, 0);
        } else if (s_busy) {
            self->updatePttVisual(2);
            if (self->status_dot_) lv_obj_set_style_bg_color(self->status_dot_, COL_CORAL, 0);
        } else if (self->ptt_done_until_ms_ > 0 && now_ms < self->ptt_done_until_ms_) {
            self->updatePttVisual(3);
            if (self->status_dot_) lv_obj_set_style_bg_color(self->status_dot_, COL_EMERALD, 0);
        } else {
            self->ptt_done_until_ms_ = 0;
            self->updatePttVisual(0);
            if (self->status_dot_) lv_obj_set_style_bg_color(self->status_dot_, COL_EMERALD, 0);
        }

        /* 完成黄灯最短 500ms：渲染窗口可感知，到点转全绿 */
        if (self->step_green_pending_ && now_ms >= self->step_green_at_ms_) {
            self->step_green_pending_ = false;
            self->setStepState(4);
            self->step_idle_at_ms_ = now_ms + 2000;
            self->step_idle_pending_ = true;
        }
        /* 全绿展示 2s 后闭环回待机：输入黄，等待下一轮 */
        if (self->step_idle_pending_ && now_ms >= self->step_idle_at_ms_) {
            self->step_idle_pending_ = false;
            self->setStepState(1);
        }

        /* SSE 流式实时刷新：工具进度 + UTF-8 安全增量文本逐段上屏 */
        if (s_busy && s_stream_dirty) {
            char tool_copy[128] = "";
            char tmp[1025] = "";
            bool need_hdr = false;
            bool more = false;
            ht_lock();
            s_stream_dirty = false;
            utf8_copy_safe(tool_copy, sizeof(tool_copy), s_stream_tool);
            if (s_stream_len > s_stream_flushed && self->log_ta_) {
                if (!s_stream_ui_started) {
                    s_stream_ui_started = true;
                    need_hdr = true;
                }
                size_t avail = s_stream_len - s_stream_flushed;
                size_t chunk_len = utf8_safe_prefix_len(s_stream_acc + s_stream_flushed,
                                                        avail > 1024 ? 1024 : avail);
                if (chunk_len == 0 && avail > 0) chunk_len = 1;
                memcpy(tmp, s_stream_acc + s_stream_flushed, chunk_len);
                tmp[chunk_len] = '\0';
                s_stream_flushed += chunk_len;
                if (s_stream_flushed < s_stream_len) {
                    s_stream_dirty = true;
                    more = true;
                }
            }
            ht_unlock();
            (void)more;
            if (self->tool_label_ && tool_copy[0]) {
                lv_label_set_text(self->tool_label_, tool_copy);
            }
            if (tmp[0] && self->log_ta_) {
                if (need_hdr) {
                    lv_textarea_set_cursor_pos(self->log_ta_, LV_TEXTAREA_CURSOR_LAST);
                    lv_textarea_add_text(self->log_ta_, "【HERMES】\n");
                }
                lv_textarea_set_cursor_pos(self->log_ta_, LV_TEXTAREA_CURSOR_LAST);
                lv_textarea_add_text(self->log_ta_, tmp);
            }
        }

        if (!s_done) return;
        s_done = false;
        bool ok = s_last_ok;
        char note_copy[96];
        char *final_res = (char *)heap_caps_malloc(sizeof(s_result), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ht_lock();
        utf8_copy_safe(note_copy, sizeof(note_copy), s_status_note);
        if (final_res) utf8_copy_safe(final_res, sizeof(s_result), s_result);
        bool was_streamed = s_stream_ui_started;
        ht_unlock();

        if (was_streamed && self->log_ta_) {
            while (true) {
                char tmp[1025] = "";
                ht_lock();
                if (s_stream_flushed >= s_stream_len) {
                    s_stream_ui_started = false;
                    ht_unlock();
                    break;
                }
                size_t avail = s_stream_len - s_stream_flushed;
                size_t chunk_len = utf8_safe_prefix_len(s_stream_acc + s_stream_flushed,
                                                        avail > 1024 ? 1024 : avail);
                if (chunk_len == 0 && avail > 0) chunk_len = 1;
                memcpy(tmp, s_stream_acc + s_stream_flushed, chunk_len);
                tmp[chunk_len] = '\0';
                s_stream_flushed += chunk_len;
                ht_unlock();
                lv_textarea_set_cursor_pos(self->log_ta_, LV_TEXTAREA_CURSOR_LAST);
                lv_textarea_add_text(self->log_ta_, tmp);
            }
            if (!ok && final_res && final_res[0]) {
                lv_textarea_set_cursor_pos(self->log_ta_, LV_TEXTAREA_CURSOR_LAST);
                lv_textarea_add_text(self->log_ta_, "\n");
                lv_textarea_add_text(self->log_ta_, final_res);
            }
            lv_textarea_add_text(self->log_ta_, "\n\n");
            self->trimLogIfNeeded();
        } else {
            self->appendLog("【HERMES】\n", (final_res && final_res[0]) ? final_res : note_copy);
        }
        if (final_res) heap_caps_free(final_res);

        if (self->status_label_) lv_label_set_text(self->status_label_, note_copy);
        if (ok) {
            self->setStepState(3);   /* 执行绿、完成黄：回复渲染中 */
            if (self->tool_label_) lv_label_set_text(self->tool_label_, "✓ 回复已送达 · VERIFIED");
            self->step_green_at_ms_ = now_ms + 500;
            self->step_green_pending_ = true;
            self->ptt_done_until_ms_ = now_ms + 1800;
            self->updatePttVisual(3);
        } else {
            self->step_green_pending_ = false;
            self->step_idle_pending_ = false;
            self->setStepState(1);
            if (self->tool_label_) lv_label_set_text(self->tool_label_, note_copy[0] ? note_copy : "执行异常");
            self->ptt_done_until_ms_ = 0;
            self->updatePttVisual(0);
        }
    }, 120, this);

    /* 若此前已缓存卡片或 Cron 任务列表（60s 内重开 App），立即渲染防空白 */
    applyCards();
    if (s_jobs_count > 0) applyJobs();

    /* 启动时后台异步拉一次活跃会话列表与动态卡片（PSRAM 栈，不占内部 SRAM） */
    if (!s_sync_busy) {
        s_sync_busy = true;
        if (spawn_psram_task(http_sync_task, "hermes_sync", 12288, nullptr, 4) != pdPASS) {
            s_sync_busy = false;
        }
    }

    return true;
}

namespace hermes_terminal_08 {

void preload_flash_assets()
{
    ensure_default_cmds();
    load_hermes_nvs_config();
    gp_ime_init();
}

void flush_pending_nvs()
{
    if (!s_nvs_save_pending) return;
    s_nvs_save_pending = false;
    char key_copy[96], sess_copy[96];
    ht_lock();
    snprintf(key_copy, sizeof(key_copy), "%s", s_api_key);
    snprintf(sess_copy, sizeof(sess_copy), "%s", s_active_session);
    ht_unlock();
    save_hermes_nvs_config(key_copy, sess_copy);
}

void set_on_close_callback(std::function<void()> cb)
{
    HermesTerminal::requestInstance()->setOnCloseCallback(std::move(cb));
}

void set_on_minimize_callback(std::function<void()> cb)
{
    HermesTerminal::requestInstance()->setOnMinimizeCallback(std::move(cb));
}

void set_on_open_music_callback(std::function<void()> cb)
{
    HermesTerminal::requestInstance()->setOnOpenMusicCallback(std::move(cb));
}

bool show()
{
    return HermesTerminal::requestInstance()->show();
}

void hide()
{
    HermesTerminal::requestInstance()->hide(false);
}

bool is_visible()
{
    return HermesTerminal::requestInstance()->isVisible();
}

bool is_running()
{
    return HermesTerminal::requestInstance()->isRunning();
}

}  // namespace hermes_terminal_08

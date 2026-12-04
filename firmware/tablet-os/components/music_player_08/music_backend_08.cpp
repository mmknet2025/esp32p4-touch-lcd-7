#include "music_backend_08.hpp"
#include "brookesia/service_manager.hpp"
#include "brookesia/service_helper/media/audio.hpp"
#include "brookesia/agent_xiaozhi.hpp"
#include "brookesia/mcp_utils/mcp_utils.hpp"
#include "glue_audio.hpp"   /* glue::set_playback_stop_hook —— 显式 Stop 钩子（单向依赖，无循环） */

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "esp_wifi.h"
#include "cJSON.h"
#include "sdkconfig.h"
#include "board.h"
#include "board_audio.h"
#include "driver/jpeg_decode.h"

#define MUSIC_DIR_SD     BOARD_SD_MOUNT_POINT "/music"
#define MUSIC_DIR_SPIFFS BOARD_SPIFFS_MOUNT_POINT "/music"

static const char *TAG = "music_svc";
static const char *BROWSER_UA = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 Chrome/126.0.0.0 Safari/537.36";
/* QQ 音乐自建 API（NAS 192.168.5.27:8080，L-1124/QQMusicApi，绿钻登录态服务端持久化） */
static const char *QQ_MUSIC_BASE = "http://192.168.5.27:8080";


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

namespace music_svc {

/* -------------------------------------------------------------------------- */
/* 工具函数：URL 编码、安全文件名、匹配打分、Wi-Fi 低延迟                      */
/* -------------------------------------------------------------------------- */
static std::string url_encode(const std::string &s)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back((char)c);
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

static std::string to_lower_ascii(const std::string &s)
{
    std::string out = s;
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return out;
}

static std::string sanitize_filename(const std::string &raw, size_t max_bytes = 120)
{
    std::string s;
    s.reserve(raw.size());
    bool prev_sp = true;
    for (unsigned char c : raw) {
        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || c == '\r' || c == '\n' || c == '\t') {
            if (!prev_sp) { s.push_back(' '); prev_sp = true; }
        } else if (c == ' ') {
            if (!prev_sp) { s.push_back(' '); prev_sp = true; }
        } else {
            s.push_back((char)c);
            prev_sp = false;
        }
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    if (s.empty()) s = "track";
    if (s.size() > max_bytes) {
        size_t cut = max_bytes;
        /* 按 UTF-8 首字节边界安全截断 */
        while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
        s.resize(cut);
        while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    }
    return s + ".mp3";
}

static int score_track(const std::string &query, const std::string &title,
                       const std::string &artist, int orig_idx)
{
    int sc = std::max(0, 60 - orig_idx * 4);
    std::string ql = to_lower_ascii(query);
    std::string tl = to_lower_ascii(title);
    std::string al = to_lower_ascii(artist);

    /* 按空格切分关键词逐项加分 */
    size_t pos = 0;
    int tok_cnt = 0, hit_cnt = 0;
    while (pos < ql.size()) {
        while (pos < ql.size() && ql[pos] == ' ') pos++;
        if (pos >= ql.size()) break;
        size_t end = ql.find(' ', pos);
        if (end == std::string::npos) end = ql.size();
        std::string tok = ql.substr(pos, end - pos);
        pos = end;
        if (tok.empty()) continue;
        tok_cnt++;
        if (tl.find(tok) != std::string::npos) { sc += 30; hit_cnt++; }
        else if (al.find(tok) != std::string::npos) { sc += 25; hit_cnt++; }
    }
    if (tok_cnt > 0 && hit_cnt == tok_cnt) sc += 25;
    if (!ql.empty() && tl == ql) sc += 35;

    static const struct { const char *kw; int pen; } PENALTIES[] = {
        {"伴奏", -35}, {"纯音乐", -25}, {"钢琴", -18}, {"karaoke", -35},
        {"dj", -28}, {"串烧", -30}, {"铃声", -40}, {"翻唱", -18},
        {"cover", -15}, {"片段", -30},
    };
    for (const auto &p : PENALTIES) {
        if (tl.find(p.kw) != std::string::npos && ql.find(p.kw) == std::string::npos) {
            sc += p.pen;
        }
    }
    return sc;
}

static bool has_audio_ext(const char *name)
{
    if (!name) return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return (strcasecmp(dot, ".mp3") == 0 || strcasecmp(dot, ".wav") == 0);
}

static std::string strip_audio_ext(const std::string &filename)
{
    size_t dot = filename.rfind('.');
    if (dot != std::string::npos) {
        std::string ext = filename.substr(dot);
        if (strcasecmp(ext.c_str(), ".mp3") == 0 || strcasecmp(ext.c_str(), ".wav") == 0) {
            return filename.substr(0, dot);
        }
    }
    return filename;
}

static void split_title_artist(const std::string &filename, std::string &title, std::string &artist)
{
    std::string base = filename;
    size_t dot = base.rfind('.');
    if (dot != std::string::npos) base = base.substr(0, dot);
    size_t sep = base.find(" - ");
    if (sep != std::string::npos) {
        title = base.substr(0, sep);
        artist = base.substr(sep + 3);
    } else {
        title = base;
        artist = "本地曲库";
    }
}

static void ensure_wifi_fast()
{
    esp_wifi_set_ps(WIFI_PS_NONE);
}

/* -------------------------------------------------------------------------- */
/* 10 套实测直连 MP3 国内 FM 音乐广播（平板直连，零主机依赖）                   */
/* 统一走 HTTP：qtfm/qingting 的 HTTPS 在 ESP32 mbedtls 握手失败(-0x0001)，     */
/* 证书可验但协商不过；HTTP 直连流实测全通，故绕开 TLS。                        */
/* -------------------------------------------------------------------------- */
static const struct {
    const char *id;
    const char *name;
    const char *sub;
    const char *url;
} BUILTIN_RADIOS[] = {
    {"js_classic", "江苏经典流行音乐",       "FM 97.5 · 直连 MP3",  "http://lhttp-hw.qtfm.cn/live/4938/64k.mp3"},
    {"sh_101",     "上海动感 101",           "FM 101.7 · 直连 MP3", "http://lhttp-hw.qtfm.cn/live/274/64k.mp3"},
    {"gd_music",   "广东音乐之声",           "FM 99.3 · 直连 MP3",  "http://lhttp-hw.qtfm.cn/live/1260/64k.mp3"},
    {"sh_classic", "上海经典音乐广播",       "FM 94.7 · 直连 MP3",  "http://lhttp-hw.qtfm.cn/live/267/64k.mp3"},
    {"sh_love",    "上海音乐广播",           "FM 103.7 · 直连 MP3", "http://lhttp.qingting.fm/live/273/64k.mp3"},
    {"hn_mango",   "湖南音乐之声 · 芒果台",   "FM 89.3 · 直连 MP3",  "http://lhttp-hw.qtfm.cn/live/4979/64k.mp3"},
    {"hj_music",   "怀集音乐之声",           "FM 98.0 · 直连 MP3",  "http://lhttp.qingting.fm/live/4804/64k.mp3"},
    {"ln_classic", "辽宁经典流行音乐",       "FM 95.9 · 直连 MP3",  "http://lhttp.qingting.fm/live/20021/64k.mp3"},
    {"dl_music",   "大连音乐广播 DLR-5",     "FM 106.7 · 直连 MP3", "http://lhttp.qingting.fm/live/1084/64k.mp3"},
    {"sx_1055",    "陕西好听 1055 经典金曲", "FM 105.5 · 直连 MP3", "http://lhttp-hw.qtfm.cn/live/4885/64k.mp3"},
};

/* -------------------------------------------------------------------------- */
/* PSRAM 边下边播 512KB 环形流 & FM 环形直播流（带引用计数，杜绝悬垂指针）      */
/* -------------------------------------------------------------------------- */
static constexpr size_t DL_RING_CAP = 524288;   /* 512KB 环形缓冲，替代整首歌线性 PSRAM */
static constexpr size_t DL_HDR_CAP  = 4096;     /* 4KB 头缓存，供 MP3 ID3/首帧回读 */

struct PsramDlStream {
    SemaphoreHandle_t lock = nullptr;
    SemaphoreHandle_t rd_sem = nullptr;
    SemaphoreHandle_t wr_sem = nullptr;
    uint8_t *ring = nullptr;
    uint8_t hdr_cache[DL_HDR_CAP] = {};
    size_t hdr_len = 0;
    size_t head = 0;
    size_t tail = 0;
    size_t used = 0;
    uint64_t logical_pos = 0;
    size_t total_downloaded = 0;
    size_t total_expected = 0;
    bool eof = false;
    bool aborted = false;
    int ref_count = 1;
};

static PsramDlStream *dl_stream_create(size_t cap)
{
    (void)cap;  /* 固定环形缓冲，不再按整首歌大小线性占用 PSRAM */
    auto *st = new (std::nothrow) PsramDlStream();
    if (!st) return nullptr;
    st->ring = (uint8_t *)heap_caps_malloc(DL_RING_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!st->ring) { delete st; return nullptr; }
    st->lock = xSemaphoreCreateMutex();
    st->rd_sem = xSemaphoreCreateBinary();
    st->wr_sem = xSemaphoreCreateBinary();
    if (!st->lock || !st->rd_sem || !st->wr_sem) {
        if (st->lock) vSemaphoreDelete(st->lock);
        if (st->rd_sem) vSemaphoreDelete(st->rd_sem);
        if (st->wr_sem) vSemaphoreDelete(st->wr_sem);
        heap_caps_free(st->ring);
        delete st;
        return nullptr;
    }
    return st;
}

static void dl_stream_addref(PsramDlStream *st)
{
    if (!st) return;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    st->ref_count++;
    xSemaphoreGive(st->lock);
}

static void dl_stream_release(PsramDlStream *st)
{
    if (!st) return;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    int left = --st->ref_count;
    xSemaphoreGive(st->lock);
    if (left <= 0) {
        if (st->ring) heap_caps_free(st->ring);
        if (st->rd_sem) vSemaphoreDelete(st->rd_sem);
        if (st->wr_sem) vSemaphoreDelete(st->wr_sem);
        if (st->lock) vSemaphoreDelete(st->lock);
        delete st;
    }
}

static void dl_stream_abort(PsramDlStream *st)
{
    if (!st) return;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    st->aborted = true;
    xSemaphoreGive(st->lock);
    xSemaphoreGive(st->rd_sem);
    xSemaphoreGive(st->wr_sem);
}

static bool dl_stream_push(PsramDlStream *st, const uint8_t *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        xSemaphoreTake(st->lock, portMAX_DELAY);
        if (st->aborted) { xSemaphoreGive(st->lock); return false; }
        if (st->hdr_len < DL_HDR_CAP) {
            size_t take = std::min(len - off, DL_HDR_CAP - st->hdr_len);
            memcpy(st->hdr_cache + st->hdr_len, data + off, take);
            st->hdr_len += take;
            off += take;
            st->total_downloaded += take;
            xSemaphoreGive(st->lock);
            xSemaphoreGive(st->rd_sem);
            continue;
        }
        size_t free_sp = DL_RING_CAP - st->used;
        if (free_sp > 0) {
            size_t chunk = std::min(len - off, free_sp);
            size_t first = std::min(chunk, DL_RING_CAP - st->head);
            memcpy(st->ring + st->head, data + off, first);
            if (chunk > first) memcpy(st->ring, data + off + first, chunk - first);
            st->head = (st->head + chunk) % DL_RING_CAP;
            st->used += chunk;
            off += chunk;
            st->total_downloaded += chunk;
            xSemaphoreGive(st->lock);
            xSemaphoreGive(st->rd_sem);
        } else {
            xSemaphoreGive(st->lock);
            xSemaphoreTake(st->wr_sem, pdMS_TO_TICKS(50));
        }
    }
    return true;
}

static int dl_readfn(void *cookie, char *dst, int n)
{
    auto *st = static_cast<PsramDlStream *>(cookie);
    if (!st || n <= 0) return 0;
    while (true) {
        xSemaphoreTake(st->lock, portMAX_DELAY);
        if (st->aborted) { xSemaphoreGive(st->lock); return 0; }
        if (st->logical_pos < st->hdr_len) {
            size_t take = std::min((size_t)n, st->hdr_len - (size_t)st->logical_pos);
            memcpy(dst, st->hdr_cache + st->logical_pos, take);
            st->logical_pos += take;
            xSemaphoreGive(st->lock);
            return (int)take;
        }
        if (st->used > 0) {
            size_t take = std::min((size_t)n, st->used);
            size_t first = std::min(take, DL_RING_CAP - st->tail);
            memcpy(dst, st->ring + st->tail, first);
            if (take > first) memcpy(dst + first, st->ring, take - first);
            st->tail = (st->tail + take) % DL_RING_CAP;
            st->used -= take;
            st->logical_pos += take;
            xSemaphoreGive(st->lock);
            xSemaphoreGive(st->wr_sem);
            return (int)take;
        }
        if (st->eof) { xSemaphoreGive(st->lock); return 0; }
        xSemaphoreGive(st->lock);
        xSemaphoreTake(st->rd_sem, pdMS_TO_TICKS(100));
    }
}

static fpos_t dl_seekfn(void *cookie, fpos_t off, int whence)
{
    auto *st = static_cast<PsramDlStream *>(cookie);
    if (!st) return (fpos_t)-1;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (whence == SEEK_CUR && off == 0) {
        fpos_t cur = (fpos_t)st->logical_pos;
        xSemaphoreGive(st->lock);
        return cur;
    }
    /* 环形缓冲仅允许尚未读过 hdr_cache 的情况下在头缓存内回 seek（供 MP3 探测首帧） */
    if (whence == SEEK_SET && off >= 0 && (size_t)off <= st->hdr_len && st->logical_pos <= st->hdr_len) {
        st->logical_pos = (uint64_t)off;
        xSemaphoreGive(st->lock);
        return off;
    }
    xSemaphoreGive(st->lock);
    errno = ESPIPE;
    return (fpos_t)-1;
}

static int dl_closefn(void *cookie)
{
    auto *st = static_cast<PsramDlStream *>(cookie);
    dl_stream_abort(st);
    dl_stream_release(st);
    return 0;
}

static constexpr size_t RADIO_RING_CAP = 131072;
static constexpr size_t RADIO_HDR_CAP  = 2048;    /* >= 2 * BUFSIZ，确保 is_mp3() 探测及回 seek 全落头缓存内 */

struct PsramRadioStream {
    SemaphoreHandle_t lock = nullptr;
    SemaphoreHandle_t rd_sem = nullptr;
    SemaphoreHandle_t wr_sem = nullptr;
    uint8_t *ring = nullptr;
    uint8_t hdr_cache[RADIO_HDR_CAP] = {};
    size_t hdr_len = 0;
    size_t head = 0;
    size_t tail = 0;
    size_t used = 0;
    uint64_t logical_pos = 0;
    bool eof = false;
    bool aborted = false;
    int ref_count = 1;
};

static PsramRadioStream *radio_stream_create()
{
    auto *st = new (std::nothrow) PsramRadioStream();
    if (!st) return nullptr;
    st->ring = (uint8_t *)heap_caps_malloc(RADIO_RING_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!st->ring) { delete st; return nullptr; }
    st->lock = xSemaphoreCreateMutex();
    st->rd_sem = xSemaphoreCreateBinary();
    st->wr_sem = xSemaphoreCreateBinary();
    if (!st->lock || !st->rd_sem || !st->wr_sem) {
        if (st->lock) vSemaphoreDelete(st->lock);
        if (st->rd_sem) vSemaphoreDelete(st->rd_sem);
        if (st->wr_sem) vSemaphoreDelete(st->wr_sem);
        heap_caps_free(st->ring);
        delete st;
        return nullptr;
    }
    return st;
}

static void radio_stream_addref(PsramRadioStream *st)
{
    if (!st) return;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    st->ref_count++;
    xSemaphoreGive(st->lock);
}

static void radio_stream_release(PsramRadioStream *st)
{
    if (!st) return;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    int left = --st->ref_count;
    xSemaphoreGive(st->lock);
    if (left <= 0) {
        if (st->ring) heap_caps_free(st->ring);
        if (st->rd_sem) vSemaphoreDelete(st->rd_sem);
        if (st->wr_sem) vSemaphoreDelete(st->wr_sem);
        if (st->lock) vSemaphoreDelete(st->lock);
        delete st;
    }
}

static void radio_stream_abort(PsramRadioStream *st)
{
    if (!st) return;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    st->aborted = true;
    xSemaphoreGive(st->lock);
    xSemaphoreGive(st->rd_sem);
    xSemaphoreGive(st->wr_sem);
}

static bool radio_stream_push(PsramRadioStream *st, const uint8_t *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        xSemaphoreTake(st->lock, portMAX_DELAY);
        if (st->aborted) { xSemaphoreGive(st->lock); return false; }
        if (st->hdr_len < RADIO_HDR_CAP) {
            size_t take = std::min(len - off, RADIO_HDR_CAP - st->hdr_len);
            memcpy(st->hdr_cache + st->hdr_len, data + off, take);
            st->hdr_len += take;
            off += take;
            xSemaphoreGive(st->lock);
            xSemaphoreGive(st->rd_sem);
            continue;
        }
        size_t free_sp = RADIO_RING_CAP - st->used;
        if (free_sp > 0) {
            size_t chunk = std::min(len - off, free_sp);
            size_t first = std::min(chunk, RADIO_RING_CAP - st->head);
            memcpy(st->ring + st->head, data + off, first);
            if (chunk > first) memcpy(st->ring, data + off + first, chunk - first);
            st->head = (st->head + chunk) % RADIO_RING_CAP;
            st->used += chunk;
            off += chunk;
            xSemaphoreGive(st->lock);
            xSemaphoreGive(st->rd_sem);
        } else {
            xSemaphoreGive(st->lock);
            xSemaphoreTake(st->wr_sem, pdMS_TO_TICKS(50));
        }
    }
    return true;
}

static int radio_readfn(void *cookie, char *dst, int n)
{
    auto *st = static_cast<PsramRadioStream *>(cookie);
    if (!st || n <= 0) return 0;
    while (true) {
        xSemaphoreTake(st->lock, portMAX_DELAY);
        if (st->aborted) { xSemaphoreGive(st->lock); return 0; }
        if (st->logical_pos < st->hdr_len) {
            size_t take = std::min((size_t)n, st->hdr_len - (size_t)st->logical_pos);
            memcpy(dst, st->hdr_cache + st->logical_pos, take);
            st->logical_pos += take;
            xSemaphoreGive(st->lock);
            return (int)take;
        }
        if (st->used > 0) {
            size_t take = std::min((size_t)n, st->used);
            size_t first = std::min(take, RADIO_RING_CAP - st->tail);
            memcpy(dst, st->ring + st->tail, first);
            if (take > first) memcpy(dst + first, st->ring, take - first);
            st->tail = (st->tail + take) % RADIO_RING_CAP;
            st->used -= take;
            st->logical_pos += take;
            xSemaphoreGive(st->lock);
            xSemaphoreGive(st->wr_sem);
            return (int)take;
        }
        if (st->eof) { xSemaphoreGive(st->lock); return 0; }
        xSemaphoreGive(st->lock);
        xSemaphoreTake(st->rd_sem, pdMS_TO_TICKS(100));
    }
}

static fpos_t radio_seekfn(void *cookie, fpos_t off, int whence)
{
    auto *st = static_cast<PsramRadioStream *>(cookie);
    if (!st) return (fpos_t)-1;
    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (whence == SEEK_CUR && off == 0) {
        fpos_t cur = (fpos_t)st->logical_pos;
        xSemaphoreGive(st->lock);
        return cur;
    }
    if (whence == SEEK_SET && off >= 0 && (size_t)off <= st->hdr_len && st->logical_pos <= st->hdr_len) {
        st->logical_pos = (uint64_t)off;
        xSemaphoreGive(st->lock);
        return off;
    }
    xSemaphoreGive(st->lock);
    errno = ESPIPE;
    return (fpos_t)-1;
}

static int radio_closefn(void *cookie)
{
    auto *st = static_cast<PsramRadioStream *>(cookie);
    radio_stream_abort(st);
    radio_stream_release(st);
    return 0;
}

/* -------------------------------------------------------------------------- */
/* 全局持久化服务状态                                                          */
/* -------------------------------------------------------------------------- */
static SemaphoreHandle_t s_mtx = nullptr;
static SemaphoreHandle_t s_adv_sem = nullptr;
static TaskHandle_t s_adv_task = nullptr;
static bool s_service_ready = false;
static bool s_adv_exit = false;

static std::vector<LocalTrack> s_local;
static std::vector<NetTrack> s_net;
static std::vector<RadioStation> s_radios;

static SourceKind s_src_kind = SourceKind::NONE;
static PlayMode s_play_mode = PlayMode::SEQ;
static bool s_playing = false;
static bool s_paused = false;
/* 原子标志：hal_glue 的 Playback::stop() 钩子在同步调用链上无锁置位，严禁拿 s_mtx */
static std::atomic<bool> s_suppress_auto_next{false};
static int s_fast_fail_streak = 0;
static bool s_voice_suspended_music = false;
static bool s_was_playing_before_voice = false;
static bool s_xz_paused_music = false;
static bool s_was_playing_before_xz = false;

static std::string s_now_title;
static std::string s_now_artist;
static std::string s_now_badge;
static int s_active_local_idx = -1;
static int s_active_net_idx = -1;
static std::string s_active_radio_id;
static uint32_t s_est_total_ms = 0;
static int s_volume = 75;
static int s_brightness = 70;
static int s_sleep_total_min = 0;
static int64_t s_sleep_end_us = 0;
static uint64_t s_sd_total_mb = 0;
static uint64_t s_sd_free_mb = 0;

static DlState s_dl_state = DlState::IDLE;
static int s_dl_track_idx = -1;
static int s_dl_percent = 0;
static size_t s_dl_bytes = 0;
static size_t s_dl_total = 0;
static int64_t s_dl_done_us = 0;
static std::string s_dl_error;
static bool s_xz_triggered_dl = false;
/* 回合级锁存：本轮 Awake 会话内是否命中过「播控/点歌类」MCP。
   只由 mcp_search_and_download / mcp_play_local / mcp_play_radio / mcp_control 置位；
   list_local 等纯查询不置位（否则「有哪些歌→要播哪一首」的多轮会被 Sleep 掐断）。
   只在 onXiaozhiTurnFinished()（Slept）清零，禁止轮内/捷径提前清零。 */
/* 原子：hal_glue 的 Stop 钩子在服务同步调用链上无锁置位，严禁拿 s_mtx */
static std::atomic<bool> s_music_action_this_turn{false};

enum class PendingXzAction {
    NONE = 0,
    DL_NET_TRACK,
    PLAY_RADIO,
    PLAY_LOCAL,
    CTRL_NEXT,
    CTRL_PREV,
    CTRL_PAUSE,
    CTRL_RESUME,
    CTRL_STOP,
};

static PendingXzAction s_xz_pending = PendingXzAction::NONE;
static int s_xz_pending_idx = -1;
static std::string s_xz_pending_str;

static volatile bool s_voice_stop_req = false;

static uint32_t s_local_rev = 0;
static uint32_t s_net_rev = 0;
static uint32_t s_radio_rev = 0;
static bool s_search_busy = false;
static std::string s_search_status;

static int s_req_switch_tab = -1;
static std::string s_toast_msg;
static bool s_toast_ok = true;
static bool s_req_open_search = false;

static PsramDlStream *s_cur_dl_stream = nullptr;
static PsramRadioStream *s_cur_radio_stream = nullptr;
static uint32_t s_stream_gen = 0;
/* 最近一次「真正进入 Playing」时的代际号。Idle 回调靠它判断本条 Idle 属于哪一代，
   防止切歌/停止后旧曲 Idle 延迟到达、误驱动新曲再 auto-next（多播一首）。 */
static uint32_t s_play_gen = 0;
static TaskHandle_t s_dl_task_handle = nullptr;
static TaskHandle_t s_radio_task_handle = nullptr;
static std::atomic<uint32_t> s_ui_ticks{0};
static std::atomic<bool> s_ui_visible{false};

/* -------------------------------------------------------------------------- */
/* 动态专辑封面双缓冲 PSRAM 状态（不跨开关释放，杜绝 LVGL 悬空指针）            */
/* -------------------------------------------------------------------------- */
static constexpr size_t COVER_BUF_BYTES = (size_t)COVER_W * (size_t)COVER_H * 2;
static uint8_t *s_cover_buf[2] = {nullptr, nullptr};
static int s_cover_active_slot = 0;
static bool s_cover_has_art = false;
static uint32_t s_cover_rev = 0;
static uint32_t s_cover_req_gen = 0;
static std::string s_cover_loaded_key;
static std::string s_cover_req_title;
static std::string s_cover_req_artist;
static std::string s_cover_req_album_mid;
static std::string s_cover_req_key;
static bool s_cover_pending = false;
static bool s_cover_exit = false;
static SemaphoreHandle_t s_cover_sem = nullptr;
static TaskHandle_t s_cover_task_handle = nullptr;

static bool ensure_cover_buffers()
{
    size_t alloc_bytes = (COVER_BUF_BYTES + 63U) & ~63U;
    for (int i = 0; i < 2; ++i) {
        if (!s_cover_buf[i]) {
            s_cover_buf[i] = (uint8_t *)heap_caps_aligned_alloc(
                64, alloc_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!s_cover_buf[i]) return false;
        }
    }
    return true;
}

static void request_cover_locked(const std::string &title, const std::string &artist,
                                 const std::string &album_mid, const std::string &key)
{
    if (key.empty() || title.empty()) {
        s_cover_req_gen++;
        s_cover_pending = false;
        s_cover_loaded_key.clear();
        if (s_cover_has_art) { s_cover_has_art = false; s_cover_rev++; }
        return;
    }
    if (s_cover_has_art && s_cover_loaded_key == key) return;
    s_cover_req_gen++;
    /* Keep the previous cover visible until the new cover finishes decoding (avoids ring flash) */
    s_cover_req_title = title;
    s_cover_req_artist = artist;
    s_cover_req_album_mid = album_mid;
    s_cover_req_key = key;
    s_cover_pending = true;
    if (s_cover_sem) xSemaphoreGive(s_cover_sem);
}

static void clear_cover_locked()
{
    s_cover_req_gen++;
    s_cover_pending = false;
    s_cover_loaded_key.clear();
    if (s_cover_has_art) {
        s_cover_has_art = false;
        s_cover_rev++;
    }
}

static void push_toast_locked(const std::string &msg, bool ok = true)
{
    s_toast_msg = msg;
    s_toast_ok = ok;
}

static void sync_global_now_playing_locked()
{
    bool active = s_service_ready && s_playing && !s_paused && !s_now_title.empty();
    board_music_set_now_playing(active, active ? s_now_title.c_str() : "");
}

static void abort_active_streams_locked()
{
    s_stream_gen++;
    if (s_cur_dl_stream) {
        dl_stream_abort(s_cur_dl_stream);
        dl_stream_release(s_cur_dl_stream);
        s_cur_dl_stream = nullptr;
    }
    if (s_cur_radio_stream) {
        radio_stream_abort(s_cur_radio_stream);
        radio_stream_release(s_cur_radio_stream);
        s_cur_radio_stream = nullptr;
    }
}

static void ensure_sd_music_dir()
{
    if (board_sdcard_is_mounted() || board_sdcard_mount() == ESP_OK) {
        struct stat st = {};
        if (stat(MUSIC_DIR_SD, &st) != 0) mkdir(MUSIC_DIR_SD, 0755);
    }
}

static bool file_exists_on_sd(const std::string &filename)
{
    if (filename.empty() || !board_sdcard_is_mounted()) return false;
    std::string p = std::string(MUSIC_DIR_SD) + "/" + filename;
    struct stat st = {};
    return (stat(p.c_str(), &st) == 0 && st.st_size > 1024);
}

/* -------------------------------------------------------------------------- */
/* 音频回调 & 后台守护任务（后台自动下一首 + 睡眠定时自动停播）                 */
/* -------------------------------------------------------------------------- */
static bool play_local_internal(int idx, const std::string &album_mid_hint, bool reset_streak = false);

static void on_audio_player_cb(audio_player_cb_ctx_t *ctx)
{
    if (!ctx) return;
    if (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_PLAYING) {
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_playing = true;
            s_paused = false;
            sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
        }
    } else if (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_PAUSE) {
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_paused = true;
            sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
        }
    } else if (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_IDLE) {
        bool should_adv = false;
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            uint32_t elapsed = board_audio_get_played_ms();
            if (elapsed >= 3000) {
                s_fast_fail_streak = 0;
            }
            if (!s_suppress_auto_next.load(std::memory_order_acquire) && !s_voice_suspended_music && s_service_ready &&
                (s_src_kind == SourceKind::LOCAL || s_src_kind == SourceKind::NET_STREAM_DL)) {
                if (elapsed < 2000) {
                    s_fast_fail_streak++;
                    if (s_fast_fail_streak >= 2) {
                        ESP_LOGW(TAG, "Fast-fail auto-next halted (streak=%d, elapsed=%lums)",
                                 s_fast_fail_streak, (unsigned long)elapsed);
                        push_toast_locked("本地曲目读取异常，已暂停自动切歌", false);
                    } else {
                        should_adv = true;
                    }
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
    } else if (ctx->audio_event == AUDIO_PLAYER_CALLBACK_EVENT_UNKNOWN_FILE_TYPE) {
        ESP_LOGW(TAG, "audio_player reported UNKNOWN_FILE_TYPE");
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (!s_suppress_auto_next.load(std::memory_order_acquire)) {
                s_playing = false;
                s_paused = false;
                sync_global_now_playing_locked();
            }
            xSemaphoreGive(s_mtx);
        }
    }
}

static void background_monitor_task(void *)
{
    /* 在独立后台任务栈上执行首次 TF 卡曲库扫描与电台加载，彻底避免占用 LVGL 主线程栈 */
    rescanLocal();
    loadRadios();

    while (!s_adv_exit) {
        bool woken = (xSemaphoreTake(s_adv_sem, pdMS_TO_TICKS(1000)) == pdTRUE);
        if (s_adv_exit || !s_service_ready) break;

        /* 诊断：播放时每 5 秒记录 I2S TX 欠载计数 + LVGL UI 心跳（快速区分 UI 卡死与触摸无响应） */
        {
            static uint32_t last_ur_log_ms = 0;
            static uint32_t last_ur_val = 0;
            static uint32_t last_ui_ticks = 0;
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            bool playing_now = false;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            playing_now = s_playing;
            xSemaphoreGive(s_mtx);
            if (playing_now && now_ms - last_ur_log_ms >= 5000) {
                uint32_t ur = board_i2s_get_tx_underrun_count();
                uint32_t ticks_now = s_ui_ticks.load();
                uint32_t lvgl_delta = ticks_now - last_ui_ticks;
                ESP_LOGI(TAG, "I2S TX underrun diag: total=%lu delta=%lu lvgl_ticks=%lu (playing)",
                         (unsigned long)ur, (unsigned long)(ur - last_ur_val), (unsigned long)lvgl_delta);
                if (s_ui_visible.load() && lvgl_delta == 0) {
                    ESP_LOGW(TAG, "LVGL UI stall detected while MusicPlayer is visible!");
                }
                last_ur_val = ur;
                last_ui_ticks = ticks_now;
                last_ur_log_ms = now_ms;
            } else if (!playing_now) {
                last_ui_ticks = s_ui_ticks.load();
            }
        }

        /* 1. 检查睡眠定时是否到期（最小化后台同样生效） */
        bool sleep_triggered = false;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (s_sleep_end_us > 0 && esp_timer_get_time() >= s_sleep_end_us) {
            s_sleep_end_us = 0;
            s_sleep_total_min = 0;
            s_suppress_auto_next.store(true, std::memory_order_release);
            s_playing = false;
            s_paused = false;
            abort_active_streams_locked();
            push_toast_locked("睡眠定时已到，已自动停止播放", true);
            sync_global_now_playing_locked();
            sleep_triggered = true;
        }
        xSemaphoreGive(s_mtx);
        if (sleep_triggered) {
            svc_simple_ctrl("Stop");
            vTaskDelay(pdMS_TO_TICKS(80));
            if (!board_audio_is_duplex_48k_mode()) {
                        }
            /* 不在此清零：睡眠停止后不应自动播下一首，抑制保持到下次真正起播（Playing） */
            continue;
        }

        /* 2. 自动下一首 */
        if (woken) {
            vTaskDelay(pdMS_TO_TICKS(120));
            if (s_adv_exit || !s_service_ready) break;
            SourceKind kind = SourceKind::NONE;
            PlayMode mode = PlayMode::SEQ;
            int local_idx = -1, local_cnt = 0;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (s_playing || s_voice_suspended_music || s_suppress_auto_next.load(std::memory_order_acquire)) {
                xSemaphoreGive(s_mtx);
                continue;
            }
            kind = s_src_kind;
            mode = s_play_mode;
            local_idx = s_active_local_idx;
            local_cnt = (int)s_local.size();
            if (kind == SourceKind::NET_STREAM_DL && local_cnt > 0) {
                std::string match_fn;
                if (s_active_net_idx >= 0 && s_active_net_idx < (int)s_net.size()) {
                    match_fn = s_net[s_active_net_idx].filename;
                }
                int matched = -1;
                for (int i = 0; i < local_cnt; ++i) {
                    if (!match_fn.empty() && s_local[i].filename == match_fn) {
                        matched = i;
                        break;
                    }
                    if (!s_now_title.empty() && s_local[i].title == s_now_title) {
                        matched = i;
                    }
                }
                local_idx = matched;
            }
            xSemaphoreGive(s_mtx);

            if (local_cnt > 0 && (kind == SourceKind::LOCAL || kind == SourceKind::NET_STREAM_DL)) {
                int next_i = 0;
                if (mode == PlayMode::LOOP_ONE && local_idx >= 0 && local_idx < local_cnt) next_i = local_idx;
                else if (mode == PlayMode::SHUFFLE && local_cnt > 1) {
                    next_i = (int)(esp_random() % (uint32_t)local_cnt);
                    if (next_i == local_idx) next_i = (next_i + 1) % local_cnt;
                } else next_i = (local_idx + 1) % local_cnt;
                play_local_internal(next_i, "");
            }
        }
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_adv_task == xTaskGetCurrentTaskHandle()) {
        s_adv_task = nullptr;
    }
    xSemaphoreGive(s_mtx);
    vTaskDelete(nullptr);
}

/* -------------------------------------------------------------------------- */
/* 跨应用语音抢占仲裁（Hermes 语音时自动暂停，录音结束无缝续播）                */
/* -------------------------------------------------------------------------- */
static void suspend_music_for_voice()
{
    if (!s_mtx) return;
    bool was_playing = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_service_ready || s_voice_suspended_music) { xSemaphoreGive(s_mtx); return; }
    s_voice_suspended_music = true;
    was_playing = (s_playing && !s_paused);
    if (s_xz_paused_music && s_was_playing_before_xz) {
        was_playing = true;
        s_xz_paused_music = false;
        s_was_playing_before_xz = false;
    }
    s_was_playing_before_voice = was_playing;
    if (was_playing) {
        s_playing = false;
        s_paused = true;
        sync_global_now_playing_locked();
    }
    xSemaphoreGive(s_mtx);

    if (was_playing) {
        svc_simple_ctrl("Pause");
    }
    if (!board_audio_is_duplex_48k_mode()) {
        }
}

static void resume_music_after_voice(bool force_skip = false)
{
    if (!s_mtx) return;
    bool should_resume = false;
    SourceKind kind = SourceKind::NONE;
    std::string radio_id;
    int local_idx = -1;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_voice_suspended_music) { xSemaphoreGive(s_mtx); return; }
    s_voice_suspended_music = false;
    should_resume = s_service_ready && s_was_playing_before_voice && !force_skip;
    s_was_playing_before_voice = false;
    kind = s_src_kind;
    radio_id = s_active_radio_id;
    local_idx = s_active_local_idx;
    if (should_resume) {
        /* 提前置回播放态，使 sync_global_now_playing_locked 同步告知 music_xz 开启严格唤醒滤波 */
        s_playing = true;
        s_paused = false;
        sync_global_now_playing_locked();
    }
    xSemaphoreGive(s_mtx);

    int cur_vol = board_codec_volume_get();
    if (cur_vol >= 0 && cur_vol <= 100) s_volume = cur_vol;
    board_codec_volume_set(s_volume, nullptr);
    board_codec_request_mute(s_volume == 0);
    if (!board_audio_is_duplex_48k_mode()) {
        board_codec_init();
        }
    if (should_resume) {
        svc_simple_ctrl("Resume");
    }
    /* 在恢复放音后再唤醒小智 WakeNet，避免切回放音瞬间泄流误触发「你好小智」 */
}

static void on_external_voice_hook(bool suspend)
{
    if (suspend) suspend_music_for_voice();
    else resume_music_after_voice(false);
}

/* -------------------------------------------------------------------------- */
/* 平板直连外网 HTTPS GET（不依赖任何主机！）                                  */
/* -------------------------------------------------------------------------- */
static int direct_https_get(const std::string &url, std::string &out_resp, int timeout_ms = 12000)
{
    out_resp.clear();
    ensure_wifi_fast();

    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = timeout_ms;
    cfg.buffer_size = 4096;
    cfg.buffer_size_tx = 2048;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.user_agent = BROWSER_UA;
    cfg.max_redirection_count = 5;

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return -1;
    esp_err_t err = esp_http_client_open(cli, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTPS open failed (%s): %s", url.c_str(), esp_err_to_name(err));
        esp_http_client_cleanup(cli);
        return -1;
    }
    esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    bool read_err = false;
    char *chunk = (char *)heap_caps_malloc(2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (chunk) {
        while (out_resp.size() < 65536) {
            int r = esp_http_client_read(cli, chunk, 2048);
            if (r < 0) { read_err = true; break; }
            if (r == 0) break;
            out_resp.append(chunk, (size_t)r);
        }
        heap_caps_free(chunk);
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    return read_err ? -1 : status;
}

/* -------------------------------------------------------------------------- */
/* 专辑封面 JPEG 下载、TF 卡 .covers/ 缓存与 ESP32-P4 硬件 JPEG RGB565 解码   */
/* -------------------------------------------------------------------------- */
static jpeg_decoder_handle_t s_hw_jpeg = nullptr;

static bool ensure_hw_jpeg()
{
    if (s_hw_jpeg) return true;
    jpeg_decode_engine_cfg_t eng_cfg = {};
    eng_cfg.intr_priority = 0;
    eng_cfg.timeout_ms = 2000;
    esp_err_t err = jpeg_new_decoder_engine(&eng_cfg, &s_hw_jpeg);
    if (err != ESP_OK || !s_hw_jpeg) {
        ESP_LOGW(TAG, "jpeg_new_decoder_engine failed: %s", esp_err_to_name(err));
        s_hw_jpeg = nullptr;
        return false;
    }
    return true;
}

static bool decode_jpeg_to_cover_rgb565(const uint8_t *jpg, size_t jpg_len, uint8_t *dst_rgb565)
{
    if (!jpg || !dst_rgb565 || jpg_len < 4 || jpg[0] != 0xFF || jpg[1] != 0xD8) {
        return false;
    }
    if (!ensure_hw_jpeg()) {
        return false;
    }

    jpeg_decode_picture_info_t pic_info = {};
    if (jpeg_decoder_get_info(jpg, (uint32_t)jpg_len, &pic_info) != ESP_OK ||
        pic_info.width < 16 || pic_info.height < 16 ||
        pic_info.width > 1200 || pic_info.height > 1200) {
        return false;
    }

    const int origin_w = (int)pic_info.width;
    const int origin_h = (int)pic_info.height;
    int mcux = 8, mcuy = 8;
    if (pic_info.sample_method == JPEG_DOWN_SAMPLING_YUV420 ||
        pic_info.sample_method == JPEG_DOWN_SAMPLING_YUV422) {
        mcux = 16;
    }
    if (pic_info.sample_method == JPEG_DOWN_SAMPLING_YUV420) {
        mcuy = 16;
    }
    const int stride_w = ((origin_w + mcux - 1) / mcux) * mcux;
    const int stride_h = ((origin_h + mcuy - 1) / mcuy) * mcuy;
    const bool is_gray = (pic_info.sample_method == JPEG_DOWN_SAMPLING_GRAY);
    const size_t bpp = is_gray ? 1 : 2;

    jpeg_decode_memory_alloc_cfg_t out_mem_cfg = {};
    out_mem_cfg.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER;
    size_t out_alloc = 0;
    uint8_t *decoded = (uint8_t *)jpeg_alloc_decoder_mem(
        (size_t)stride_w * (size_t)stride_h * bpp, &out_mem_cfg, &out_alloc);
    if (!decoded) {
        return false;
    }

    jpeg_decode_cfg_t hw_cfg = {};
    if (is_gray) {
        hw_cfg.output_format = JPEG_DECODE_OUT_FORMAT_GRAY;
    } else {
        hw_cfg.output_format = JPEG_DECODE_OUT_FORMAT_RGB565;
        hw_cfg.rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR;
        hw_cfg.conv_std = JPEG_YUV_RGB_CONV_STD_BT601;
    }

    uint32_t out_size = 0;
    esp_err_t err = jpeg_decoder_process(
        s_hw_jpeg, &hw_cfg, jpg, (uint32_t)jpg_len, decoded, (uint32_t)out_alloc, &out_size);
    if (is_gray) {
        /* 规避 IDF esp_driver_jpeg 灰度解码置位 no_color_conversion 后不复位导致后续 YUV444 彩色封面异常 */
        jpeg_del_decoder_engine(s_hw_jpeg);
        s_hw_jpeg = nullptr;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HW JPEG decode failed: %s (%lux%lu)",
                 esp_err_to_name(err), (unsigned long)origin_w, (unsigned long)origin_h);
        heap_caps_free(decoded);
        return false;
    }

    uint16_t *dst16 = reinterpret_cast<uint16_t *>(dst_rgb565);
    int crop_w = origin_w;
    int crop_h = origin_h;
    if ((uint64_t)origin_w * (uint64_t)COVER_H > (uint64_t)COVER_W * (uint64_t)origin_h) {
        crop_w = (origin_h * COVER_W) / COVER_H;
    } else {
        crop_h = (origin_w * COVER_H) / COVER_W;
    }
    if (crop_w < 1) crop_w = 1;
    if (crop_w > origin_w) crop_w = origin_w;
    if (crop_h < 1) crop_h = 1;
    if (crop_h > origin_h) crop_h = origin_h;
    const int sx0 = (origin_w - crop_w) / 2;
    const int sy0 = (origin_h - crop_h) / 2;

    if (is_gray) {
        for (int y = 0; y < COVER_H; ++y) {
            int sy = sy0 + (y * crop_h) / COVER_H;
            const uint8_t *srow = decoded + sy * stride_w;
            uint16_t *drow = dst16 + y * COVER_W;
            for (int x = 0; x < COVER_W; ++x) {
                int sx = sx0 + (x * crop_w) / COVER_W;
                uint8_t g = srow[sx];
                drow[x] = (uint16_t)(((uint16_t)(g >> 3) << 11) |
                                     ((uint16_t)(g >> 2) << 5) |
                                     (uint16_t)(g >> 3));
            }
        }
    } else {
        const uint16_t *src16 = reinterpret_cast<const uint16_t *>(decoded);
        if (origin_w >= COVER_W && origin_h >= COVER_H &&
            origin_w <= COVER_W + 40 && origin_h <= COVER_H + 40) {
            int cx0 = (origin_w - COVER_W) / 2;
            int cy0 = (origin_h - COVER_H) / 2;
            for (int y = 0; y < COVER_H; ++y) {
                memcpy(dst16 + y * COVER_W, src16 + (cy0 + y) * stride_w + cx0, COVER_W * 2);
            }
        } else {
            for (int y = 0; y < COVER_H; ++y) {
                int sy = sy0 + (y * crop_h) / COVER_H;
                const uint16_t *srow = src16 + sy * stride_w;
                uint16_t *drow = dst16 + y * COVER_W;
                for (int x = 0; x < COVER_W; ++x) {
                    int sx = sx0 + (x * crop_w) / COVER_W;
                    drow[x] = srow[sx];
                }
            }
        }
    }

    heap_caps_free(decoded);
    return true;
}

static bool http_download_binary(const std::string &url, uint8_t **out_buf, size_t *out_len,
                                 size_t max_bytes = 384 * 1024, int timeout_ms = 8000)
{
    *out_buf = nullptr;
    *out_len = 0;
    ensure_wifi_fast();

    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = timeout_ms;
    cfg.buffer_size = 4096;
    cfg.buffer_size_tx = 1024;
    cfg.user_agent = BROWSER_UA;
    cfg.max_redirection_count = 3;

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    if (esp_http_client_open(cli, 0) != ESP_OK) {
        esp_http_client_cleanup(cli);
        return false;
    }
    int64_t clen = esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    if (status != 200 || (clen > 0 && (size_t)clen > max_bytes)) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return false;
    }

    size_t cap = (clen > 0 && (size_t)clen <= max_bytes) ? (size_t)clen : max_bytes;
    size_t alloc_cap = (cap + 63U) & ~63U;
    uint8_t *buf = (uint8_t *)heap_caps_aligned_alloc(
        64, alloc_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return false;
    }

    size_t got = 0;
    int empty_reads = 0;
    int64_t start_us = esp_timer_get_time();
    while (got < cap) {
        int r = esp_http_client_read(cli, (char *)buf + got, (int)(cap - got));
        if (r < 0) { got = 0; break; }
        if (r == 0) {
            if (esp_http_client_is_complete_data_received(cli)) break;
            if (++empty_reads >= 20 || (esp_timer_get_time() - start_us) > 12000000LL) {
                got = 0;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }
        empty_reads = 0;
        got += (size_t)r;
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);

    if (got < 512) {
        heap_caps_free(buf);
        return false;
    }
    *out_buf = buf;
    *out_len = got;
    return true;
}

static std::string lookup_qq_album_mid(const std::string &title, const std::string &artist)
{
    std::string q = title;
    if (!artist.empty() && artist != "本地曲库" && artist != "未知歌手") {
        q += " " + artist;
    }
    std::string url = std::string(QQ_MUSIC_BASE) + "/search/search_by_type?keyword=" +
                      url_encode(q) + "&search_type=0&num=1&page=1";
    std::string resp;
    if (direct_https_get(url, resp, 5000) != 200 || resp.empty()) return "";

    cJSON *root = cJSON_Parse(resp.c_str());
    if (!root) return "";
    std::string mid;
    cJSON *data = cJSON_GetObjectItem(root, "data");
    cJSON *arr = data ? cJSON_GetObjectItem(data, "song") : nullptr;
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0) {
        cJSON *it = cJSON_GetArrayItem(arr, 0);
        cJSON *jalbum = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "album") : nullptr;
        cJSON *jalm = cJSON_IsObject(jalbum) ? cJSON_GetObjectItem(jalbum, "mid") : nullptr;
        if (cJSON_IsString(jalm) && jalm->valuestring) mid = jalm->valuestring;
    }
    cJSON_Delete(root);
    return mid;
}

static void cover_worker_task(void *)
{
    static uint8_t *s_cover_io_vbuf = nullptr;
    if (!s_cover_io_vbuf) {
        s_cover_io_vbuf = (uint8_t *)heap_caps_aligned_alloc(
            64, 8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }

    while (true) {
        xSemaphoreTake(s_cover_sem, pdMS_TO_TICKS(250));

        uint32_t gen = 0;
        std::string title, artist, album_mid, key;
        bool has_job = false;

        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (s_cover_exit) {
            xSemaphoreGive(s_mtx);
            break;
        }
        if (s_cover_pending) {
            has_job = true;
            s_cover_pending = false;
            gen = s_cover_req_gen;
            title = s_cover_req_title;
            artist = s_cover_req_artist;
            album_mid = s_cover_req_album_mid;
            key = s_cover_req_key;
        }
        xSemaphoreGive(s_mtx);
        if (!has_job) continue;

        uint8_t *jpg = nullptr;
        size_t jpg_len = 0;
        bool sd_ok = board_sdcard_is_mounted();
        std::string cache_dir = std::string(MUSIC_DIR_SD) + "/.covers";
        std::string cache_path = cache_dir + "/" + key + ".jpg";

        /* 1) 优先读 TF 卡离线缓存 /sdcard/music/.covers/<key>.jpg（64B 对齐 PSRAM + 8KB setvbuf） */
        if (sd_ok) {
            struct stat st = {};
            if (stat(cache_path.c_str(), &st) == 0 && st.st_size >= 512 && st.st_size <= 393216) {
                FILE *fp = fopen(cache_path.c_str(), "rb");
                if (fp) {
                    if (s_cover_io_vbuf) {
                        setvbuf(fp, (char *)s_cover_io_vbuf, _IOFBF, 8192);
                    }
                    size_t fsz = (size_t)st.st_size;
                    size_t alloc_sz = (fsz + 63U) & ~63U;
                    uint8_t *buf = (uint8_t *)heap_caps_aligned_alloc(
                        64, alloc_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    size_t got = 0;
                    if (buf) {
                        while (got < fsz) {
                            size_t chunk = std::min<size_t>(4096, fsz - got);
                            size_t n = fread(buf + got, 1, chunk, fp);
                            if (n == 0) break;
                            got += n;
                        }
                    }
                    if (buf && got == fsz && buf[0] == 0xFF && buf[1] == 0xD8) {
                        jpg = buf;
                        jpg_len = fsz;
                    } else if (buf) {
                        heap_caps_free(buf);
                    }
                    fclose(fp);
                }
            }
        }

        /* 2) 未命中缓存时：必要时查 QQ album.mid 并下载 500x500（回退 300x300）JPEG */
        bool from_cache = (jpg != nullptr);
        if (!jpg) {
            if (album_mid.empty()) {
                album_mid = lookup_qq_album_mid(title, artist);
            }
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            bool stale = (gen != s_cover_req_gen || s_cover_exit);
            xSemaphoreGive(s_mtx);
            if (!stale && !album_mid.empty()) {
                std::string u500 = "http://y.gtimg.cn/music/photo_new/T002R500x500M000" + album_mid + ".jpg";
                if (!http_download_binary(u500, &jpg, &jpg_len)) {
                    std::string u300 = "http://y.gtimg.cn/music/photo_new/T002R300x300M000" + album_mid + ".jpg";
                    http_download_binary(u300, &jpg, &jpg_len);
                }
                if (jpg && !(jpg_len >= 4 && jpg[0] == 0xFF && jpg[1] == 0xD8)) {
                    heap_caps_free(jpg);
                    jpg = nullptr;
                    jpg_len = 0;
                }
            }
        }

        xSemaphoreTake(s_mtx, portMAX_DELAY);
        bool stale = (gen != s_cover_req_gen || s_cover_exit || !s_service_ready);
        int write_slot = 1 - s_cover_active_slot;
        xSemaphoreGive(s_mtx);

        bool decoded_ok = false;
        if (!stale && jpg && ensure_cover_buffers()) {
            bool dec_res = decode_jpeg_to_cover_rgb565(jpg, jpg_len, s_cover_buf[write_slot]);
            if (!dec_res && !from_cache && !album_mid.empty()) {
                heap_caps_free(jpg);
                jpg = nullptr;
                jpg_len = 0;
                std::string u300 = "http://y.gtimg.cn/music/photo_new/T002R300x300M000" + album_mid + ".jpg";
                if (http_download_binary(u300, &jpg, &jpg_len) && jpg && jpg_len >= 4 &&
                    jpg[0] == 0xFF && jpg[1] == 0xD8) {
                    dec_res = decode_jpeg_to_cover_rgb565(jpg, jpg_len, s_cover_buf[write_slot]);
                }
            }
            if (dec_res) {
                if (!from_cache && sd_ok && jpg && jpg_len >= 512) {
                    ensure_sd_music_dir();
                    struct stat cst = {};
                    if (stat(cache_dir.c_str(), &cst) != 0) mkdir(cache_dir.c_str(), 0755);
                    std::string tmp_path = cache_path + ".tmp";
                    FILE *fp = fopen(tmp_path.c_str(), "wb");
                    if (fp) {
                        if (s_cover_io_vbuf) {
                            setvbuf(fp, (char *)s_cover_io_vbuf, _IOFBF, 8192);
                        }
                        size_t put = 0;
                        bool ok = true;
                        while (put < jpg_len) {
                            size_t chunk = std::min<size_t>(4096, jpg_len - put);
                            if (fwrite(jpg + put, 1, chunk, fp) != chunk) {
                                ok = false;
                                break;
                            }
                            put += chunk;
                        }
                        if (fclose(fp) != 0) ok = false;
                        if (ok) {
                            unlink(cache_path.c_str());
                            rename(tmp_path.c_str(), cache_path.c_str());
                        } else {
                            unlink(tmp_path.c_str());
                        }
                    }
                }
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                if (gen == s_cover_req_gen && !s_cover_exit && s_service_ready) {
                    s_cover_active_slot = write_slot;
                    s_cover_has_art = true;
                    s_cover_loaded_key = key;
                    s_cover_rev++;
                    decoded_ok = true;
                    ESP_LOGI(TAG, "Album cover ready: %s (slot=%d, jpg=%uB, dma_free=%uB)",
                             key.c_str(), write_slot, (unsigned)jpg_len,
                             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA));
                }
                xSemaphoreGive(s_mtx);
            }
        }
        if (!decoded_ok && !stale) {
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (gen == s_cover_req_gen && !s_cover_exit && s_service_ready) {
                s_cover_loaded_key.clear();
                if (s_cover_has_art) {
                    s_cover_has_art = false;
                    s_cover_rev++;
                }
            }
            xSemaphoreGive(s_mtx);
        }
        if (jpg) heap_caps_free(jpg);
    }

    s_cover_task_handle = nullptr;
    board_psram_task_exit();
}

/* -------------------------------------------------------------------------- */
/* 本地曲库扫描、TF 卡容量查询 & 删除                                          */
/* -------------------------------------------------------------------------- */
void rescanLocal(bool allow_spiffs)
{
    std::vector<LocalTrack> list;
    bool sd_ok = board_sdcard_is_mounted() || (board_sdcard_mount() == ESP_OK);
    uint64_t tot_mb = 0, free_mb = 0;

    if (sd_ok) {
        ensure_sd_music_dir();
        uint64_t total_b = 0, free_b = 0;
        if (esp_vfs_fat_info(BOARD_SD_MOUNT_POINT, &total_b, &free_b) == ESP_OK) {
            tot_mb = total_b / (1024ULL * 1024ULL);
            free_mb = free_b / (1024ULL * 1024ULL);
        }
        DIR *dir = opendir(MUSIC_DIR_SD);
        if (dir) {
            struct dirent *ent;
            while ((ent = readdir(dir)) != nullptr) {
                if (ent->d_name[0] == '.' || !has_audio_ext(ent->d_name)) continue;
                LocalTrack t;
                t.filename = ent->d_name;
                t.path = std::string(MUSIC_DIR_SD) + "/" + ent->d_name;
                t.on_sd = true;
                struct stat st = {};
                if (stat(t.path.c_str(), &st) == 0) t.size_bytes = (size_t)st.st_size;
                split_title_artist(t.filename, t.title, t.artist);
                list.push_back(std::move(t));
            }
            closedir(dir);
        }
    }
    if (list.empty() && allow_spiffs) {
        DIR *dir = opendir(MUSIC_DIR_SPIFFS);
        if (dir) {
            struct dirent *ent;
            while ((ent = readdir(dir)) != nullptr) {
                if (ent->d_name[0] == '.' || !has_audio_ext(ent->d_name)) continue;
                LocalTrack t;
                t.filename = ent->d_name;
                t.path = std::string(MUSIC_DIR_SPIFFS) + "/" + ent->d_name;
                t.on_sd = false;
                struct stat st = {};
                if (stat(t.path.c_str(), &st) == 0) t.size_bytes = (size_t)st.st_size;
                split_title_artist(t.filename, t.title, t.artist);
                list.push_back(std::move(t));
            }
            closedir(dir);
        }
    }
    std::sort(list.begin(), list.end(), [](const LocalTrack &a, const LocalTrack &b) {
        return a.filename < b.filename;
    });

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_sd_total_mb = tot_mb;
    s_sd_free_mb = free_mb;
    std::string cur_path;
    if (s_src_kind == SourceKind::LOCAL && s_active_local_idx >= 0 &&
        s_active_local_idx < (int)s_local.size()) {
        cur_path = s_local[s_active_local_idx].path;
    }
    s_local = std::move(list);
    s_active_local_idx = -1;
    if (!cur_path.empty()) {
        for (int i = 0; i < (int)s_local.size(); ++i) {
            if (s_local[i].path == cur_path) { s_active_local_idx = i; break; }
        }
    }
    for (auto &nt : s_net) nt.saved_local = file_exists_on_sd(nt.filename);
    s_local_rev++;
    s_net_rev++;
    xSemaphoreGive(s_mtx);
}

bool deleteLocalTrack(int idx)
{
    LocalTrack target;
    bool was_playing_target = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (idx < 0 || idx >= (int)s_local.size()) { xSemaphoreGive(s_mtx); return false; }
    target = s_local[idx];
    if (!target.on_sd) {
        push_toast_locked("内置示例曲目只读，不可删除", false);
        xSemaphoreGive(s_mtx);
        return false;
    }
    was_playing_target = (s_src_kind == SourceKind::LOCAL && s_active_local_idx == idx);
    if (was_playing_target) {
        s_suppress_auto_next.store(true, std::memory_order_release);
        s_playing = false;
        s_paused = false;
        s_active_local_idx = -1;
        s_src_kind = SourceKind::NONE;
        s_now_title.clear();
        s_now_artist.clear();
        s_now_badge.clear();
        sync_global_now_playing_locked();
    }
    xSemaphoreGive(s_mtx);

    if (was_playing_target) {
        svc_simple_ctrl("Stop");
        vTaskDelay(pdMS_TO_TICKS(100));  /* 等 Stop 生效再 unlink，保留 */
        /* 不在此清零：删除后 s_src_kind=NONE 本就不在 auto-next 判据内，抑制保持到下次起播 */
    }
    if (unlink(target.path.c_str()) != 0) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        push_toast_locked("删除失败", false);
        xSemaphoreGive(s_mtx);
        return false;
    }
    rescanLocal(false);
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    push_toast_locked("已删除：" + target.title, true);
    xSemaphoreGive(s_mtx);
    return true;
}

/* -------------------------------------------------------------------------- */
/* 加载 10 套直连 MP3 电台（优先读 /sdcard/music/radios.json，回退内置列表）     */
/* -------------------------------------------------------------------------- */
void loadRadios()
{
    std::vector<RadioStation> list;
    if (board_sdcard_is_mounted()) {
        std::string rpath = std::string(MUSIC_DIR_SD) + "/radios.json";
        FILE *fp = fopen(rpath.c_str(), "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END);
            long sz = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            if (sz > 10 && sz < 32768) {
                std::string buf((size_t)sz, '\0');
                fread(buf.data(), 1, (size_t)sz, fp);
                cJSON *root = cJSON_Parse(buf.c_str());
                cJSON *arr = cJSON_IsArray(root) ? root : (root ? cJSON_GetObjectItem(root, "radios") : nullptr);
                if (cJSON_IsArray(arr)) {
                    int n = cJSON_GetArraySize(arr);
                    for (int i = 0; i < n && i < 30; ++i) {
                        cJSON *it = cJSON_GetArrayItem(arr, i);
                        cJSON *jid = cJSON_GetObjectItem(it, "id");
                        cJSON *jnm = cJSON_GetObjectItem(it, "name");
                        cJSON *jsb = cJSON_GetObjectItem(it, "sub");
                        cJSON *jur = cJSON_GetObjectItem(it, "url");
                        if (cJSON_IsString(jnm) && cJSON_IsString(jur)) {
                            RadioStation r;
                            r.id = cJSON_IsString(jid) ? jid->valuestring : ("r" + std::to_string(i));
                            r.name = jnm->valuestring;
                            r.sub = cJSON_IsString(jsb) ? jsb->valuestring : "TF 卡自定义 · 直连 MP3";
                            r.url = jur->valuestring;
                            list.push_back(std::move(r));
                        }
                    }
                }
                if (root) cJSON_Delete(root);
            }
            fclose(fp);
        }
    }
    if (list.empty()) {
        for (const auto &b : BUILTIN_RADIOS) {
            list.push_back({b.id, b.name, b.sub, b.url});
        }
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_radios = std::move(list);
    s_radio_rev++;
    xSemaphoreGive(s_mtx);
}

/* -------------------------------------------------------------------------- */
/* 生命周期：init / shutdown                                                   */
/* -------------------------------------------------------------------------- */
static const board_music_mcp_ops_t &get_music_mcp_ops();

/* hal_glue 的 Playback::stop() 钩子实现：无锁、不拿 s_mtx、不回调进 HAL。
   覆盖「小智直接调 Service.AudioPlayback.Stop」这条绕过 mcp_control 的外部路径。
   解除点唯一：onPlaybackStateChanged("Playing")。 */
static void on_explicit_playback_stop()
{
    /* 显式 Stop 既是「抑制 auto-next」也是「本轮播控动作」——后者保证走
       Service.AudioPlayback.Stop（绕过 mcp_control）时 TTS 说完仍能立即 Sleep，
       不必干等 34~38 秒的 AFE WakeEnd。两个标志均为原子，全程无锁。 */
    s_suppress_auto_next.store(true, std::memory_order_release);
    s_music_action_this_turn.store(true, std::memory_order_release);
}

void noteExplicitStop() { on_explicit_playback_stop(); }

bool init()
{
    if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
    if (!s_adv_sem) s_adv_sem = xSemaphoreCreateBinary();
    if (!s_cover_sem) s_cover_sem = xSemaphoreCreateBinary();

    /* 注册显式 Stop 钩子（幂等：函数指针重复赋值无副作用） */
    glue::set_playback_stop_hook(&on_explicit_playback_stop);

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_service_ready) { xSemaphoreGive(s_mtx); return true; }
    xSemaphoreGive(s_mtx);

    /* AudioPlayback service owns board_player_init() in Brookesia 0.8 */
    s_volume = board_codec_volume_get();
    if (s_volume <= 0 || s_volume > 100) s_volume = 75;
    board_codec_volume_set(s_volume, nullptr);

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_service_ready = true;
    s_adv_exit = false;
    s_cover_exit = false;
    xSemaphoreGive(s_mtx);

    if (!s_adv_task) {
        board_psram_task_create(background_monitor_task, "music_mon", 8192, nullptr, 4, &s_adv_task, tskNO_AFFINITY);
    }
    if (!s_cover_task_handle) {
        board_psram_task_create(cover_worker_task, "music_cover", 16384, nullptr, 3,
                                &s_cover_task_handle, tskNO_AFFINITY);
    }

    /* 启动 48 kHz 全双工「你好小智」常驻唤醒 + 小智云端 MCP 搜歌下载引擎（异步拉起，零阻塞 LVGL！） */
    return true;
}

void shutdown()
{
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_service_ready) { xSemaphoreGive(s_mtx); return; }
    s_service_ready = false;
    s_adv_exit = true;
    s_cover_exit = true;
    s_suppress_auto_next.store(true, std::memory_order_release);
    s_voice_stop_req = true;
    s_sleep_end_us = 0;
    s_sleep_total_min = 0;
    s_playing = false;
    s_paused = false;
    s_src_kind = SourceKind::NONE;
    s_active_local_idx = -1;
    s_active_net_idx = -1;
    s_active_radio_id.clear();
    s_now_title.clear();
    s_now_artist.clear();
    s_now_badge.clear();
    s_dl_state = DlState::IDLE;
    s_dl_track_idx = -1;
    s_fast_fail_streak = 0;
    clear_cover_locked();
    abort_active_streams_locked();
    sync_global_now_playing_locked();
    xSemaphoreGive(s_mtx);

    if (s_adv_sem) xSemaphoreGive(s_adv_sem);
    if (s_cover_sem) xSemaphoreGive(s_cover_sem);
    /* 必须先停播放器再停 music_xz（保证 audio 回调退出后才销毁 AFE） */
    svc_simple_ctrl("Stop");
    /* 等下载/电台/封面/监控任务真正退出再释放播放器/codec，防 use-after-free */
    for (int i = 0; i < 400 && (s_dl_task_handle != nullptr || s_radio_task_handle != nullptr ||
                                s_cover_task_handle != nullptr || s_adv_task != nullptr); ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    board_music_set_now_playing(false, "");
}

bool isRunning() { return s_service_ready; }

/* -------------------------------------------------------------------------- */
/* 播放控制 & 实用设置（睡眠定时 / 屏幕亮度）                                   */
/* -------------------------------------------------------------------------- */
static void prepare_codec_for_music()
{
    int cur_vol = board_codec_volume_get();
    if (cur_vol >= 0 && cur_vol <= 100) s_volume = cur_vol;
    if (board_audio_is_duplex_48k_mode()) {
        /* 48 kHz 全双工总线已打开且 ES7210 正在持续监听「你好小智」，只设音量不重开总线！ */
        board_codec_volume_set(s_volume, nullptr);
        board_codec_request_mute(s_volume == 0);
        return;
    }
    board_codec_init();
    board_codec_volume_set(s_volume, nullptr);
    board_codec_request_mute(s_volume == 0);
}

static bool play_local_internal(int idx, const std::string &album_mid_hint, bool reset_streak)
{
    LocalTrack t;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_service_ready || idx < 0 || idx >= (int)s_local.size()) {
        xSemaphoreGive(s_mtx);
        return false;
    }
    if (reset_streak) s_fast_fail_streak = 0;
    t = s_local[idx];
    s_suppress_auto_next.store(true, std::memory_order_release);
    abort_active_streams_locked();
    s_src_kind = SourceKind::LOCAL;
    s_active_local_idx = idx;
    s_active_net_idx = -1;
    s_active_radio_id.clear();
    s_now_title = t.title;
    s_now_artist = t.artist;
    s_now_badge = t.on_sd ? "TF 卡 · /sdcard/music" : "内置示例 · /spiffs/music";
    s_est_total_ms = (t.size_bytes > 0) ? (uint32_t)((t.size_bytes * 8ULL) / 320ULL) : 210000;
    s_playing = true;
    s_paused = false;
    request_cover_locked(t.title, t.artist, album_mid_hint, strip_audio_ext(t.filename));
    sync_global_now_playing_locked();
    xSemaphoreGive(s_mtx);

    prepare_codec_for_music();
    esp_err_t ret = svc_play_url(std::string("file://") + t.path) ? ESP_OK : ESP_FAIL;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (ret != ESP_OK) {
        /* 失败才解除抑制，保住「解码失败连跳下一首」机制；成功路径统一由 Playing 事件解除，
           避免 interrupt 产生的 Idle 晚于此处清零而误触发 auto-next。 */
        s_suppress_auto_next.store(false, std::memory_order_release);
        s_playing = false;
        push_toast_locked("播放失败：" + t.title, false);
        sync_global_now_playing_locked();
    }
    xSemaphoreGive(s_mtx);
    return ret == ESP_OK;
}

bool playLocalIndex(int idx)
{
    return play_local_internal(idx, "", true);
}

void togglePlayPause()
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
    } else {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        int cnt = (int)s_local.size();
        int cur = s_active_local_idx;
        xSemaphoreGive(s_mtx);
        if (cnt > 0) playLocalIndex((cur >= 0 && cur < cnt) ? cur : 0);
    }
}

void playNext()
{
    std::string target_radio;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    SourceKind kind = s_src_kind;
    PlayMode mode = s_play_mode;
    int lcnt = (int)s_local.size(), lidx = s_active_local_idx;
    int rcnt = (int)s_radios.size();
    std::string rid = s_active_radio_id;
    if (kind == SourceKind::RADIO && rcnt > 0) {
        int cur = 0;
        for (int i = 0; i < rcnt; ++i) if (s_radios[i].id == rid) { cur = i; break; }
        target_radio = s_radios[(cur + 1) % rcnt].id;
    }
    xSemaphoreGive(s_mtx);

    if (!target_radio.empty()) {
        playRadioById(target_radio);
        return;
    }
    if (lcnt > 0) {
        int nxt = (mode == PlayMode::SHUFFLE && lcnt > 1)
                      ? (int)(esp_random() % (uint32_t)lcnt)
                      : ((lidx + 1 + lcnt) % lcnt);
        playLocalIndex(nxt);
    }
}

void playPrev()
{
    std::string target_radio;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    SourceKind kind = s_src_kind;
    int lcnt = (int)s_local.size(), lidx = s_active_local_idx;
    int rcnt = (int)s_radios.size();
    std::string rid = s_active_radio_id;
    if (kind == SourceKind::RADIO && rcnt > 0) {
        int cur = 0;
        for (int i = 0; i < rcnt; ++i) if (s_radios[i].id == rid) { cur = i; break; }
        target_radio = s_radios[(cur - 1 + rcnt) % rcnt].id;
    }
    xSemaphoreGive(s_mtx);

    if (!target_radio.empty()) {
        playRadioById(target_radio);
        return;
    }
    if (lcnt > 0) playLocalIndex((lidx <= 0) ? (lcnt - 1) : (lidx - 1));
}

void cyclePlayMode()
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_play_mode = static_cast<PlayMode>(((int)s_play_mode + 1) % 3);
    xSemaphoreGive(s_mtx);
}

void setVolume(int vol)
{
    vol = std::clamp(vol, 0, 100);
    s_volume = vol;
    board_codec_volume_set(vol, nullptr);
    board_codec_request_mute(vol == 0);
    svc_set_volume(vol);
}
int getVolume()
{
    int cur_vol = board_codec_volume_get();
    if (cur_vol >= 0 && cur_vol <= 100) s_volume = cur_vol;
    return s_volume;
}

void setSleepTimerMinutes(int minutes)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (minutes <= 0) {
        s_sleep_total_min = 0;
        s_sleep_end_us = 0;
        push_toast_locked("已关闭睡眠定时", true);
    } else {
        s_sleep_total_min = minutes;
        s_sleep_end_us = esp_timer_get_time() + (int64_t)minutes * 60LL * 1000000LL;
        push_toast_locked("已设睡眠定时：" + std::to_string(minutes) + " 分钟后停播", true);
    }
    xSemaphoreGive(s_mtx);
}

void setBrightness(int pct)
{
    pct = std::clamp(pct, 10, 100);
    s_brightness = pct;
    board_display_brightness_set(pct);
}
int getBrightness() { return s_brightness; }

/* -------------------------------------------------------------------------- */
/* 平板独立直连外网搜歌：QQ 音乐自建 API（NAS，绿钻登录态服务端持久化）         */
/* -------------------------------------------------------------------------- */
static bool fetch_qq_search(const std::string &query, std::vector<NetTrack> &out)
{
    out.clear();
    std::string url = std::string(QQ_MUSIC_BASE) + "/search/search_by_type?keyword=" +
                      url_encode(query) + "&search_type=0&num=8&page=1";
    std::string resp;
    int st = direct_https_get(url, resp, 12000);
    if (st != 200 || resp.empty()) return false;

    cJSON *root = cJSON_Parse(resp.c_str());
    if (!root) return false;
    cJSON *data = cJSON_GetObjectItem(root, "data");
    cJSON *arr = data ? cJSON_GetObjectItem(data, "song") : nullptr;
    if (!cJSON_IsArray(arr)) { cJSON_Delete(root); return false; }

    int n = cJSON_GetArraySize(arr);
    for (int i = 0; i < n && i < 10; ++i) {
        cJSON *it = cJSON_GetArrayItem(arr, i);
        if (!cJSON_IsObject(it)) continue;
        cJSON *jmid = cJSON_GetObjectItem(it, "mid");
        cJSON *jnm = cJSON_GetObjectItem(it, "name");
        cJSON *jsinger = cJSON_GetObjectItem(it, "singer");
        cJSON *jalbum = cJSON_GetObjectItem(it, "album");
        if (!cJSON_IsString(jmid) || !cJSON_IsString(jnm)) continue;

        NetTrack t;
        t.id = jmid->valuestring;          /* QQ 歌曲 mid，取链用 */
        if (t.id.empty()) continue;
        t.source = "qq";
        t.title = jnm->valuestring;
        if (cJSON_IsArray(jsinger)) {
            int an = cJSON_GetArraySize(jsinger);
            for (int k = 0; k < an; ++k) {
                cJSON *a = cJSON_GetArrayItem(jsinger, k);
                cJSON *anm = cJSON_IsObject(a) ? cJSON_GetObjectItem(a, "name") : nullptr;
                if (cJSON_IsString(anm)) {
                    if (!t.artist.empty()) t.artist += "/";
                    t.artist += anm->valuestring;
                }
            }
        }
        if (t.artist.empty()) t.artist = "未知歌手";
        if (cJSON_IsObject(jalbum)) {
            cJSON *jaln = cJSON_GetObjectItem(jalbum, "name");
            if (cJSON_IsString(jaln)) t.album = jaln->valuestring;
            cJSON *jalm = cJSON_GetObjectItem(jalbum, "mid");
            if (cJSON_IsString(jalm) && jalm->valuestring) t.album_mid = jalm->valuestring;
        }
        t.display = t.title + " - " + t.artist;
        t.filename = sanitize_filename(t.display);
        t.bitrate = 320;
        t.score = score_track(query, t.title, t.artist, i);
        t.saved_local = file_exists_on_sd(t.filename);
        out.push_back(std::move(t));
    }
    cJSON_Delete(root);

    std::sort(out.begin(), out.end(), [](const NetTrack &a, const NetTrack &b) {
        return a.score > b.score;
    });
    return !out.empty();
}

struct SearchJobArg {
    std::string query;
    bool auto_play_best;
};

static void search_task(void *arg)
{
    SearchJobArg *job = static_cast<SearchJobArg *>(arg);
    std::vector<NetTrack> parsed;
    const char *used_prov = "QQ音乐";
    fetch_qq_search(job->query, parsed);

    bool do_auto = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_search_busy = false;
    if (!parsed.empty()) {
        s_search_status = std::string("独立直连 · ") + used_prov + " · 共 " + std::to_string(parsed.size()) + " 个版本";
        s_net = std::move(parsed);
        s_dl_track_idx = -1;
        s_dl_state = DlState::IDLE;
        do_auto = job->auto_play_best;
    } else {
        s_search_status = "未搜到「" + job->query + "」· 请检查平板 Wi-Fi";
        push_toast_locked("未搜到匹配歌曲", false);
    }
    s_net_rev++;
    xSemaphoreGive(s_mtx);

    if (do_auto) {
        startDownloadAndPlayNetTrack(0);
    }
    delete job;
    board_psram_task_exit();
}

void startSearchAsync(const std::string &query, bool auto_play_best)
{
    if (query.empty()) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_search_busy = true;
    s_search_status = "平板直连外网搜索「" + query + "」…";
    s_req_switch_tab = 1;
    s_net_rev++;
    xSemaphoreGive(s_mtx);

    auto *job = new SearchJobArg{query, auto_play_best};
    if (board_psram_task_create(search_task, "music_search", 16384, job, 4, nullptr, tskNO_AFFINITY) != pdPASS) {
        delete job;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_search_busy = false;
        s_search_status = "搜索任务创建失败";
        xSemaphoreGive(s_mtx);
    }
}

/* -------------------------------------------------------------------------- */
/* QQ 音乐 CDN 节点（缓存 sip[0]，12h TTL + 失败自动刷新）                     */
/* -------------------------------------------------------------------------- */
static std::string s_qq_cdn;
static int64_t s_qq_cdn_ts_us = 0;
static constexpr int64_t QQ_CDN_TTL_US = 12LL * 3600LL * 1000000LL;

static void qq_cdn_invalidate()
{
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_qq_cdn.clear();
    s_qq_cdn_ts_us = 0;
    xSemaphoreGive(s_mtx);
}

static std::string qq_cdn_host()
{
    if (s_mtx) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (!s_qq_cdn.empty() && (esp_timer_get_time() - s_qq_cdn_ts_us) < QQ_CDN_TTL_US) {
            std::string cached = s_qq_cdn;
            xSemaphoreGive(s_mtx);
            return cached;
        }
        xSemaphoreGive(s_mtx);
    }
    std::string resp;
    std::string fetched;
    int st = direct_https_get(std::string(QQ_MUSIC_BASE) + "/song/get_cdn_dispatch", resp, 12000);
    if (st == 200 && !resp.empty()) {
        cJSON *root = cJSON_Parse(resp.c_str());
        if (root) {
            cJSON *data = cJSON_GetObjectItem(root, "data");
            cJSON *sip = data ? cJSON_GetObjectItem(data, "sip") : nullptr;
            if (cJSON_IsArray(sip) && cJSON_GetArraySize(sip) > 0) {
                cJSON *first = cJSON_GetArrayItem(sip, 0);
                if (cJSON_IsString(first) && first->valuestring) fetched = first->valuestring;
            }
            cJSON_Delete(root);
        }
    }
    if (!fetched.empty() && s_mtx) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_qq_cdn = fetched;
        s_qq_cdn_ts_us = esp_timer_get_time();
        xSemaphoreGive(s_mtx);
    }
    return fetched;
}

/* -------------------------------------------------------------------------- */
/* 平板独立直连边下边播 + 原子落盘 /sdcard/music/<name>.mp3                     */
/* -------------------------------------------------------------------------- */
struct DlJobArg {
    NetTrack track;
    int net_idx;
    uint32_t gen;
};

static void download_and_stream_task(void *arg)
{
    DlJobArg *job = static_cast<DlJobArg *>(arg);
    ensure_wifi_fast();

    esp_http_client_handle_t cli = nullptr;
    PsramDlStream *st = nullptr;
    FILE *part_fp = nullptr;
    uint8_t *part_vbuf = nullptr;
    std::string part_path, final_path;
    bool playback_started = false;
    bool ok = false;
    std::string err_msg;

    do {
        /* 1) 向 NAS QQ 音乐 API 取 320kbps MP3 直链（file_type=12=M800），再拼 CDN 节点 */
        std::string meta_url = std::string(QQ_MUSIC_BASE) + "/song/" + url_encode(job->track.id) +
                               "/url?file_type=12";
        std::string meta_resp;
        int mst = direct_https_get(meta_url, meta_resp, 12000);
        if (mst != 200 || meta_resp.empty()) {
            err_msg = "获取直链失败 (HTTP " + std::to_string(mst) + ")";
            break;
        }
        std::string purl;
        cJSON *mroot = cJSON_Parse(meta_resp.c_str());
        if (mroot) {
            cJSON *mdata = cJSON_GetObjectItem(mroot, "data");
            cJSON *marr = mdata ? cJSON_GetObjectItem(mdata, "data") : nullptr;
            if (cJSON_IsArray(marr) && cJSON_GetArraySize(marr) > 0) {
                cJSON *row = cJSON_GetArrayItem(marr, 0);
                cJSON *jresult = cJSON_GetObjectItem(row, "result");
                cJSON *jpurl = cJSON_GetObjectItem(row, "purl");
                int result = cJSON_IsNumber(jresult) ? (int)jresult->valuedouble : -1;
                if (result == 0 && cJSON_IsString(jpurl)) purl = jpurl->valuestring;
            }
            cJSON_Delete(mroot);
        }
        if (purl.empty()) {
            err_msg = "暂无播放权限（绿钻到期或需重新扫码登录）";
            break;
        }
        std::string cdn = qq_cdn_host();
        if (cdn.empty()) {
            err_msg = "获取 CDN 节点失败";
            break;
        }
        std::string audio_url = cdn + purl;
        ESP_LOGI(TAG, "QQ 320k MP3 URL ready for %s", job->track.display.c_str());

        /* 2) 直连 MP3 CDN 边下边播 + 落盘 */
        esp_http_client_config_t cfg = {};
        cfg.url = audio_url.c_str();
        cfg.method = HTTP_METHOD_GET;
        cfg.timeout_ms = 25000;
        cfg.buffer_size = 16384;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.user_agent = BROWSER_UA;
        cfg.max_redirection_count = 5;

        cli = esp_http_client_init(&cfg);
        if (!cli || esp_http_client_open(cli, 0) != ESP_OK) {
            qq_cdn_invalidate();
            err_msg = "音频直链连接失败";
            break;
        }
        int64_t clen = esp_http_client_fetch_headers(cli);
        int status = esp_http_client_get_status_code(cli);
        ESP_LOGI(TAG, "DL dbg: CDN status=%d clen=%lld", status, (long long)clen);
        if (status != 200) {
            if (status == 403 || status == 404 || status >= 500) qq_cdn_invalidate();
            err_msg = "音频 CDN HTTP " + std::to_string(status);
            break;
        }
        size_t total_expected = (clen > 0) ? (size_t)clen : 0;

        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (job->gen != s_stream_gen || !s_service_ready) { xSemaphoreGive(s_mtx); break; }
        s_dl_total = total_expected;
        s_dl_bytes = 0;
        s_dl_percent = 2;
        s_est_total_ms = (total_expected > 0)
                             ? (uint32_t)((total_expected * 8ULL) / (uint32_t)(job->track.bitrate > 0 ? job->track.bitrate : 320))
                             : 220000;
        xSemaphoreGive(s_mtx);

        if (board_sdcard_is_mounted() || board_sdcard_mount() == ESP_OK) {
            ensure_sd_music_dir();
            final_path = std::string(MUSIC_DIR_SD) + "/" + job->track.filename;
            part_path = final_path + ".part";
            part_fp = fopen(part_path.c_str(), "wb");
            if (part_fp) {
                part_vbuf = (uint8_t *)heap_caps_aligned_alloc(64, 16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (part_vbuf) setvbuf(part_fp, (char *)part_vbuf, _IOFBF, 16384);
            }
        }
        if (!part_fp) {
            err_msg = "TF 卡未挂载或不可写";
            break;
        }

        uint8_t *io_buf = (uint8_t *)heap_caps_aligned_alloc(64, 16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!io_buf) { err_msg = "IO 缓冲不足"; break; }

        size_t cur_written = 0;
        uint32_t dbg_n = 0;
        while (true) {
            if (!s_service_ready || job->gen != s_stream_gen) { ok = false; break; }
            int r = esp_http_client_read(cli, (char *)io_buf, 16384);
            if (r < 0) { err_msg = "下载中断"; break; }
            if (r == 0) {
                ok = (cur_written > 4096);
                if (!ok) err_msg = "音频流为空";
                break;
            }
            if (fwrite(io_buf, 1, (size_t)r, part_fp) != (size_t)r) {
                err_msg = "写入 TF 卡失败";
                break;
            }
            cur_written += (size_t)r;

            int pct = (total_expected > 0)
                          ? (int)((cur_written * 100ULL) / total_expected)
                          : (int)std::min<size_t>(95, cur_written / 40960);
            pct = std::clamp(pct, 2, 99);
            if ((++dbg_n % 64) == 1) {
                ESP_LOGI(TAG, "DL progress: %u / %lld (%d%%)", (unsigned)cur_written, (long long)clen, pct);
            }
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (job->gen == s_stream_gen) { s_dl_bytes = cur_written; s_dl_percent = pct; }
            xSemaphoreGive(s_mtx);
        }
        heap_caps_free(io_buf);
    } while (0);

    if (cli) { esp_http_client_close(cli); esp_http_client_cleanup(cli); }
    bool saved_sd = false;
    if (part_fp) {
        fclose(part_fp);
        if (part_vbuf) { heap_caps_free(part_vbuf); part_vbuf = nullptr; }
        if (ok && job->gen == s_stream_gen && s_service_ready) {
            unlink(final_path.c_str());
            if (rename(part_path.c_str(), final_path.c_str()) == 0) saved_sd = true;
            else unlink(part_path.c_str());
        } else {
            unlink(part_path.c_str());
        }
    }

    if (ok && saved_sd) {
        rescanLocal(false);   /* PSRAM 栈任务禁扫 /spiffs：内部 flash 关 cache 触发栈断言崩溃 */
        int saved_idx = -1;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        for (int i = 0; i < (int)s_local.size(); ++i) {
            if (s_local[i].filename == job->track.filename) { saved_idx = i; break; }
        }
        bool start_now = false;
        if (job->gen == s_stream_gen && s_service_ready) {
            s_dl_percent = 100;
            s_dl_state = DlState::DONE_HOLD;
            s_dl_done_us = esp_timer_get_time();
            if (job->net_idx >= 0 && job->net_idx < (int)s_net.size() &&
                s_net[job->net_idx].id == job->track.id) {
                s_net[job->net_idx].saved_local = true;
            }
            s_now_badge = "已存 TF 卡 · 本地播放";
            push_toast_locked("下载完成", true);
            s_net_rev++;
            /* 不在此清零：随后起播的 Playing 事件统一解除，避免 interrupt 的 Idle 晚到误触发 */
            s_xz_triggered_dl = false;
            bool voice_hold = (s_xz_paused_music || s_voice_suspended_music);
            if (voice_hold) {
                s_xz_pending = PendingXzAction::PLAY_LOCAL;
                s_xz_pending_idx = (saved_idx >= 0) ? saved_idx : 0;
            } else {
                s_src_kind = SourceKind::LOCAL;
                s_active_local_idx = saved_idx;
                s_active_net_idx = -1;
                s_active_radio_id.clear();
                s_now_title = job->track.title;
                s_now_artist = job->track.artist;
                s_playing = true;
                s_paused = false;
                sync_global_now_playing_locked();
                start_now = true;
            }
        }
        xSemaphoreGive(s_mtx);
        if (start_now) {
            prepare_codec_for_music();
            ESP_LOGI(TAG, "DL complete, starting AudioPlayback: %s", final_path.c_str());
            svc_play_url(std::string("file://") + final_path);
        }
    } else {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (job->gen == s_stream_gen) {
            s_suppress_auto_next.store(false, std::memory_order_release);
            s_xz_triggered_dl = false;
            if (!playback_started) {
                s_playing = false;
                sync_global_now_playing_locked();
            }
            if (!err_msg.empty()) {
                s_dl_state = DlState::ERROR;
                s_dl_error = err_msg;
                push_toast_locked("下载失败：" + err_msg, false);
                s_net_rev++;
            }
        }
        xSemaphoreGive(s_mtx);
    }

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool should_unmute = (job->gen == s_stream_gen && s_service_ready && s_volume > 0);
    if (s_dl_task_handle == xTaskGetCurrentTaskHandle()) {
        s_dl_task_handle = nullptr;
    }
    xSemaphoreGive(s_mtx);

    if (should_unmute) board_codec_mute_set(false);
    delete job;
    board_psram_task_exit();
}

void startDownloadAndPlayNetTrack(int net_idx)
{
    NetTrack t;
    uint32_t gen = 0;
    int local_match_idx = -1;

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_service_ready || net_idx < 0 || net_idx >= (int)s_net.size()) {
        s_xz_triggered_dl = false;  /* 早退不建下载任务，必须复位门控标志 */
        xSemaphoreGive(s_mtx);
        return;
    }
    t = s_net[net_idx];
    if (file_exists_on_sd(t.filename)) {
        for (int i = 0; i < (int)s_local.size(); ++i) {
            if (s_local[i].filename == t.filename) { local_match_idx = i; break; }
        }
    }
    if (local_match_idx >= 0) {
        s_net[net_idx].saved_local = true;
        s_active_net_idx = net_idx;
        push_toast_locked("已在 TF 卡中，直接播放", true);
        s_net_rev++;
        /* 修正#1a：与 mcp_play_local 同构——处于小智 Awake 会话中一律挂起到 Slept，
           绝不在轮内（TTS 期间）抢播。s_xz_paused_music 由 suspendForXiaozhi() 无条件置位
           （与 was_playing 无关），语义即「会话中」，第一轮也为 true。
           s_xz_triggered_dl 不在此清零，改由 onXiaozhiTurnFinished()（Slept）统一清。 */
        bool in_xz_session = s_xz_paused_music;
        if (in_xz_session) {
            s_xz_pending = PendingXzAction::PLAY_LOCAL;
            s_xz_pending_idx = local_match_idx;
        }
        xSemaphoreGive(s_mtx);
        if (!in_xz_session) play_local_internal(local_match_idx, t.album_mid, true);
        return;
    }

    s_fast_fail_streak = 0;
    s_suppress_auto_next.store(true, std::memory_order_release);
    abort_active_streams_locked();
    gen = s_stream_gen;
    s_src_kind = SourceKind::NET_STREAM_DL;
    s_active_net_idx = net_idx;
    s_active_local_idx = -1;
    s_active_radio_id.clear();
    s_now_title = t.title;
    s_now_artist = t.artist;
    s_now_badge = "平板直连 · 边下边播";
    s_dl_state = DlState::DOWNLOADING;
    s_dl_track_idx = net_idx;
    s_dl_percent = 2;
    s_dl_bytes = 0;
    s_dl_total = 0;
    s_dl_error.clear();
    s_playing = true;
    s_paused = false;
    s_net_rev++;
    request_cover_locked(t.title, t.artist, t.album_mid, strip_audio_ext(t.filename));
    sync_global_now_playing_locked();
    xSemaphoreGive(s_mtx);

    board_codec_request_mute(true); /* 非阻塞请求切歌过渡静音，严禁在 LVGL 线程同步写 codec I2C */
    svc_simple_ctrl("Stop");

    /* 等旧下载任务完全退出（最多 1s），避免新旧任务栈/缓冲叠加耗尽内存 */
    for (int i = 0; i < 100; ++i) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        bool running = (s_dl_task_handle != nullptr);
        xSemaphoreGive(s_mtx);
        if (!running) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    auto *job = new DlJobArg{t, net_idx, gen};
    TaskHandle_t new_handle = nullptr;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    BaseType_t create_ok = (job->gen == s_stream_gen && s_service_ready)
        ? board_psram_task_create(download_and_stream_task, "music_dl", 16384, job, 5,
                                  &new_handle, tskNO_AFFINITY)
        : pdFAIL;
    if (create_ok == pdPASS) {
        s_dl_task_handle = new_handle;
        xSemaphoreGive(s_mtx);
    } else {
        if (job->gen == s_stream_gen) {
            s_suppress_auto_next.store(false, std::memory_order_release);
            s_playing = false;
            s_dl_state = DlState::ERROR;
            s_xz_triggered_dl = false;  /* 任务没建起来，同样不会有下载任务来复位 */
            push_toast_locked("下载任务创建失败", false);
            sync_global_now_playing_locked();
        }
        xSemaphoreGive(s_mtx);
        delete job;
        board_codec_request_mute(false);
    }
}

/* -------------------------------------------------------------------------- */
/* 平板直连 MP3 FM 电台直播（无需主机 ffmpeg）                                  */
/* -------------------------------------------------------------------------- */
struct RadioJobArg {
    RadioStation st;
    uint32_t gen;
};

static size_t parse_mp3_frame_len(const uint8_t *h, size_t avail, uint8_t *out_ver, uint8_t *out_sr_idx)
{
    if (avail < 4) return 0;
    if (h[0] != 0xFF || (h[1] != 0xFB && h[1] != 0xF3 && h[1] != 0xF2)) return 0;

    uint8_t ver  = (h[1] >> 3) & 0x03;  /* 3=MPEG1, 2=MPEG2 */
    uint8_t br_i = (h[2] >> 4) & 0x0F;
    uint8_t sr_i = (h[2] >> 2) & 0x03;
    uint8_t pad  = (h[2] >> 1) & 0x01;
    if (br_i == 0 || br_i == 15 || sr_i == 3) return 0;

    static constexpr uint16_t BR_V1_L3[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static constexpr uint16_t BR_V2_L3[16] = {0,  8, 16, 24, 32, 40, 48, 56,  64,  80,  96, 112, 128, 144, 160, 0};
    static constexpr uint32_t SR_V1[4]     = {44100, 48000, 32000, 0};
    static constexpr uint32_t SR_V2[4]     = {22050, 24000, 16000, 0};

    uint32_t flen = 0;
    if (ver == 3) {
        uint32_t br = BR_V1_L3[br_i];
        uint32_t sr = SR_V1[sr_i];
        if (!br || !sr) return 0;
        flen = (144000U * br) / sr + pad;
    } else if (ver == 2) {
        uint32_t br = BR_V2_L3[br_i];
        uint32_t sr = SR_V2[sr_i];
        if (!br || !sr) return 0;
        flen = (72000U * br) / sr + pad;
    } else {
        return 0;
    }
    if (flen < 24 || flen > 2048) return 0;
    if (out_ver) *out_ver = ver;
    if (out_sr_idx) *out_sr_idx = sr_i;
    return (size_t)flen;
}

static bool find_mp3_stream_sync(const uint8_t *buf, size_t len, size_t *out_off)
{
    if (len >= 10 && memcmp(buf, "ID3", 3) == 0 &&
        buf[3] != 0xFF && buf[4] != 0xFF &&
        ((buf[6] | buf[7] | buf[8] | buf[9]) & 0x80U) == 0) {
        if (out_off) *out_off = 0;
        return true;
    }
    for (size_t i = 0; i + 4 <= len; ++i) {
        uint8_t ver1 = 0, sr1 = 0;
        size_t flen1 = parse_mp3_frame_len(buf + i, len - i, &ver1, &sr1);
        if (flen1 > 0 && i + flen1 + 4 <= len) {
            uint8_t ver2 = 0, sr2 = 0;
            size_t flen2 = parse_mp3_frame_len(buf + i + flen1, len - (i + flen1), &ver2, &sr2);
            if (flen2 > 0 && ver2 == ver1 && sr2 == sr1) {
                if (out_off) *out_off = i;
                return true;
            }
        }
    }
    return false;
}

static void radio_stream_task(void *arg)
{
    RadioJobArg *job = static_cast<RadioJobArg *>(arg);
    ensure_wifi_fast();

    ESP_LOGI(TAG, "Direct FM tune: %s -> %s", job->st.name.c_str(), job->st.url.c_str());

    esp_http_client_config_t cfg = {};
    cfg.url = job->st.url.c_str();
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = 8000;  /* 冷启动 DNS/边缘节点建连允许 8s，HTTP 200 后下调为 3s 流读超时 */
    cfg.buffer_size = 8192;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.user_agent = BROWSER_UA;
    cfg.max_redirection_count = 5;

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    PsramRadioStream *rs = nullptr;
    uint8_t *chunk = nullptr;
    uint8_t *sync_buf = nullptr;
    bool started = false;
    std::string err_msg;

    do {
        if (!cli) {
            err_msg = "电台直连失败，请检查 Wi-Fi";
            break;
        }

        bool stale = false;
        bool opened = false;
        for (int attempt = 0; attempt < 2; ++attempt) {
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            stale = (job->gen != s_stream_gen || !s_service_ready);
            xSemaphoreGive(s_mtx);
            if (stale) break;

            if (esp_http_client_open(cli, 0) == ESP_OK) {
                opened = true;
                break;
            }
            ESP_LOGW(TAG, "Direct FM connect attempt %d failed, retrying...", attempt + 1);
            esp_http_client_close(cli);
            if (attempt == 0) {
                vTaskDelay(pdMS_TO_TICKS(150));
            }
        }
        if (stale) break;
        if (!opened) {
            err_msg = "电台连接超时，请稍后重试";
            break;
        }

        esp_http_client_fetch_headers(cli);
        int status = esp_http_client_get_status_code(cli);
        if (status != 200) {
            err_msg = "电台暂不可用 (HTTP " + std::to_string(status) + ")";
            break;
        }
        esp_http_client_set_timeout_ms(cli, 3000);  /* 切台时快速中断读阻塞 */
        rs = radio_stream_create();
        if (!rs) { err_msg = "PSRAM 缓冲不足"; break; }

        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (job->gen != s_stream_gen || !s_service_ready) { xSemaphoreGive(s_mtx); break; }
        radio_stream_addref(rs);
        s_cur_radio_stream = rs;
        xSemaphoreGive(s_mtx);

        chunk = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        sync_buf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!chunk || !sync_buf) { err_msg = "缓冲内存不足"; break; }

        size_t total_rx = 0;
        bool synced = false;
        size_t sync_len = 0;
        size_t discarded_pre_sync = 0;
        int empty_reads = 0;

        while (!rs->aborted && s_service_ready) {
            size_t to_read = synced ? 4096 : (4096 - sync_len);
            if (to_read == 0) to_read = 1024;
            int r = esp_http_client_read(cli, (char *)chunk, (int)to_read);
            if (r < 0) { err_msg = "电台流断开"; break; }
            if (r == 0) {
                if (esp_http_client_is_complete_data_received(cli)) break;
                if (++empty_reads >= 5) { err_msg = "电台流超时断开"; break; }
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            empty_reads = 0;

            if (!synced) {
                memcpy(sync_buf + sync_len, chunk, (size_t)r);
                sync_len += (size_t)r;

                size_t sync_off = 0;
                if (find_mp3_stream_sync(sync_buf, sync_len, &sync_off)) {
                    synced = true;
                    ESP_LOGI(TAG, "Direct FM MP3 sync locked: skipped %u bytes (hdr=%02x %02x %02x %02x)",
                             (unsigned)(discarded_pre_sync + sync_off),
                             sync_buf[sync_off], sync_buf[sync_off + 1],
                             sync_buf[sync_off + 2], sync_buf[sync_off + 3]);
                    size_t push_len = sync_len - sync_off;
                    if (!radio_stream_push(rs, sync_buf + sync_off, push_len)) break;
                    total_rx += push_len;
                } else {
                    if (sync_len >= 4096) {
                        size_t keep = 1024;
                        discarded_pre_sync += sync_len - keep;
                        memmove(sync_buf, sync_buf + (sync_len - keep), keep);
                        sync_len = keep;
                    }
                    if (discarded_pre_sync > 32768) {
                        err_msg = "电台流非 MP3 格式";
                        break;
                    }
                    continue;
                }
            } else {
                if (!radio_stream_push(rs, chunk, (size_t)r)) break;
                total_rx += (size_t)r;
            }

            if (!started && synced && total_rx >= 12288 && !rs->aborted) {
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                bool voice_hold = (s_xz_paused_music || s_voice_suspended_music || job->gen != s_stream_gen || !s_service_ready);
                xSemaphoreGive(s_mtx);
                if (voice_hold) {
                    err_msg = "语音通话占用，已取消电台开播";
                    break;
                }
                started = true;
                prepare_codec_for_music();
                radio_stream_addref(rs);
                FILE *vfp = funopen(rs, radio_readfn, nullptr, radio_seekfn, radio_closefn);
                if (vfp) {
                    xSemaphoreTake(s_mtx, portMAX_DELAY);
                    s_suppress_auto_next.store(true, std::memory_order_release);
                    xSemaphoreGive(s_mtx);
                    esp_err_t pr = svc_play_url(job->st.url) ? ESP_OK : ESP_FAIL;
                    /* 单点关闭：radio_closefn 内部已经 abort + release（引用计数 −1，可能立即 free）。
                       错误分支不得再次 fclose，否则对已释放的 stream 二次释放（UAF / 堆破坏）。 */
                    fclose(vfp);
                    vfp = nullptr;
                    xSemaphoreTake(s_mtx, portMAX_DELAY);
                    s_suppress_auto_next.store(false, std::memory_order_release);
                    xSemaphoreGive(s_mtx);
                    ESP_LOGI(TAG, "Direct FM playback started: %s (pr=%d, buffered=%u)",
                             job->st.name.c_str(), (int)pr, (unsigned)total_rx);
                    if (pr != ESP_OK) {
                        err_msg = "电台解码启动失败";
                        started = false;
                        break;
                    }
                } else {
                    radio_stream_release(rs);
                    err_msg = "电台流句柄创建失败";
                    started = false;
                    break;
                }
            }
        }
    } while (0);

    if (sync_buf) heap_caps_free(sync_buf);
    if (chunk) heap_caps_free(chunk);
    if (rs) {
        xSemaphoreTake(rs->lock, portMAX_DELAY);
        rs->eof = true;
        xSemaphoreGive(rs->lock);
        xSemaphoreGive(rs->rd_sem);
        radio_stream_release(rs);
    }
    if (cli) { esp_http_client_close(cli); esp_http_client_cleanup(cli); }

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_radio_task_handle == xTaskGetCurrentTaskHandle()) {
        s_radio_task_handle = nullptr;
    }
    bool active_gen = (job->gen == s_stream_gen);
    if (!started && active_gen) {
        s_suppress_auto_next.store(false, std::memory_order_release);
        s_playing = false;
        if (!err_msg.empty()) push_toast_locked(err_msg, false);
        sync_global_now_playing_locked();
    } else if (started && active_gen && !rs->aborted && !err_msg.empty()) {
        s_playing = false;
        push_toast_locked(err_msg, false);
        sync_global_now_playing_locked();
    }
    bool should_unmute = (!started && active_gen && s_service_ready && s_volume > 0);
    xSemaphoreGive(s_mtx);

    if (should_unmute) {
        board_codec_mute_set(false);
    }
    delete job;
    board_psram_task_exit();
}

void playRadioById(const std::string &station_id)
{
    RadioStation target;
    bool found = false;
    uint32_t gen = 0;

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_service_ready) { xSemaphoreGive(s_mtx); return; }
    for (const auto &r : s_radios) {
        if (r.id == station_id) { target = r; found = true; break; }
    }
    if (!found || target.url.empty()) {
        push_toast_locked("未找到电台流地址", false);
        xSemaphoreGive(s_mtx);
        return;
    }
    s_fast_fail_streak = 0;
    s_suppress_auto_next.store(true, std::memory_order_release);
    abort_active_streams_locked();
    gen = s_stream_gen;
    s_src_kind = SourceKind::RADIO;
    s_active_radio_id = target.id;
    s_active_local_idx = -1;
    s_active_net_idx = -1;
    s_now_title = target.name;
    s_now_artist = target.sub;
    s_now_badge = "FM 直播 · 平板直连 MP3";
    s_est_total_ms = 0;
    s_playing = true;
    s_paused = false;
    s_radio_rev++;
    clear_cover_locked();
    sync_global_now_playing_locked();
    xSemaphoreGive(s_mtx);

    board_codec_request_mute(true); /* 非阻塞切台静音过渡 */
    svc_simple_ctrl("Stop");

    for (int i = 0; i < 30; ++i) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        bool running = (s_radio_task_handle != nullptr);
        xSemaphoreGive(s_mtx);
        if (!running) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    auto *job = new RadioJobArg{target, gen};
    TaskHandle_t new_handle = nullptr;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    BaseType_t ok = (job->gen == s_stream_gen && s_service_ready)
        ? board_psram_task_create(radio_stream_task, "music_radio", 16384, job, 5,
                                  &new_handle, tskNO_AFFINITY)
        : pdFAIL;
    if (ok == pdPASS) {
        s_radio_task_handle = new_handle;
        xSemaphoreGive(s_mtx);
    } else {
        if (job->gen == s_stream_gen) {
            s_suppress_auto_next.store(false, std::memory_order_release);
            s_playing = false;
            push_toast_locked("电台启动失败", false);
            sync_global_now_playing_locked();
        }
        xSemaphoreGive(s_mtx);
        delete job;
        board_codec_request_mute(false);
    }
}

/* -------------------------------------------------------------------------- */
/* 小智 AI 全双工挂起/恢复 & 5 个官方 MCP 音乐工具（100% 零主机独立运行！）      */
/* -------------------------------------------------------------------------- */

void suspendForXiaozhi()
{
    /* 轮次起点无条件清零（必须在任何 early-return 之前）：Stop 钩子也会在 Slept
       处理期间的切歌 interrupt 触发，若不清会把锁存残留到下一轮，误 Sleep 纯闲聊。 */
    s_music_action_this_turn.store(false, std::memory_order_release);
    if (!s_mtx) return;
    bool was_playing = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_service_ready) { xSemaphoreGive(s_mtx); return; }
    if (!s_xz_paused_music) {
        s_xz_paused_music = true;
        was_playing = (audio_player_get_state() == AUDIO_PLAYER_STATE_PLAYING);
        s_was_playing_before_xz = was_playing;
        s_xz_pending = PendingXzAction::NONE;
        s_xz_pending_idx = -1;
        s_xz_pending_str.clear();
        if (was_playing) {
            s_playing = false;
            s_paused = true;
            sync_global_now_playing_locked();
        }
    }
    xSemaphoreGive(s_mtx);

    /* 只暂停音乐解码，绝不关闭 48 kHz 全双工 ES8311/ES7210 总线！ */
    if (was_playing) {
        svc_simple_ctrl("Pause");
    }
}

bool hasPendingXzAction()
{
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool has = (s_xz_pending != PendingXzAction::NONE) || s_xz_triggered_dl;
    xSemaphoreGive(s_mtx);
    return has;
}

bool hasMusicActionThisTurn()
{
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool has = s_music_action_this_turn.load(std::memory_order_acquire);
    xSemaphoreGive(s_mtx);
    return has;
}

void onXiaozhiTurnFinished()
{
    if (!s_mtx) return;
    PendingXzAction act = PendingXzAction::NONE;
    int idx = -1;
    std::string str;
    bool resume_prev = false;

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_voice_suspended_music) {
        s_xz_paused_music = false;
        s_was_playing_before_xz = false;
        s_xz_pending = PendingXzAction::NONE;
        s_xz_pending_idx = -1;
        s_xz_pending_str.clear();
        s_music_action_this_turn.store(false, std::memory_order_release);  /* 回合级锁存只在 Slept 清（含早退分支） */
        s_xz_triggered_dl = false;
        xSemaphoreGive(s_mtx);
        return;
    }
    act = s_xz_pending;
    idx = s_xz_pending_idx;
    str = s_xz_pending_str;
    s_xz_pending = PendingXzAction::NONE;
    s_xz_pending_idx = -1;
    s_xz_pending_str.clear();
    /* Resume 的唯一控制点（main.cpp 的 Slept 分支不再另发一套，消灭双头 Resume）。
       门控：① 本轮无播控动作（停止/暂停/切歌都不该恢复旧歌）
             ② 底层确实仍处于 PAUSE —— 消灭「过时 Resume」：显式 Stop 后底层已 IDLE、
                或新歌已起播底层已 PLAYING 时都不再发（实测 289551 / 186486 脱节根因）。 */
    resume_prev = s_xz_paused_music && s_was_playing_before_xz &&
                  (act == PendingXzAction::NONE) && !s_music_action_this_turn.load(std::memory_order_acquire) &&
                  (audio_player_get_state() == AUDIO_PLAYER_STATE_PAUSE);
    s_xz_paused_music = false;
    s_was_playing_before_xz = false;
    s_music_action_this_turn.store(false, std::memory_order_release);  /* 回合级锁存只在 Slept 清零 */
    s_xz_triggered_dl = false;         /* 捷径挂起后不再由下载任务复位，统一在此清 */
    xSemaphoreGive(s_mtx);

    switch (act) {
    case PendingXzAction::DL_NET_TRACK:
        if (idx >= 0) startDownloadAndPlayNetTrack(idx);
        break;
    case PendingXzAction::PLAY_RADIO:
        if (!str.empty()) playRadioById(str);
        break;
    case PendingXzAction::PLAY_LOCAL:
        if (idx >= 0) playLocalIndex(idx);
        break;
    case PendingXzAction::CTRL_NEXT:
        playNext();
        break;
    case PendingXzAction::CTRL_PREV:
        playPrev();
        break;
    case PendingXzAction::CTRL_PAUSE:
        svc_simple_ctrl("Pause");
        break;
    case PendingXzAction::CTRL_STOP:
        /* 抑制 auto-next 必须在异步 Stop 之前置位，且**不在此清零** ——
           Idle 回调晚到（实测 +8ms），统一由 onPlaybackStateChanged("Playing") 解除。 */
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_suppress_auto_next.store(true, std::memory_order_release);
        xSemaphoreGive(s_mtx);
        svc_simple_ctrl("Stop");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        abort_active_streams_locked();
        s_playing = false;
        s_paused = false;
        sync_global_now_playing_locked();
        xSemaphoreGive(s_mtx);
        break;
    case PendingXzAction::CTRL_RESUME:
        if (audio_player_get_state() == AUDIO_PLAYER_STATE_PAUSE) {
            prepare_codec_for_music();
            svc_simple_ctrl("Resume");
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            s_playing = true; s_paused = false; sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
        }
        break;
    case PendingXzAction::NONE:
        if (resume_prev) {
            svc_simple_ctrl("Resume");
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            s_playing = true; s_paused = false; sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
        }
        break;
    }
}

static bool mcp_search_and_download(const char *query, char *reply_buf, size_t reply_cap)
{
    if (!query || !query[0]) {
        snprintf(reply_buf, reply_cap, "需要歌名或歌手关键词");
        return false;
    }
    if (!isRunning()) init();
    std::string q = query;
    ESP_LOGI(TAG, "MCP self.music.search_and_download(%s)", q.c_str());

    std::vector<NetTrack> parsed;
    const char *used_prov = "QQ音乐";
    fetch_qq_search(q, parsed);
    if (parsed.empty()) {
        snprintf(reply_buf, reply_cap, "抱歉，没有搜索到《%s》的可播放音源。", q.c_str());
        return false;
    }

    std::string top_disp = parsed[0].display;
    size_t cnt = parsed.size();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_net = std::move(parsed);
    s_search_status = std::string("小智点歌「") + q + "」· " + used_prov + " · " + std::to_string(cnt) + " 个版本";
    s_req_switch_tab = 1;  /* 立刻切到网络页展示全部匹配版本 */
    s_dl_track_idx = -1;
    s_dl_state = DlState::IDLE;
    s_net_rev++;
    s_xz_triggered_dl = true;
    s_music_action_this_turn.store(true, std::memory_order_release);  /* 点歌类 MCP：回合级锁存，仅 Slept 清 */
    xSemaphoreGive(s_mtx);

    /* 立刻开始后台下载到 TF 卡；播报期间若下完则挂起等小智 Slept 后立刻起播 */
    startDownloadAndPlayNetTrack(0);
    snprintf(reply_buf, reply_cap, "已找到《%s》等 %u 个版本，正在为你下载到 TF 卡并马上播放。",
             top_disp.c_str(), (unsigned)cnt);
    return true;
}

static bool mcp_play_radio(const char *station, char *reply_buf, size_t reply_cap)
{
    if (!isRunning()) init();
    std::string q = station ? station : "";
    auto radios = getRadioStations();
    if (radios.empty()) {
        snprintf(reply_buf, reply_cap, "电台列表为空");
        return false;
    }
    int best = 0;
    if (!q.empty()) {
        for (int i = 0; i < (int)radios.size(); ++i) {
            if (radios[i].name.find(q) != std::string::npos ||
                radios[i].sub.find(q) != std::string::npos ||
                q.find(radios[i].name) != std::string::npos) {
                best = i;
                break;
            }
        }
        if (q.find("101") != std::string::npos) {
            for (int i = 0; i < (int)radios.size(); ++i) if (radios[i].id == "sh_101") { best = i; break; }
        } else if (q.find("广东") != std::string::npos) {
            for (int i = 0; i < (int)radios.size(); ++i) if (radios[i].id == "gd_music") { best = i; break; }
        } else if (q.find("江苏") != std::string::npos) {
            for (int i = 0; i < (int)radios.size(); ++i) if (radios[i].id == "js_classic") { best = i; break; }
        } else if (q.find("湖南") != std::string::npos || q.find("芒果") != std::string::npos) {
            for (int i = 0; i < (int)radios.size(); ++i) if (radios[i].id == "hn_mango") { best = i; break; }
        } else if (q.find("陕西") != std::string::npos || q.find("1055") != std::string::npos) {
            for (int i = 0; i < (int)radios.size(); ++i) if (radios[i].id == "sx_1055") { best = i; break; }
        }
    }
    std::string sid = radios[best].id;
    std::string sname = radios[best].name;
    bool in_xz_turn = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_req_switch_tab = 2;
    in_xz_turn = s_xz_paused_music;
    s_music_action_this_turn.store(true, std::memory_order_release);  /* 播控类 MCP：回合级锁存，仅 Slept 清 */
    if (in_xz_turn) {
        s_xz_pending = PendingXzAction::PLAY_RADIO;
        s_xz_pending_str = sid;
    }
    xSemaphoreGive(s_mtx);

    if (!in_xz_turn) playRadioById(sid);
    snprintf(reply_buf, reply_cap, "好的，马上为你接通《%s》直连 FM 直播。", sname.c_str());
    return true;
}

static bool mcp_play_local(const char *query, char *reply_buf, size_t reply_cap)
{
    if (!isRunning()) init();
    auto tracks = getLocalTracks();
    if (tracks.empty()) {
        rescanLocal(false);
        tracks = getLocalTracks();
    }
    if (tracks.empty()) {
        snprintf(reply_buf, reply_cap, "TF 卡本地暂无曲目，可以让我在线搜索下载。");
        return false;
    }
    std::string q = query ? to_lower_ascii(query) : "";
    int match = 0;
    bool matched = q.empty();
    if (!q.empty()) {
        for (int i = 0; i < (int)tracks.size(); ++i) {
            if (to_lower_ascii(tracks[i].filename).find(q) != std::string::npos ||
                to_lower_ascii(tracks[i].title).find(q) != std::string::npos) {
                match = i;
                matched = true;
                break;
            }
        }
    }
    if (!matched) {
        snprintf(reply_buf, reply_cap, "TF 卡本地未找到《%s》，可以让我在线搜索下载。", query);
        return false;
    }
    bool in_xz_turn = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_req_switch_tab = 0;
    in_xz_turn = s_xz_paused_music;
    s_music_action_this_turn.store(true, std::memory_order_release);  /* 点歌类 MCP：回合级锁存，仅 Slept 清 */
    if (in_xz_turn) {
        s_xz_pending = PendingXzAction::PLAY_LOCAL;
        s_xz_pending_idx = match;
    }
    xSemaphoreGive(s_mtx);

    if (!in_xz_turn) playLocalIndex(match);
    snprintf(reply_buf, reply_cap, "好的，马上播放本地歌曲《%s》。", tracks[match].title.c_str());
    return true;
}

static bool mcp_control(const char *action, char *reply_buf, size_t reply_cap)
{
    if (!isRunning()) init();
    std::string a = action ? to_lower_ascii(action) : "";
    PendingXzAction act = PendingXzAction::NONE;
    const char *msg = "已执行音乐控制";
    if (a == "next") { act = PendingXzAction::CTRL_NEXT; msg = "好的，切换下一首。"; }
    else if (a == "prev") { act = PendingXzAction::CTRL_PREV; msg = "好的，切换上一首。"; }
    else if (a == "pause") { act = PendingXzAction::CTRL_PAUSE; msg = "已暂停播放。"; }
    else if (a == "stop") { act = PendingXzAction::CTRL_STOP; msg = "已停止播放。"; }
    else if (a == "resume" || a == "play") { act = PendingXzAction::CTRL_RESUME; msg = "好的，继续播放。"; }
    else { snprintf(reply_buf, reply_cap, "不支持的操作：%s", a.c_str()); return false; }

    bool in_xz_turn = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    in_xz_turn = s_xz_paused_music;
    s_music_action_this_turn.store(true, std::memory_order_release);  /* 播控类 MCP（next/prev/pause/stop/resume）：仅 Slept 清 */
    if (in_xz_turn) s_xz_pending = act;
    xSemaphoreGive(s_mtx);

    if (!in_xz_turn) {
        if (act == PendingXzAction::CTRL_NEXT) playNext();
        else if (act == PendingXzAction::CTRL_PREV) playPrev();
        else if (act == PendingXzAction::CTRL_PAUSE) {
            svc_simple_ctrl("Pause");
        } else if (act == PendingXzAction::CTRL_STOP) {
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            s_suppress_auto_next.store(true, std::memory_order_release);
            abort_active_streams_locked();
            s_playing = false;
            s_paused = false;
            sync_global_now_playing_locked();
            xSemaphoreGive(s_mtx);
            svc_simple_ctrl("Stop");
            /* 不在此清零：异步 Stop 的 Idle 回调晚到，统一由 Playing 解除（同 CTRL_STOP pending 分支） */
        } else if (act == PendingXzAction::CTRL_RESUME) {
            togglePlayPause();
        }
    }
    snprintf(reply_buf, reply_cap, "%s", msg);
    return true;
}

static bool mcp_list_local(char *reply_buf, size_t reply_cap)
{
    if (!isRunning()) init();
    auto tracks = getLocalTracks();
    if (tracks.empty()) {
        rescanLocal(false);
        tracks = getLocalTracks();
    }
    if (tracks.empty()) {
        snprintf(reply_buf, reply_cap, "本地曲库为空。");
        return true;
    }
    std::string out = "本地共有 " + std::to_string(tracks.size()) + " 首歌：";
    for (size_t i = 0; i < tracks.size() && i < 10; ++i) {
        if (i > 0) out += "、";
        out += tracks[i].title;
    }
    snprintf(reply_buf, reply_cap, "%s", out.c_str());
    return true;
}

void onPlaybackStateChanged(const std::string &state)
{
    if (!s_mtx) return;
    if (state == "Playing") {
        /* 抑制解除必须放在取锁之前：本行是唯一「真起播」解除点，若留在 50ms 超时锁内，
           一旦取锁失败就被静默丢弃 → suppress 永久为真、自动切歌彻底失效。 */
        s_suppress_auto_next.store(false, std::memory_order_release);
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_playing = true;
            s_paused = false;
            s_play_gen = s_stream_gen;   /* 记录本条 Playing 属于哪一代，供 Idle 归属校验 */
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
            /* 代际校验：切歌/停止都会 abort_active_streams_locked() 把 s_stream_gen++，
               所以旧曲延迟到达的 Idle 在此必然不匹配，不得驱动新曲 auto-next。 */
            bool gen_match = (s_play_gen == s_stream_gen);
            if (elapsed >= 3000) s_fast_fail_streak = 0;
            if (gen_match && !s_suppress_auto_next.load(std::memory_order_acquire) && !s_voice_suspended_music && s_service_ready &&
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
}

void onAgentVoiceState(bool voice_active)
{
    if (voice_active) {
        suspendForXiaozhi();
    } else {
        onXiaozhiTurnFinished();
    }
}

/* -------------------------------------------------------------------------- */
/* UI 快照 & 列表拷贝                                                          */
/* -------------------------------------------------------------------------- */
UiSnapshot getSnapshot()
{
    UiSnapshot snap;
    if (!s_mtx) return snap;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_dl_state == DlState::DONE_HOLD &&
        (esp_timer_get_time() - s_dl_done_us) >= 600000LL) {
        s_dl_state = DlState::DONE_CLEAN;
        s_net_rev++;
    }
    snap.service_ready = s_service_ready;
    snap.sd_mounted = board_sdcard_is_mounted();
    snap.sd_total_mb = s_sd_total_mb;
    snap.sd_free_mb = s_sd_free_mb;
    snap.playing = s_playing;
    snap.paused = s_paused;
    snap.source_kind = s_src_kind;
    snap.play_mode = s_play_mode;
    snap.now_title = s_now_title;
    snap.now_artist = s_now_artist;
    snap.now_source_badge = s_now_badge;
    snap.local_count = s_local.size();
    snap.active_local_idx = s_active_local_idx;
    snap.active_net_idx = s_active_net_idx;
    snap.active_radio_id = s_active_radio_id;
    snap.played_ms = board_audio_get_played_ms();
    snap.est_total_ms = s_est_total_ms;
    int cur_vol = board_codec_volume_get();
    if (cur_vol >= 0 && cur_vol <= 100) s_volume = cur_vol;
    snap.volume = s_volume;
    snap.brightness = s_brightness;
    snap.sleep_total_min = s_sleep_total_min;
    if (s_sleep_end_us > 0) {
        int64_t rem = (s_sleep_end_us - esp_timer_get_time()) / 1000000LL;
        snap.sleep_remain_sec = (rem > 0) ? (int)rem : 0;
    }
    snap.dl_state = s_dl_state;
    snap.dl_track_idx = s_dl_track_idx;
    snap.dl_percent = s_dl_percent;
    snap.dl_bytes = s_dl_bytes;
    snap.dl_total = s_dl_total;
    snap.dl_error = s_dl_error;
    snap.local_rev = s_local_rev;
    snap.net_rev = s_net_rev;
    snap.radio_rev = s_radio_rev;
    snap.cover_rev = s_cover_rev;
    snap.cover_has_art = s_cover_has_art;
    snap.search_busy = s_search_busy;
    snap.search_status = s_search_status;
    xSemaphoreGive(s_mtx);
    return snap;
}

const uint8_t *getCoverRgb565()
{
    if (!s_mtx) return nullptr;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    const uint8_t *ptr = (s_cover_has_art && s_cover_buf[s_cover_active_slot])
        ? s_cover_buf[s_cover_active_slot]
        : nullptr;
    xSemaphoreGive(s_mtx);
    return ptr;
}

void notifyUiTick()
{
    s_ui_ticks.fetch_add(1, std::memory_order_relaxed);
}

void setUiVisible(bool visible)
{
    s_ui_visible.store(visible, std::memory_order_relaxed);
}

void consumeUiEvents(int &switch_tab, std::string &toast_msg, bool &toast_ok, bool &open_search)
{
    switch_tab = -1;
    toast_msg.clear();
    toast_ok = true;
    open_search = false;
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    switch_tab = s_req_switch_tab;
    s_req_switch_tab = -1;
    toast_msg = s_toast_msg;
    toast_ok = s_toast_ok;
    s_toast_msg.clear();
    open_search = s_req_open_search;
    s_req_open_search = false;
    xSemaphoreGive(s_mtx);
}

std::vector<LocalTrack> getLocalTracks()
{
    std::vector<LocalTrack> out;
    if (!s_mtx) return out;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    out = s_local;
    xSemaphoreGive(s_mtx);
    return out;
}

std::vector<NetTrack> getNetTracks()
{
    std::vector<NetTrack> out;
    if (!s_mtx) return out;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    out = s_net;
    xSemaphoreGive(s_mtx);
    return out;
}

std::vector<RadioStation> getRadioStations()
{
    std::vector<RadioStation> out;
    if (!s_mtx) return out;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    out = s_radios;
    xSemaphoreGive(s_mtx);
    return out;
}

} // namespace music_svc

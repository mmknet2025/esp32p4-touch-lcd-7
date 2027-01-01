/*
 * HAL glue layer implementation. See glue_audio.hpp.
 * Mic chain (48k TDM -> 3:1 decimation -> 16k MMR -> AFE) mirrors the proven
 * music_xiaozhi.cpp capture path; Opus encode runs on a dedicated PSRAM-stack
 * task because esp_opus_enc_process needs ~40KB stack.
 *
 * SPDX-License-Identifier: MIT
 */
#include "glue_audio.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "freertos/idf_additions.h"
#include "board_audio.h"
#include "audio_player.h"
#include "encoder/impl/esp_opus_enc.h"
#include "decoder/impl/esp_opus_dec.h"
#include "brookesia/lib_utils/plugin.hpp"

static const char *TAG = "hal_glue";

using namespace esp_brookesia;

namespace glue {

// B2: 语音处理/唤醒词时序控制（agent 经 extern "C" 调用，对齐生产 start_dialogue_turn/TTS_START/finish_dialogue_turn）
static std::mutex g_enc_mtx;
static Encoder *g_active_enc = nullptr;
static std::mutex g_dec_mtx;
static Decoder *g_active_dec = nullptr;
static std::atomic<bool> g_local_playing{false};
static std::atomic<bool> g_tts_speaking{false};
static std::atomic<int64_t> g_playback_start_us{0};
static std::atomic<bool> g_chime_enabled{true};
static std::atomic<bool> g_user_mic_muted{false};   // 控制中心全局静音锁存（优先级最高）
static std::atomic<bool> g_mic_borrowed{false};     // Hermes 终端临时借麦暂停
static std::atomic<bool> g_desired_wake{true};      // 小智期望的唤醒词武装态

static void sync_encoder_gate_locked()
{
    if (!g_active_enc) return;
    const bool muted = g_user_mic_muted.load(std::memory_order_acquire);
    const bool borrowed = g_mic_borrowed.load(std::memory_order_acquire);
    const bool want_pause = muted || borrowed;
    if (want_pause) {
        g_active_enc->pause();
        if (muted) g_active_enc->set_voice_processing(false);
    } else {
        g_active_enc->resume();
    }
    g_active_enc->set_wake_word(g_desired_wake.load(std::memory_order_acquire) && !want_pause);
}

static void sync_wake_strict()
{
    std::lock_guard<std::mutex> lk(g_enc_mtx);
    if (g_active_enc) {
        g_active_enc->set_wake_word_strict(g_local_playing.load() || g_tts_speaking.load());
    }
}

extern "C" void glue_encoder_set_voice(bool on)
{
    std::lock_guard<std::mutex> lk(g_enc_mtx);
    if (g_active_enc) {
        g_active_enc->set_voice_processing(on && !g_user_mic_muted.load(std::memory_order_acquire));
    }
}
extern "C" void glue_encoder_set_wake(bool on)
{
    g_desired_wake.store(on, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_enc_mtx);
    sync_encoder_gate_locked();
}
extern "C" void glue_encoder_set_paused(bool paused)
{
    g_mic_borrowed.store(paused, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_enc_mtx);
    sync_encoder_gate_locked();
}
extern "C" void glue_set_user_mic_muted(bool muted)
{
    g_user_mic_muted.store(muted, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_enc_mtx);
    sync_encoder_gate_locked();
}
extern "C" bool glue_is_user_mic_muted(void)
{
    return g_user_mic_muted.load(std::memory_order_acquire);
}
extern "C" void glue_encoder_set_tts_speaking(bool on)
{
    g_tts_speaking.store(on);
    if (on) {
        g_playback_start_us.store(esp_timer_get_time());
    } else {
        Decoder *dec = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_dec_mtx);
            dec = g_active_dec;
        }
        if (dec) {
            dec->flush_tail();
        }
    }
    sync_wake_strict();
}

extern "C" void glue_set_chime_enabled(bool on)
{
    g_chime_enabled.store(on, std::memory_order_release);
}

extern "C" void glue_play_chime(void)
{
    {
        Decoder *dec = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_dec_mtx);
            dec = g_active_dec;
        }
        if (dec) {
            dec->discard_prebuffer();
        }
    }
    if (!g_chime_enabled.load(std::memory_order_acquire) || g_local_playing.load()) {
        return;  // 用户关闭提示音或避免与 audio_player 争抢 I2S 输出
    }
    board_codec_ensure_tts_output();

    constexpr int kRate = 48000;
    constexpr int kBlockFrames = 240;  // 5 ms @ 48 kHz
    constexpr int kToneBlocks = 15;    // 75 ms
    constexpr int kTailBlocks = 2;     // 10 ms 静音尾帧
    constexpr int kFadeFrames = 480;   // 10 ms 淡入淡出
    constexpr int kTotalToneFrames = kBlockFrames * kToneBlocks;
    constexpr float kTwoPi = 6.283185307179586f;

    int16_t buf[kBlockFrames * 2];
    int frame_idx = 0;
    size_t bw = 0;
    for (int b = 0; b < kToneBlocks; ++b) {
        for (int i = 0; i < kBlockFrames; ++i, ++frame_idx) {
            float env = 1.0f;
            if (frame_idx < kFadeFrames) {
                env = 0.5f * (1.0f - cosf(3.14159265f * frame_idx / kFadeFrames));
            } else if (frame_idx >= kTotalToneFrames - kFadeFrames) {
                int rem = kTotalToneFrames - 1 - frame_idx;
                env = 0.5f * (1.0f - cosf(3.14159265f * rem / kFadeFrames));
            }
            float t = static_cast<float>(frame_idx) / static_cast<float>(kRate);
            float sample = (0.6f * sinf(kTwoPi * 880.0f * t) + 0.4f * sinf(kTwoPi * 1320.0f * t)) * 3200.0f * env;
            int16_t s = static_cast<int16_t>(sample);
            buf[i * 2] = s;
            buf[i * 2 + 1] = s;
        }
        board_i2s_write(buf, sizeof(buf), &bw, 100);
    }
    memset(buf, 0, sizeof(buf));
    for (int b = 0; b < kTailBlocks; ++b) {
        board_i2s_write(buf, sizeof(buf), &bw, 100);
    }
}

// ===========================================================================
// CodecPlayer
// ===========================================================================
bool CodecPlayer::open(const Config &config)
{
    if (board_audio_is_duplex_48k_mode()) {
        ESP_LOGI(TAG, "CodecPlayer open skipped reclock (%lu Hz): 48k duplex bus active",
                 (unsigned long)config.sample_rate);
        return true;
    }
    i2s_slot_mode_t ch = (config.channels == 1) ? I2S_SLOT_MODE_MONO : I2S_SLOT_MODE_STEREO;
    esp_err_t err = board_codec_set_fs(config.sample_rate, config.bits, ch);
    ESP_LOGI(TAG, "CodecPlayer open %lu Hz/%u bit/%u ch -> %s",
             (unsigned long)config.sample_rate, config.bits, config.channels, esp_err_to_name(err));
    return err == ESP_OK;
}

void CodecPlayer::close()
{
    if (board_audio_is_duplex_48k_mode()) {
        return;  // 红线 6：48k 全双工期间禁调 board_codec_output_stop()
    }
    board_codec_output_stop();
}

bool CodecPlayer::set_volume(uint8_t volume)
{
    return board_codec_volume_set(volume, nullptr) == ESP_OK;
}

bool CodecPlayer::write_data(const uint8_t *data, size_t size)
{
    return board_i2s_write(const_cast<uint8_t *>(data), size, nullptr, 100) == ESP_OK;
}

// ===========================================================================
// Playback
// ===========================================================================
bool Playback::open(EventCallback callback)
{
    event_cb_ = std::move(callback);
    esp_err_t err = board_player_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Playback: board_player_init failed: %s", esp_err_to_name(err));
        return false;
    }
    board_player_register_callback(&Playback::player_cb, this);
    opened_.store(true);
    ESP_LOGI(TAG, "Playback opened");
    return true;
}

void Playback::close()
{
    if (opened_.exchange(false)) {
        board_player_del();
        ESP_LOGI(TAG, "Playback closed");
    }
}

void Playback::player_cb(audio_player_cb_ctx_t *c)
{
    auto *self = reinterpret_cast<Playback *>(c->user_ctx);
    if (!self || !self->event_cb_) return;
    using S = hal::audio::PlayState;
    switch (c->audio_event) {
    case AUDIO_PLAYER_CALLBACK_EVENT_PLAYING:
    case AUDIO_PLAYER_CALLBACK_EVENT_COMPLETED_PLAYING_NEXT:
        g_local_playing.store(true);
        g_playback_start_us.store(esp_timer_get_time());
        sync_wake_strict();
        self->event_cb_(S::Playing); break;
    case AUDIO_PLAYER_CALLBACK_EVENT_PAUSE:
        g_local_playing.store(false);
        sync_wake_strict();
        self->event_cb_(S::Paused); break;
    case AUDIO_PLAYER_CALLBACK_EVENT_IDLE:
    case AUDIO_PLAYER_CALLBACK_EVENT_SHUTDOWN:
        g_local_playing.store(false);
        sync_wake_strict();
        self->event_cb_(S::Idle); break;
    default: break;
    }
}

bool Playback::play(const std::string &url)
{
    std::string path = url;
    if (path.rfind("http://", 0) == 0 || path.rfind("https://", 0) == 0) {
        // 轻量直通流：esp_http_client + funopen（补 fetch_headers / 重定向 / TLS 证书束 / 2KB header 缓存以支持 is_mp3 SEEK_SET(0)）
        struct HttpStream {
            esp_http_client_handle_t client;
            uint8_t hdr_cache[2048];
            size_t hdr_len;
            uint64_t logical_pos;
        };
        auto *st = static_cast<HttpStream *>(
            heap_caps_calloc(1, sizeof(HttpStream), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!st) return false;
        esp_http_client_config_t cfg = {};
        cfg.url = path.c_str();
        cfg.timeout_ms = 15000;
        cfg.buffer_size = 4096;
        cfg.buffer_size_tx = 1024;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        st->client = esp_http_client_init(&cfg);
        if (!st->client) { heap_caps_free(st); return false; }

        int status = -1;
        esp_err_t err = ESP_FAIL;
        for (int redir = 0; redir < 5; ++redir) {
            err = esp_http_client_open(st->client, 0);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Playback http open failed: %s", esp_err_to_name(err));
                esp_http_client_cleanup(st->client); heap_caps_free(st);
                return false;
            }
            int64_t content_len = esp_http_client_fetch_headers(st->client);
            if (content_len < 0 && !esp_http_client_is_chunked_response(st->client)) {
                ESP_LOGE(TAG, "Playback http fetch_headers failed");
                esp_http_client_close(st->client); esp_http_client_cleanup(st->client); heap_caps_free(st);
                return false;
            }
            status = esp_http_client_get_status_code(st->client);
            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                if (esp_http_client_set_redirection(st->client) != ESP_OK) break;
                esp_http_client_close(st->client);
                continue;
            }
            break;
        }
        if (status != 200 && status != 206) {
            ESP_LOGE(TAG, "Playback http status %d", status);
            esp_http_client_close(st->client); esp_http_client_cleanup(st->client); heap_caps_free(st);
            return false;
        }
        auto readfn = [](void *cookie, char *buf, int len) -> int {
            auto *s = static_cast<HttpStream *>(cookie);
            if (!s || len <= 0) return 0;
            if (s->logical_pos < s->hdr_len) {
                size_t take = std::min(static_cast<size_t>(len), s->hdr_len - static_cast<size_t>(s->logical_pos));
                memcpy(buf, s->hdr_cache + s->logical_pos, take);
                s->logical_pos += take;
                return static_cast<int>(take);
            }
            int r = esp_http_client_read(s->client, buf, len);
            if (r > 0) {
                if (s->logical_pos == s->hdr_len && s->hdr_len < sizeof(s->hdr_cache)) {
                    size_t cache_take = std::min(static_cast<size_t>(r), sizeof(s->hdr_cache) - s->hdr_len);
                    memcpy(s->hdr_cache + s->hdr_len, buf, cache_take);
                    s->hdr_len += cache_take;
                }
                s->logical_pos += static_cast<uint64_t>(r);
            }
            return r >= 0 ? r : -1;
        };
        auto seekfn = [](void *cookie, fpos_t off, int whence) -> fpos_t {
            auto *s = static_cast<HttpStream *>(cookie);
            if (!s) return static_cast<fpos_t>(-1);
            if (whence == SEEK_CUR && off == 0) {
                return static_cast<fpos_t>(s->logical_pos);
            }
            if (whence == SEEK_SET && off >= 0 &&
                static_cast<size_t>(off) <= s->hdr_len && s->logical_pos <= s->hdr_len) {
                s->logical_pos = static_cast<uint64_t>(off);
                return off;
            }
            errno = ESPIPE;
            return static_cast<fpos_t>(-1);
        };
        auto closefn = [](void *cookie) -> int {
            auto *s = static_cast<HttpStream *>(cookie);
            esp_http_client_close(s->client);
            esp_http_client_cleanup(s->client);
            heap_caps_free(s);
            return 0;
        };
        FILE *fp = funopen(st, readfn, nullptr, seekfn, closefn);
        if (!fp) { esp_http_client_close(st->client); esp_http_client_cleanup(st->client); heap_caps_free(st); return false; }
        err = board_player_play_stream(fp, "glue_http");  // ESP_OK 时 fp 所有权移交 player
        if (err != ESP_OK) { fclose(fp); }
        ESP_LOGI(TAG, "Playback play stream %s -> %s", path.c_str(), esp_err_to_name(err));
        return err == ESP_OK;
    }
    if (path.rfind("file://", 0) == 0) {
        path = path.substr(7);
        if (!path.empty() && path[0] != '/') path = "/" + path;  // 兼容 file://spiffs/foo.mp3 与 file:///spiffs/foo.mp3
    }
    if (!path.empty() && path[0] == '/') {
        esp_err_t err = board_player_play_file(path.c_str());
        ESP_LOGI(TAG, "Playback play file %s -> %s", path.c_str(), esp_err_to_name(err));
        return err == ESP_OK;
    }
    ESP_LOGW(TAG, "Playback: 不支持的 URL: %s", url.c_str());
    return false;
}

bool Playback::pause()  { return audio_player_pause() == ESP_OK; }
bool Playback::resume() { return audio_player_resume() == ESP_OK; }

namespace {
void (*s_playback_stop_hook)(void) = nullptr;
} // namespace

void set_playback_stop_hook(void (*cb)(void)) { s_playback_stop_hook = cb; }

bool Playback::stop()
{
    /* 显式 Stop 的唯一必经点（function_stop / 切歌 interrupt），自然播完不经此处。
       先通知上层抑制 auto-next 再停底层；钩子实现必须无锁——此处处于服务同步调用链，
       回调里拿 App 侧 mutex 会重入死锁。 */
    if (s_playback_stop_hook) s_playback_stop_hook();
    return audio_player_stop() == ESP_OK;
}

// ===========================================================================
// Encoder
// ===========================================================================
namespace {
constexpr size_t RING_CAP = 32 * 1024;          // Opus 输出环形缓冲（PSRAM）
constexpr size_t PCM_FRAME_SAMPLES = 960;       // 60 ms @ 16 kHz
struct PcmChunk { int16_t samples[PCM_FRAME_SAMPLES]; };
} // namespace

Encoder::~Encoder()
{
    if (started_.load()) stop();
}

std::vector<std::string> Encoder::get_afe_wake_words()
{
    // 板级 srmodels 配置: CONFIG_SR_WN_WN9S_NIHAOXIAOZHI=y
    return {"你好小智"};
}

bool Encoder::start(const EncoderDynamicConfig &config, Callbacks callbacks)
{
    if (started_.load()) return true;
    cfg_ = config;
    cbs_ = std::move(callbacks);

    // 1. 48 kHz 全双工总线（STD 输出 + TDM 4ch 输入）
    esp_err_t err = board_codec_set_voice_fs(48000, 16);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Encoder: set_voice_fs failed: %s", esp_err_to_name(err));
        return false;
    }
    board_audio_set_duplex_48k_mode(true);

    // 2. AFE 前端（AEC + BSS + VAD + WakeNet9）
    proc_ = new esp_brookesia::apps::XiaozhiAudioProcessor();
    if (!proc_->initialize()) {
        ESP_LOGE(TAG, "Encoder: AFE initialize failed");
        delete proc_; proc_ = nullptr;
        return false;
    }
    proc_->setWakeWordCallback([this](const std::string &w) { on_wake(w); });
    proc_->setVadCallback([this](bool speaking) { on_vad(speaking); });
    proc_->setPcmFrameCallback([this](const int16_t *pcm, size_t n) { on_pcm(pcm, n); });
    proc_->enableWakeWord(true);
    proc_->enableVoiceProcessing(false);  // 空闲态 voice=false（对齐生产）；唤醒开通道后由 agent 置 true

    // 3. Opus 编码器（配置镜像 music_xiaozhi 已验收参数）
    esp_opus_enc_config_t enc = ESP_OPUS_ENC_CONFIG_DEFAULT();
    enc.sample_rate = config.general.sample_rate;
    enc.channel = ESP_AUDIO_MONO;
    enc.bits_per_sample = ESP_AUDIO_BIT16;
    enc.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS;
    enc.application_mode = ESP_OPUS_ENC_APPLICATION_AUDIO;
    enc.complexity = 0;
    enc.enable_fec = false;
    enc.enable_dtx = true;
    enc.enable_vbr = true;
    if (auto *opus = std::get_if<hal::audio::EncoderExtraConfigOpus>(&config.extra)) {
        enc.enable_vbr = opus->enable_vbr;
        if (opus->bitrate > 0) enc.bitrate = opus->bitrate;
    }
    // 对齐生产 music_xiaozhi：VBR + AUTO 码率（语音质量优先，帧长变长由 NOSPLIT 环承载）
    enc.enable_vbr = true;
    enc.bitrate = ESP_OPUS_BITRATE_AUTO;
    int in_sz = 0;
    if (esp_opus_enc_open(&enc, sizeof(enc), &opus_enc_) != ESP_AUDIO_ERR_OK ||
        esp_opus_enc_get_frame_size(opus_enc_, &in_sz, reinterpret_cast<int *>(&opus_out_bytes_)) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "Encoder: opus open failed");
        cleanup_resources();
        return false;
    }
    opus_in_bytes_ = static_cast<size_t>(in_sz);

    // 4. 环形缓冲 + PCM 队列（PSRAM）
    frame_ring_ = xRingbufferCreateWithCaps(RING_CAP, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);  // 帧对齐：一帧一 item（PSRAM 保内部 DMA）
    pcm_q_ = xQueueCreateWithCaps(8, sizeof(PcmChunk), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame_ring_ || !pcm_q_) {
        ESP_LOGE(TAG, "Encoder: PSRAM alloc failed");
        cleanup_resources();
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(g_enc_mtx);
        g_active_enc = this;
        running_.store(true);
        sync_encoder_gate_locked();
    }
    sync_wake_strict();

    wake_active_.store(false);

    // 5. 采集任务 + 编码任务（PSRAM 栈；编码需 ~40KB）
    mic_exited_.store(false);
    if (board_psram_task_create(&Encoder::mic_task_entry, "glue_mic", 12288, this, 6, &mic_task_, tskNO_AFFINITY) != pdPASS) {
        ESP_LOGE(TAG, "Encoder: mic task create failed");
        mic_exited_.store(true);
        running_.store(false);
        cleanup_resources();
        return false;
    }
    enc_exited_.store(false);
    if (board_psram_task_create(&Encoder::enc_task_entry, "glue_enc", 40960, this, 5, &enc_task_, tskNO_AFFINITY) != pdPASS) {
        ESP_LOGE(TAG, "Encoder: enc task create failed");
        enc_exited_.store(true);
        stop();
        return false;
    }

    started_.store(true);
    ESP_LOGI(TAG, "Encoder started (afe=%d, %lu Hz, wake words: 你好小智)",
             config.enable_afe, (unsigned long)config.general.sample_rate);
    return true;
}

void Encoder::on_wake(const std::string &word)
{
    constexpr int64_t AEC_CONVERGENCE_US = 1500000;
    if ((g_local_playing.load() || g_tts_speaking.load()) &&
        g_playback_start_us.load() > 0 &&
        (esp_timer_get_time() - g_playback_start_us.load()) < AEC_CONVERGENCE_US) {
        ESP_LOGI(TAG, "Encoder: ignored wake word '%s' in 1.5s AEC convergence window, re-arming WakeNet",
                 word.c_str());
        // XiaozhiAudioProcessor::handleWakeWord() 已在回调前 disable_wakenet()，丢弃分支必须立刻重武装否则永久失聪
        if (proc_) proc_->enableWakeWord(true);
        return;
    }
    ESP_LOGI(TAG, "Encoder: wake word '%s'", word.c_str());
    wake_active_.store(true);
    if (cbs_.afe_event) cbs_.afe_event(hal::audio::AfeEvent::WakeStart);
}

void Encoder::on_vad(bool speaking)
{
    vad_speaking_.store(speaking);
    // B2 离散轮次下，唤醒词武装由 agent_xiaozhi 在 AUDIO_CHANNEL_OPENED/CLOSED 统一控制
    if (cbs_.afe_event) {
        cbs_.afe_event(speaking ? hal::audio::AfeEvent::VAD_Start : hal::audio::AfeEvent::VAD_End);
    }
}

void Encoder::on_pcm(const int16_t *pcm, size_t samples)
{
    if (cbs_.recorder_data) {
        cbs_.recorder_data(reinterpret_cast<const uint8_t *>(pcm), samples * sizeof(int16_t));
    }
    if (pcm_q_ && samples == PCM_FRAME_SAMPLES) {
        xQueueSend(pcm_q_, pcm, pdMS_TO_TICKS(30));
    }
}

void Encoder::mic_task_entry(void *arg) { static_cast<Encoder *>(arg)->mic_loop(); }
void Encoder::enc_task_entry(void *arg) { static_cast<Encoder *>(arg)->enc_loop(); }

void Encoder::mic_loop()
{
    const size_t feed_frames = proc_ ? proc_->getFeedFrames() : 512;
    const size_t tdm48_frames = feed_frames * 3;
    const size_t tdm48_bytes = tdm48_frames * 4 * sizeof(int16_t);
    int16_t *tdm48 = static_cast<int16_t *>(heap_caps_malloc(tdm48_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    int16_t *mmr16 = static_cast<int16_t *>(heap_caps_malloc(feed_frames * 3 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!tdm48 || !mmr16) {
        ESP_LOGE(TAG, "mic_loop PSRAM alloc failed");
        if (tdm48) heap_caps_free(tdm48);
        if (mmr16) heap_caps_free(mmr16);
        mic_task_ = nullptr;
        mic_exited_.store(true, std::memory_order_release);
        board_psram_task_exit();
    }
    ESP_LOGI(TAG, "mic_loop: 48kHz TDM -> 3:1 decimation -> 16kHz MMR (feed=%u)", (unsigned)feed_frames);
    uint32_t fed = 0, errs = 0, diag_n = 0;
    while (running_.load()) {
        if (paused_.load()) { vTaskDelay(pdMS_TO_TICKS(30)); continue; }
        size_t got = 0;
        esp_err_t ret = board_i2s_read(tdm48, tdm48_bytes, &got, 100);
        if (ret != ESP_OK || got < tdm48_bytes) { ++errs; vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        if (!running_.load() || paused_.load() || !proc_ || !proc_->isReady()) continue;
        // 精确 3:1 三抽头抗混叠降采样，提取 MIC1 / MIC2 / MIC3(回声参考)
        for (size_t i = 0; i < feed_frames; ++i) {
            const size_t base = (i * 3) * 4;
            const int16_t *f0 = tdm48 + base;
            const int16_t *f1 = tdm48 + base + 4;
            const int16_t *f2 = tdm48 + base + 8;
            int32_t m1 = ((int32_t)f0[BOARD_MIC1_CHANNEL_INDEX] + 2 * (int32_t)f1[BOARD_MIC1_CHANNEL_INDEX] + (int32_t)f2[BOARD_MIC1_CHANNEL_INDEX]) >> 2;
            int32_t m2 = ((int32_t)f0[BOARD_MIC2_CHANNEL_INDEX] + 2 * (int32_t)f1[BOARD_MIC2_CHANNEL_INDEX] + (int32_t)f2[BOARD_MIC2_CHANNEL_INDEX]) >> 2;
            int32_t ec = ((int32_t)f0[BOARD_ECHO_REF_CHANNEL_INDEX] + 2 * (int32_t)f1[BOARD_ECHO_REF_CHANNEL_INDEX] + (int32_t)f2[BOARD_ECHO_REF_CHANNEL_INDEX]) >> 2;
            mmr16[i * 3 + 0] = static_cast<int16_t>(m1);
            mmr16[i * 3 + 1] = static_cast<int16_t>(m2);
            mmr16[i * 3 + 2] = static_cast<int16_t>(ec);
        }
        proc_->feed(mmr16, feed_frames);
        ++fed;
        // 对齐官方 processor_impl：AFE 只发 WakeStart/VAD_Start/VAD_End，不发 WakeEnd。
        // REALTIME 云端会话保持连续，由云端 VAD 管轮次，不逐轮 Sleep 关通道。
        if (++diag_n >= 80) {  // ~5s 诊断：采集是否存活
            ESP_LOGI(TAG, "mic_loop diag: fed=%lu errs=%lu paused=%d",
                     (unsigned long)fed, (unsigned long)errs, paused_.load());
            diag_n = 0;
        }
    }
    heap_caps_free(tdm48);
    heap_caps_free(mmr16);
    mic_task_ = nullptr;
    mic_exited_.store(true, std::memory_order_release);
    board_psram_task_exit();
}

void Encoder::enc_loop()
{
    auto *frame = static_cast<PcmChunk *>(heap_caps_malloc(sizeof(PcmChunk), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    size_t out_cap = opus_out_bytes_ > 256 ? opus_out_bytes_ : 512;
    uint8_t *enc_out = static_cast<uint8_t *>(heap_caps_malloc(out_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!frame || !enc_out) {
        if (frame) heap_caps_free(frame);
        if (enc_out) heap_caps_free(enc_out);
        enc_task_ = nullptr;
        enc_exited_.store(true, std::memory_order_release);
        board_psram_task_exit();
    }
    while (running_.load()) {
        if (xQueueReceive(pcm_q_, frame, pdMS_TO_TICKS(100)) != pdTRUE) continue;
        if (!opus_enc_) continue;
        esp_audio_enc_in_frame_t in = {};
        in.buffer = reinterpret_cast<uint8_t *>(frame->samples);
        in.len = sizeof(frame->samples);
        esp_audio_enc_out_frame_t out = {};
        out.buffer = enc_out;
        out.len = out_cap;
        if (esp_opus_enc_process(opus_enc_, &in, &out) == ESP_AUDIO_ERR_OK && out.encoded_bytes > 0) {
            ring_push(enc_out, out.encoded_bytes);
        }
    }
    heap_caps_free(frame);
    heap_caps_free(enc_out);
    enc_task_ = nullptr;
    enc_exited_.store(true, std::memory_order_release);
    board_psram_task_exit();
}

void Encoder::ring_push(const uint8_t *data, size_t size)
{
    if (!frame_ring_ || size == 0) return;
    // NOSPLIT：一帧一个连续 item，严格一写一读、单帧单包；满则丢最新帧（不阻塞编码任务）
    if (xRingbufferSend(frame_ring_, data, size, 0) != pdTRUE) return;
}

int Encoder::read_encoded_data(uint8_t *data, size_t size)
{
    if (!frame_ring_) return 0;
    size_t item_size = 0;
    void *item = xRingbufferReceive(frame_ring_, &item_size, 0);  // 一次取一个完整 Opus 帧（item_size 即帧长，不写死）
    if (!item) return 0;
    size_t n = item_size < size ? item_size : size;
    memcpy(data, item, n);
    vRingbufferReturnItem(frame_ring_, item);
    return static_cast<int>(n);
}

void Encoder::cleanup_resources()
{
    {
        std::lock_guard<std::mutex> lk(g_enc_mtx);
        if (g_active_enc == this) g_active_enc = nullptr;
    }
    if (proc_) { proc_->shutdown(); delete proc_; proc_ = nullptr; }
    if (opus_enc_) { esp_opus_enc_close(opus_enc_); opus_enc_ = nullptr; }
    if (pcm_q_) { vQueueDeleteWithCaps(pcm_q_); pcm_q_ = nullptr; }
    if (frame_ring_) { vRingbufferDeleteWithCaps(frame_ring_); frame_ring_ = nullptr; }
    /* 保持 48kHz 全双工常驻：断连销毁 Encoder 不退双工重采样，防播歌变调与重连停 codec */
}

void Encoder::stop()
{
    running_.store(false);
    // 等待任务退出（board_psram_task_exit 经共享 reaper 回收），最长 3s
    bool tasks_exited = false;
    for (int i = 0; i < 150; ++i) {
        if (mic_exited_.load(std::memory_order_acquire) && enc_exited_.load(std::memory_order_acquire)) {
            tasks_exited = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    {
        std::lock_guard<std::mutex> lk(g_enc_mtx);
        if (g_active_enc == this) g_active_enc = nullptr;
    }
    if (!tasks_exited) {
        ESP_LOGE(TAG, "Encoder::stop timeout waiting for mic/enc tasks; skipping resource free to avoid UAF");
        started_.store(false);
        return;
    }
    cleanup_resources();
    started_.store(false);
    ESP_LOGI(TAG, "Encoder stopped");
}

// ===========================================================================
// Decoder
// ===========================================================================
Decoder::~Decoder()
{
    if (started_.load()) stop();
}

bool Decoder::write_pcm_locked(const int16_t *pcm, size_t samples)
{
    const uint32_t before = board_i2s_get_tx_underrun_count();
    if (board_audio_write_tts_mono(pcm, samples, sample_rate_) != ESP_OK) {
        return false;
    }
    last_write_us_ = esp_timer_get_time();
    const uint32_t after = board_i2s_get_tx_underrun_count();
    if (!first_write_) {
        underrun_events_ += (after - last_tx_underrun_);
    } else {
        underrun_events_ += (after - before);
        first_write_ = false;
    }
    last_tx_underrun_ = after;
    return true;
}

bool Decoder::start(const DecoderDynamicConfig &config)
{
    std::lock_guard<std::mutex> dlk(dec_mtx_);
    if (started_.load()) return true;
    sample_rate_ = config.general.sample_rate;
    esp_opus_dec_cfg_t dec = ESP_OPUS_DEC_CONFIG_DEFAULT();
    dec.sample_rate = config.general.sample_rate;
    dec.channel = config.general.channels;
    dec.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_60_MS;
    dec.self_delimited = false;
    if (esp_opus_dec_open(&dec, sizeof(dec), &opus_dec_) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "Decoder: opus open failed");
        return false;
    }
    pcm_out_cap_ = config.general.sample_rate / 1000 * 120 * config.general.channels;  // 最长 120ms 帧
    pcm_out_ = static_cast<int16_t *>(heap_caps_malloc(pcm_out_cap_ * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pcm_out_) { esp_opus_dec_close(opus_dec_); opus_dec_ = nullptr; return false; }
    if (!prebuf_.init(sample_rate_, PlayoutPrebuffer::DEFAULT_DELAY_MS)) {
        ESP_LOGW(TAG, "Decoder: prebuffer alloc failed, falling back to direct write");
    }
    priming_ = true;
    first_write_ = true;
    last_tx_underrun_ = board_i2s_get_tx_underrun_count();
    rebuffer_count_ = 0;
    underrun_events_ = 0;
    frames_decoded_ = 0;
    last_write_us_ = 0;
    board_codec_ensure_tts_output();
    started_.store(true);
    {
        std::lock_guard<std::mutex> glk(g_dec_mtx);
        g_active_dec = this;
    }
    ESP_LOGI(TAG, "Decoder started (%lu Hz, %u ch, prebuf=%u ms)",
             (unsigned long)sample_rate_, config.general.channels, prebuf_.delay_ms());
    return true;
}

bool Decoder::feed_data(const uint8_t *data, size_t size)
{
    std::lock_guard<std::mutex> dlk(dec_mtx_);
    if (!started_.load() || !opus_dec_) return false;
    esp_audio_dec_in_raw_t in = {};
    in.buffer = const_cast<uint8_t *>(data);
    in.len = size;
    esp_audio_dec_out_frame_t out = {};
    out.buffer = reinterpret_cast<uint8_t *>(pcm_out_);
    out.len = pcm_out_cap_ * sizeof(int16_t);
    esp_audio_dec_info_t info = {};
    if (esp_opus_dec_decode(opus_dec_, &in, &out, &info) != ESP_AUDIO_ERR_OK || out.decoded_size == 0) {
        return false;
    }
    const size_t samples = out.decoded_size / sizeof(int16_t);
    ++frames_decoded_;
    if (prebuf_.capacity() == 0) {
        return write_pcm_locked(pcm_out_, samples);
    }

    const int64_t now_us = esp_timer_get_time();
    const uint32_t now_ms = static_cast<uint32_t>(now_us / 1000);
    if (!first_write_ && !priming_) {
        const uint32_t cur_ur = board_i2s_get_tx_underrun_count();
        const bool dma_starved = (cur_ur != last_tx_underrun_);
        const bool gap_reprime = (last_write_us_ > 0) &&
            ((now_us - last_write_us_) > static_cast<int64_t>(prebuf_.delay_ms()) * 1000LL);
        if (dma_starved || gap_reprime) {
            if (dma_starved) {
                underrun_events_ += (cur_ur - last_tx_underrun_);
                last_tx_underrun_ = cur_ur;
            }
            priming_ = true;
            ++rebuffer_count_;
        }
    }

    if (priming_) {
        if (!prebuf_.append(pcm_out_, samples, now_ms)) {
            if (!prebuf_.empty() && !write_pcm_locked(prebuf_.data(), prebuf_.size())) {
                prebuf_.clear();
                return false;
            }
            prebuf_.clear();
            priming_ = false;
            return write_pcm_locked(pcm_out_, samples);
        }
        if (prebuf_.ready(now_ms, true)) {
            const bool ok = write_pcm_locked(prebuf_.data(), prebuf_.size());
            prebuf_.clear();
            priming_ = false;
            return ok;
        }
        return true;
    }
    return write_pcm_locked(pcm_out_, samples);
}

void Decoder::flush_tail()
{
    std::lock_guard<std::mutex> dlk(dec_mtx_);
    if (!started_.load()) return;
    if (!prebuf_.empty()) {
        write_pcm_locked(prebuf_.data(), prebuf_.size());
        prebuf_.clear();
    }
    priming_ = true;
}

void Decoder::discard_prebuffer()
{
    std::lock_guard<std::mutex> dlk(dec_mtx_);
    prebuf_.clear();
    priming_ = true;
}

void Decoder::stop()
{
    {
        std::lock_guard<std::mutex> glk(g_dec_mtx);
        if (g_active_dec == this) {
            g_active_dec = nullptr;
        }
    }
    std::lock_guard<std::mutex> dlk(dec_mtx_);
    if (!started_.exchange(false)) return;
    const uint32_t frames = frames_decoded_;
    const uint32_t rebufs = rebuffer_count_;
    const uint32_t ur = underrun_events_;
    const bool had_audio = !first_write_ || !prebuf_.empty();
    prebuf_.deinit();
    if (opus_dec_) { esp_opus_dec_close(opus_dec_); opus_dec_ = nullptr; }
    if (pcm_out_) { heap_caps_free(pcm_out_); pcm_out_ = nullptr; }
    if (had_audio && !g_local_playing.load(std::memory_order_acquire)) {
        board_audio_flush_tts_silence();
    }
    ESP_LOGI(TAG, "Decoder stopped (frames=%lu rebuffers=%lu tx_underruns=%lu)",
             (unsigned long)frames, (unsigned long)rebufs, (unsigned long)ur);
}

// ===========================================================================
// Device
// ===========================================================================
std::vector<hal::InterfaceSpec> Device::get_interface_specs() const
{
    return {
        {hal::audio::CodecPlayerIface::NAME, hal::audio::CodecPlayerIface::NAME},
        {hal::audio::PlaybackIface::NAME, hal::audio::PlaybackIface::get_default_instance_name()},
        {hal::audio::EncoderIface::NAME, hal::audio::EncoderIface::get_default_instance_name(0)},
        {hal::audio::DecoderIface::NAME, hal::audio::DecoderIface::get_default_instance_name(0)},
        {hal::storage::KeyValueIface::NAME, "Storage:KeyValue"},
        {hal::storage::FileSystemIface::NAME, "Storage:FileSystem"},
        {hal::network::ConnectivityIface::NAME, "Network:Connectivity"},
        {hal::network::SntpClientIface::NAME, "Network:SntpClient"},
    };
}

bool Device::on_init()
{
    interfaces_.emplace(hal::audio::CodecPlayerIface::NAME, std::make_shared<CodecPlayer>());
    interfaces_.emplace(hal::audio::PlaybackIface::get_default_instance_name(), std::make_shared<Playback>());
    interfaces_.emplace(hal::audio::EncoderIface::get_default_instance_name(0), std::make_shared<Encoder>());
    interfaces_.emplace(hal::audio::DecoderIface::get_default_instance_name(0), std::make_shared<Decoder>());
    interfaces_.emplace("Storage:KeyValue", std::make_shared<KeyValue>());
    interfaces_.emplace("Storage:FileSystem", std::make_shared<FileSystem>());
    interfaces_.emplace("Network:Connectivity", std::make_shared<Connectivity>());
    interfaces_.emplace("Network:SntpClient", std::make_shared<SntpClient>());
    ESP_LOGI(TAG, "GulongAudio device initialized (8 interfaces)");
    return true;
}

void Device::on_deinit()
{
    interfaces_.clear();
}

// 链接锚点：确保 glue_audio.o 被拉入（静态插件注册依赖它）
void anchor() {}

BROOKESIA_PLUGIN_REGISTER(esp_brookesia::hal::Device, Device, std::string(Device::NAME));

} // namespace glue

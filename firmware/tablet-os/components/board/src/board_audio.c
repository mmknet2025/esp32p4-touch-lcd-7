/*
 * SPDX-FileCopyrightText: 2015-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "board_audio.h"
#include "board_audio_internal.h"

static const char *TAG = "board_audio";
static bool _is_player_init = false;

static audio_player_cb_t audio_idle_callback = NULL;
static void *audio_idle_cb_user_data = NULL;
static char audio_file_path[256];

/* Real-time VU meter & playback clock state tapped from audio_player PCM output */
static volatile float s_vu_left_db = -60.0f;
static volatile float s_vu_right_db = -60.0f;
static volatile uint64_t s_played_pcm_bytes = 0;
static volatile uint32_t s_music_rate = 44100;
static volatile uint32_t s_music_bits = 16;
static volatile i2s_slot_mode_t s_music_ch = I2S_SLOT_MODE_STEREO;

/* 48 kHz full-duplex mode: keep ES8311+ES7210 open at 48 kHz so WakeNet9+AEC runs while music plays */
static volatile bool s_duplex_48k = false;
static int16_t *s_resamp_buf = NULL;
static size_t s_resamp_cap_samples = 0;
static double s_resamp_phase = 0.0;
static int16_t *s_tts_upsamp_buf = NULL;
static size_t s_tts_upsamp_cap_samples = 0;

/* Cross-app background music <-> voice I2S arbitration & now-playing banner */
static portMUX_TYPE s_music_meta_mux = portMUX_INITIALIZER_UNLOCKED;
static board_music_voice_hook_t s_voice_hook = NULL;
static bool s_now_playing = false;
static char s_now_playing_title[160] = "";
static board_music_mcp_ops_t s_mcp_ops = {};
static bool s_has_mcp_ops = false;

static esp_err_t music_clk_set_tap(uint32_t rate, uint32_t bits_cfg, i2s_slot_mode_t ch)
{
    s_music_rate = rate;
    s_music_bits = bits_cfg;
    s_music_ch = ch;
    s_resamp_phase = 0.0;
    if (s_duplex_48k) {
        /* 48 kHz full-duplex bus is already open for both ES8311 and ES7210; never close/reclock it */
        return ESP_OK;
    }
    return board_codec_set_fs(rate, bits_cfg, ch);
}

static esp_err_t music_i2s_write_tap(void *audio_buffer, size_t len, size_t *bytes_written, uint32_t timeout_ms)
{
    board_codec_apply_pending_volume();   /* 音频任务上下文应用 pending 音量，避免 LVGL 同步 I2C 死锁 */
    if (audio_buffer && len >= 4 && s_music_bits == 16) {
        const int16_t *pcm = (const int16_t *)audio_buffer;
        const size_t total_samples = len / sizeof(int16_t);
        const bool stereo = (s_music_ch == I2S_SLOT_MODE_STEREO);
        double sum_l = 0.0, sum_r = 0.0;
        size_t cnt = 0;
        /* Subsample by 4 frames for ultra-low CPU (<0.1% on ESP32-P4) while keeping exact envelope */
        if (stereo) {
            for (size_t i = 0; i + 1 < total_samples; i += 8) {
                double l = (double)pcm[i] / 32768.0;
                double r = (double)pcm[i + 1] / 32768.0;
                sum_l += l * l;
                sum_r += r * r;
                cnt++;
            }
        } else {
            for (size_t i = 0; i < total_samples; i += 4) {
                double m = (double)pcm[i] / 32768.0;
                sum_l += m * m;
                cnt++;
            }
            sum_r = sum_l;
        }
        if (cnt > 0) {
            float rms_l = sqrtf((float)(sum_l / (double)cnt));
            float rms_r = sqrtf((float)(sum_r / (double)cnt));
            float db_l = (rms_l > 0.001f) ? (20.0f * log10f(rms_l)) : -60.0f;
            float db_r = (rms_r > 0.001f) ? (20.0f * log10f(rms_r)) : -60.0f;
            if (db_l < -60.0f) db_l = -60.0f;
            if (db_r < -60.0f) db_r = -60.0f;
            if (db_l > 0.0f) db_l = 0.0f;
            if (db_r > 0.0f) db_r = 0.0f;
            /* Fast attack, smooth release directly at PCM chunk cadence */
            float prev_l = s_vu_left_db;
            float prev_r = s_vu_right_db;
            s_vu_left_db  = (db_l > prev_l) ? (prev_l * 0.25f + db_l * 0.75f) : (prev_l * 0.72f + db_l * 0.28f);
            s_vu_right_db = (db_r > prev_r) ? (prev_r * 0.25f + db_r * 0.75f) : (prev_r * 0.72f + db_r * 0.28f);
        }

        /* 48 kHz full-duplex mode: transparently resample non-48k or mono audio to 48 kHz stereo */
        if (s_duplex_48k && (s_music_rate != 48000 || !stereo)) {
            uint32_t sr = s_music_rate ? s_music_rate : 44100;
            size_t in_frames = stereo ? (total_samples / 2) : total_samples;
            if (in_frames > 0) {
                double step = (double)sr / 48000.0;
                size_t max_out_frames = (size_t)((double)in_frames / step) + 8;
                size_t need_samples = max_out_frames * 2;
                if (need_samples > s_resamp_cap_samples) {
                    int16_t *nb = (int16_t *)heap_caps_realloc(
                        s_resamp_buf, need_samples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (nb) {
                        s_resamp_buf = nb;
                        s_resamp_cap_samples = need_samples;
                    }
                }
                if (s_resamp_buf && s_resamp_cap_samples >= need_samples) {
                    size_t out_f = 0;
                    double p = s_resamp_phase;
                    while (p < (double)in_frames && out_f < max_out_frames) {
                        int idx = (int)floor(p);
                        float frac = (float)(p - (double)idx);
                        int16_t l0, r0, l1, r1;
                        if (stereo) {
                            l0 = pcm[idx * 2]; r0 = pcm[idx * 2 + 1];
                        } else {
                            l0 = r0 = pcm[idx];
                        }
                        int idx1 = idx + 1;
                        if (idx1 >= (int)in_frames) idx1 = (int)in_frames - 1;
                        if (idx1 < 0) idx1 = 0;
                        if (stereo) {
                            l1 = pcm[idx1 * 2]; r1 = pcm[idx1 * 2 + 1];
                        } else {
                            l1 = r1 = pcm[idx1];
                        }
                        s_resamp_buf[out_f * 2]     = (int16_t)(l0 + (int16_t)((l1 - l0) * frac));
                        s_resamp_buf[out_f * 2 + 1] = (int16_t)(r0 + (int16_t)((r1 - r0) * frac));
                        out_f++;
                        p += step;
                    }
                    s_resamp_phase = p - (double)in_frames;
                    size_t bw = 0;
                    esp_err_t ret = board_i2s_write(s_resamp_buf, out_f * 2 * sizeof(int16_t), &bw, timeout_ms);
                    if (bytes_written) *bytes_written = (ret == ESP_OK) ? len : 0;
                    if (ret == ESP_OK) {
                        portENTER_CRITICAL(&s_music_meta_mux);
                        s_played_pcm_bytes += len;
                        portEXIT_CRITICAL(&s_music_meta_mux);
                    }
                    return ret;
                }
            }
        }
    }
    esp_err_t ret = board_i2s_write(audio_buffer, len, bytes_written, timeout_ms);
    if (ret == ESP_OK && bytes_written) {
        portENTER_CRITICAL(&s_music_meta_mux);
        s_played_pcm_bytes += *bytes_written;
        portEXIT_CRITICAL(&s_music_meta_mux);
    }
    return ret;
}

static esp_err_t audio_file_path_length(const char *file_path, size_t *length)
{
    if (file_path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t path_length = strnlen(file_path, sizeof(audio_file_path));
    if (path_length >= sizeof(audio_file_path)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (length != NULL) {
        *length = path_length;
    }
    return ESP_OK;
}

static esp_err_t set_audio_file_path(const char *file_path)
{
    size_t path_length;
    ESP_RETURN_ON_ERROR(audio_file_path_length(file_path, &path_length), TAG, "Invalid audio file path");
    memcpy(audio_file_path, file_path, path_length + 1);
    return ESP_OK;
}

static void audio_callback(audio_player_cb_ctx_t *ctx)
{
    if (audio_idle_callback) {
        ctx->user_ctx = audio_idle_cb_user_data;
        audio_idle_callback(ctx);
    }
}

esp_err_t board_player_init(void)
{
    if (_is_player_init) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(board_codec_init(), TAG, "Initialize codec failed");
    ESP_RETURN_ON_ERROR(board_codec_dev_resume(), TAG, "Resume output codec failed");
    audio_player_config_t config = {
        .mute_fn = board_audio_player_mute,
        .write_fn = music_i2s_write_tap,
        .clk_set_fn = music_clk_set_tap,
        .priority = 5,
        .coreID = 1   /* 音频输出绑 core 1，避开 core 0 的 WiFi 协议栈抢占（消 I2S 欠载滋滋声） */
    };
    ESP_RETURN_ON_ERROR(audio_player_new(config), TAG, "audio_player_init failed");
    audio_player_callback_register(audio_callback, NULL);

    _is_player_init = true;

    return ESP_OK;
}

esp_err_t board_player_del(void)
{
    esp_err_t ret = audio_player_delete();
    ESP_RETURN_ON_ERROR(ret, TAG, "Delete audio player failed");
    _is_player_init = false;
    board_audio_reset_vu_and_clock();
    ESP_RETURN_ON_ERROR(board_codec_output_stop(), TAG, "Stop playback codec failed");

    return ESP_OK;
}

esp_err_t board_file_instance_init(const char *path, file_iterator_instance_t **ret_instance)
{
    ESP_RETURN_ON_FALSE(path, ESP_FAIL, TAG, "path is NULL");
    ESP_RETURN_ON_FALSE(ret_instance, ESP_FAIL, TAG, "ret_instance is NULL");

    file_iterator_instance_t *file_iterator = file_iterator_new(path);
    ESP_RETURN_ON_FALSE(file_iterator, ESP_FAIL, TAG, "file_iterator_new failed, %s", path);

    *ret_instance = file_iterator;

    return ESP_OK;
}

esp_err_t board_player_play_index(file_iterator_instance_t *instance, int index)
{
    ESP_RETURN_ON_FALSE(instance, ESP_FAIL, TAG, "instance is NULL");

    ESP_LOGI(TAG, "play_index(%d)", index);
    char filename[256];
    int retval = file_iterator_get_full_path_from_index(instance, index, filename, sizeof(filename));
    ESP_RETURN_ON_FALSE(retval != 0, ESP_FAIL, TAG, "file_iterator_get_full_path_from_index failed");
    ESP_RETURN_ON_ERROR(audio_file_path_length(filename, NULL), TAG, "Invalid audio file path");

    ESP_LOGI(TAG, "opening file '%s'", filename);
    FILE *fp = fopen(filename, "rb");
    ESP_RETURN_ON_FALSE(fp, ESP_FAIL, TAG, "unable to open file");

    ESP_LOGI(TAG, "Playing '%s'", filename);
    board_audio_reset_vu_and_clock();
    esp_err_t ret = audio_player_play(fp);
    if (ret != ESP_OK) {
        fclose(fp);
        ESP_LOGE(TAG, "audio_player_play failed: %s", esp_err_to_name(ret));
        return ret;
    }

    file_iterator_set_index(instance, index);
    ESP_RETURN_ON_ERROR(set_audio_file_path(filename), TAG, "Invalid audio file path");

    return ESP_OK;
}

esp_err_t board_player_play_file(const char *file_path)
{
    static uint8_t *s_local_file_vbuf[4] = {NULL, NULL, NULL, NULL};
    static uint32_t s_local_file_vbuf_idx = 0;

    ESP_RETURN_ON_ERROR(audio_file_path_length(file_path, NULL), TAG, "Invalid audio file path");
    ESP_LOGI(TAG, "opening file '%s'", file_path);
    FILE *fp = fopen(file_path, "rb");
    ESP_RETURN_ON_FALSE(fp, ESP_FAIL, TAG, "unable to open file");

    portENTER_CRITICAL(&s_music_meta_mux);
    uint32_t slot = (s_local_file_vbuf_idx++) & 3U;
    uint8_t *vbuf = s_local_file_vbuf[slot];
    portEXIT_CRITICAL(&s_music_meta_mux);
    if (!vbuf) {
        uint8_t *nb = (uint8_t *)heap_caps_aligned_alloc(
            64, 16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        portENTER_CRITICAL(&s_music_meta_mux);
        if (!s_local_file_vbuf[slot]) {
            s_local_file_vbuf[slot] = nb;
            nb = NULL;
        }
        vbuf = s_local_file_vbuf[slot];
        portEXIT_CRITICAL(&s_music_meta_mux);
        if (nb) heap_caps_free(nb);
    }
    if (vbuf) {
        /* 64-byte aligned 16 KB PSRAM stdio buffer lets SDMMC DMA read directly to PSRAM */
        setvbuf(fp, (char *)vbuf, _IOFBF, 16384);
    }

    ESP_LOGI(TAG, "Playing '%s'", file_path);
    board_audio_reset_vu_and_clock();
    esp_err_t ret = audio_player_play(fp);
    if (ret != ESP_OK) {
        fclose(fp);
        ESP_LOGE(TAG, "audio_player_play failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_RETURN_ON_ERROR(set_audio_file_path(file_path), TAG, "Invalid audio file path");

    return ESP_OK;
}

void board_player_register_callback(audio_player_cb_t cb, void *user_data)
{
    audio_idle_callback = cb;
    audio_idle_cb_user_data = user_data;
}

bool board_player_is_playing_by_path(const char *file_path)
{
    if (audio_file_path_length(file_path, NULL) != ESP_OK) {
        return false;
    }
    return (strcmp(audio_file_path, file_path) == 0);
}

bool board_player_is_playing_by_index(file_iterator_instance_t *instance, int index)
{
    return (index == file_iterator_get_index(instance));
}

esp_err_t board_player_play_stream(FILE *fp, const char *display_tag)
{
    ESP_RETURN_ON_FALSE(fp, ESP_ERR_INVALID_ARG, TAG, "stream fp is NULL");
    board_audio_reset_vu_and_clock();
    esp_err_t ret = audio_player_play(fp);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "audio_player_play(stream) failed: %s", esp_err_to_name(ret));
        return ret;
    }
    board_codec_mute_set(false);   /* 新流开播即解除切歌过渡静音 */
    if (display_tag && display_tag[0]) {
        snprintf(audio_file_path, sizeof(audio_file_path), "%s", display_tag);
    }
    return ESP_OK;
}

esp_err_t board_player_restore_music_fs(void)
{
    if (s_duplex_48k) {
        return board_codec_set_voice_fs(48000, 16);
    }
    uint32_t rate = s_music_rate ? s_music_rate : 44100;
    uint32_t bits = s_music_bits ? s_music_bits : 16;
    i2s_slot_mode_t ch = s_music_ch ? s_music_ch : I2S_SLOT_MODE_STEREO;
    return board_codec_set_fs(rate, bits, ch);
}

void board_audio_get_vu_db(float *left_db, float *right_db)
{
    if (left_db) *left_db = s_vu_left_db;
    if (right_db) *right_db = s_vu_right_db;
}

void board_audio_reset_vu_and_clock(void)
{
    s_vu_left_db = -60.0f;
    s_vu_right_db = -60.0f;
    portENTER_CRITICAL(&s_music_meta_mux);
    s_played_pcm_bytes = 0;
    portEXIT_CRITICAL(&s_music_meta_mux);
    s_resamp_phase = 0.0;
}

uint32_t board_audio_get_played_ms(void)
{
    uint32_t rate = s_music_rate ? s_music_rate : 44100;
    uint32_t ch = (s_music_ch == I2S_SLOT_MODE_STEREO) ? 2U : 1U;
    uint32_t bps = (s_music_bits ? s_music_bits : 16U) / 8U;
    uint64_t bytes_per_sec = (uint64_t)rate * ch * bps;
    if (bytes_per_sec == 0) return 0;
    portENTER_CRITICAL(&s_music_meta_mux);
    uint64_t played = s_played_pcm_bytes;
    portEXIT_CRITICAL(&s_music_meta_mux);
    return (uint32_t)((played * 1000ULL) / bytes_per_sec);
}

void board_music_register_voice_hook(board_music_voice_hook_t hook)
{
    portENTER_CRITICAL(&s_music_meta_mux);
    s_voice_hook = hook;
    portEXIT_CRITICAL(&s_music_meta_mux);
}

void board_music_suspend_for_voice(void)
{
    board_music_voice_hook_t hook = NULL;
    portENTER_CRITICAL(&s_music_meta_mux);
    hook = s_voice_hook;
    portEXIT_CRITICAL(&s_music_meta_mux);
    if (hook) {
        hook(true);
    }
}

void board_music_resume_after_voice(void)
{
    board_music_voice_hook_t hook = NULL;
    portENTER_CRITICAL(&s_music_meta_mux);
    hook = s_voice_hook;
    portEXIT_CRITICAL(&s_music_meta_mux);
    if (hook) {
        hook(false);
    }
}

static void utf8_copy_safe_c(char *dst, size_t dst_cap, const char *src)
{
    if (!dst || dst_cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t max_len = dst_cap - 1;
    size_t n = strlen(src);
    if (n > max_len) {
        n = max_len;
        while (n > 0 && (((uint8_t)src[n] & 0xC0U) == 0x80U)) {
            --n;
        }
    }
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}

void board_music_set_now_playing(bool playing, const char *title)
{
    portENTER_CRITICAL(&s_music_meta_mux);
    s_now_playing = playing;
    if (title && title[0]) {
        utf8_copy_safe_c(s_now_playing_title, sizeof(s_now_playing_title), title);
    } else if (!playing) {
        s_now_playing_title[0] = '\0';
    }
    portEXIT_CRITICAL(&s_music_meta_mux);
}

bool board_music_get_now_playing(char *title_buf, size_t buf_len)
{
    bool playing = false;
    portENTER_CRITICAL(&s_music_meta_mux);
    playing = s_now_playing;
    if (title_buf && buf_len > 0) {
        snprintf(title_buf, buf_len, "%s", s_now_playing_title);
    }
    portEXIT_CRITICAL(&s_music_meta_mux);
    return playing;
}

void board_audio_set_duplex_48k_mode(bool enable)
{
    s_duplex_48k = enable;
    s_resamp_phase = 0.0;
}

bool board_audio_is_duplex_48k_mode(void)
{
    return s_duplex_48k;
}

esp_err_t board_audio_write_tts_mono(const int16_t *pcm, size_t samples, uint32_t sample_rate)
{
    if (!pcm || samples == 0) return ESP_OK;
    board_codec_ensure_tts_output();
    /* In 48 kHz full-duplex mode, upsample 24 kHz (2:1) or 16 kHz (3:1) mono TTS to 48 kHz stereo */
    uint32_t ratio = (sample_rate == 16000) ? 3U : (sample_rate == 48000 ? 1U : 2U);
    size_t out_frames = samples * ratio;
    size_t need_samples = out_frames * 2;
    if (need_samples > s_tts_upsamp_cap_samples || !s_tts_upsamp_buf) {
        int16_t *nb = (int16_t *)heap_caps_realloc(
            s_tts_upsamp_buf, need_samples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!nb) return ESP_ERR_NO_MEM;
        s_tts_upsamp_buf = nb;
        s_tts_upsamp_cap_samples = need_samples;
    }
    int16_t *out = s_tts_upsamp_buf;
    size_t w = 0;
    for (size_t i = 0; i < samples; ++i) {
        int16_t s0 = pcm[i];
        int16_t s1 = (i + 1 < samples) ? pcm[i + 1] : s0;
        for (uint32_t k = 0; k < ratio; ++k) {
            int16_t v = (ratio == 1U) ? s0 : (int16_t)(s0 + ((int32_t)(s1 - s0) * (int32_t)k) / (int32_t)ratio);
            out[w++] = v;
            out[w++] = v;
        }
    }
    size_t bw = 0;
    return board_i2s_write(out, need_samples * sizeof(int16_t), &bw, 200);
}

esp_err_t board_audio_flush_tts_silence(void)
{
    /* Flush ~60 ms of zero frames into the active I2S TX DMA ring without closing ES8311/ES7210 */
    static const int16_t k_zero_chunk[BOARD_I2S_DMA_FRAME_NUM * 2] = {0};
    const int blocks = s_duplex_48k ? BOARD_I2S_DMA_DESC_NUM : 4;
    for (int i = 0; i < blocks; ++i) {
        size_t bw = 0;
        esp_err_t ret = board_i2s_write((void *)k_zero_chunk, sizeof(k_zero_chunk), &bw, 50);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    return ESP_OK;
}

void board_music_register_mcp_ops(const board_music_mcp_ops_t *ops)
{
    portENTER_CRITICAL(&s_music_meta_mux);
    if (ops) {
        s_mcp_ops = *ops;
        s_has_mcp_ops = true;
    } else {
        memset(&s_mcp_ops, 0, sizeof(s_mcp_ops));
        s_has_mcp_ops = false;
    }
    portEXIT_CRITICAL(&s_music_meta_mux);
}

const board_music_mcp_ops_t *board_music_get_mcp_ops(void)
{
    return s_has_mcp_ops ? &s_mcp_ops : NULL;
}

bool board_music_copy_mcp_ops(board_music_mcp_ops_t *out)
{
    if (!out) return false;
    bool has = false;
    portENTER_CRITICAL(&s_music_meta_mux);
    has = s_has_mcp_ops;
    if (has) {
        *out = s_mcp_ops;
    } else {
        memset(out, 0, sizeof(*out));
    }
    portEXIT_CRITICAL(&s_music_meta_mux);
    return has;
}

static QueueHandle_t s_psram_reap_q = NULL;
static pthread_once_t s_psram_reaper_once = PTHREAD_ONCE_INIT;

static void psram_reaper_task(void *arg)
{
    (void)arg;
    TaskHandle_t h = NULL;
    for (;;) {
        if (xQueueReceive(s_psram_reap_q, &h, portMAX_DELAY) == pdTRUE && h != NULL) {
            for (int i = 0; i < 100 && eTaskGetState(h) != eSuspended; ++i) {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            vTaskDeleteWithCaps(h);
        }
    }
}

static void init_psram_reaper(void)
{
    s_psram_reap_q = xQueueCreate(24, sizeof(TaskHandle_t));
    if (s_psram_reap_q) {
        BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
            psram_reaper_task, "psram_reaper", 3072, NULL, 1, NULL, tskNO_AFFINITY,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ok != pdPASS) {
            ESP_LOGE(TAG, "Failed to create psram_reaper task");
            vQueueDelete(s_psram_reap_q);
            s_psram_reap_q = NULL;
        }
    }
}

BaseType_t board_psram_task_create(TaskFunction_t fn, const char *name, uint32_t stack_bytes,
                                   void *arg, UBaseType_t prio, TaskHandle_t *out_handle,
                                   BaseType_t core_id)
{
    pthread_once(&s_psram_reaper_once, init_psram_reaper);
    return xTaskCreatePinnedToCoreWithCaps(
        fn, name, stack_bytes, arg, prio, out_handle, core_id,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void board_psram_task_exit(void)
{
    pthread_once(&s_psram_reaper_once, init_psram_reaper);
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    if (s_psram_reap_q && xQueueSend(s_psram_reap_q, &self, pdMS_TO_TICKS(2000)) == pdTRUE) {
        vTaskSuspend(NULL);
    }
    /* Fallback only if reaper queue unavailable/full */
    vTaskDeleteWithCaps(NULL);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

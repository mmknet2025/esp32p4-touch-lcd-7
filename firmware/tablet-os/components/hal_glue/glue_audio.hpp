/*
 * HAL glue layer (Strategy A): wraps the proven board audio assets behind
 * brookesia 0.8 hal_interface contracts.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "brookesia/hal_interface/device.hpp"
#include "brookesia/hal_interface/interfaces/audio/codec_player.hpp"
#include "brookesia/hal_interface/interfaces/audio/processor.hpp"
#include "brookesia/hal_interface/interfaces/storage/key_value.hpp"
#include "brookesia/hal_interface/interfaces/storage/file_system.hpp"
#include "brookesia/hal_interface/interfaces/network/connectivity.hpp"
#include "brookesia/hal_interface/interfaces/network/sntp_client.hpp"
#include "XiaozhiAudioProcessor.hpp"
#include "playout_prebuffer.hpp"
#include "audio_player.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"

namespace glue {

namespace hal = esp_brookesia::hal;
using hal::audio::EncoderDynamicConfig;
using hal::audio::DecoderDynamicConfig;

// ---------------------------------------------------------------------------
// CodecPlayerIface -> ES8311 via board_codec / board_i2s_write
// ---------------------------------------------------------------------------
class CodecPlayer : public esp_brookesia::hal::audio::CodecPlayerIface {
public:
    bool open(const Config &config) override;
    void close() override;
    bool set_volume(uint8_t volume) override;
    bool write_data(const uint8_t *data, size_t size) override;
    bool is_pa_on_off_supported() override { return false; }  // PA 由板级 audio_dac 设备自动管理
    bool set_pa_on_off(bool on) override { return false; }
    bool is_pa_on() const override { return true; }
};

// ---------------------------------------------------------------------------
// PlaybackIface -> chmorgan audio_player via board_player_*
// 支持本地文件路径（"/..." / "file://..."）与 http(s) 直通流（esp_http_client + funopen）。
// ---------------------------------------------------------------------------
class Playback : public esp_brookesia::hal::audio::PlaybackIface {
public:
    bool open(EventCallback callback) override;
    void close() override;
    bool play(const std::string &url) override;
    bool pause() override;
    bool resume() override;
    bool stop() override;
    bool is_opened() const override { return opened_.load(); }

private:
    static void player_cb(audio_player_cb_ctx_t *ctx);
    std::atomic<bool> opened_{false};
    EventCallback event_cb_;
};

// ---------------------------------------------------------------------------
// EncoderIface -> 48kHz TDM capture + 3:1 decimation + XiaozhiAudioProcessor
//                 (AEC/BSS/VAD/WakeNet9) + Opus encode ring
// ---------------------------------------------------------------------------
class Encoder : public esp_brookesia::hal::audio::EncoderIface {
public:
    Encoder() = default;
    ~Encoder() override;

    std::vector<std::string> get_afe_wake_words() override;
    void set_voice_processing(bool on) { if (proc_) proc_->enableVoiceProcessing(on); }
    void set_wake_word(bool on) { if (proc_) proc_->enableWakeWord(on); }
    void set_wake_word_strict(bool strict) { if (proc_) proc_->setWakeWordStrict(strict); }
    bool start(const EncoderDynamicConfig &config, Callbacks callbacks) override;
    int read_encoded_data(uint8_t *data, size_t size) override;
    void stop() override;
    void pause() override { paused_.store(true); }
    void resume() override { paused_.store(false); }
    bool is_started() const override { return started_.load(); }
    bool is_paused() const override { return paused_.load(); }

private:
    static void mic_task_entry(void *arg);
    static void enc_task_entry(void *arg);
    void mic_loop();
    void enc_loop();
    void on_wake(const std::string &word);
    void on_vad(bool speaking);
    void on_pcm(const int16_t *pcm, size_t samples);
    void ring_push(const uint8_t *data, size_t size);
    void cleanup_resources();

    esp_brookesia::apps::XiaozhiAudioProcessor *proc_ = nullptr;
    void *opus_enc_ = nullptr;
    size_t opus_in_bytes_ = 0;
    size_t opus_out_bytes_ = 0;
    TaskHandle_t mic_task_ = nullptr;
    TaskHandle_t enc_task_ = nullptr;
    QueueHandle_t pcm_q_ = nullptr;

    std::atomic<bool> running_{false};
    std::atomic<bool> started_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> wake_active_{false};
    std::atomic<bool> vad_speaking_{false};
    std::atomic<bool> mic_exited_{true};
    std::atomic<bool> enc_exited_{true};

    Callbacks cbs_;
    EncoderDynamicConfig cfg_;

    // Opus 输出环形缓冲（PSRAM）
    RingbufHandle_t frame_ring_ = nullptr;
};

// ---------------------------------------------------------------------------
// DecoderIface -> Opus decode + board_audio_write_tts_mono (48k stereo bus)
// ---------------------------------------------------------------------------
class Decoder : public esp_brookesia::hal::audio::DecoderIface {
public:
    ~Decoder() override;
    bool start(const DecoderDynamicConfig &config) override;
    void stop() override;
    bool is_started() const override { return started_.load(); }
    bool feed_data(const uint8_t *data, size_t size) override;
    void flush_tail();
    void discard_prebuffer();

private:
    bool write_pcm_locked(const int16_t *pcm, size_t samples);

    std::mutex dec_mtx_;
    void *opus_dec_ = nullptr;
    std::atomic<bool> started_{false};
    uint32_t sample_rate_ = 16000;
    int16_t *pcm_out_ = nullptr;
    size_t pcm_out_cap_ = 0;
    PlayoutPrebuffer prebuf_;
    bool priming_ = true;
    bool first_write_ = true;
    uint32_t last_tx_underrun_ = 0;
    uint32_t rebuffer_count_ = 0;
    uint32_t underrun_events_ = 0;
    uint32_t frames_decoded_ = 0;
    int64_t last_write_us_ = 0;
};

// ---------------------------------------------------------------------------
// Storage: KeyValueIface -> NVS; FileSystemIface -> VFS (SPIFFS/SD)
// ---------------------------------------------------------------------------
class KeyValue : public esp_brookesia::hal::storage::KeyValueIface {
public:
    bool init() override;
    void deinit() override {}
    bool list(const std::string &nspace, std::vector<EntryInfo> &entries) override;
    bool set(const std::string &nspace, const KeyValueMap &key_value_map) override;
    bool get(const std::string &nspace, const std::vector<std::string> &keys, KeyValueMap &key_value_map) override;
    bool erase(const std::string &nspace, const std::vector<std::string> &keys) override;
};

class FileSystem : public esp_brookesia::hal::storage::FileSystemIface {
public:
    FileSystem();
    bool get_capacity(const char *mount_point, Capacity &capacity) override;
};

// ---------------------------------------------------------------------------
// Network: ConnectivityIface -> esp_wifi/netif; SntpClientIface -> esp_sntp
// ---------------------------------------------------------------------------
class Connectivity : public esp_brookesia::hal::network::ConnectivityIface {
public:
    esp_brookesia::hal::network::NetworkStatus get_status() const override;
};

class SntpClient : public esp_brookesia::hal::network::SntpClientIface {
public:
    bool init(const Config &config) override;
    void deinit() override;
    bool start() override;
    void stop() override;
    bool is_initialized() const override;
    bool is_running() const override;
    bool wait_time_sync(uint32_t timeout_ms) override;
    bool is_time_synced() const override;
    bool set_servers(const std::vector<std::string> &servers) override;
    std::vector<std::string> get_servers() const override { return servers_; }
    std::size_t get_max_servers() const override { return 4; }
    bool set_timezone(const std::string &tz) override;
    std::string get_timezone() const override;

private:
    std::vector<std::string> servers_;
    bool inited_ = false;
    bool running_ = false;
};

// ---------------------------------------------------------------------------
// GlueDevice: publishes all interfaces; auto-registered via plugin macro.
// ---------------------------------------------------------------------------
class Device : public esp_brookesia::hal::Device {
public:
    static constexpr const char *NAME = "GulongAudio";
    Device() : esp_brookesia::hal::Device(NAME) {}

    bool probe() override { return true; }
    std::vector<esp_brookesia::hal::InterfaceSpec> get_interface_specs() const override;
    bool on_init() override;
    void on_deinit() override;
};

// 链接锚点（main 调用，确保插件注册对象被链接）
void anchor();

// 显式 Stop 钩子（解耦：hal_glue 不反向依赖任何 App 组件，避免层级倒置与 CMake 循环依赖）。
// 所有 Stop 都必经 Playback::stop()：function_stop()（含小智直接调 Service.AudioPlayback.Stop）
// 与 submit_interrupt_playback_request() 的切歌 stop。自然播完不经此处。
// 回调在同步调用链上触发，实现方必须无锁、不得回调进本层。
void set_playback_stop_hook(void (*cb)(void));

} // namespace glue

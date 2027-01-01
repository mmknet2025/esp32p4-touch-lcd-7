/*
 * Bounded PCM playout prebuffer adapted from openai-live-esp32 (Apache-2.0)
 * for dynamic sample rates (16 / 24 / 48 kHz mono) with PSRAM storage.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "esp_heap_caps.h"

namespace glue {

class PlayoutPrebuffer {
public:
    static constexpr unsigned DEFAULT_DELAY_MS = 120;
    static constexpr unsigned MIN_DELAY_MS = 20;
    static constexpr unsigned MAX_DELAY_MS = 300;
    static constexpr unsigned MAX_PACKET_MS = 120;

    PlayoutPrebuffer() = default;
    ~PlayoutPrebuffer() { deinit(); }

    PlayoutPrebuffer(const PlayoutPrebuffer &) = delete;
    PlayoutPrebuffer &operator=(const PlayoutPrebuffer &) = delete;

    static constexpr bool valid_delay(unsigned ms)
    {
        return ms >= MIN_DELAY_MS && ms <= MAX_DELAY_MS;
    }

    bool init(uint32_t sample_rate, unsigned delay_ms = DEFAULT_DELAY_MS)
    {
        deinit();
        if (sample_rate == 0 || sample_rate > 48000) {
            return false;
        }
        rate_ = sample_rate;
        delay_ms_ = valid_delay(delay_ms) ? delay_ms : DEFAULT_DELAY_MS;
        target_ = static_cast<size_t>(rate_) * delay_ms_ / 1000U;
        max_packet_ = static_cast<size_t>(rate_) * MAX_PACKET_MS / 1000U;
        capacity_ = target_ + max_packet_;
        pcm_ = static_cast<int16_t *>(
            heap_caps_malloc(capacity_ * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        );
        if (!pcm_) {
            capacity_ = target_ = max_packet_ = 0;
            return false;
        }
        size_ = 0;
        started_ms_ = 0;
        return true;
    }

    void deinit()
    {
        if (pcm_) {
            heap_caps_free(pcm_);
            pcm_ = nullptr;
        }
        size_ = capacity_ = target_ = max_packet_ = 0;
        started_ms_ = 0;
    }

    bool append(const int16_t *input, size_t samples, uint32_t now_ms)
    {
        if (!pcm_ || !input || samples == 0 || samples > max_packet_ ||
            size_ > capacity_ || samples > capacity_ - size_) {
            return false;
        }
        if (size_ == 0) {
            started_ms_ = now_ms;
        }
        std::memcpy(pcm_ + size_, input, samples * sizeof(int16_t));
        size_ += samples;
        return true;
    }

    bool ready(uint32_t now_ms, bool enabled) const
    {
        return size_ > 0 && (!enabled || size_ >= target_ ||
                             static_cast<uint32_t>(now_ms - started_ms_) >= delay_ms_);
    }

    void clear()
    {
        size_ = 0;
        started_ms_ = 0;
    }

    const int16_t *data() const { return pcm_; }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    unsigned delay_ms() const { return delay_ms_; }
    size_t target() const { return target_; }
    size_t capacity() const { return capacity_; }

private:
    int16_t *pcm_ = nullptr;
    uint32_t rate_ = 16000;
    unsigned delay_ms_ = DEFAULT_DELAY_MS;
    size_t target_ = 0;
    size_t max_packet_ = 0;
    size_t capacity_ = 0;
    size_t size_ = 0;
    uint32_t started_ms_ = 0;
};

} // namespace glue

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace music_svc {

static constexpr int COVER_W = 480;
static constexpr int COVER_H = 472;

enum class SourceKind {
    NONE = 0,
    LOCAL,
    NET_STREAM_DL,
    RADIO,
};

enum class PlayMode {
    SEQ = 0,
    LOOP_ONE,
    SHUFFLE,
};

enum class DlState {
    IDLE = 0,
    DOWNLOADING,
    DONE_HOLD,
    DONE_CLEAN,
    ERROR,
};

struct LocalTrack {
    std::string path;
    std::string filename;
    std::string title;
    std::string artist;
    bool on_sd = false;
    size_t size_bytes = 0;
};

struct NetTrack {
    std::string id;
    std::string source;
    std::string title;
    std::string artist;
    std::string album;
    std::string album_mid;
    std::string display;
    std::string filename;
    int bitrate = 192;
    int score = 0;
    bool saved_local = false;
};

struct RadioStation {
    std::string id;
    std::string name;
    std::string sub;
    std::string url;
};

struct UiSnapshot {
    bool service_ready = false;
    bool sd_mounted = false;
    uint64_t sd_total_mb = 0;
    uint64_t sd_free_mb = 0;
    bool playing = false;
    bool paused = false;
    SourceKind source_kind = SourceKind::NONE;
    PlayMode play_mode = PlayMode::SEQ;

    std::string now_title;
    std::string now_artist;
    std::string now_source_badge;
    size_t local_count = 0;
    int active_local_idx = -1;
    int active_net_idx = -1;
    std::string active_radio_id;

    uint32_t played_ms = 0;
    uint32_t est_total_ms = 0;
    int volume = 75;
    int brightness = 70;
    int sleep_total_min = 0;
    int sleep_remain_sec = 0;

    DlState dl_state = DlState::IDLE;
    int dl_track_idx = -1;
    int dl_percent = 0;
    size_t dl_bytes = 0;
    size_t dl_total = 0;
    std::string dl_error;

    uint32_t local_rev = 0;
    uint32_t net_rev = 0;
    uint32_t radio_rev = 0;
    uint32_t cover_rev = 0;
    bool cover_has_art = false;
    bool search_busy = false;
    std::string search_status;
};

/* 生命周期管理（接入 Brookesia 0.8 AudioPlayback + XiaoZhi MCP） */
bool init();
void shutdown();
bool isRunning();
bool registerMcpTools();
void onPlaybackStateChanged(const std::string &state);
void onAgentVoiceState(bool voice_active);
bool hasPendingXzAction();
bool hasMusicActionThisTurn();
void noteExplicitStop();

/* 状态快照与一次性 UI 事件消费 */
UiSnapshot getSnapshot();
const uint8_t *getCoverRgb565();
void notifyUiTick();
void setUiVisible(bool visible);
void consumeUiEvents(int &switch_tab, std::string &toast_msg, bool &toast_ok, bool &open_search);
std::vector<LocalTrack> getLocalTracks();
std::vector<NetTrack> getNetTracks();
std::vector<RadioStation> getRadioStations();

/* 本地扫描与删除 */
void rescanLocal(bool allow_spiffs = true);
bool deleteLocalTrack(int idx);

/* 播放控制 */
bool playLocalIndex(int idx);
void togglePlayPause();
void playNext();
void playPrev();
void cyclePlayMode();
void setVolume(int vol);
int getVolume();

/* 实用工具：睡眠定时停播 & 屏幕亮度 */
void setSleepTimerMinutes(int minutes);
void setBrightness(int pct);
int getBrightness();

/* 平板独立直连网络搜歌、存 TF 卡后播控 */
void startSearchAsync(const std::string &query, bool auto_play_best = false);
void startDownloadAndPlayNetTrack(int net_idx);

/* 10 套平板直连 MP3 FM 电台 */
void loadRadios();
void playRadioById(const std::string &station_id);

}  // namespace music_svc

/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "music_player_08.hpp"
#include "music_backend_08.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include "lvgl.h"
extern "C" {
LV_IMAGE_DECLARE(ico_pip_toggle);
}
#ifdef ESP_UTILS_LOG_TAG
#undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "BS:MusicPlayer"
#include "esp_log.h"
#include "esp_timer.h"
#include "board.h"
#include "google_pinyin_engine.h"
#include "glass_ime_08.hpp"

LV_FONT_DECLARE(font_puhui_20_4);

static const char *TAG = "MusicPlayer";
static constexpr int LIST_ROW_W = 734;
static constexpr int LIST_ROW_H = 68;

/* 严格对齐全屏毛玻璃视觉的固定半透明翡翠毛玻璃色板 */
static inline lv_color_t C_EMERALD()    { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_CORAL()      { return lv_color_hex(0xE11D48); }
static inline lv_color_t C_CYAN()       { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_AMBER()      { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_GLASS_DARK() { return lv_color_hex(0xFFFFFF); }
static inline lv_color_t C_WHITE()      { return lv_color_hex(0xFFFFFF); }
static inline lv_color_t C_TEXT_PRI()   { return lv_color_hex(0x0F172A); }
static inline lv_color_t C_TEXT_SEC()   { return lv_color_hex(0x334155); }
static inline lv_color_t C_TEXT_MUTE()  { return lv_color_hex(0x475569); }

/* 3-level 中文回退链：puhui 20 -> montserrat 20 -> 共享板级 puhui 30 */
static lv_font_t s_ui_font;
static lv_font_t s_ui_sym_font;
static bool s_ui_font_ready = false;
static const lv_font_t *ui_font()
{
    if (!s_ui_font_ready) {
        memcpy(&s_ui_sym_font, &lv_font_montserrat_20, sizeof(lv_font_t));
        s_ui_sym_font.fallback = board_get_shared_puhui_30_font();
        memcpy(&s_ui_font, &font_puhui_20_4, sizeof(lv_font_t));
        s_ui_font.fallback = &s_ui_sym_font;
        s_ui_font_ready = true;
    }
    return &s_ui_font;
}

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

static void fmt_mss(uint32_t ms, char *buf, size_t cap)
{
    uint32_t sec = ms / 1000U;
    snprintf(buf, cap, "%lu:%02lu", (unsigned long)(sec / 60U), (unsigned long)(sec % 60U));
}

/* 搜索弹窗简明键盘 */
#define SK_SPEC (LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG)
#define SK_CHR  (LV_BUTTONMATRIX_CTRL_POPOVER)
static const char *s_search_kb_map[] = {
    "q","w","e","r","t","y","u","i","o","p","\n",
    "a","s","d","f","g","h","j","k","l",LV_SYMBOL_BACKSPACE,"\n",
    "拼/EN","z","x","c","v","b","n","m","空格","搜索",""
};
static const lv_buttonmatrix_ctrl_t s_search_kb_ctrl[] = {
    SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,
    SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_SPEC|5,
    SK_SPEC|6,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_CHR|4,SK_SPEC|6,SK_SPEC|6
};

namespace {
class MusicPlayer {
public:
    static MusicPlayer *requestInstance() {
        static MusicPlayer inst;
        return &inst;
    }
    MusicPlayer() = default;
    ~MusicPlayer() { close(); }

    bool show();
    void hide(bool is_close = false, bool to_mini = false);
    bool isVisible() const { return root_ && !lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN); }
    bool isRunning() const { return running_; }
    void setCallbacks(std::function<void()> on_to_mini, std::function<void()> on_min, std::function<void()> on_cls) {
        on_to_mini_cb_ = std::move(on_to_mini);
        on_min_cb_ = std::move(on_min);
        on_cls_cb_ = std::move(on_cls);
    }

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

    static MusicPlayer *_instance;

    /* 1:1 严格对齐 HTML 原型 (1280×720) 的 UI 构建与刷新 */
    void buildUi(lv_obj_t *scr);
    void buildToolsPanel(lv_obj_t *parent);
    void buildSearchModal(lv_obj_t *scr);
    void switchTab(int tab);
    void updateCornerModeIcon();
    void rebuildLocalList(const music_svc::UiSnapshot &snap);
    void rebuildNetList(const music_svc::UiSnapshot &snap);
    void rebuildRadioList(const music_svc::UiSnapshot &snap);
    void updateToolsPanelState(const music_svc::UiSnapshot &snap);
    void showTopPill(const std::string &msg, bool ok);
    void hideTopPill();
    void onUiTick();
    void updateCompactVu(float l_db, float r_db);

    /* 中文拼音搜歌弹窗 */
    void openSearchModal();
    void closeSearchModal();
    void refreshSearchCandidates();
    void submitSearchQuery();

    lv_timer_t *ui_timer_ = nullptr;
    bool ui_built_ = false;
    int active_tab_ = 0;            /* 0=本地, 1=网络, 2=电台, 3=实用 */
    int swiped_local_idx_ = -1;
    int swipe_start_x_ = 0;
    int swipe_start_y_ = 0;
    bool swipe_tracking_ = false;
    bool swipe_consumed_click_ = false;
    uint32_t last_local_rev_ = 0xFFFFFFFF;
    uint32_t last_net_rev_ = 0xFFFFFFFF;
    uint32_t last_radio_rev_ = 0xFFFFFFFF;
    uint32_t last_cover_rev_ = 0xFFFFFFFF;
    int last_active_local_ = -2;
    int last_active_net_ = -2;
    std::string last_active_radio_;
    music_svc::DlState last_dl_state_ = music_svc::DlState::IDLE;
    int last_dl_idx_ = -1;
    int last_dl_percent_ = -1;
    int last_sleep_min_ = -1;
    int last_bright_pct_ = -1;
    int last_ui_vol_ = -1;
    int last_play_mode_ = -1;
    int last_prog_val_ = -1;
    int last_voice_state_ = -1;
    bool last_ai_visible_ = false;
    std::string last_time_str_;

    /* 背景时钟 & 顶部灵动岛胶囊 & 底部白色小智对话气泡 */
    lv_obj_t *bg_clock_ = nullptr;
    lv_obj_t *top_pill_ = nullptr;
    lv_obj_t *top_pill_lbl_ = nullptr;
    lv_obj_t *ai_toast_ = nullptr;
    lv_obj_t *ai_toast_lbl_ = nullptr;
    int64_t pill_hide_at_us_ = 0;

    /* 左栏控件 */
    lv_obj_t *voice_btn_ = nullptr;
    lv_obj_t *voice_bars_[5] = {};
    lv_obj_t *cover_img_ = nullptr;
    lv_obj_t *ring_group_ = nullptr;
    lv_obj_t *cover_scrim_ = nullptr;
    lv_image_dsc_t cover_dsc_[2] = {};
    uint8_t cover_dsc_idx_ = 0;
    lv_obj_t *vinyl_dot_ = nullptr;
    lv_obj_t *source_badge_lbl_ = nullptr;
    lv_obj_t *cover_play_lbl_ = nullptr;
    lv_obj_t *cover_count_lbl_ = nullptr;
    lv_obj_t *cover_title_lbl_ = nullptr;
    lv_obj_t *cover_now_lbl_ = nullptr;
    lv_obj_t *tab_tiles_[4] = {};
    lv_obj_t *tab_icos_[4] = {};
    lv_obj_t *tab_lbls_[4] = {};

    /* 右栏顶头 & 列表 & 实用面板 */
    lv_obj_t *right_title_lbl_ = nullptr;
    lv_obj_t *right_sub_lbl_ = nullptr;
    lv_obj_t *list_area_ = nullptr;
    lv_obj_t *tools_panel_ = nullptr;

    /* 当前下载行进度条直接指针（30fps 丝滑无闪烁推进） */
    lv_obj_t *dl_fill_bar_ = nullptr;
    lv_obj_t *dl_pct_lbl_ = nullptr;

    /* 第 4 格「实用」面板控件 */
    lv_obj_t *vu_needle_ = nullptr;
    lv_obj_t *vu_db_lbl_ = nullptr;
    lv_point_precise_t vu_pts_[2] = {};
    float disp_vu_db_ = -52.0f;
    lv_obj_t *sleep_badge_ = nullptr;
    lv_obj_t *sleep_btns_[4] = {};
    lv_obj_t *bright_badge_ = nullptr;
    lv_obj_t *bright_btns_[3] = {};
    lv_obj_t *vol_badge_ = nullptr;
    lv_obj_t *vol_slider_ = nullptr;
    lv_obj_t *sd_info_lbl_ = nullptr;

    /* 底部播控条 */
    lv_obj_t *time_lbl_ = nullptr;
    lv_obj_t *prog_bar_ = nullptr;
    lv_obj_t *mode_btn_ = nullptr;
    lv_obj_t *mode_lbl_ = nullptr;
    lv_obj_t *transport_play_lbl_ = nullptr;
    lv_obj_t *corner_mode_btn_ = nullptr;
    lv_obj_t *corner_mode_lbl_ = nullptr;

    /* 中文拼音搜歌弹窗 */
    lv_obj_t *search_modal_ = nullptr;
    lv_obj_t *search_ta_ = nullptr;
    lv_obj_t *search_py_lbl_ = nullptr;
    lv_obj_t *search_cand_bar_ = nullptr;
    lv_obj_t *search_kb_ = nullptr;
    std::string search_py_buf_;
    bool search_cn_mode_ = true;
    int search_cand_page_ = 0;
    size_t search_cand_total_ = 0;
    uint32_t vinyl_phase_ = 0;
    uint32_t clock_tick_ = 0;
    uint32_t wave_tick_ = 0;
};
} // namespace

namespace {



bool MusicPlayer::run(void)
{
    ESP_LOGI(TAG, "Run MusicPlayer (1280x720 Fullscreen Glass)");
    if (!music_svc::init()) return false;

    last_local_rev_ = 0xFFFFFFFF;
    last_net_rev_ = 0xFFFFFFFF;
    last_radio_rev_ = 0xFFFFFFFF;
    last_cover_rev_ = 0xFFFFFFFF;
    last_active_local_ = -2;
    last_active_net_ = -2;
    last_active_radio_.clear();
    last_sleep_min_ = -1;
    last_bright_pct_ = -1;
    last_ui_vol_ = -1;
    last_play_mode_ = -1;
    last_prog_val_ = -1;
    last_voice_state_ = -1;
    last_ai_visible_ = false;
    last_time_str_.clear();
    swiped_local_idx_ = -1;
    wave_tick_ = 0;
    dl_fill_bar_ = nullptr;
    dl_pct_lbl_ = nullptr;

    root_ = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, 1280, 720);
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    buildUi(root_);
    lv_obj_move_foreground(root_);
    lv_obj_update_layout(root_);
    ESP_LOGI(TAG, "MusicPlayer UI ready: %dx%d", (int)lv_obj_get_width(root_), (int)lv_obj_get_height(root_));
    ui_built_ = true;
    music_svc::setUiVisible(true);
    switchTab(active_tab_);

    if (ui_timer_) { lv_timer_delete(ui_timer_); ui_timer_ = nullptr; }
    ui_timer_ = lv_timer_create([](lv_timer_t *t) {
        static_cast<MusicPlayer *>(lv_timer_get_user_data(t))->onUiTick();
    }, 33, this);

    onUiTick();
    return true;
}

bool MusicPlayer::show(void)
{
    running_ = true;
    if (!root_) return run();
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(root_);
    /* hide(true) 会走 music_svc::shutdown()（s_service_ready=false），而 root_ 仍保留，
       因此再次 show() 只会走 resume()（仅恢复定时器）。必须重新拉起后端，
       否则所有播控在 !s_service_ready 处直接 return，表现为「关闭音乐再进永久失效」。 */
    if (!music_svc::isRunning() && !music_svc::init()) {
        ESP_LOGE(TAG, "MusicPlayer::show: backend re-init failed");
        return false;
    }
    return resume();
}

void MusicPlayer::hide(bool is_close, bool to_mini)
{
    if (search_modal_) lv_obj_add_flag(search_modal_, LV_OBJ_FLAG_HIDDEN);
    pause();
    if (root_) lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    if (is_close) {
        running_ = false;
        music_svc::shutdown();
        if (on_cls_cb_) on_cls_cb_();
    } else if (to_mini) {
        if (on_to_mini_cb_) on_to_mini_cb_();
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
}

bool MusicPlayer::pause(void)
{
    /* 最小化回桌面 / 切 Hermes 干活：仅暂停 UI 定时刷新，后台音乐不中断！ */
    music_svc::setUiVisible(false);
    if (ui_timer_) lv_timer_pause(ui_timer_);
    return true;
}

bool MusicPlayer::resume(void)
{
    music_svc::setUiVisible(true);
    if (ui_timer_) lv_timer_resume(ui_timer_);
    onUiTick();
    return true;
}

bool MusicPlayer::close(void)
{
    music_svc::setUiVisible(false);
    if (ui_timer_) { lv_timer_delete(ui_timer_); ui_timer_ = nullptr; }
    ui_built_ = false;
    if (cover_img_) lv_image_set_src(cover_img_, nullptr);
    cover_img_ = nullptr;
    ring_group_ = nullptr;
    cover_scrim_ = nullptr;
    for (int i = 0; i < 5; ++i) voice_bars_[i] = nullptr;
    dl_fill_bar_ = nullptr;
    dl_pct_lbl_ = nullptr;
    last_dl_percent_ = -1;
    top_pill_ = nullptr;
    ai_toast_ = nullptr;
    ai_toast_lbl_ = nullptr;
    search_modal_ = nullptr;
    music_svc::shutdown();
    return true;
}

/* -------------------------------------------------------------------------- */
/* 全屏毛玻璃视觉布局 (1280×720 铺满屏幕)                                      */
/* -------------------------------------------------------------------------- */
void MusicPlayer::buildUi(lv_obj_t *scr)
{
    const lv_font_t *f = ui_font();

    /* ==================== 1. 固定森林柔光半透明基底 (1280×720) ==================== */
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, 1280, 720);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xC8D6E2), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(0xEADFD2), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 4 个柔和氛围光斑（透过上方全屏半透明 main_card 呈现灵镜级通透感） */
    auto add_orb = [&](int x, int y, int sz, uint32_t hex, lv_opa_t opa) {
        lv_obj_t *orb = make_glass(scr, lv_color_hex(hex), opa, C_WHITE(), LV_OPA_TRANSP, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_size(orb, sz, sz);
        lv_obj_set_pos(orb, x, y);
    };
    add_orb(40,  -40, 440, 0xFFFFFF, 90);   /* 左上翡翠林光 */
    add_orb(780, -80, 480, 0xE0F2FE, 80);   /* 右上冰蓝透光 */
    add_orb(860, 340, 460, 0xFFFFFF, 72);   /* 右下柔绿光晕 */
    add_orb(240, 430, 420, 0xF5E2CC, 85);   /* 左下森林基底 */

    /* ==================== 2. 铺满全屏半透明毛玻璃主容器 (0, 0, 1280×720) ==================== */
    lv_obj_t *main_card = make_glass(scr, C_WHITE(), 136, C_WHITE(), 210, 0, 1);
    lv_obj_set_size(main_card, 1280, 720);
    lv_obj_set_pos(main_card, 0, 0);

    /* ==================== 3. 左栏 (x=18, y=16, w=480, h=688) ==================== */
    lv_obj_t *left_col = lv_obj_create(main_card);
    lv_obj_remove_style_all(left_col);
    lv_obj_set_size(left_col, 480, 688);
    lv_obj_set_pos(left_col, 18, 16);
    lv_obj_clear_flag(left_col, LV_OBJ_FLAG_SCROLLABLE);

    /* --- 3.1 搜索胶囊 (406×62, r=31) + 绿色圆形 AI 语音键 (62×62) --- */
    lv_obj_t *search_pill = make_glass(left_col, C_WHITE(), 28, C_WHITE(), 40, 31, 1);
    lv_obj_set_size(search_pill, 480, 62);
    lv_obj_set_style_bg_opa(search_pill, 165, 0);
    lv_obj_set_style_border_opa(search_pill, 220, 0);
    lv_obj_set_pos(search_pill, 0, 0);
    lv_obj_add_flag(search_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *sp_ico = lv_label_create(search_pill);
    lv_label_set_text(sp_ico, "搜");
    lv_obj_set_style_text_font(sp_ico, f, 0);
    lv_obj_set_style_text_color(sp_ico, C_EMERALD(), 0);
    lv_obj_align(sp_ico, LV_ALIGN_LEFT_MID, 18, 0);

    lv_obj_t *sp_lbl = lv_label_create(search_pill);
    lv_label_set_text(sp_lbl, "歌名 / 歌手（支持拼音）");
    lv_obj_set_style_text_font(sp_lbl, f, 0);
    lv_obj_set_style_text_color(sp_lbl, C_TEXT_SEC(), 0);
    lv_obj_align(sp_lbl, LV_ALIGN_LEFT_MID, 48, 0);
    lv_obj_add_event_cb(search_pill, [](lv_event_t *e) {
        static_cast<MusicPlayer *>(lv_event_get_user_data(e))->openSearchModal();
    }, LV_EVENT_CLICKED, this);

    voice_btn_ = nullptr;

    /* --- 3.2 中段大封面艺术卡片 (480×472, y=78, r=22) —— 纯白珠光液态玻璃风格 --- */
    lv_obj_t *cover_card = make_glass(left_col, lv_color_hex(0xEEF4F9), 228, C_WHITE(), 245, 22, 1);
    lv_obj_set_size(cover_card, 480, 472);
    lv_obj_set_pos(cover_card, 0, 78);
    lv_obj_set_style_bg_grad_color(cover_card, lv_color_hex(0xCBDCEB), 0);
    lv_obj_set_style_bg_grad_dir(cover_card, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_clip_corner(cover_card, true, 0);

    /* 动态专辑封面底图层 (480×472)，无封面或电台时自动隐藏并显示下方珠光唱片 */
    cover_img_ = lv_image_create(cover_card);
    lv_obj_set_size(cover_img_, music_svc::COVER_W, music_svc::COVER_H);
    lv_obj_set_pos(cover_img_, 0, 0);
    lv_obj_set_style_radius(cover_img_, 22, 0);
    lv_obj_set_style_clip_corner(cover_img_, true, 0);
    lv_obj_clear_flag(cover_img_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(cover_img_, LV_OBJ_FLAG_HIDDEN);

    /* 兜底珠光白玻璃唱片装饰组 */
    ring_group_ = lv_obj_create(cover_card);
    lv_obj_remove_style_all(ring_group_);
    lv_obj_set_size(ring_group_, 480, 472);
    lv_obj_set_pos(ring_group_, 0, 0);
    lv_obj_clear_flag(ring_group_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *neon_glow = make_glass(ring_group_, C_WHITE(), 165, C_WHITE(), LV_OPA_TRANSP, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(neon_glow, 264, 264);
    lv_obj_set_pos(neon_glow, 196, 42);

    lv_obj_t *v_outer = make_glass(ring_group_, lv_color_hex(0xE6EFF7), 230, C_WHITE(), 245, LV_RADIUS_CIRCLE, 4);
    lv_obj_set_size(v_outer, 196, 196);
    lv_obj_set_pos(v_outer, 230, 76);

    lv_obj_t *v_mid = make_glass(v_outer, lv_color_hex(0xDAE6F2), 185, C_WHITE(), 235, LV_RADIUS_CIRCLE, 2);
    lv_obj_set_size(v_mid, 134, 134);
    lv_obj_center(v_mid);

    lv_obj_t *v_core = make_glass(v_outer, C_WHITE(), 255, lv_color_hex(0xCBD5E1), 240, LV_RADIUS_CIRCLE, 3);
    lv_obj_set_size(v_core, 66, 66);
    lv_obj_center(v_core);

    lv_obj_t *v_pin = make_glass(v_core, lv_color_hex(0x64748B), 255, lv_color_hex(0x64748B), 0, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(v_pin, 18, 18);
    lv_obj_center(v_pin);

    vinyl_dot_ = make_glass(v_outer, lv_color_hex(0x64748B), 255, C_WHITE(), 200, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(vinyl_dot_, 12, 12);
    lv_obj_set_pos(vinyl_dot_, 92, 12);

    /* 封面底部信息带：默认奶白玻璃；有专辑大图时自动切换深色压暗衬底 */
    cover_scrim_ = make_glass(cover_card, C_WHITE(), 188, C_WHITE(), 235, 0, 1);
    lv_obj_set_size(cover_scrim_, 480, 144);
    lv_obj_set_pos(cover_scrim_, 0, 328);

    source_badge_lbl_ = nullptr;

    /* 封面底部左侧 72×72 石墨灰圆形播放键 */
    lv_obj_t *cplay_btn = make_glass(cover_card, lv_color_hex(0x64748B), LV_OPA_COVER, C_WHITE(), 95, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_style_bg_grad_color(cplay_btn, lv_color_hex(0x475569), 0);
    lv_obj_set_style_bg_grad_dir(cplay_btn, LV_GRAD_DIR_VER, 0);
    lv_obj_set_size(cplay_btn, 72, 72);
    lv_obj_set_pos(cplay_btn, 22, 368);
    lv_obj_add_flag(cplay_btn, LV_OBJ_FLAG_CLICKABLE);
    cover_play_lbl_ = lv_label_create(cplay_btn);
    lv_label_set_text(cover_play_lbl_, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_font(cover_play_lbl_, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(cover_play_lbl_, C_WHITE(), 0);
    lv_obj_center(cover_play_lbl_);
    lv_obj_add_event_cb(cplay_btn, [](lv_event_t *e) {
        (void)e;
        music_svc::togglePlayPause();
    }, LV_EVENT_CLICKED, nullptr);

    /* 封面底部三行元数据 */
    cover_count_lbl_ = lv_label_create(cover_card);
    lv_label_set_text(cover_count_lbl_, "0 Songs");
    lv_obj_set_style_text_font(cover_count_lbl_, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(cover_count_lbl_, lv_color_hex(0x475569), 0);
    lv_obj_set_pos(cover_count_lbl_, 110, 362);

    cover_title_lbl_ = lv_label_create(cover_card);
    lv_label_set_text(cover_title_lbl_, "默认歌单");
    lv_label_set_long_mode(cover_title_lbl_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(cover_title_lbl_, 352);
    lv_obj_set_style_text_font(cover_title_lbl_, f, 0);
    lv_obj_set_style_text_color(cover_title_lbl_, C_TEXT_PRI(), 0);
    lv_obj_set_pos(cover_title_lbl_, 110, 386);

    cover_now_lbl_ = lv_label_create(cover_card);
    lv_label_set_text(cover_now_lbl_, "点击曲目或搜索开始播放");
    lv_label_set_long_mode(cover_now_lbl_, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_width(cover_now_lbl_, 352);
    lv_obj_set_style_text_font(cover_now_lbl_, f, 0);
    lv_obj_set_style_text_color(cover_now_lbl_, C_TEXT_SEC(), 0);
    lv_obj_set_pos(cover_now_lbl_, 110, 416);

    /* --- 3.3 左下 4 个大圆角玻璃方块 Tab (y=566, 4× 111×122, gap=12, r=18) --- */
    static const char *TAB_ICONS[4] = {
        LV_SYMBOL_DIRECTORY, LV_SYMBOL_DOWNLOAD, LV_SYMBOL_WIFI, LV_SYMBOL_SETTINGS
    };
    static const char *TAB_NAMES[4] = { "本地", "网路", "电台", "功能" };
    for (int i = 0; i < 4; ++i) {
        lv_obj_t *tile = make_glass(left_col, C_WHITE(), 24, C_WHITE(), 28, 18, 1);
        lv_obj_set_size(tile, 111, 122);
        lv_obj_set_pos(tile, i * (111 + 12), 566);
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(tile, reinterpret_cast<void *>(static_cast<intptr_t>(i)));

        lv_obj_t *ico = lv_label_create(tile);
        lv_label_set_text(ico, TAB_ICONS[i]);
        lv_obj_set_style_text_font(ico, &lv_font_montserrat_26, 0);
        lv_obj_set_style_text_color(ico, C_TEXT_SEC(), 0);
        lv_obj_align(ico, LV_ALIGN_TOP_MID, 0, 26);

        lv_obj_t *lbl = lv_label_create(tile);
        lv_label_set_text(lbl, TAB_NAMES[i]);
        lv_obj_set_style_text_font(lbl, f, 0);
        lv_obj_set_style_text_color(lbl, C_TEXT_SEC(), 0);
        lv_obj_align(lbl, LV_ALIGN_BOTTOM_MID, 0, -22);

        lv_obj_add_event_cb(tile, [](lv_event_t *e) {
            auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
            lv_obj_t *t = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(t)));
            self->switchTab(idx);
        }, LV_EVENT_CLICKED, this);

        tab_tiles_[i] = tile;
        tab_icos_[i] = ico;
        tab_lbls_[i] = lbl;
    }

    /* ==================== 4. 右栏 (x=518, y=16, w=744, h=688) ==================== */
    lv_obj_t *right_col = lv_obj_create(main_card);
    lv_obj_remove_style_all(right_col);
    lv_obj_set_size(right_col, 744, 688);
    lv_obj_set_pos(right_col, 518, 16);
    lv_obj_clear_flag(right_col, LV_OBJ_FLAG_SCROLLABLE);

    /* --- 4.1 右栏顶头 (744×56) --- */
    lv_obj_t *rhdr = lv_obj_create(right_col);
    lv_obj_remove_style_all(rhdr);
    lv_obj_set_size(rhdr, 744, 56);
    lv_obj_set_pos(rhdr, 0, 0);
    lv_obj_set_style_border_color(rhdr, C_WHITE(), 0);
    lv_obj_set_style_border_opa(rhdr, 26, 0);
    lv_obj_set_style_border_side(rhdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(rhdr, 1, 0);
    lv_obj_clear_flag(rhdr, LV_OBJ_FLAG_SCROLLABLE);

    right_title_lbl_ = lv_label_create(rhdr);
    lv_label_set_text(right_title_lbl_, "歌曲列表");
    lv_obj_set_style_text_font(right_title_lbl_, f, 0);
    lv_obj_set_style_text_color(right_title_lbl_, C_TEXT_PRI(), 0);
    lv_obj_align(right_title_lbl_, LV_ALIGN_LEFT_MID, 0, -2);

    lv_obj_t *sub_pill = make_glass(rhdr, C_WHITE(), 145, C_WHITE(), 210, 15, 1);
    lv_obj_set_size(sub_pill, 412, 30);
    lv_obj_set_pos(sub_pill, 116, 12);
    right_sub_lbl_ = lv_label_create(sub_pill);
    lv_label_set_text(right_sub_lbl_, "/sdcard/music · 左滑单曲可删");
    lv_label_set_long_mode(right_sub_lbl_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(right_sub_lbl_, 388);
    lv_obj_set_style_text_font(right_sub_lbl_, f, 0);
    lv_obj_set_style_text_color(right_sub_lbl_, C_TEXT_SEC(), 0);
    lv_obj_align(right_sub_lbl_, LV_ALIGN_LEFT_MID, 12, 0);

    /* 右栏顶头时钟（并入 rhdr，避免全屏模式下与右上 ✕ 按钮重叠） */
    bg_clock_ = lv_label_create(rhdr);
    lv_label_set_text(bg_clock_, "22:00");
    lv_obj_set_style_text_font(bg_clock_, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(bg_clock_, C_TEXT_SEC(), 0);
    lv_obj_set_style_text_opa(bg_clock_, 210, 0);
    lv_obj_align(bg_clock_, LV_ALIGN_RIGHT_MID, -118, -2);

    /* 右上圆形 — 最小化按钮（后台播放） */
    lv_obj_t *min_btn = make_glass(rhdr, C_WHITE(), 175, C_WHITE(), 225, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(min_btn, 46, 46);
    lv_obj_set_pos(min_btn, 640, 3);
    lv_obj_add_flag(min_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *min_l = lv_label_create(min_btn);
    lv_label_set_text(min_l, "—");
    lv_obj_set_style_text_font(min_l, f, 0);
    lv_obj_set_style_text_color(min_l, C_TEXT_PRI(), 0);
    lv_obj_center(min_l);
    lv_obj_add_event_cb(min_btn, [](lv_event_t *e) {
        static_cast<MusicPlayer *>(lv_event_get_user_data(e))->hide(false);
    }, LV_EVENT_CLICKED, this);

    /* 右上圆形 ✕ 完全退出按钮（停播释放 I2S） */
    lv_obj_t *cls_btn = make_glass(rhdr, C_WHITE(), 175, C_WHITE(), 225, LV_RADIUS_CIRCLE, 1);
    lv_obj_set_size(cls_btn, 46, 46);
    lv_obj_set_pos(cls_btn, 698, 3);
    lv_obj_add_flag(cls_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *cls_l = lv_label_create(cls_btn);
    lv_label_set_text(cls_l, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(cls_l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cls_l, C_TEXT_PRI(), 0);
    lv_obj_center(cls_l);
    lv_obj_add_event_cb(cls_btn, [](lv_event_t *e) {
        static_cast<MusicPlayer *>(lv_event_get_user_data(e))->hide(true);
    }, LV_EVENT_CLICKED, this);

    /* --- 4.2 中间滚动列表区 (744×552, y=62) --- */
    list_area_ = lv_obj_create(right_col);
    lv_obj_remove_style_all(list_area_);
    lv_obj_set_size(list_area_, 744, 552);
    lv_obj_set_pos(list_area_, 0, 62);
    lv_obj_set_flex_flow(list_area_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list_area_, 6, 0);
    lv_obj_set_style_pad_ver(list_area_, 4, 0);
    lv_obj_set_scroll_dir(list_area_, LV_DIR_VER);

    /* --- 4.3 第 4 格「实用」控制面板 (744×552, y=62) --- */
    buildToolsPanel(right_col);

    /* --- 4.4 底部播控条 (744×68, y=620，右下角音乐/电台图标联动) --- */
    lv_obj_t *tbar = lv_obj_create(right_col);
    lv_obj_remove_style_all(tbar);
    lv_obj_set_size(tbar, 744, 68);
    lv_obj_set_pos(tbar, 0, 620);
    lv_obj_set_style_border_color(tbar, C_WHITE(), 0);
    lv_obj_set_style_border_opa(tbar, 36, 0);
    lv_obj_set_style_border_side(tbar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(tbar, 1, 0);
    lv_obj_clear_flag(tbar, LV_OBJ_FLAG_SCROLLABLE);

    time_lbl_ = lv_label_create(tbar);
    lv_label_set_text(time_lbl_, "0:00");
    lv_obj_set_style_text_font(time_lbl_, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(time_lbl_, C_TEXT_PRI(), 0);
    lv_obj_set_pos(time_lbl_, 0, 24);

    prog_bar_ = lv_bar_create(tbar);
    lv_obj_set_size(prog_bar_, 362, 8);
    lv_obj_set_pos(prog_bar_, 68, 31);
    lv_bar_set_range(prog_bar_, 0, 1000);
    lv_obj_set_style_bg_color(prog_bar_, C_TEXT_PRI(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(prog_bar_, 35, LV_PART_MAIN);
    lv_obj_set_style_bg_color(prog_bar_, lv_color_hex(0x64748B), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(prog_bar_, lv_color_hex(0x475569), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(prog_bar_, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    lv_obj_set_style_radius(prog_bar_, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(prog_bar_, 4, LV_PART_INDICATOR);

    auto make_ctrl = [&](int x, const char *sym, bool primary, lv_obj_t **out_lbl) -> lv_obj_t * {
        lv_obj_t *b = make_glass(tbar, C_WHITE(), primary ? LV_OPA_COVER : 140,
                                 C_WHITE(), primary ? LV_OPA_COVER : 190, 14, 1);
        lv_obj_set_size(b, 50, 50);
        lv_obj_set_pos(b, x, 12);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, sym);
        lv_obj_set_style_text_font(l, primary ? &lv_font_montserrat_24 : &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, C_TEXT_PRI(), 0);
        lv_obj_center(l);
        if (out_lbl) *out_lbl = l;
        return b;
    };

    mode_btn_ = make_ctrl(452, LV_SYMBOL_SHUFFLE, false, &mode_lbl_);
    lv_obj_add_event_cb(mode_btn_, [](lv_event_t *e) { (void)e; music_svc::cyclePlayMode(); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *prev_b = make_ctrl(510, LV_SYMBOL_PREV, false, nullptr);
    lv_obj_add_event_cb(prev_b, [](lv_event_t *e) { (void)e; music_svc::playPrev(); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *play_b = make_ctrl(568, LV_SYMBOL_PLAY, true, &transport_play_lbl_);
    lv_obj_add_event_cb(play_b, [](lv_event_t *e) { (void)e; music_svc::togglePlayPause(); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *next_b = make_ctrl(626, LV_SYMBOL_NEXT, false, nullptr);
    lv_obj_add_event_cb(next_b, [](lv_event_t *e) { (void)e; music_svc::playNext(); }, LV_EVENT_CLICKED, nullptr);

    /* 最右下角图标按钮：单击切换为桌面小音乐卡 */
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
        static_cast<MusicPlayer *>(lv_event_get_user_data(e))->hide(false, true);
    }, LV_EVENT_CLICKED, this);

    /* ==================== 5. 顶部居中深色灵动岛胶囊 (✓ 下载完成 ✕) ==================== */
    top_pill_ = make_glass(scr, lv_color_hex(0x0A141C), 240, C_EMERALD(), 120, 26, 1);
    lv_obj_set_size(top_pill_, LV_SIZE_CONTENT, 52);
    lv_obj_set_style_pad_hor(top_pill_, 18, 0);
    lv_obj_set_flex_flow(top_pill_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_pill_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top_pill_, 14, 0);
    lv_obj_align(top_pill_, LV_ALIGN_TOP_MID, 0, 14);

    top_pill_lbl_ = lv_label_create(top_pill_);
    lv_label_set_text(top_pill_lbl_, LV_SYMBOL_OK " 下载完成");
    lv_obj_set_style_text_font(top_pill_lbl_, f, 0);
    lv_obj_set_style_text_color(top_pill_lbl_, C_WHITE(), 0);

    lv_obj_t *pill_x = lv_label_create(top_pill_);
    lv_label_set_text(pill_x, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(pill_x, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(pill_x, C_TEXT_SEC(), 0);
    lv_obj_add_flag(pill_x, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(pill_x, [](lv_event_t *e) {
        static_cast<MusicPlayer *>(lv_event_get_user_data(e))->hideTopPill();
    }, LV_EVENT_CLICKED, this);
    lv_obj_add_flag(top_pill_, LV_OBJ_FLAG_HIDDEN);

    /* ==================== 5.5 底部悬浮白色小智 AI 对话气泡 ==================== */
    ai_toast_ = make_glass(scr, lv_color_hex(0xF2F8F5), 245, C_EMERALD(), 110, 26, 1);
    lv_obj_set_size(ai_toast_, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_max_width(ai_toast_, 960, 0);
    lv_obj_set_style_pad_hor(ai_toast_, 24, 0);
    lv_obj_set_style_pad_ver(ai_toast_, 10, 0);
    lv_obj_align(ai_toast_, LV_ALIGN_BOTTOM_MID, 0, -14);
    ai_toast_lbl_ = lv_label_create(ai_toast_);
    lv_label_set_text(ai_toast_lbl_, "");
    lv_label_set_long_mode(ai_toast_lbl_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(ai_toast_lbl_, 900, 0);
    lv_obj_set_style_text_font(ai_toast_lbl_, f, 0);
    lv_obj_set_style_text_color(ai_toast_lbl_, lv_color_hex(0x1C2D27), 0);
    lv_obj_center(ai_toast_lbl_);
    lv_obj_add_flag(ai_toast_, LV_OBJ_FLAG_HIDDEN);

    /* ==================== 6. 中文拼音搜歌弹窗 ==================== */
    buildSearchModal(scr);
}

/* -------------------------------------------------------------------------- */
/* 第 4 格「实用」控制面板（去掉换肤，改为：固定紧凑 VU + 睡眠定时 + 亮度/音量 + 独立直连状态） */
/* -------------------------------------------------------------------------- */
void MusicPlayer::buildToolsPanel(lv_obj_t *parent)
{
    const lv_font_t *f = ui_font();

    tools_panel_ = lv_obj_create(parent);
    lv_obj_remove_style_all(tools_panel_);
    lv_obj_set_size(tools_panel_, 744, 552);
    lv_obj_set_pos(tools_panel_, 0, 62);
    lv_obj_clear_flag(tools_panel_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(tools_panel_, LV_OBJ_FLAG_HIDDEN);

    /* 1) 上方固定半透明翡翠风格紧凑实时 VU 表 (744×172, r=16) —— 零换肤按钮 */
    lv_obj_t *vu_box = make_glass(tools_panel_, lv_color_hex(0x0A1A16), 190, C_EMERALD(), 70, 16, 1);
    lv_obj_set_size(vu_box, 744, 172);
    lv_obj_set_pos(vu_box, 0, 6);
    lv_obj_set_style_clip_corner(vu_box, true, 0);

    lv_obj_t *vu_arc = lv_arc_create(vu_box);
    lv_obj_set_size(vu_arc, 440, 440);
    lv_obj_set_pos(vu_arc, 152, 30);
    lv_arc_set_bg_angles(vu_arc, 224, 316);
    lv_arc_set_value(vu_arc, 0);
    lv_obj_remove_style(vu_arc, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(vu_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(vu_arc, 9, LV_PART_MAIN);
    lv_obj_set_style_arc_color(vu_arc, C_EMERALD(), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(vu_arc, 175, LV_PART_MAIN);
    lv_obj_set_style_arc_width(vu_arc, 0, LV_PART_INDICATOR);

    lv_obj_t *vu_red = lv_arc_create(vu_box);
    lv_obj_set_size(vu_red, 440, 440);
    lv_obj_set_pos(vu_red, 152, 30);
    lv_arc_set_bg_angles(vu_red, 290, 316);
    lv_arc_set_value(vu_red, 0);
    lv_obj_remove_style(vu_red, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(vu_red, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(vu_red, 11, LV_PART_MAIN);
    lv_obj_set_style_arc_color(vu_red, C_CORAL(), LV_PART_MAIN);
    lv_obj_set_style_arc_width(vu_red, 0, LV_PART_INDICATOR);

    lv_obj_t *vu_tag = lv_label_create(vu_box);
    lv_label_set_text(vu_tag, "VU · 实时输出电平");
    lv_obj_set_style_text_font(vu_tag, f, 0);
    lv_obj_set_style_text_color(vu_tag, C_EMERALD(), 0);
    lv_obj_set_pos(vu_tag, 18, 12);

    vu_db_lbl_ = lv_label_create(vu_box);
    lv_label_set_text(vu_db_lbl_, "-52.0 dB");
    lv_obj_set_style_text_font(vu_db_lbl_, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(vu_db_lbl_, C_TEXT_PRI(), 0);
    lv_obj_align(vu_db_lbl_, LV_ALIGN_TOP_RIGHT, -18, 14);

    vu_pts_[0] = { 372, 250 };
    vu_pts_[1] = { 220, 92 };
    vu_needle_ = lv_line_create(vu_box);
    lv_line_set_points(vu_needle_, vu_pts_, 2);
    lv_obj_set_style_line_width(vu_needle_, 4, 0);
    lv_obj_set_style_line_rounded(vu_needle_, true, 0);
    lv_obj_set_style_line_color(vu_needle_, C_CORAL(), 0);

    /* 2) 左中卡：睡眠定时自动停播 (364×172, x=0, y=192) */
    lv_obj_t *c_sleep = make_glass(tools_panel_, C_WHITE(), 155, C_WHITE(), 220, 16, 1);
    lv_obj_set_size(c_sleep, 364, 172);
    lv_obj_set_pos(c_sleep, 0, 192);
    lv_obj_t *st1 = lv_label_create(c_sleep);
    lv_label_set_text(st1, "睡眠定时停播");
    lv_obj_set_style_text_font(st1, f, 0);
    lv_obj_set_style_text_color(st1, C_TEXT_PRI(), 0);
    lv_obj_set_pos(st1, 16, 16);

    sleep_badge_ = lv_label_create(c_sleep);
    lv_label_set_text(sleep_badge_, "未开启");
    lv_obj_set_style_text_font(sleep_badge_, f, 0);
    lv_obj_set_style_text_color(sleep_badge_, C_EMERALD(), 0);
    lv_obj_align(sleep_badge_, LV_ALIGN_TOP_RIGHT, -16, 16);

    static const int SLEEP_MINS[4] = { 0, 15, 30, 60 };
    static const char *SLEEP_TXT[4] = { "关闭", "15分", "30分", "60分" };
    for (int i = 0; i < 4; ++i) {
        lv_obj_t *b = make_glass(c_sleep, C_WHITE(), 170, C_WHITE(), 220, 12, 1);
        lv_obj_set_size(b, 78, 48);
        lv_obj_set_pos(b, 16 + i * 85, 88);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(b, reinterpret_cast<void *>(static_cast<intptr_t>(SLEEP_MINS[i])));
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, SLEEP_TXT[i]);
        lv_obj_set_style_text_font(l, f, 0);
        lv_obj_set_style_text_color(l, C_TEXT_PRI(), 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            lv_obj_t *btn = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            int mins = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
            music_svc::setSleepTimerMinutes(mins);
        }, LV_EVENT_CLICKED, nullptr);
        sleep_btns_[i] = b;
    }

    /* 3) 右中卡：护眼屏幕亮度 (364×172, x=380, y=192) */
    lv_obj_t *c_br = make_glass(tools_panel_, C_WHITE(), 155, C_WHITE(), 220, 16, 1);
    lv_obj_set_size(c_br, 364, 172);
    lv_obj_set_pos(c_br, 380, 192);
    lv_obj_t *bt1 = lv_label_create(c_br);
    lv_label_set_text(bt1, "屏幕亮度");
    lv_obj_set_style_text_font(bt1, f, 0);
    lv_obj_set_style_text_color(bt1, C_TEXT_PRI(), 0);
    lv_obj_set_pos(bt1, 16, 16);

    bright_badge_ = lv_label_create(c_br);
    lv_label_set_text(bright_badge_, "70%");
    lv_obj_set_style_text_font(bright_badge_, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(bright_badge_, C_EMERALD(), 0);
    lv_obj_align(bright_badge_, LV_ALIGN_TOP_RIGHT, -16, 16);

    static const int BR_VALS[3] = { 15, 65, 95 };
    static const char *BR_TXT[3] = { "暗屏", "护眼", "明亮" };
    for (int i = 0; i < 3; ++i) {
        lv_obj_t *b = make_glass(c_br, C_WHITE(), 170, C_WHITE(), 220, 12, 1);
        lv_obj_set_size(b, 104, 48);
        lv_obj_set_pos(b, 16 + i * 114, 88);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(b, reinterpret_cast<void *>(static_cast<intptr_t>(BR_VALS[i])));
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, BR_TXT[i]);
        lv_obj_set_style_text_font(l, f, 0);
        lv_obj_set_style_text_color(l, C_TEXT_PRI(), 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            lv_obj_t *btn = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            int pct = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
            music_svc::setBrightness(pct);
        }, LV_EVENT_CLICKED, nullptr);
        bright_btns_[i] = b;
    }

    /* 4) 左下卡：扬声器音量调节 (364×172, x=0, y=378) */
    lv_obj_t *c_vol = make_glass(tools_panel_, C_WHITE(), 155, C_WHITE(), 220, 16, 1);
    lv_obj_set_size(c_vol, 364, 172);
    lv_obj_set_pos(c_vol, 0, 378);
    lv_obj_t *vt1 = lv_label_create(c_vol);
    lv_label_set_text(vt1, LV_SYMBOL_VOLUME_MAX " 扬声器音量");
    lv_obj_set_style_text_font(vt1, f, 0);
    lv_obj_set_style_text_color(vt1, C_TEXT_PRI(), 0);
    lv_obj_set_pos(vt1, 16, 16);

    vol_badge_ = lv_label_create(c_vol);
    lv_label_set_text(vol_badge_, "75%");
    lv_obj_set_style_text_font(vol_badge_, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(vol_badge_, C_EMERALD(), 0);
    lv_obj_align(vol_badge_, LV_ALIGN_TOP_RIGHT, -16, 16);

    vol_slider_ = lv_slider_create(c_vol);
    lv_obj_set_size(vol_slider_, 320, 14);
    lv_obj_set_pos(vol_slider_, 22, 96);
    lv_slider_set_range(vol_slider_, 0, 100);
    lv_slider_set_value(vol_slider_, music_svc::getVolume(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vol_slider_, C_WHITE(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(vol_slider_, 56, LV_PART_MAIN);
    lv_obj_set_style_bg_color(vol_slider_, lv_color_hex(0x64748B), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(vol_slider_, C_WHITE(), LV_PART_KNOB);
    lv_obj_add_event_cb(vol_slider_, [](lv_event_t *e) {
        auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
        int v = (int)lv_slider_get_value(self->vol_slider_);
        if (v == self->last_ui_vol_) return;
        self->last_ui_vol_ = v;
        music_svc::setVolume(v);
        if (self->vol_badge_) {
            char b[16];
            snprintf(b, sizeof(b), "%d%%", v);
            lv_label_set_text(self->vol_badge_, b);
        }
    }, LV_EVENT_VALUE_CHANGED, this);

    /* 5) 右下卡：平板独立直连网络 & TF 卡存储状态 (364×172, x=380, y=378) */
    lv_obj_t *c_sd = make_glass(tools_panel_, C_WHITE(), 155, C_WHITE(), 220, 16, 1);
    lv_obj_set_size(c_sd, 364, 172);
    lv_obj_set_pos(c_sd, 380, 378);

    lv_obj_t *nt1 = lv_label_create(c_sd);
    lv_label_set_text(nt1, "独立联网 & TF 卡");
    lv_obj_set_style_text_font(nt1, f, 0);
    lv_obj_set_style_text_color(nt1, C_TEXT_PRI(), 0);
    lv_obj_set_pos(nt1, 16, 14);

    lv_obj_t *rescan_b = make_glass(c_sd, C_EMERALD(), 46, C_EMERALD(), 150, 10, 1);
    lv_obj_set_size(rescan_b, 80, 30);
    lv_obj_align(rescan_b, LV_ALIGN_TOP_RIGHT, -12, 12);
    lv_obj_add_flag(rescan_b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *rl = lv_label_create(rescan_b);
    lv_label_set_text(rl, "重扫");
    lv_obj_set_style_text_font(rl, f, 0);
    lv_obj_set_style_text_color(rl, C_EMERALD(), 0);
    lv_obj_center(rl);
    lv_obj_add_event_cb(rescan_b, [](lv_event_t *e) {
        (void)e;
        music_svc::rescanLocal(false);
        music_svc::loadRadios();
    }, LV_EVENT_CLICKED, nullptr);

    sd_info_lbl_ = lv_label_create(c_sd);
    lv_label_set_text(sd_info_lbl_, "平板直连外网 · 无需主机\nTF 卡：正在读取容量…");
    lv_obj_set_width(sd_info_lbl_, 332);
    lv_obj_set_style_text_font(sd_info_lbl_, f, 0);
    lv_obj_set_style_text_color(sd_info_lbl_, C_TEXT_SEC(), 0);
    lv_obj_set_pos(sd_info_lbl_, 16, 62);
}

void MusicPlayer::updateCompactVu(float l_db, float r_db)
{
    float avg = (l_db + r_db) * 0.5f;
    disp_vu_db_ = (avg > disp_vu_db_) ? (disp_vu_db_ * 0.28f + avg * 0.72f)
                                      : (disp_vu_db_ * 0.80f + avg * 0.20f);
    if (active_tab_ != 3 || !vu_needle_) return;

    float norm = (disp_vu_db_ + 46.0f) / 46.0f;
    if (norm < 0.0f) norm = 0.0f;
    if (norm > 1.0f) norm = 1.0f;
    float deg = -44.0f + norm * 88.0f;
    float rad = deg * 3.14159265f / 180.0f;
    constexpr float cx = 372.0f, cy = 250.0f, len = 220.0f;
    vu_pts_[0].x = cx;
    vu_pts_[0].y = cy;
    vu_pts_[1].x = cx + sinf(rad) * len;
    vu_pts_[1].y = cy - cosf(rad) * len;
    lv_line_set_points(vu_needle_, vu_pts_, 2);
    if (vu_db_lbl_) {
        char b[24];
        snprintf(b, sizeof(b), "%+.1f dB", disp_vu_db_);
        lv_label_set_text(vu_db_lbl_, b);
    }
}

void MusicPlayer::updateToolsPanelState(const music_svc::UiSnapshot &snap)
{
    if (active_tab_ != 3) return;
    static const int SLEEP_MINS[4] = { 0, 15, 30, 60 };
    if (snap.sleep_total_min != last_sleep_min_) {
        last_sleep_min_ = snap.sleep_total_min;
        for (int i = 0; i < 4; ++i) {
            if (!sleep_btns_[i]) continue;
            bool on = (snap.sleep_total_min == SLEEP_MINS[i]);
            lv_obj_set_style_bg_color(sleep_btns_[i], on ? C_EMERALD() : C_WHITE(), 0);
            lv_obj_set_style_bg_opa(sleep_btns_[i], on ? 62 : 24, 0);
            lv_obj_set_style_border_color(sleep_btns_[i], on ? C_EMERALD() : C_WHITE(), 0);
            lv_obj_set_style_border_opa(sleep_btns_[i], on ? 180 : 36, 0);
        }
    }
    if (sleep_badge_) {
        char sb[32];
        if (snap.sleep_remain_sec > 0) {
            snprintf(sb, sizeof(sb), "剩 %d:%02d", snap.sleep_remain_sec / 60, snap.sleep_remain_sec % 60);
        } else {
            snprintf(sb, sizeof(sb), "未开启");
        }
        if (strcmp(lv_label_get_text(sleep_badge_), sb) != 0) lv_label_set_text(sleep_badge_, sb);
    }

    static const int BR_VALS[3] = { 15, 65, 95 };
    if (snap.brightness != last_bright_pct_) {
        last_bright_pct_ = snap.brightness;
        for (int i = 0; i < 3; ++i) {
            if (!bright_btns_[i]) continue;
            bool on = (abs(snap.brightness - BR_VALS[i]) <= 12);
            lv_obj_set_style_bg_color(bright_btns_[i], on ? C_EMERALD() : C_WHITE(), 0);
            lv_obj_set_style_bg_opa(bright_btns_[i], on ? 62 : 24, 0);
            lv_obj_set_style_border_color(bright_btns_[i], on ? C_EMERALD() : C_WHITE(), 0);
            lv_obj_set_style_border_opa(bright_btns_[i], on ? 180 : 36, 0);
        }
    }
    if (bright_badge_) {
        char bb[16];
        snprintf(bb, sizeof(bb), "%d%%", snap.brightness);
        if (strcmp(lv_label_get_text(bright_badge_), bb) != 0) lv_label_set_text(bright_badge_, bb);
    }
    if (vol_slider_ && !lv_obj_has_state(vol_slider_, LV_STATE_PRESSED) && snap.volume != last_ui_vol_) {
        last_ui_vol_ = snap.volume;
        lv_slider_set_value(vol_slider_, snap.volume, LV_ANIM_OFF);
        if (vol_badge_) {
            char vb[16];
            snprintf(vb, sizeof(vb), "%d%%", snap.volume);
            lv_label_set_text(vol_badge_, vb);
        }
    }
    if (sd_info_lbl_) {
        char ib[160];
        if (snap.sd_mounted && snap.sd_total_mb > 0) {
            snprintf(ib, sizeof(ib), "直连外网 · 无需主机\nTF 卡可用 %.1f / %.1f GB",
                     (double)snap.sd_free_mb / 1024.0, (double)snap.sd_total_mb / 1024.0);
        } else {
            snprintf(ib, sizeof(ib), "直连外网 · 无需主机\n%s",
                     snap.sd_mounted ? "TF 卡已挂载" : "未检测到 TF 卡（示例模式）");
        }
        if (strcmp(lv_label_get_text(sd_info_lbl_), ib) != 0) lv_label_set_text(sd_info_lbl_, ib);
    }
}

/* -------------------------------------------------------------------------- */
/* Tab 切换 + 右下角图标联动（本地/网络=音乐符号 ♪，电台=电台广播符号）         */
/* -------------------------------------------------------------------------- */
void MusicPlayer::updateCornerModeIcon()
{
    return;
    if (active_tab_ == 2) {
        /* 电台页面：右下角切换为电台广播符号 */
        lv_label_set_text(corner_mode_lbl_, LV_SYMBOL_WIFI);
        lv_obj_set_style_text_color(corner_mode_lbl_, C_AMBER(), 0);
    } else {
        /* 本地 / 网络页面：右下角保持音乐符号 ♪ */
        lv_label_set_text(corner_mode_lbl_, LV_SYMBOL_AUDIO);
        lv_obj_set_style_text_color(corner_mode_lbl_, C_EMERALD(), 0);
    }
}

void MusicPlayer::switchTab(int tab)
{
    if (tab < 0 || tab > 3) tab = 0;
    active_tab_ = tab;
    swiped_local_idx_ = -1;

    for (int i = 0; i < 4; ++i) {
        bool on = (i == active_tab_);
        if (tab_tiles_[i]) {
            lv_obj_set_style_bg_color(tab_tiles_[i], on ? C_WHITE() : C_TEXT_PRI(), 0);
            lv_obj_set_style_bg_opa(tab_tiles_[i], on ? LV_OPA_COVER : 86, 0);
            lv_obj_set_style_border_color(tab_tiles_[i], C_WHITE(), 0);
            lv_obj_set_style_border_opa(tab_tiles_[i], on ? LV_OPA_COVER : 96, 0);
        }
        if (tab_icos_[i]) lv_obj_set_style_text_color(tab_icos_[i], on ? C_TEXT_PRI() : C_WHITE(), 0);
        if (tab_lbls_[i]) lv_obj_set_style_text_color(tab_lbls_[i], on ? C_TEXT_PRI() : C_WHITE(), 0);
    }

    updateCornerModeIcon();

    if (active_tab_ == 3) {
        if (list_area_) lv_obj_add_flag(list_area_, LV_OBJ_FLAG_HIDDEN);
        if (tools_panel_) lv_obj_clear_flag(tools_panel_, LV_OBJ_FLAG_HIDDEN);
        if (right_title_lbl_) lv_label_set_text(right_title_lbl_, "功能控制");
        if (right_sub_lbl_) lv_label_set_text(right_sub_lbl_, "睡眠定时 · 亮度音量 · 独立直连");
    } else {
        if (tools_panel_) lv_obj_add_flag(tools_panel_, LV_OBJ_FLAG_HIDDEN);
        if (list_area_) lv_obj_clear_flag(list_area_, LV_OBJ_FLAG_HIDDEN);
        /* 强制按新 Tab 重建列表 */
        last_local_rev_ = 0xFFFFFFFF;
        last_net_rev_ = 0xFFFFFFFF;
        last_radio_rev_ = 0xFFFFFFFF;
    }
}

/* -------------------------------------------------------------------------- */
/* 本地列表重建（行高 66px，播放行珊瑚红高亮，左滑 / 点 ⋮ 出现红色垃圾桶）      */
/* -------------------------------------------------------------------------- */
void MusicPlayer::rebuildLocalList(const music_svc::UiSnapshot &snap)
{
    if (!list_area_ || active_tab_ != 0) return;
    lv_obj_clean(list_area_);
    dl_fill_bar_ = nullptr;
    dl_pct_lbl_ = nullptr;
    last_dl_percent_ = -1;
    const lv_font_t *f = ui_font();

    auto tracks = music_svc::getLocalTracks();
    if (right_title_lbl_) lv_label_set_text(right_title_lbl_, "歌曲列表");
    if (right_sub_lbl_) {
        char sb[96];
        snprintf(sb, sizeof(sb), "%s · %u 首 · 左滑单曲可删",
                 snap.sd_mounted ? "/sdcard/music" : "/spiffs/music", (unsigned)tracks.size());
        lv_label_set_text(right_sub_lbl_, sb);
    }

    if (tracks.empty()) {
        lv_obj_t *emp = lv_label_create(list_area_);
        lv_label_set_text(emp, "本地暂无曲目 · 点左上搜索框直连搜歌并下载到 TF 卡");
        lv_obj_set_style_text_font(emp, f, 0);
        lv_obj_set_style_text_color(emp, C_TEXT_MUTE(), 0);
        return;
    }

    for (int i = 0; i < (int)tracks.size(); ++i) {
        const auto &t = tracks[i];
        bool is_act = (snap.source_kind == music_svc::SourceKind::LOCAL && snap.active_local_idx == i);
        bool is_swiped = (swiped_local_idx_ == i && t.on_sd);

        lv_obj_t *row = make_glass(list_area_,
                                   is_act ? C_CORAL() : C_WHITE(),
                                   is_act ? 34 : 145,
                                   is_act ? C_CORAL() : C_WHITE(),
                                   is_act ? 90 : 210, 14, 1);
        lv_obj_set_size(row, LIST_ROW_W, LIST_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);   /* 左滑手势冒泡到行，展开删除 */
        lv_obj_set_user_data(row, reinterpret_cast<void *>(static_cast<intptr_t>(i)));

        lv_obj_t *idx_l = lv_label_create(row);
        char ib[12];
        snprintf(ib, sizeof(ib), "%d", i + 1);
        lv_label_set_text(idx_l, ib);
        lv_obj_set_style_text_font(idx_l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(idx_l, is_act ? C_CORAL() : C_TEXT_SEC(), 0);
        lv_obj_set_pos(idx_l, 14, 21);

        int tw = is_swiped ? 524 : 596;
        lv_obj_t *tl = lv_label_create(row);
        lv_label_set_text(tl, t.title.c_str());
        lv_label_set_long_mode(tl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(tl, tw);
        lv_obj_set_style_text_font(tl, f, 0);
        lv_obj_set_style_text_color(tl, is_act ? C_CORAL() : C_TEXT_PRI(), 0);
        lv_obj_set_pos(tl, 50, 10);

        lv_obj_t *ml = lv_label_create(row);
        char mbuf[128];
        snprintf(mbuf, sizeof(mbuf), "%s · %.1f MB · %s",
                 t.artist.c_str(), (double)t.size_bytes / (1024.0 * 1024.0),
                 t.on_sd ? "/sdcard/music" : "内置示例");
        lv_label_set_text(ml, mbuf);
        lv_label_set_long_mode(ml, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(ml, tw);
        lv_obj_set_style_text_font(ml, f, 0);
        lv_obj_set_style_text_color(ml, C_TEXT_MUTE(), 0);
        lv_obj_set_pos(ml, 50, 36);

        /* 左滑展开垃圾桶 / 右滑收回 */
        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
            lv_obj_t *target = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target)));
            lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
            if (dir == LV_DIR_LEFT) {
                self->swiped_local_idx_ = idx;
                self->last_local_rev_ = 0xFFFFFFFF;
            } else if (dir == LV_DIR_RIGHT && self->swiped_local_idx_ == idx) {
                self->swiped_local_idx_ = -1;
                self->last_local_rev_ = 0xFFFFFFFF;
            }
        }, LV_EVENT_GESTURE, this);

        /* 手动横滑检测：PRESSING 跟踪横向位移，比 LVGL 手势更灵敏（不受列表滚动竞争） */
        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            MusicPlayer *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
            lv_indev_t *indev = lv_indev_active();
            if (!indev) return;
            lv_point_t pt; lv_indev_get_point(indev, &pt);
            self->swipe_start_x_ = pt.x; self->swipe_start_y_ = pt.y;
            self->swipe_tracking_ = true;
            self->swipe_consumed_click_ = false;
        }, LV_EVENT_PRESSED, this);
        if (t.on_sd) {
            lv_obj_add_event_cb(row, [](lv_event_t *e) {
                MusicPlayer *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
                if (!self->swipe_tracking_) return;
                lv_indev_t *indev = lv_indev_active();
                if (!indev) return;
                lv_point_t pt; lv_indev_get_point(indev, &pt);
                int dx = pt.x - self->swipe_start_x_;
                int dy = pt.y - self->swipe_start_y_;
                int ady = dy > 0 ? dy : -dy;
                if (dx < -35 && (-dx) > ady * 1.2f) {   /* 左滑超 35px 且横向为主 */
                    lv_obj_t *target = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
                    int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target)));
                    self->swipe_tracking_ = false;
                    self->swipe_consumed_click_ = true;
                    self->swiped_local_idx_ = idx;
                    self->last_local_rev_ = 0xFFFFFFFF;
                } else if (dx > 35 && dx > ady * 1.2f && self->swiped_local_idx_ >= 0) {
                    self->swipe_tracking_ = false;
                    self->swipe_consumed_click_ = true;
                    self->swiped_local_idx_ = -1;
                    self->last_local_rev_ = 0xFFFFFFFF;
                }
            }, LV_EVENT_PRESSING, this);
        }
        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            MusicPlayer *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
            self->swipe_tracking_ = false;
        }, LV_EVENT_RELEASED, this);

        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
            if (self->swipe_consumed_click_) {
                self->swipe_consumed_click_ = false;
                return;
            }
            lv_obj_t *target = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target)));
            if (self->swiped_local_idx_ >= 0) {
                self->swiped_local_idx_ = -1;
                self->last_local_rev_ = 0xFFFFFFFF;
                return;
            }
            music_svc::playLocalIndex(idx);
        }, LV_EVENT_CLICKED, this);

        if (t.on_sd) {
            if (is_swiped) {
                lv_obj_t *del_b = make_glass(row, C_CORAL(), 52, C_CORAL(), 180, 12, 1);
                lv_obj_set_size(del_b, 92, 44);
                lv_obj_align(del_b, LV_ALIGN_RIGHT_MID, -10, 0);
                lv_obj_add_flag(del_b, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_user_data(del_b, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
                lv_obj_t *dl = lv_label_create(del_b);
                lv_label_set_text(dl, LV_SYMBOL_TRASH " 删");
                lv_obj_set_style_text_font(dl, f, 0);
                lv_obj_set_style_text_color(dl, C_CORAL(), 0);
                lv_obj_center(dl);
                lv_obj_add_event_cb(del_b, [](lv_event_t *e) {
                    lv_event_stop_bubbling(e);
                    auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
                    lv_obj_t *btn = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
                    int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
                    self->swiped_local_idx_ = -1;
                    music_svc::deleteLocalTrack(idx);
                }, LV_EVENT_CLICKED, this);
            } else {
                lv_obj_t *more = make_glass(row, C_WHITE(), 16, C_WHITE(), 24, 10, 1);
                lv_obj_set_size(more, 40, 40);
                lv_obj_align(more, LV_ALIGN_RIGHT_MID, -10, 0);
                lv_obj_add_flag(more, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_user_data(more, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
                lv_obj_t *ml2 = lv_label_create(more);
                lv_label_set_text(ml2, "⋮");
                lv_obj_set_style_text_font(ml2, f, 0);
                lv_obj_set_style_text_color(ml2, C_TEXT_SEC(), 0);
                lv_obj_center(ml2);
                lv_obj_add_event_cb(more, [](lv_event_t *e) {
                    lv_event_stop_bubbling(e);
                    auto *self = static_cast<MusicPlayer *>(lv_event_get_user_data(e));
                    lv_obj_t *btn = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
                    int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
                    self->swiped_local_idx_ = idx;
                    self->last_local_rev_ = 0xFFFFFFFF;
                }, LV_EVENT_CLICKED, this);
            }
        }
    }
}

/* -------------------------------------------------------------------------- */
/* 网络列表重建（整行翡翠绿下载进度条，100% 停 600ms 后自动消失只留 ✓）        */
/* -------------------------------------------------------------------------- */
void MusicPlayer::rebuildNetList(const music_svc::UiSnapshot &snap)
{
    if (!list_area_ || active_tab_ != 1) return;
    lv_obj_clean(list_area_);
    dl_fill_bar_ = nullptr;
    dl_pct_lbl_ = nullptr;
    last_dl_percent_ = -1;
    const lv_font_t *f = ui_font();

    if (right_title_lbl_) lv_label_set_text(right_title_lbl_, "网路歌曲");
    if (right_sub_lbl_) {
        lv_label_set_text(right_sub_lbl_,
                          snap.search_status.empty()
                              ? "平板独立直连搜歌 · 点击即边下边播存 TF 卡"
                              : snap.search_status.c_str());
    }

    auto tracks = music_svc::getNetTracks();
    if (tracks.empty()) {
        lv_obj_t *hint = lv_label_create(list_area_);
        lv_label_set_text(hint, "点左上搜索框输入歌名（如：邓紫棋 后会无期）直连全网搜歌");
        lv_obj_set_style_text_font(hint, f, 0);
        lv_obj_set_style_text_color(hint, C_TEXT_MUTE(), 0);
        return;
    }

    for (int i = 0; i < (int)tracks.size(); ++i) {
        const auto &t = tracks[i];
        bool is_dl_row = (snap.dl_track_idx == i) &&
                         (snap.dl_state == music_svc::DlState::DOWNLOADING ||
                          snap.dl_state == music_svc::DlState::DONE_HOLD);
        bool is_act = (snap.active_net_idx == i && snap.source_kind == music_svc::SourceKind::NET_STREAM_DL);

        lv_obj_t *row = make_glass(list_area_,
                                   is_act ? C_EMERALD() : C_WHITE(),
                                   is_act ? 30 : 145,
                                   (is_dl_row || is_act) ? C_EMERALD() : C_WHITE(),
                                   (is_dl_row || is_act) ? 130 : 210, 14, 1);
        lv_obj_set_size(row, LIST_ROW_W, LIST_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_clip_corner(row, true, 0);
        lv_obj_set_user_data(row, reinterpret_cast<void *>(static_cast<intptr_t>(i)));

        /* 整行翡翠绿下载背景填充条（DONE_CLEAN 后彻底消失，恢复干净列表） */
        if (is_dl_row) {
            lv_obj_t *fill = make_glass(row, C_EMERALD(), 165, C_EMERALD(), 0, 10, 0);
            lv_obj_set_pos(fill, 0, 2);
            lv_obj_set_height(fill, 64);
            lv_obj_set_width(fill, (LIST_ROW_W * snap.dl_percent) / 100);
            dl_fill_bar_ = fill;
        }

        lv_obj_t *idx_l = lv_label_create(row);
        char ib[12];
        snprintf(ib, sizeof(ib), "%d", i + 1);
        lv_label_set_text(idx_l, ib);
        lv_obj_set_style_text_font(idx_l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(idx_l, is_dl_row ? C_WHITE() : (i == 0 ? C_EMERALD() : C_TEXT_SEC()), 0);
        lv_obj_set_pos(idx_l, 14, 21);

        lv_obj_t *tl = lv_label_create(row);
        lv_label_set_text(tl, t.title.c_str());
        lv_label_set_long_mode(tl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(tl, 512);
        lv_obj_set_style_text_font(tl, f, 0);
        lv_obj_set_style_text_color(tl, is_dl_row ? C_WHITE() : C_TEXT_PRI(), 0);
        lv_obj_set_pos(tl, 48, 10);

        lv_obj_t *ml = lv_label_create(row);
        char mbuf[160];
        snprintf(mbuf, sizeof(mbuf), "%s%s · %dk MP3",
                 (i == 0) ? "[最相近] " : "", t.artist.c_str(), t.bitrate);
        lv_label_set_text(ml, mbuf);
        lv_label_set_long_mode(ml, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(ml, 512);
        lv_obj_set_style_text_font(ml, f, 0);
        lv_obj_set_style_text_color(ml, is_dl_row ? C_WHITE() : C_TEXT_MUTE(), 0);
        lv_obj_set_pos(ml, 48, 36);

        lv_obj_t *st_l = lv_label_create(row);
        lv_obj_set_style_text_font(st_l, f, 0);
        lv_obj_align(st_l, LV_ALIGN_RIGHT_MID, -14, 0);
        if (is_dl_row) {
            char pb[32];
            snprintf(pb, sizeof(pb), "下载中 %d%%", snap.dl_percent);
            lv_label_set_text(st_l, pb);
            lv_obj_set_style_text_color(st_l, C_WHITE(), 0);
            dl_pct_lbl_ = st_l;
        } else if (t.saved_local) {
            lv_label_set_text(st_l, "已存 TF 卡 " LV_SYMBOL_OK);
            lv_obj_set_style_text_color(st_l, C_EMERALD(), 0);
        } else {
            lv_label_set_text(st_l, LV_SYMBOL_DOWNLOAD " 边下边播");
            lv_obj_set_style_text_color(st_l, C_CYAN(), 0);
        }

        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            lv_obj_t *target = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target)));
            music_svc::startDownloadAndPlayNetTrack(idx);
        }, LV_EVENT_CLICKED, nullptr);
    }
}

/* -------------------------------------------------------------------------- */
/* 电台列表重建（10 套平板直连 MP3 FM，无需主机）                               */
/* -------------------------------------------------------------------------- */
void MusicPlayer::rebuildRadioList(const music_svc::UiSnapshot &snap)
{
    if (!list_area_ || active_tab_ != 2) return;
    lv_obj_clean(list_area_);
    dl_fill_bar_ = nullptr;
    dl_pct_lbl_ = nullptr;
    last_dl_percent_ = -1;
    const lv_font_t *f = ui_font();

    if (right_title_lbl_) lv_label_set_text(right_title_lbl_, "电台列表");
    if (right_sub_lbl_) lv_label_set_text(right_sub_lbl_, "平板直连 10 套国内 MP3 FM · 无需主机");

    auto radios = music_svc::getRadioStations();
    for (size_t i = 0; i < radios.size(); ++i) {
        const auto &r = radios[i];
        bool is_live = (snap.source_kind == music_svc::SourceKind::RADIO && snap.active_radio_id == r.id);

        lv_obj_t *row = make_glass(list_area_,
                                   is_live ? C_EMERALD() : C_WHITE(),
                                   is_live ? 34 : 145,
                                   is_live ? C_EMERALD() : C_WHITE(),
                                   is_live ? 130 : 210, 14, 1);
        lv_obj_set_size(row, LIST_ROW_W, LIST_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(row, reinterpret_cast<void *>(static_cast<intptr_t>(i)));

        lv_obj_t *idx_l = lv_label_create(row);
        char ib[12];
        snprintf(ib, sizeof(ib), "%u", (unsigned)(i + 1));
        lv_label_set_text(idx_l, ib);
        lv_obj_set_style_text_font(idx_l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(idx_l, is_live ? C_EMERALD() : C_TEXT_SEC(), 0);
        lv_obj_set_pos(idx_l, 14, 21);

        lv_obj_t *tl = lv_label_create(row);
        lv_label_set_text(tl, r.name.c_str());
        lv_label_set_long_mode(tl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(tl, 544);
        lv_obj_set_style_text_font(tl, f, 0);
        lv_obj_set_style_text_color(tl, is_live ? C_EMERALD() : C_TEXT_PRI(), 0);
        lv_obj_set_pos(tl, 50, 10);

        lv_obj_t *ml = lv_label_create(row);
        lv_label_set_text(ml, r.sub.c_str());
        lv_obj_set_style_text_font(ml, f, 0);
        lv_obj_set_style_text_color(ml, C_TEXT_MUTE(), 0);
        lv_obj_set_pos(ml, 50, 36);

        lv_obj_t *tag = lv_label_create(row);
        lv_label_set_text(tag, is_live ? "LIVE" : LV_SYMBOL_PLAY);
        lv_obj_set_style_text_font(tag, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(tag, is_live ? C_CORAL() : C_TEXT_SEC(), 0);
        lv_obj_align(tag, LV_ALIGN_RIGHT_MID, -18, 0);

        lv_obj_add_event_cb(row, [](lv_event_t *e) {
            lv_obj_t *target = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target)));
            auto list = music_svc::getRadioStations();
            if (idx < list.size()) music_svc::playRadioById(list[idx].id);
        }, LV_EVENT_CLICKED, nullptr);
    }
}

/* -------------------------------------------------------------------------- */
/* 顶部灵动岛胶囊 (✓ 下载完成 ✕)                                               */
/* -------------------------------------------------------------------------- */
void MusicPlayer::showTopPill(const std::string &msg, bool ok)
{
    if (!top_pill_ || !top_pill_lbl_ || msg.empty()) return;
    std::string full = std::string(ok ? LV_SYMBOL_OK " " : "! ") + msg;
    lv_label_set_text(top_pill_lbl_, full.c_str());
    lv_obj_set_style_text_color(top_pill_lbl_, ok ? C_WHITE() : C_CORAL(), 0);
    lv_obj_set_style_border_color(top_pill_, ok ? C_EMERALD() : C_CORAL(), 0);
    lv_obj_clear_flag(top_pill_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(top_pill_);
    pill_hide_at_us_ = esp_timer_get_time() + 4200000LL;
}

void MusicPlayer::hideTopPill()
{
    if (top_pill_) lv_obj_add_flag(top_pill_, LV_OBJ_FLAG_HIDDEN);
    pill_hide_at_us_ = 0;
}

/* -------------------------------------------------------------------------- */
/* 30fps 主刷新循环                                                            */
/* -------------------------------------------------------------------------- */
void MusicPlayer::onUiTick()
{
    if (!ui_built_) return;
    music_svc::notifyUiTick();

    int req_tab = -1;
    std::string toast_msg;
    bool toast_ok = true, open_search = false;
    music_svc::consumeUiEvents(req_tab, toast_msg, toast_ok, open_search);
    if (req_tab >= 0 && req_tab <= 3) switchTab(req_tab);
    if (!toast_msg.empty()) showTopPill(toast_msg, toast_ok);
    if (open_search) openSearchModal();
    if (pill_hide_at_us_ > 0 && esp_timer_get_time() >= pill_hide_at_us_) hideTopPill();

    /* 更新右上角背景时钟（每秒一次） */
    if ((clock_tick_++ % 30) == 0 && bg_clock_) {
        time_t now = time(nullptr);
        struct tm tmv = {};
        localtime_r(&now, &tmv);
        if (tmv.tm_year + 1900 >= 2024) {
            char cb[16];
            snprintf(cb, sizeof(cb), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
            lv_label_set_text(bg_clock_, cb);
        }
    }

    auto snap = music_svc::getSnapshot();

    /* 动态专辑封面铺满与兜底星环切换 */
    if (snap.cover_rev != last_cover_rev_) {
        last_cover_rev_ = snap.cover_rev;
        const uint8_t *px = snap.cover_has_art ? music_svc::getCoverRgb565() : nullptr;
        if (px && cover_img_) {
            cover_dsc_idx_ ^= 1U;
            lv_image_dsc_t &dsc = cover_dsc_[cover_dsc_idx_];
            memset(&dsc, 0, sizeof(dsc));
            dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
            dsc.header.cf = LV_COLOR_FORMAT_RGB565;
            dsc.header.flags = 0;
            dsc.header.w = music_svc::COVER_W;
            dsc.header.h = music_svc::COVER_H;
            dsc.header.stride = music_svc::COVER_W * 2;
            dsc.data_size = (uint32_t)music_svc::COVER_W * (uint32_t)music_svc::COVER_H * 2U;
            dsc.data = px;
            lv_image_set_src(cover_img_, &dsc);
            lv_obj_clear_flag(cover_img_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(cover_img_);
            if (ring_group_) lv_obj_add_flag(ring_group_, LV_OBJ_FLAG_HIDDEN);
            if (cover_scrim_) lv_obj_set_style_bg_color(cover_scrim_, lv_color_hex(0x0F172A), 0);
            if (cover_scrim_) lv_obj_set_style_bg_opa(cover_scrim_, 165, 0);
            if (cover_count_lbl_) lv_obj_set_style_text_color(cover_count_lbl_, lv_color_hex(0xCBD5E1), 0);
            if (cover_title_lbl_) lv_obj_set_style_text_color(cover_title_lbl_, C_WHITE(), 0);
            if (cover_now_lbl_) lv_obj_set_style_text_color(cover_now_lbl_, C_WHITE(), 0);
        } else {
            if (cover_img_) {
                lv_image_set_src(cover_img_, nullptr);
                lv_obj_add_flag(cover_img_, LV_OBJ_FLAG_HIDDEN);
            }
            if (ring_group_) lv_obj_clear_flag(ring_group_, LV_OBJ_FLAG_HIDDEN);
            if (cover_scrim_) lv_obj_set_style_bg_color(cover_scrim_, C_WHITE(), 0);
            if (cover_scrim_) lv_obj_set_style_bg_opa(cover_scrim_, 188, 0);
            if (cover_count_lbl_) lv_obj_set_style_text_color(cover_count_lbl_, lv_color_hex(0x475569), 0);
            if (cover_title_lbl_) lv_obj_set_style_text_color(cover_title_lbl_, C_TEXT_PRI(), 0);
            if (cover_now_lbl_) lv_obj_set_style_text_color(cover_now_lbl_, C_TEXT_SEC(), 0);
        }
    }

    /* 实时双声道 VU + 黑胶光点旋转（仅星环可见时重绘） */
    float l_db = -60.0f, r_db = -60.0f;
    if (snap.playing && !snap.paused) {
        board_audio_get_vu_db(&l_db, &r_db);
        if (!snap.cover_has_art) {
            vinyl_phase_ = (vinyl_phase_ + 3) % 360;
            if (vinyl_dot_) {
                float rad = (float)vinyl_phase_ * 3.14159265f / 180.0f;
                lv_obj_set_pos(vinyl_dot_, (int)(98.0f + cosf(rad) * 80.0f) - 6,
                               (int)(98.0f + sinf(rad) * 80.0f) - 6);
            }
        }
    }
    updateCompactVu(l_db, r_db);

    /* 下载满行翡翠绿进度条仅在百分比变化时更新，避免 30fps 无效重绘 */
    if (dl_fill_bar_ && (snap.dl_state == music_svc::DlState::DOWNLOADING ||
                         snap.dl_state == music_svc::DlState::DONE_HOLD)) {
        if (snap.dl_percent != last_dl_percent_ || snap.dl_state != last_dl_state_) {
            last_dl_percent_ = snap.dl_percent;
            lv_obj_set_width(dl_fill_bar_, (LIST_ROW_W * snap.dl_percent) / 100);
            if (dl_pct_lbl_) {
                char pb[32];
                snprintf(pb, sizeof(pb), snap.dl_state == music_svc::DlState::DONE_HOLD ? "下载完成 100%%" : "下载中 %d%%",
                         snap.dl_percent);
                lv_label_set_text(dl_pct_lbl_, pb);
            }
        }
    } else {
        last_dl_percent_ = -1;
    }

    /* 按当前 Tab 增量重建列表 */
    if (active_tab_ == 0 && (snap.local_rev != last_local_rev_ || snap.active_local_idx != last_active_local_)) {
        last_local_rev_ = snap.local_rev;
        last_active_local_ = snap.active_local_idx;
        rebuildLocalList(snap);
    } else if (active_tab_ == 1 && (snap.net_rev != last_net_rev_ || snap.active_net_idx != last_active_net_ ||
                                    snap.dl_state != last_dl_state_ || snap.dl_track_idx != last_dl_idx_)) {
        last_net_rev_ = snap.net_rev;
        last_active_net_ = snap.active_net_idx;
        last_dl_state_ = snap.dl_state;
        last_dl_idx_ = snap.dl_track_idx;
        rebuildNetList(snap);
    } else if (active_tab_ == 2 && (snap.radio_rev != last_radio_rev_ || snap.active_radio_id != last_active_radio_)) {
        last_radio_rev_ = snap.radio_rev;
        last_active_radio_ = snap.active_radio_id;
        rebuildRadioList(snap);
    } else if (active_tab_ == 3) {
        updateToolsPanelState(snap);
    }

    /* 更新左侧封面卡片 */
    if (cover_count_lbl_) {
        char sc[32];
        snprintf(sc, sizeof(sc), "%u Songs", (unsigned)snap.local_count);
        if (strcmp(lv_label_get_text(cover_count_lbl_), sc) != 0) lv_label_set_text(cover_count_lbl_, sc);
    }
    if (cover_title_lbl_) {
        const char *pt = (snap.source_kind == music_svc::SourceKind::RADIO) ? "国内广播电台"
                         : (snap.source_kind == music_svc::SourceKind::NET_STREAM_DL) ? "网路热搜" : "默认歌单";
        if (strcmp(lv_label_get_text(cover_title_lbl_), pt) != 0) lv_label_set_text(cover_title_lbl_, pt);
    }
    if (cover_now_lbl_) {
        std::string np = snap.now_title.empty() ? "未选择曲目" : ("正在播放：" + snap.now_title);
        if (strcmp(lv_label_get_text(cover_now_lbl_), np.c_str()) != 0) lv_label_set_text(cover_now_lbl_, np.c_str());
    }
    if (source_badge_lbl_) {
        std::string sb = "";
        if (strcmp(lv_label_get_text(source_badge_lbl_), sb.c_str()) != 0) lv_label_set_text(source_badge_lbl_, sb.c_str());
    }

    /* 播放 / 暂停双图标同步 */
    const char *p_sym = (snap.playing && !snap.paused) ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY;
    if (cover_play_lbl_ && strcmp(lv_label_get_text(cover_play_lbl_), p_sym) != 0) lv_label_set_text(cover_play_lbl_, p_sym);
    if (transport_play_lbl_ && strcmp(lv_label_get_text(transport_play_lbl_), p_sym) != 0) lv_label_set_text(transport_play_lbl_, p_sym);

    /* 播放模式图标 */
    if (mode_lbl_ && (int)snap.play_mode != last_play_mode_) {
        last_play_mode_ = (int)snap.play_mode;
        const char *ms = (snap.play_mode == music_svc::PlayMode::SHUFFLE) ? LV_SYMBOL_SHUFFLE : LV_SYMBOL_LOOP;
        lv_label_set_text(mode_lbl_, ms);
        lv_obj_set_style_text_color(mode_lbl_, (snap.play_mode == music_svc::PlayMode::SEQ) ? C_CYAN() : C_EMERALD(), 0);
    }

    /* 底部进度条与时间 */
    if (time_lbl_ && prog_bar_) {
        char tb[16];
        int val = 0;
        if (snap.source_kind == music_svc::SourceKind::RADIO) {
            snprintf(tb, sizeof(tb), "LIVE");
            val = snap.playing ? 1000 : 0;
        } else {
            fmt_mss(snap.played_ms, tb, sizeof(tb));
            val = (snap.est_total_ms > 0) ? (int)((uint64_t)snap.played_ms * 1000ULL / snap.est_total_ms) : 0;
            if (val > 1000) val = 1000;
        }
        if (last_time_str_ != tb) {
            last_time_str_ = tb;
            lv_label_set_text(time_lbl_, tb);
        }
        if (val != last_prog_val_) {
            last_prog_val_ = val;
            lv_bar_set_value(prog_bar_, val, LV_ANIM_OFF);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* 中文拼音 + 热搜搜歌弹窗（平板独立直连外网搜歌）                              */
/* -------------------------------------------------------------------------- */
void MusicPlayer::buildSearchModal(lv_obj_t *scr)
{
    (void)scr;
    search_modal_ = nullptr;
}

void MusicPlayer::openSearchModal()
{
    static const char *const MUSIC_CHIPS[] = {
        "周杰伦 彩虹", "邓紫棋 后会无期", "周杰伦 晴天", "林俊杰 江南", "陈奕迅 十年"
    };
    glass_ime_08::OpenConfig cfg;
    cfg.mode = glass_ime_08::Mode::MusicSearch;
    cfg.mode_tag = "搜歌";
    cfg.placeholder = "输入歌名或歌手（支持拼音）...";
    cfg.submit_label = "搜索";
    cfg.quick_chips = MUSIC_CHIPS;
    cfg.quick_chip_count = sizeof(MUSIC_CHIPS) / sizeof(MUSIC_CHIPS[0]);
    cfg.on_submit = [this](const std::string &q) {
        if (!q.empty()) {
            music_svc::startSearchAsync(q, false);
            switchTab(1);
        }
    };
    glass_ime_08::open(cfg);
}

void MusicPlayer::closeSearchModal()
{
    glass_ime_08::close();
}

void MusicPlayer::refreshSearchCandidates() {}
void MusicPlayer::submitSearchQuery() {}

} // namespace

namespace music_player_08 {

void init_service() { music_svc::init(); }
bool register_mcp_tools() { return music_svc::registerMcpTools(); }
void on_audio_playback_state_changed(const std::string &state) { music_svc::onPlaybackStateChanged(state); }
void on_agent_voice_state(bool voice_active) { music_svc::onAgentVoiceState(voice_active); }
bool has_pending_voice_action() { return music_svc::hasPendingXzAction(); }
bool has_music_action_this_turn() { return music_svc::hasMusicActionThisTurn(); }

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

bool get_cover_art(uint32_t &rev, const uint8_t *&rgb565, int &w, int &h)
{
    auto snap = music_svc::getSnapshot();
    rev = snap.cover_rev;
    if (snap.cover_has_art) {
        rgb565 = music_svc::getCoverRgb565();
        if (rgb565) {
            w = music_svc::COVER_W;
            h = music_svc::COVER_H;
            return true;
        }
    }
    rgb565 = nullptr;
    w = 0;
    h = 0;
    return false;
}

}  // namespace music_player_08

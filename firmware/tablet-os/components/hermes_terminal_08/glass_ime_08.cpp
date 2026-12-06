#include "glass_ime_08.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "lvgl.h"
#include "board.h"
#include "google_pinyin_engine.h"

LV_FONT_DECLARE(font_puhui_20_4);

namespace glass_ime_08 {
namespace {

enum LangLayout {
    LANG_ZH = 0,
    LANG_EN_LOWER = 1,
    LANG_EN_UPPER = 2,
    LANG_NUM = 3,
};

static lv_font_t s_ime_font;
static lv_font_t s_ime_sym_font;
static bool s_font_ready = false;

static const lv_font_t *ime_font()
{
    if (!s_font_ready) {
        memcpy(&s_ime_sym_font, &lv_font_montserrat_24, sizeof(lv_font_t));
        s_ime_sym_font.fallback = board_get_shared_puhui_30_font();
        memcpy(&s_ime_font, &font_puhui_20_4, sizeof(lv_font_t));
        s_ime_font.fallback = &s_ime_sym_font;
        s_font_ready = true;
    }
    return &s_ime_font;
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

struct State {
    lv_obj_t *overlay = nullptr;
    lv_obj_t *sheet = nullptr;
    lv_obj_t *mode_tag_lbl = nullptr;
    lv_obj_t *ta = nullptr;
    lv_obj_t *clear_btn = nullptr;
    lv_obj_t *submit_lbl = nullptr;
    lv_obj_t *chips_row = nullptr;
    lv_obj_t *cand_row = nullptr;
    lv_obj_t *py_lbl = nullptr;
    lv_obj_t *cand_list = nullptr;
    lv_obj_t *kb = nullptr;

    Mode mode = Mode::HermesInput;
    LangLayout lang = LANG_ZH;
    std::string py_buf;
    size_t cand_page = 0;
    size_t cand_total = 0;
    std::vector<size_t> valid_cands;
    std::vector<std::string> chip_texts;
    char submit_buf[24] = "确定";

    std::function<void(const std::string &)> on_submit;
    std::function<void()> on_cancel;
};

static State s_ime;

static bool can_render_utf8(const lv_font_t *f, const char *s)
{
    if (!f || !s || !s[0]) return false;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(s);
    while (*p) {
        uint32_t cp = 0;
        if (*p < 0x80U) {
            cp = *p++;
        } else if ((*p & 0xE0U) == 0xC0U) {
            if ((p[1] & 0xC0U) != 0x80U) return false;
            cp = ((uint32_t)(p[0] & 0x1FU) << 6) | (uint32_t)(p[1] & 0x3FU);
            p += 2;
        } else if ((*p & 0xF0U) == 0xE0U) {
            if ((p[1] & 0xC0U) != 0x80U || (p[2] & 0xC0U) != 0x80U) return false;
            cp = ((uint32_t)(p[0] & 0x0FU) << 12) | ((uint32_t)(p[1] & 0x3FU) << 6) | (uint32_t)(p[2] & 0x3FU);
            p += 3;
        } else if ((*p & 0xF8U) == 0xF0U) {
            if ((p[1] & 0xC0U) != 0x80U || (p[2] & 0xC0U) != 0x80U || (p[3] & 0xC0U) != 0x80U) return false;
            cp = ((uint32_t)(p[0] & 0x07U) << 18) | ((uint32_t)(p[1] & 0x3FU) << 12) |
                 ((uint32_t)(p[2] & 0x3FU) << 6) | (uint32_t)(p[3] & 0x3FU);
            p += 4;
        } else {
            return false;
        }
        if (cp > 0x20U) {
            lv_font_glyph_dsc_t dsc{};
            if (!lv_font_get_glyph_dsc(f, &dsc, cp, 0)) return false;
        }
    }
    return true;
}

static constexpr lv_buttonmatrix_ctrl_t K_SPEC =
    (lv_buttonmatrix_ctrl_t)(LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG);
static constexpr lv_buttonmatrix_ctrl_t K_ACT =
    (lv_buttonmatrix_ctrl_t)(K_SPEC | LV_BUTTONMATRIX_CTRL_CHECKED);
static constexpr lv_buttonmatrix_ctrl_t K_KEY = LV_BUTTONMATRIX_CTRL_NONE;

static const char *s_map_zh[] = {
    "q","w","e","r","t","y","u","i","o","p","\n",
    "a","s","d","f","g","h","j","k","l","\n",
    "中/EN","z","x","c","v","b","n","m",LV_SYMBOL_BACKSPACE,"\n",
    "123",",","空格",".",s_ime.submit_buf,""
};
static const lv_buttonmatrix_ctrl_t s_ctrl_zh[] = {
    (lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),
    (lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),
    (lv_buttonmatrix_ctrl_t)(K_SPEC|6),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_SPEC|6),
    (lv_buttonmatrix_ctrl_t)(K_SPEC|5),(lv_buttonmatrix_ctrl_t)(K_KEY|3),(lv_buttonmatrix_ctrl_t)(K_SPEC|12),(lv_buttonmatrix_ctrl_t)(K_KEY|3),(lv_buttonmatrix_ctrl_t)(K_ACT|7)
};

static const char *s_map_en_lo[] = {
    "q","w","e","r","t","y","u","i","o","p","\n",
    "a","s","d","f","g","h","j","k","l","\n",
    "ABC","z","x","c","v","b","n","m",LV_SYMBOL_BACKSPACE,"\n",
    "123",",","空格",".",s_ime.submit_buf,""
};
static const char *s_map_en_up[] = {
    "Q","W","E","R","T","Y","U","I","O","P","\n",
    "A","S","D","F","G","H","J","K","L","\n",
    "中/en","Z","X","C","V","B","N","M",LV_SYMBOL_BACKSPACE,"\n",
    "123",",","空格",".",s_ime.submit_buf,""
};
static const char *s_map_num[] = {
    "1","2","3","4","5","6","7","8","9","0","\n",
    "@","#","$","%","&","*","-","_","/","\n",
    "返回",".",",","?","!",":",";","+",LV_SYMBOL_BACKSPACE,"\n",
    "中/EN",",","空格",".",s_ime.submit_buf,""
};
static const lv_buttonmatrix_ctrl_t s_ctrl_num[] = {
    (lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),
    (lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),
    (lv_buttonmatrix_ctrl_t)(K_SPEC|6),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_KEY|4),(lv_buttonmatrix_ctrl_t)(K_SPEC|6),
    (lv_buttonmatrix_ctrl_t)(K_SPEC|5),(lv_buttonmatrix_ctrl_t)(K_KEY|3),(lv_buttonmatrix_ctrl_t)(K_SPEC|12),(lv_buttonmatrix_ctrl_t)(K_KEY|3),(lv_buttonmatrix_ctrl_t)(K_ACT|7)
};

static void update_clear_btn()
{
    if (!s_ime.clear_btn || !s_ime.ta) return;
    const char *txt = lv_textarea_get_text(s_ime.ta);
    bool empty = (!txt || !txt[0]) && s_ime.py_buf.empty();
    if (empty) lv_obj_add_flag(s_ime.clear_btn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_ime.clear_btn, LV_OBJ_FLAG_HIDDEN);
}

static void refresh_candidates();

static constexpr size_t IDX_ROW2_LEFT = 21;
static constexpr size_t IDX_ROW3_LEFT = 31;
static_assert(sizeof(s_map_zh) / sizeof(s_map_zh[0]) == 37, "s_map_zh size mismatch");
static_assert(sizeof(s_map_en_lo) / sizeof(s_map_en_lo[0]) == 37, "s_map_en_lo size mismatch");
static_assert(sizeof(s_map_en_up) / sizeof(s_map_en_up[0]) == 37, "s_map_en_up size mismatch");
static_assert(sizeof(s_map_num) / sizeof(s_map_num[0]) == 37, "s_map_num size mismatch");
static_assert(sizeof(s_ctrl_zh) / sizeof(s_ctrl_zh[0]) == 33, "s_ctrl_zh size mismatch");
static_assert(sizeof(s_ctrl_num) / sizeof(s_ctrl_num[0]) == 33, "s_ctrl_num size mismatch");

static void apply_kb_layout()
{
    if (!s_ime.kb) return;
    s_map_en_lo[IDX_ROW2_LEFT] = "ABC";
    s_map_en_up[IDX_ROW2_LEFT] = (s_ime.mode == Mode::WifiPassword) ? "abc" : "中/en";
    s_map_num[IDX_ROW3_LEFT]   = (s_ime.mode == Mode::WifiPassword) ? "abc" : "中/EN";

    switch (s_ime.lang) {
    case LANG_ZH:
        lv_buttonmatrix_set_map(s_ime.kb, s_map_zh);
        lv_buttonmatrix_set_ctrl_map(s_ime.kb, s_ctrl_zh);
        break;
    case LANG_EN_LOWER:
        lv_buttonmatrix_set_map(s_ime.kb, s_map_en_lo);
        lv_buttonmatrix_set_ctrl_map(s_ime.kb, s_ctrl_zh);
        break;
    case LANG_EN_UPPER:
        lv_buttonmatrix_set_map(s_ime.kb, s_map_en_up);
        lv_buttonmatrix_set_ctrl_map(s_ime.kb, s_ctrl_zh);
        break;
    case LANG_NUM:
        lv_buttonmatrix_set_map(s_ime.kb, s_map_num);
        lv_buttonmatrix_set_ctrl_map(s_ime.kb, s_ctrl_num);
        break;
    }
}

static void refresh_candidates()
{
    update_clear_btn();
    if (!s_ime.cand_list || !s_ime.py_lbl) return;
    lv_obj_clean(s_ime.cand_list);
    const lv_font_t *f = ime_font();

    if (s_ime.mode == Mode::WifiPassword) return;

    if (s_ime.lang == LANG_EN_LOWER || s_ime.lang == LANG_EN_UPPER) {
        lv_label_set_text(s_ime.py_lbl, "EN · 英文");
        s_ime.cand_total = 0;
        lv_obj_t *hint = lv_label_create(s_ime.cand_list);
        lv_label_set_text(hint, "直接输入英文字母或数字");
        lv_obj_set_style_text_font(hint, f, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(0x64748B), 0);
        return;
    }
    if (s_ime.lang == LANG_NUM) {
        lv_label_set_text(s_ime.py_lbl, "123 · 符号");
        s_ime.cand_total = 0;
        lv_obj_t *hint = lv_label_create(s_ime.cand_list);
        lv_label_set_text(hint, "数字符号键盘");
        lv_obj_set_style_text_font(hint, f, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(0x64748B), 0);
        return;
    }

    if (s_ime.py_buf.empty()) {
        lv_label_set_text(s_ime.py_lbl, "拼 · 中文");
        s_ime.cand_total = 0;
        return;
    }

    if (!gp_ime_ready()) {
        lv_label_set_text(s_ime.py_lbl, s_ime.py_buf.c_str());
        s_ime.cand_total = 0;
        return;
    }

    s_ime.cand_total = gp_ime_search(s_ime.py_buf.c_str());
    s_ime.valid_cands.clear();
    size_t scan_limit = std::min<size_t>(s_ime.cand_total, 80);
    for (size_t i = 0; i < scan_limit; ++i) {
        char cand[64] = "";
        if (!gp_ime_get_candidate(i, cand, sizeof(cand))) break;
        if (cand[0] && can_render_utf8(f, cand)) {
            s_ime.valid_cands.push_back(i);
        }
    }

    char seg[64] = "";
    gp_ime_get_segmented(seg, sizeof(seg));
    char py_tag[80];
    snprintf(py_tag, sizeof(py_tag), "拼 · %s", seg[0] ? seg : s_ime.py_buf.c_str());
    lv_label_set_text(s_ime.py_lbl, py_tag);

    size_t total_valid = s_ime.valid_cands.size();
    size_t start = s_ime.cand_page * 6;
    if (start >= total_valid) { s_ime.cand_page = 0; start = 0; }

    for (size_t k = start; k < total_valid && k < start + 6; ++k) {
        size_t real_idx = s_ime.valid_cands[k];
        char cand[64] = "";
        if (!gp_ime_get_candidate(real_idx, cand, sizeof(cand))) break;
        lv_obj_t *b = make_glass(s_ime.cand_list, lv_color_hex(0xFFFFFF), LV_OPA_COVER,
                                 lv_color_hex(0x0F172A), 22, 11, 1);
        lv_obj_set_size(b, LV_SIZE_CONTENT, 38);
        lv_obj_set_style_pad_hor(b, 14, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(b, reinterpret_cast<void *>(static_cast<intptr_t>(real_idx)));
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, cand);
        lv_obj_set_style_text_font(l, f, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0x0F172A), 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, [](lv_event_t *e) {
            lv_obj_t *btn = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            size_t idx = static_cast<size_t>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
            char com[96] = "", rem[64] = "";
            if (gp_ime_choose(idx, com, sizeof(com), rem, sizeof(rem))) {
                lv_textarea_add_text(s_ime.ta, com);
                s_ime.py_buf = rem;
                s_ime.cand_page = 0;
                refresh_candidates();
            }
        }, LV_EVENT_CLICKED, nullptr);
    }

    if (total_valid > 6) {
        lv_obj_t *nx = make_glass(s_ime.cand_list, lv_color_hex(0xE2E8F0), 210,
                                  lv_color_hex(0x0F172A), 24, 11, 1);
        lv_obj_set_size(nx, 68, 38);
        lv_obj_add_flag(nx, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *nl = lv_label_create(nx);
        lv_label_set_text(nl, "换页");
        lv_obj_set_style_text_font(nl, f, 0);
        lv_obj_set_style_text_color(nl, lv_color_hex(0x334155), 0);
        lv_obj_center(nl);
        lv_obj_add_event_cb(nx, [](lv_event_t *) {
            s_ime.cand_page++;
            refresh_candidates();
        }, LV_EVENT_CLICKED, nullptr);
    }
}

static void submit_and_close()
{
    if (s_ime.lang == LANG_ZH && !s_ime.py_buf.empty() && s_ime.ta) {
        char com[96] = "", rem[64] = "";
        size_t first_idx = s_ime.valid_cands.empty() ? 0 : s_ime.valid_cands[0];
        if (gp_ime_ready() && gp_ime_search(s_ime.py_buf.c_str()) > 0 &&
            !s_ime.valid_cands.empty() &&
            gp_ime_choose(first_idx, com, sizeof(com), rem, sizeof(rem))) {
            lv_textarea_add_text(s_ime.ta, com);
        } else {
            lv_textarea_add_text(s_ime.ta, s_ime.py_buf.c_str());
        }
        s_ime.py_buf.clear();
    }
    const char *raw = s_ime.ta ? lv_textarea_get_text(s_ime.ta) : "";
    std::string text = raw ? raw : "";
    auto cb = std::move(s_ime.on_submit);
    close();
    if (cb) cb(text);
}

static void cancel_and_close()
{
    auto cb = std::move(s_ime.on_cancel);
    close();
    if (cb) cb();
}

static void ensure_built()
{
    if (s_ime.overlay) return;
    const lv_font_t *f = ime_font();
    lv_obj_t *top = lv_layer_top();

    s_ime.overlay = lv_obj_create(top);
    lv_obj_remove_style_all(s_ime.overlay);
    lv_obj_set_size(s_ime.overlay, 1280, 720);
    lv_obj_set_pos(s_ime.overlay, 0, 0);
    lv_obj_set_style_bg_color(s_ime.overlay, lv_color_hex(0x0F172A), 0);
    lv_obj_set_style_bg_opa(s_ime.overlay, 48, 0);
    lv_obj_add_flag(s_ime.overlay, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));
    lv_obj_add_event_cb(s_ime.overlay, [](lv_event_t *e) {
        if (lv_event_get_target(e) == s_ime.overlay) cancel_and_close();
    }, LV_EVENT_CLICKED, nullptr);

    s_ime.sheet = make_glass(s_ime.overlay, lv_color_hex(0xF8FBFF), 240,
                             lv_color_hex(0xFFFFFF), 248, 28, 2);
    lv_obj_set_size(s_ime.sheet, 1040, LV_SIZE_CONTENT);
    lv_obj_align(s_ime.sheet, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_set_style_pad_hor(s_ime.sheet, 18, 0);
    lv_obj_set_style_pad_ver(s_ime.sheet, 16, 0);
    lv_obj_set_flex_flow(s_ime.sheet, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_ime.sheet, 10, 0);

    /* Row 1: Mode tag + Input box + Clear + Submit + Close */
    lv_obj_t *row1 = lv_obj_create(s_ime.sheet);
    lv_obj_remove_style_all(row1);
    lv_obj_set_size(row1, 1004, 56);
    lv_obj_set_flex_flow(row1, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row1, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row1, 10, 0);
    lv_obj_clear_flag(row1, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *tag_box = make_glass(row1, lv_color_hex(0x0F172A), 18,
                                   lv_color_hex(0xFFFFFF), LV_OPA_TRANSP, 14, 0);
    lv_obj_set_size(tag_box, LV_SIZE_CONTENT, 42);
    lv_obj_set_style_max_width(tag_box, 230, 0);
    lv_obj_set_style_pad_hor(tag_box, 14, 0);
    s_ime.mode_tag_lbl = lv_label_create(tag_box);
    lv_label_set_text(s_ime.mode_tag_lbl, "输入");
    lv_label_set_long_mode(s_ime.mode_tag_lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(s_ime.mode_tag_lbl, 202, 0);
    lv_obj_set_style_text_font(s_ime.mode_tag_lbl, f, 0);
    lv_obj_set_style_text_color(s_ime.mode_tag_lbl, lv_color_hex(0x0F172A), 0);
    lv_obj_center(s_ime.mode_tag_lbl);

    lv_obj_t *inp_wrap = make_glass(row1, lv_color_hex(0xFFFFFF), LV_OPA_COVER,
                                    lv_color_hex(0x0F172A), 32, 16, 1);
    lv_obj_set_height(inp_wrap, 54);
    lv_obj_set_flex_grow(inp_wrap, 1);
    lv_obj_set_flex_flow(inp_wrap, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(inp_wrap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(inp_wrap, 12, 0);
    lv_obj_set_style_pad_column(inp_wrap, 8, 0);

    s_ime.ta = lv_textarea_create(inp_wrap);
    lv_obj_set_height(s_ime.ta, 48);
    lv_obj_set_flex_grow(s_ime.ta, 1);
    lv_textarea_set_one_line(s_ime.ta, true);
    lv_obj_set_style_bg_opa(s_ime.ta, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ime.ta, 0, 0);
    lv_obj_set_style_text_font(s_ime.ta, f, 0);
    lv_obj_set_style_text_color(s_ime.ta, lv_color_hex(0x0F172A), 0);
    lv_obj_set_style_pad_ver(s_ime.ta, 10, 0);

    s_ime.clear_btn = make_glass(inp_wrap, lv_color_hex(0x0F172A), 20,
                                 lv_color_hex(0xFFFFFF), LV_OPA_TRANSP, 17, 0);
    lv_obj_set_size(s_ime.clear_btn, 34, 34);
    lv_obj_add_flag(s_ime.clear_btn, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));
    lv_obj_t *cl_l = lv_label_create(s_ime.clear_btn);
    lv_label_set_text(cl_l, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(cl_l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(cl_l, lv_color_hex(0x475569), 0);
    lv_obj_center(cl_l);
    lv_obj_add_event_cb(s_ime.clear_btn, [](lv_event_t *) {
        if (s_ime.ta) lv_textarea_set_text(s_ime.ta, "");
        s_ime.py_buf.clear();
        s_ime.cand_page = 0;
        refresh_candidates();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *sub_btn = make_glass(row1, lv_color_hex(0x526071), LV_OPA_COVER,
                                   lv_color_hex(0xFFFFFF), 64, 16, 1);
    lv_obj_set_size(sub_btn, 108, 54);
    lv_obj_add_flag(sub_btn, LV_OBJ_FLAG_CLICKABLE);
    s_ime.submit_lbl = lv_label_create(sub_btn);
    lv_label_set_text(s_ime.submit_lbl, "确定");
    lv_obj_set_style_text_font(s_ime.submit_lbl, f, 0);
    lv_obj_set_style_text_color(s_ime.submit_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(s_ime.submit_lbl);
    lv_obj_add_event_cb(sub_btn, [](lv_event_t *) { submit_and_close(); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *cls_btn = make_glass(row1, lv_color_hex(0xFFFFFF), 210,
                                   lv_color_hex(0x0F172A), 26, 16, 1);
    lv_obj_set_size(cls_btn, 54, 54);
    lv_obj_add_flag(cls_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *cls_l = lv_label_create(cls_btn);
    lv_label_set_text(cls_l, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(cls_l, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(cls_l, lv_color_hex(0x334155), 0);
    lv_obj_center(cls_l);
    lv_obj_add_event_cb(cls_btn, [](lv_event_t *) { cancel_and_close(); }, LV_EVENT_CLICKED, nullptr);

    /* Row 2: Optional quick chips */
    s_ime.chips_row = lv_obj_create(s_ime.sheet);
    lv_obj_remove_style_all(s_ime.chips_row);
    lv_obj_set_size(s_ime.chips_row, 1004, 40);
    lv_obj_set_flex_flow(s_ime.chips_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ime.chips_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_ime.chips_row, 10, 0);
    lv_obj_add_flag(s_ime.chips_row, LV_OBJ_FLAG_HIDDEN);

    /* Row 3: Compact pinyin badge + candidate pills */
    s_ime.cand_row = make_glass(s_ime.sheet, lv_color_hex(0x0F172A), 12,
                                lv_color_hex(0xFFFFFF), LV_OPA_TRANSP, 14, 0);
    lv_obj_set_size(s_ime.cand_row, 1004, 48);
    lv_obj_set_flex_flow(s_ime.cand_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ime.cand_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(s_ime.cand_row, 8, 0);
    lv_obj_set_style_pad_column(s_ime.cand_row, 10, 0);

    lv_obj_t *py_badge = make_glass(s_ime.cand_row, lv_color_hex(0x64748B), LV_OPA_COVER,
                                    lv_color_hex(0xFFFFFF), LV_OPA_TRANSP, 11, 0);
    lv_obj_set_size(py_badge, LV_SIZE_CONTENT, 36);
    lv_obj_set_style_pad_hor(py_badge, 14, 0);
    s_ime.py_lbl = lv_label_create(py_badge);
    lv_label_set_text(s_ime.py_lbl, "拼 · 中文");
    lv_obj_set_style_text_font(s_ime.py_lbl, f, 0);
    lv_obj_set_style_text_color(s_ime.py_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(s_ime.py_lbl);

    s_ime.cand_list = lv_obj_create(s_ime.cand_row);
    lv_obj_remove_style_all(s_ime.cand_list);
    lv_obj_set_height(s_ime.cand_list, 40);
    lv_obj_set_flex_grow(s_ime.cand_list, 1);
    lv_obj_set_flex_flow(s_ime.cand_list, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ime.cand_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_ime.cand_list, 8, 0);
    lv_obj_clear_flag(s_ime.cand_list, LV_OBJ_FLAG_SCROLLABLE);

    /* Row 4: Enlarged QWERTY / Symbol keyboard */
    s_ime.kb = lv_buttonmatrix_create(s_ime.sheet);
    lv_obj_set_size(s_ime.kb, 1004, 276);
    lv_obj_set_style_bg_opa(s_ime.kb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ime.kb, 0, 0);
    lv_obj_set_style_pad_all(s_ime.kb, 0, 0);
    lv_obj_set_style_pad_row(s_ime.kb, 8, 0);
    lv_obj_set_style_pad_column(s_ime.kb, 8, 0);
    lv_obj_set_style_bg_color(s_ime.kb, lv_color_hex(0xFFFFFF), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(s_ime.kb, 238, LV_PART_ITEMS);
    lv_obj_set_style_border_color(s_ime.kb, lv_color_hex(0x0F172A), LV_PART_ITEMS);
    lv_obj_set_style_border_opa(s_ime.kb, 22, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_ime.kb, 1, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_ime.kb, 14, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_ime.kb, lv_color_hex(0x0F172A), LV_PART_ITEMS);
    lv_obj_set_style_text_font(s_ime.kb, f, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_ime.kb, lv_color_hex(0xE2E8F0), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(s_ime.kb, lv_color_hex(0x526071), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(s_ime.kb, LV_OPA_COVER, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(s_ime.kb, lv_color_hex(0xFFFFFF), LV_PART_ITEMS | LV_STATE_CHECKED);

    lv_obj_add_event_cb(s_ime.kb, [](lv_event_t *) {
        uint32_t id = lv_buttonmatrix_get_selected_button(s_ime.kb);
        const char *txt = lv_buttonmatrix_get_button_text(s_ime.kb, id);
        if (!txt || !txt[0]) return;

        if (strcmp(txt, s_ime.submit_buf) == 0) {
            submit_and_close();
            return;
        }
        if (strcmp(txt, "中/EN") == 0 || strcmp(txt, "中/en") == 0 ||
            strcmp(txt, "ABC") == 0 || strcmp(txt, "abc") == 0) {
            if (s_ime.lang == LANG_ZH) {
                if (!s_ime.py_buf.empty()) {
                    lv_textarea_add_text(s_ime.ta, s_ime.py_buf.c_str());
                    s_ime.py_buf.clear();
                }
                s_ime.lang = LANG_EN_LOWER;
            } else if (s_ime.lang == LANG_EN_LOWER) {
                s_ime.lang = LANG_EN_UPPER;
            } else {
                s_ime.lang = (s_ime.mode == Mode::WifiPassword) ? LANG_EN_LOWER : LANG_ZH;
            }
            s_ime.cand_page = 0;
            apply_kb_layout();
            refresh_candidates();
            return;
        }
        if (strcmp(txt, "123") == 0) {
            if (s_ime.lang == LANG_ZH && !s_ime.py_buf.empty()) {
                lv_textarea_add_text(s_ime.ta, s_ime.py_buf.c_str());
                s_ime.py_buf.clear();
            }
            s_ime.lang = LANG_NUM;
            apply_kb_layout();
            refresh_candidates();
            return;
        }
        if (strcmp(txt, "返回") == 0) {
            s_ime.lang = (s_ime.mode == Mode::WifiPassword) ? LANG_EN_LOWER : LANG_ZH;
            apply_kb_layout();
            refresh_candidates();
            return;
        }
        if (strcmp(txt, LV_SYMBOL_BACKSPACE) == 0) {
            if (!s_ime.py_buf.empty()) {
                s_ime.py_buf.pop_back();
                s_ime.cand_page = 0;
                refresh_candidates();
            } else {
                lv_textarea_delete_char(s_ime.ta);
                update_clear_btn();
            }
            return;
        }
        if (strcmp(txt, "空格") == 0) {
            if (s_ime.lang == LANG_ZH && !s_ime.py_buf.empty()) {
                char com[96] = "", rem[64] = "";
                size_t first_idx = s_ime.valid_cands.empty() ? 0 : s_ime.valid_cands[0];
                if (gp_ime_ready() && !s_ime.valid_cands.empty() &&
                    gp_ime_choose(first_idx, com, sizeof(com), rem, sizeof(rem))) {
                    lv_textarea_add_text(s_ime.ta, com);
                    s_ime.py_buf = rem;
                } else {
                    lv_textarea_add_text(s_ime.ta, s_ime.py_buf.c_str());
                    s_ime.py_buf.clear();
                }
                s_ime.cand_page = 0;
                refresh_candidates();
            } else {
                lv_textarea_add_char(s_ime.ta, ' ');
                update_clear_btn();
            }
            return;
        }
        if (s_ime.lang == LANG_ZH && txt[0] >= 'a' && txt[0] <= 'z' && txt[1] == '\0') {
            if (s_ime.py_buf.size() < 28) {
                s_ime.py_buf.push_back(txt[0]);
                s_ime.cand_page = 0;
                refresh_candidates();
            }
            return;
        }
        lv_textarea_add_text(s_ime.ta, txt);
        update_clear_btn();
    }, LV_EVENT_VALUE_CHANGED, nullptr);
}

} // namespace

void open(const OpenConfig &cfg)
{
    ensure_built();
    s_ime.mode = cfg.mode;
    s_ime.lang = (cfg.mode == Mode::WifiPassword) ? LANG_EN_LOWER : LANG_ZH;
    s_ime.py_buf.clear();
    s_ime.cand_page = 0;
    s_ime.cand_total = 0;
    s_ime.on_submit = cfg.on_submit;
    s_ime.on_cancel = cfg.on_cancel;

    snprintf(s_ime.submit_buf, sizeof(s_ime.submit_buf), "%s",
             (cfg.submit_label && cfg.submit_label[0]) ? cfg.submit_label : "确定");
    lv_label_set_text(s_ime.mode_tag_lbl, (cfg.mode_tag && cfg.mode_tag[0]) ? cfg.mode_tag : "输入");
    lv_label_set_text(s_ime.submit_lbl, s_ime.submit_buf);
    lv_textarea_set_placeholder_text(s_ime.ta, cfg.placeholder ? cfg.placeholder : "请输入...");
    lv_textarea_set_text(s_ime.ta, cfg.initial_text ? cfg.initial_text : "");
    lv_textarea_set_cursor_pos(s_ime.ta, LV_TEXTAREA_CURSOR_LAST);
    /* 密码掩码：Wi-Fi 密码等场景显示为圆点；普通输入显式关掉，避免上一次会话的状态残留。
       注意必须在 set_text 之后再设置，否则初始文本会以明文渲染一帧。 */
    lv_textarea_set_password_mode(s_ime.ta, cfg.mode == Mode::WifiPassword);

    lv_obj_clean(s_ime.chips_row);
    s_ime.chip_texts.clear();
    if (cfg.quick_chips && cfg.quick_chip_count > 0) {
        const lv_font_t *f = ime_font();
        for (size_t i = 0; i < cfg.quick_chip_count; ++i) {
            const char *txt = cfg.quick_chips[i];
            if (!txt || !txt[0]) continue;
            size_t chip_idx = s_ime.chip_texts.size();
            s_ime.chip_texts.emplace_back(txt);
            lv_obj_t *chip = make_glass(s_ime.chips_row, lv_color_hex(0xFFFFFF), 218,
                                        lv_color_hex(0x0F172A), 24, 19, 1);
            lv_obj_set_size(chip, LV_SIZE_CONTENT, 38);
            lv_obj_set_style_pad_hor(chip, 16, 0);
            lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *l = lv_label_create(chip);
            lv_label_set_text(l, txt);
            lv_obj_set_style_text_font(l, f, 0);
            lv_obj_set_style_text_color(l, lv_color_hex(0x334155), 0);
            lv_obj_center(l);
            lv_obj_add_event_cb(chip, [](lv_event_t *e) {
                size_t idx = static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
                if (idx < s_ime.chip_texts.size() && s_ime.ta) {
                    lv_textarea_set_text(s_ime.ta, s_ime.chip_texts[idx].c_str());
                    s_ime.py_buf.clear();
                    submit_and_close();
                }
            }, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<uintptr_t>(chip_idx)));
        }
        lv_obj_remove_flag(s_ime.chips_row, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ime.chips_row, LV_OBJ_FLAG_HIDDEN);
    }

    if (cfg.mode == Mode::WifiPassword) {
        lv_obj_add_flag(s_ime.cand_row, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(s_ime.cand_row, LV_OBJ_FLAG_HIDDEN);
    }

    apply_kb_layout();
    refresh_candidates();
    lv_obj_remove_flag(s_ime.overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ime.overlay);
}

void close()
{
    s_ime.py_buf.clear();
    s_ime.chip_texts.clear();
    s_ime.on_submit = nullptr;
    s_ime.on_cancel = nullptr;
    if (s_ime.ta) {
        lv_textarea_set_text(s_ime.ta, "");
        lv_textarea_set_password_mode(s_ime.ta, false);
    }
    if (s_ime.overlay) {
        lv_obj_add_flag(s_ime.overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

bool is_open()
{
    return s_ime.overlay && !lv_obj_has_flag(s_ime.overlay, LV_OBJ_FLAG_HIDDEN);
}

} // namespace glass_ime_08

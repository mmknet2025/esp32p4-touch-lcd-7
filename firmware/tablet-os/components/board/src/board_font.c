/*
 * SPDX-FileCopyrightText: 2026 Waveshare / Hermes Cockpit
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "board_font.h"

#include <stdio.h>
#include <string.h>

#include "board_storage.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#if !LV_FONT_FMT_TXT_LARGE
#error "board_font.c requires CONFIG_LV_FONT_FMT_TXT_LARGE=y"
#endif

static const char *TAG = "board_font";

#define COMMON_FONT_PATH     BOARD_SPIFFS_MOUNT_POINT "/xiaozhi/font.bin"
#define MAX_COMMON_FONT_SIZE (4U * 1024U * 1024U)

static inline uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline int32_t rd_i32(const uint8_t *p)
{
    return (int32_t)rd_u32(p);
}

static const void *resolve_rel(const uint8_t *base, size_t max_len, uint32_t rel, size_t min_bytes)
{
    if (rel == 0 || (size_t)rel > max_len || max_len - (size_t)rel < min_bytes) {
        return NULL;
    }
    return base + rel;
}

static bool valid_bpp(uint8_t bpp)
{
    return bpp == 1 || bpp == 2 || bpp == 4 || bpp == 8;
}

lv_font_t *board_cbin_font_create(const uint8_t *bin_addr, size_t bin_size)
{
    if (!bin_addr || bin_size < 64) {
        return NULL;
    }

    /* Decode LVGL 9.2-9.5 lv_font_t header (36 bytes):
     *   +0x0C int32  line_height
     *   +0x10 int32  base_line
     *   +0x14 uint8  flags (subpx:2, kerning:1, static_bitmap:1)
     *   +0x15 int8   underline_position
     *   +0x16 int8   underline_thickness
     *   +0x18 uint32 dsc offset from bin_addr
     */
    int32_t line_height = rd_i32(bin_addr + 0x0C);
    int32_t base_line = rd_i32(bin_addr + 0x10);
    uint8_t flags = bin_addr[0x14];
    int8_t underline_pos = (int8_t)bin_addr[0x15];
    int8_t underline_thick = (int8_t)bin_addr[0x16];
    uint32_t dsc_ofs = rd_u32(bin_addr + 0x18);

    if (line_height <= 0 || line_height > 200 || dsc_ofs < 36 ||
        (size_t)dsc_ofs > bin_size || bin_size - (size_t)dsc_ofs < 24) {
        ESP_LOGE(TAG, "Invalid cbin header: line_h=%ld dsc_ofs=0x%lx size=%u",
                 (long)line_height, (unsigned long)dsc_ofs, (unsigned)bin_size);
        return NULL;
    }

    const uint8_t *dsc_base = bin_addr + dsc_ofs;
    size_t dsc_avail = bin_size - (size_t)dsc_ofs;

    /* Old lv_font_fmt_txt_dsc_t layout (24 bytes):
     *   +0x00 u32 glyph_bitmap rel
     *   +0x04 u32 glyph_dsc rel
     *   +0x08 u32 cmaps rel
     *   +0x0C u32 kern_dsc rel
     *   +0x10 u16 kern_scale
     *   +0x12 u16 packed: cmap_num:9 | bpp:4 | kern_classes:1 | bitmap_format:2
     */
    uint32_t glyph_bitmap_rel = rd_u32(dsc_base + 0x00);
    uint32_t glyph_dsc_rel = rd_u32(dsc_base + 0x04);
    uint32_t cmaps_rel = rd_u32(dsc_base + 0x08);
    uint32_t kern_dsc_rel = rd_u32(dsc_base + 0x0C);
    uint16_t kern_scale = rd_u16(dsc_base + 0x10);
    uint16_t packed = rd_u16(dsc_base + 0x12);

    uint16_t cmap_num = (uint16_t)(packed & 0x1FFU);
    uint8_t bpp = (uint8_t)((packed >> 9) & 0x0FU);
    uint8_t kern_classes = (uint8_t)((packed >> 13) & 0x01U);
    uint8_t bitmap_format = (uint8_t)((packed >> 14) & 0x03U);

    size_t cmaps_bytes = (size_t)cmap_num * 20;
    if (cmap_num == 0 || !valid_bpp(bpp) || bitmap_format > 2 ||
        (size_t)glyph_bitmap_rel >= dsc_avail ||
        (size_t)glyph_dsc_rel >= dsc_avail ||
        (size_t)cmaps_rel > dsc_avail || dsc_avail - (size_t)cmaps_rel < cmaps_bytes) {
        ESP_LOGE(TAG, "Invalid cbin txt dsc: cmaps=%u bpp=%u fmt=%u",
                 (unsigned)cmap_num, (unsigned)bpp, (unsigned)bitmap_format);
        return NULL;
    }

    lv_font_t *font = (lv_font_t *)heap_caps_calloc(1, sizeof(lv_font_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    lv_font_fmt_txt_dsc_t *dsc = (lv_font_fmt_txt_dsc_t *)heap_caps_calloc(1, sizeof(lv_font_fmt_txt_dsc_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    lv_font_fmt_txt_cmap_t *cmaps = (lv_font_fmt_txt_cmap_t *)heap_caps_calloc(cmap_num, sizeof(lv_font_fmt_txt_cmap_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!font || !dsc || !cmaps) {
        heap_caps_free(cmaps);
        heap_caps_free(dsc);
        heap_caps_free(font);
        return NULL;
    }

    dsc->glyph_bitmap = dsc_base + glyph_bitmap_rel;
    dsc->glyph_dsc = (const lv_font_fmt_txt_glyph_dsc_t *)(dsc_base + glyph_dsc_rel);
    dsc->cmaps = cmaps;
    dsc->kern_scale = kern_scale;
    dsc->cmap_num = cmap_num;
    dsc->bpp = bpp;
    dsc->kern_classes = kern_classes;
    dsc->bitmap_format = bitmap_format;
    dsc->stride = 0;
    dsc->are_glyphs_dynamic_loaded = false;

    const uint8_t *cmaps_addr = dsc_base + cmaps_rel;
    size_t cmaps_avail = dsc_avail - (size_t)cmaps_rel;
    for (uint16_t i = 0; i < cmap_num; ++i) {
        const uint8_t *p = cmaps_addr + (size_t)i * 20;
        lv_font_fmt_txt_cmap_t *cm = &cmaps[i];
        cm->range_start = rd_u32(p + 0);
        cm->range_length = rd_u16(p + 4);
        cm->glyph_id_start = rd_u16(p + 6);
        uint32_t ulist_rel = rd_u32(p + 8);
        uint32_t ofs_rel = rd_u32(p + 12);
        cm->list_length = rd_u16(p + 16);
        uint8_t cm_type = p[18];
        if (cm_type > 3) {
            ESP_LOGE(TAG, "Invalid cmap[%u] type=%u", (unsigned)i, (unsigned)cm_type);
            font->dsc = dsc;
            board_cbin_font_delete(font);
            return NULL;
        }
        cm->type = (lv_font_fmt_txt_cmap_type_t)cm_type;
        if (ulist_rel != 0) {
            size_t need = (cm->list_length > 0) ? ((size_t)cm->list_length * sizeof(uint16_t)) : sizeof(uint16_t);
            cm->unicode_list = (const uint16_t *)resolve_rel(cmaps_addr, cmaps_avail, ulist_rel, need);
            if (!cm->unicode_list) {
                font->dsc = dsc;
                board_cbin_font_delete(font);
                return NULL;
            }
        }
        if (ofs_rel != 0) {
            cm->glyph_id_ofs_list = resolve_rel(cmaps_addr, cmaps_avail, ofs_rel, 1);
            if (!cm->glyph_id_ofs_list) {
                font->dsc = dsc;
                board_cbin_font_delete(font);
                return NULL;
            }
        }
    }

    if (kern_dsc_rel != 0 && (size_t)kern_dsc_rel <= dsc_avail && dsc_avail - (size_t)kern_dsc_rel >= 16) {
        const uint8_t *kern_addr = dsc_base + kern_dsc_rel;
        size_t kern_avail = dsc_avail - (size_t)kern_dsc_rel;
        if (kern_classes == 1) {
            lv_font_fmt_txt_kern_classes_t *kcl = (lv_font_fmt_txt_kern_classes_t *)heap_caps_calloc(
                1, sizeof(lv_font_fmt_txt_kern_classes_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (kcl) {
                uint32_t cp_rel = rd_u32(kern_addr + 0);
                uint32_t l_rel = rd_u32(kern_addr + 4);
                uint32_t r_rel = rd_u32(kern_addr + 8);
                kcl->left_class_cnt = kern_addr[12];
                kcl->right_class_cnt = kern_addr[13];
                size_t cp_need = (size_t)kcl->left_class_cnt * (size_t)kcl->right_class_cnt;
                kcl->class_pair_values = (const int8_t *)resolve_rel(kern_addr, kern_avail, cp_rel, cp_need ? cp_need : 1);
                kcl->left_class_mapping = (const uint8_t *)resolve_rel(kern_addr, kern_avail, l_rel, 1);
                kcl->right_class_mapping = (const uint8_t *)resolve_rel(kern_addr, kern_avail, r_rel, 1);
                if (kcl->class_pair_values && kcl->left_class_mapping && kcl->right_class_mapping) {
                    dsc->kern_dsc = kcl;
                } else {
                    heap_caps_free(kcl);
                }
            }
        } else {
            lv_font_fmt_txt_kern_pair_t *kp = (lv_font_fmt_txt_kern_pair_t *)heap_caps_calloc(
                1, sizeof(lv_font_fmt_txt_kern_pair_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (kp) {
                uint32_t ids_rel = rd_u32(kern_addr + 0);
                uint32_t vals_rel = rd_u32(kern_addr + 4);
                uint32_t kp_packed = rd_u32(kern_addr + 8);
                kp->pair_cnt = kp_packed & 0x3FFFFFFFU;
                kp->glyph_ids_size = (kp_packed >> 30) & 0x03U;
                size_t id_elem = kp->glyph_ids_size ? 4 : 2;
                size_t ids_need = (size_t)kp->pair_cnt * id_elem;
                kp->glyph_ids = resolve_rel(kern_addr, kern_avail, ids_rel, ids_need ? ids_need : 1);
                kp->values = (const int8_t *)resolve_rel(kern_addr, kern_avail, vals_rel, kp->pair_cnt ? (size_t)kp->pair_cnt : 1);
                if (kp->glyph_ids && kp->values) {
                    dsc->kern_dsc = kp;
                } else {
                    heap_caps_free(kp);
                }
            }
        }
    }

    font->dsc = dsc;
    font->fallback = &lv_font_montserrat_24;
    font->get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt;
    font->get_glyph_bitmap = lv_font_get_bitmap_fmt_txt;
    font->release_glyph = NULL;
    font->line_height = line_height;
    font->base_line = base_line;
    font->cap_height = 0;
    font->x_height = 0;
    font->subpx = flags & 0x03U;
    font->kerning = (flags >> 2) & 0x01U;
    font->static_bitmap = 0;
    font->underline_position = underline_pos;
    font->underline_thickness = underline_thick;

    return font;
}

void board_cbin_font_delete(lv_font_t *font)
{
    if (!font) {
        return;
    }
    lv_font_fmt_txt_dsc_t *dsc = (lv_font_fmt_txt_dsc_t *)font->dsc;
    if (dsc) {
        heap_caps_free((void *)dsc->cmaps);
        heap_caps_free((void *)dsc->kern_dsc);
        heap_caps_free(dsc);
    }
    heap_caps_free(font);
}

const lv_font_t *board_get_shared_puhui_30_font(void)
{
    static portMUX_TYPE s_mtx_guard = portMUX_INITIALIZER_UNLOCKED;
    static SemaphoreHandle_t s_font_mtx = NULL;
    static const lv_font_t *s_shared_font = NULL;
    static bool s_attempted = false;

    const lv_font_t *cached = __atomic_load_n(&s_shared_font, __ATOMIC_ACQUIRE);
    if (cached) {
        return cached;
    }

    if (!s_font_mtx) {
        SemaphoreHandle_t created = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_mtx_guard);
        if (!s_font_mtx) {
            s_font_mtx = created;
            created = NULL;
        }
        portEXIT_CRITICAL(&s_mtx_guard);
        if (created) {
            vSemaphoreDelete(created);
        }
    }

    if (s_font_mtx) {
        xSemaphoreTake(s_font_mtx, portMAX_DELAY);
    }

    if (!__atomic_load_n(&s_shared_font, __ATOMIC_RELAXED) && !s_attempted) {
        int stack_probe = 0;
        if (!esp_ptr_internal(&stack_probe)) {
            ESP_LOGE(TAG, "board_get_shared_puhui_30_font SPIFFS open forbidden on PSRAM stack!");
            if (s_font_mtx) xSemaphoreGive(s_font_mtx);
            return NULL;
        }
        FILE *f = fopen(COMMON_FONT_PATH, "rb");
        if (!f) {
            s_attempted = true;
            ESP_LOGW(TAG, "Shared font missing: %s", COMMON_FONT_PATH);
        } else {
            long sz = 0;
            if (fseek(f, 0, SEEK_END) == 0) {
                sz = ftell(f);
            }
            if (sz > 64 && (size_t)sz <= MAX_COMMON_FONT_SIZE && fseek(f, 0, SEEK_SET) == 0) {
                uint8_t *data = (uint8_t *)heap_caps_malloc((size_t)sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (data) {
                    size_t got = fread(data, 1, (size_t)sz, f);
                    if (got == (size_t)sz) {
                        lv_font_t *font = board_cbin_font_create(data, (size_t)sz);
                        if (font) {
                            const lv_font_fmt_txt_dsc_t *fdsc = (const lv_font_fmt_txt_dsc_t *)font->dsc;
                            ESP_LOGI(TAG, "Loaded shared cbin font: line_h=%ld base=%ld cmaps=%u bpp=%u (%u bytes)",
                                     (long)font->line_height, (long)font->base_line,
                                     (unsigned)fdsc->cmap_num, (unsigned)fdsc->bpp, (unsigned)sz);
                            __atomic_store_n(&s_shared_font, font, __ATOMIC_RELEASE);
                            s_attempted = true;
                            data = NULL; /* permanently owned by shared font */
                        } else {
                            s_attempted = true; /* invalid binary format */
                        }
                    }
                    if (data) {
                        heap_caps_free(data);
                    }
                }
            } else {
                s_attempted = true;
            }
            fclose(f);
        }
    }

    cached = __atomic_load_n(&s_shared_font, __ATOMIC_ACQUIRE);
    if (s_font_mtx) {
        xSemaphoreGive(s_font_mtx);
    }
    return cached;
}

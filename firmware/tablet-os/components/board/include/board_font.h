/*
 * SPDX-FileCopyrightText: 2026 Waveshare / Hermes Cockpit
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Decode an LVGL 9.2-9.5 serialized cbin font buffer into LVGL 9.6 structs in PSRAM.
 *        Caller retains ownership of bin_addr for the lifetime of the returned font.
 */
lv_font_t *board_cbin_font_create(const uint8_t *bin_addr, size_t bin_size);

/**
 * @brief Free the LVGL 9.6 metadata structs allocated by board_cbin_font_create().
 *        Does not free the backing bin_addr buffer.
 */
void board_cbin_font_delete(lv_font_t *font);

/**
 * @brief Get the process-wide shared 30px Puhui cbin font loaded from /spiffs/xiaozhi/font.bin.
 *        Thread-safe singleton; kept resident in PSRAM so XiaozhiUi and HermesTerminal can share it safely.
 */
const lv_font_t *board_get_shared_puhui_30_font(void);

#ifdef __cplusplus
}
#endif

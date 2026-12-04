#pragma once

#include <stdbool.h>
#include <stddef.h>

/**
 * 轻量 Google Pinyin 解码核封装（基于 libgooglepinyin + dict Flash 分区**整块 esp_partition_read 进 PSRAM**，
 * 经自建只读 VFS 暴露成文件；禁用 esp_partition_mmap，见 AGENTS.md 红线 4）。
 * 供自定义暗色座舱键盘直接调用，支持全拼连打、词组、整句、分词与候选翻页。
 */
bool gp_ime_init(void);
bool gp_ime_ready(void);
void gp_ime_reset(void);

/* 输入完整拼音串进行增量搜索，返回候选总数（最多 60） */
size_t gp_ime_search(const char *pinyin);

/* 获取第 idx 个候选词（UTF-8），成功返回 true */
bool gp_ime_get_candidate(size_t idx, char *out_utf8, size_t out_cap);

/* 获取带音节分隔符的拼音展示串（如 "ni'hao"） */
void gp_ime_get_segmented(char *out, size_t out_cap);

/**
 * 选中第 idx 个候选词。
 * - committed_utf8: 本次确认的中文词/整句（UTF-8）
 * - remaining_py:   若只选了前缀（部分选词），返回尚未消耗的剩余拼音串；若整句完成则为空串 ""
 * 返回 true 表示选中成功。
 */
bool gp_ime_choose(size_t idx, char *committed_utf8, size_t committed_cap,
                   char *remaining_py, size_t remaining_cap);

/* 基于已上屏的中文词进行下一词联想，返回联想词数量（最多 18） */
size_t gp_ime_predict(const char *history_utf8);

/* 获取第 idx 个联想词（UTF-8），成功返回 true */
bool gp_ime_get_predict(size_t idx, char *out_utf8, size_t out_cap);

/*
 * Storage glue: KeyValueIface -> NVS, FileSystemIface -> VFS (SPIFFS / SD FATFS).
 * SPDX-License-Identifier: MIT
 */
#include "glue_audio.hpp"

#include <cstring>
#include <algorithm>
#include <unistd.h>
#include "esp_log.h"
#include "esp_spiffs.h"
#include "esp_vfs_fat.h"
#include "nvs_flash.h"
#include "nvs.h"

static const char *TAG = "glue_storage";

namespace glue {

namespace st = esp_brookesia::hal::storage;

// ===========================================================================
// KeyValue (NVS)
// ===========================================================================
bool KeyValue::init()
{
    info_.max_namespace_length = 15;  // NVS 硬限制
    info_.max_key_length = 15;
    return true;
}

bool KeyValue::list(const std::string &nspace, std::vector<EntryInfo> &entries)
{
    nvs_iterator_t it = nullptr;
    esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, nspace.c_str(), NVS_TYPE_ANY, &it);
    if (err == ESP_ERR_NVS_NOT_FOUND) return true;  // 空命名空间为合法空集
    if (err != ESP_OK) { last_error_ = esp_err_to_name(err); return false; }
    while (it) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        ValueType vt = ValueType::Max;
        if (info.type == NVS_TYPE_U8) vt = ValueType::Bool;
        else if (info.type == NVS_TYPE_I32) vt = ValueType::Int;
        else if (info.type == NVS_TYPE_STR) vt = ValueType::String;
        entries.push_back({info.namespace_name, info.key, vt});
        err = nvs_entry_next(&it);
        if (err != ESP_OK) break;
    }
    nvs_release_iterator(it);
    return true;
}

bool KeyValue::set(const std::string &nspace, const KeyValueMap &key_value_map)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(nspace.c_str(), NVS_READWRITE, &h);
    if (err != ESP_OK) { last_error_ = esp_err_to_name(err); return false; }
    for (const auto &[k, v] : key_value_map) {
        if (auto *b = std::get_if<bool>(&v)) err = nvs_set_u8(h, k.c_str(), *b ? 1 : 0);
        else if (auto *i = std::get_if<int32_t>(&v)) err = nvs_set_i32(h, k.c_str(), *i);
        else if (auto *s = std::get_if<std::string>(&v)) err = nvs_set_str(h, k.c_str(), s->c_str());
        if (err != ESP_OK) break;
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) { last_error_ = esp_err_to_name(err); return false; }
    return true;
}

bool KeyValue::get(const std::string &nspace, const std::vector<std::string> &keys, KeyValueMap &key_value_map)
{
    // 统一走迭代器：keys 为空取全部，否则过滤
    std::vector<EntryInfo> all;
    if (!list(nspace, all)) return false;
    if (all.empty() && keys.empty()) return true;
    nvs_handle_t h;
    esp_err_t err = nvs_open(nspace.c_str(), NVS_READONLY, &h);
    if (err != ESP_OK) {
        // 命名空间不存在且请求为空 ⇒ 视为空集成功
        if (keys.empty() && err == ESP_ERR_NVS_NOT_FOUND) return true;
        last_error_ = esp_err_to_name(err);
        return false;
    }
    for (const auto &e : all) {
        if (!keys.empty() && std::find(keys.begin(), keys.end(), e.key) == keys.end()) continue;
        if (e.type == ValueType::Bool) {
            uint8_t b = 0; if (nvs_get_u8(h, e.key.c_str(), &b) == ESP_OK) key_value_map[e.key] = (b != 0);
        } else if (e.type == ValueType::Int) {
            int32_t i = 0; if (nvs_get_i32(h, e.key.c_str(), &i) == ESP_OK) key_value_map[e.key] = i;
        } else if (e.type == ValueType::String) {
            size_t len = 0;
            if (nvs_get_str(h, e.key.c_str(), nullptr, &len) == ESP_OK && len > 0) {
                std::string s(len - 1, '\0');
                if (nvs_get_str(h, e.key.c_str(), s.data(), &len) == ESP_OK) key_value_map[e.key] = std::move(s);
            }
        }
    }
    nvs_close(h);
    return true;
}

bool KeyValue::erase(const std::string &nspace, const std::vector<std::string> &keys)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(nspace.c_str(), NVS_READWRITE, &h);
    if (err != ESP_OK) { last_error_ = esp_err_to_name(err); return false; }
    if (keys.empty()) {
        err = nvs_erase_all(h);
    } else {
        for (const auto &k : keys) {
            err = nvs_erase_key(h, k.c_str());
            if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) break;
            err = ESP_OK;
        }
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) { last_error_ = esp_err_to_name(err); return false; }
    return true;
}

// ===========================================================================
// FileSystem (VFS)
// ===========================================================================
FileSystem::FileSystem()
{
    // SPIFFS（board_manager 已挂载 /spiffs）
    info_list_.push_back({FileSystemType::SPIFFS, MediumType::Flash, "/spiffs", "", false});
    // SD FATFS（若已挂载）
    if (access("/sdcard", F_OK) == 0) {
        info_list_.push_back({FileSystemType::FATFS, MediumType::SDCard, "/sdcard", "", true});
    }
}

bool FileSystem::get_capacity(const char *mount_point, Capacity &capacity)
{
    if (!mount_point) return false;
    if (std::strcmp(mount_point, "/spiffs") == 0) {
        size_t total = 0, used = 0;
        if (esp_spiffs_info("storage", &total, &used) != ESP_OK) return false;
        capacity.total_bytes = total;
        capacity.used_bytes = used;
        capacity.free_bytes = total >= used ? (total - used) : 0;
        return true;
    }
    if (std::strcmp(mount_point, "/sdcard") == 0) {
        uint64_t total = 0, free_b = 0;
        if (esp_vfs_fat_info("/sdcard", &total, &free_b) != ESP_OK) return false;
        capacity.total_bytes = total;
        capacity.free_bytes = free_b;
        capacity.used_bytes = total >= free_b ? (total - free_b) : 0;
        return true;
    }
    return false;
}

} // namespace glue

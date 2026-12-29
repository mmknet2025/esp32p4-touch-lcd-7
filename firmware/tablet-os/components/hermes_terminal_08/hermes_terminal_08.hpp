#pragma once

#include <functional>

namespace hermes_terminal_08 {

// 必须在 app_main 等内部 RAM 栈调用一次：预加载 NVS 配置与 Google Pinyin 词典分区
void preload_flash_assets();

// 必须在内部 RAM 栈周期调用：刷出 LVGL 侧标记待保存的 NVS 变更
void flush_pending_nvs();

// 以下必须在 LVGL 锁/线程内调用（懒创建 + show/hide 不销毁）
void set_on_close_callback(std::function<void()> cb);
void set_on_minimize_callback(std::function<void()> cb);
void set_on_open_music_callback(std::function<void()> cb);
void set_on_volume_change_callback(std::function<void(int)> cb);
bool show();
void hide();
bool is_visible();
bool is_running();

}  // namespace hermes_terminal_08

#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace glass_ime_08 {

enum class Mode {
    MusicSearch,
    HermesInput,
    WifiPassword,
};

struct OpenConfig {
    Mode mode = Mode::HermesInput;
    const char *mode_tag = "输入";
    const char *placeholder = "请输入...";
    const char *submit_label = "确定";
    const char *initial_text = "";
    const char *const *quick_chips = nullptr;
    size_t quick_chip_count = 0;
    std::function<void(const std::string &)> on_submit;
    std::function<void()> on_cancel;
};

void open(const OpenConfig &cfg);
void close();
bool is_open();

} // namespace glass_ime_08

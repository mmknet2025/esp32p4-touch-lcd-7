# 自定义 UI：在小智固件上加自己的界面

照 [zongzhu-bot](https://github.com/Liu-zhongxian/zongzhu-bot) 的做法：**继承板级 LCD 实现类，只覆盖 `SetupUI()`，不修改 `main/display/` 下任何上游文件**。

这样上游升级时 `git merge` 冲突面为零。

## 1. 已有的实现（可当模板）

| 文件 | 说明 |
| --- | --- |
| `xiaozhi-esp32/main/boards/common/gulong/gulong_display.h` | `GulongDisplay : public MipiLcdDisplay`，含「信息」按钮 + 全屏信息页 + 每秒刷新 + 返回 |
| `xiaozhi-esp32/main/boards/waveshare/esp32-p4-wifi6-touch-lcd/esp32-p4-wifi6-touch-lcd.cc` | 板级接入（include + `new GulongDisplay(...)`） |
| `xiaozhi-esp32/main/boards/waveshare/esp32-p4-wifi6-touch-lcd/config.h` | `#define CUSTOM_LCDDISPLAY 1`（7 寸分支，**必须显式加**，默认是 0） |

## 2. 类层次（选对基类）

```
Display            (main/display/display.h，纯虚接口 + DisplayLockGuard)
 └ LvglDisplay
    └ LcdDisplay        ← 7 寸用这个（MIPI-DSI）
       ├ MipiLcdDisplay ← 直接继承它，构造函数已做好 lv_init + lvgl_port_init
       ├ SpiLcdDisplay  ← zongzhu 的圆屏用这个
       ├ RgbLcdDisplay
       └ ...
```

用 `MipiLcdDisplay` 当基类时，**不要**自己调 `lv_init()` / `lvgl_port_init()`，基类构造函数已经做了。

## 3. 最小骨架

```cpp
#pragma once
#include "display/lcd_display.h"

class MyDisplay : public MipiLcdDisplay {
public:
    using MipiLcdDisplay::MipiLcdDisplay;

    void SetupUI() override {
        if (setup_ui_called_) return;      // 防重入（基类可能被调多次）
        MipiLcdDisplay::SetupUI();          // 先拿官方骨架：状态栏 + 表情 + 字幕

        DisplayLockGuard lock(this);        // LVGL 不是线程安全的，改 UI 必须加锁

        // 在这里加你的控件
        lv_obj_t* btn = lv_button_create(lv_screen_active());
        lv_obj_set_size(btn, 140, 64);
        lv_obj_align(btn, LV_ALIGN_TOP_RIGHT, -24, 24);
        lv_obj_add_event_cb(btn, OnClick, LV_EVENT_CLICKED, this);
        lv_obj_move_foreground(btn);        // 必须置顶，否则被基类的 container_ 盖住
    }

private:
    static void OnClick(lv_event_t* e) {
        auto* self = static_cast<MyDisplay*>(lv_event_get_user_data(e));
        // ...
    }
};
```

## 4. 加一个完整页面（复制这段）

```cpp
private:
    lv_obj_t* page_ = nullptr;

    void BuildPage() {                                  // 懒建，第一次打开才创建
        DisplayLockGuard lock(this);
        page_ = lv_obj_create(lv_screen_active());
        lv_obj_set_size(page_, LV_PCT(100), LV_PCT(100));   // 全屏
        lv_obj_set_style_bg_color(page_, lv_color_hex(0x101418), 0);
        lv_obj_set_style_bg_opa(page_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(page_, LV_OBJ_FLAG_SCROLLABLE);
        // ... 加自己的控件
    }

    void ShowPage() {
        DisplayLockGuard lock(this);
        if (!page_) BuildPage();
        lv_obj_remove_flag(page_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(page_);
    }

    void HidePage() {
        DisplayLockGuard lock(this);
        if (page_) lv_obj_add_flag(page_, LV_OBJ_FLAG_HIDDEN);
    }
```

## 5. 页面里的动态数据（lv_timer）

```cpp
static void OnTimer(lv_timer_t* t) {
    auto* self = static_cast<MyDisplay*>(lv_timer_get_user_data(t));
    DisplayLockGuard lock(self);
    // esp_get_free_heap_size() / esp_timer_get_time() ...
}

// 打开页面时
timer_ = lv_timer_create(OnTimer, 1000, this);
// 关闭时务必删除，否则泄漏
lv_timer_delete(timer_); timer_ = nullptr;
```

## 6. 坑（实测踩过的）

| 坑 | 现象 | 解法 |
| --- | --- | --- |
| **`CUSTOM_LCDDISPLAY` 默认 0** | 改了板级代码但完全没生效，屏幕毫无变化 | 在 `config.h` 的 **7 寸分支**显式 `#define CUSTOM_LCDDISPLAY 1`。这个宏原本只在 7B（1024×600）分支定义 |
| **控件被盖住** | 代码执行了但看不见 | 创建后 `lv_obj_move_foreground(obj)`。基类 `SetupUI()` 会建全屏 `container_` |
| **不加锁** | 偶发重启 / 花屏 | 所有 LVGL 调用包在 `DisplayLockGuard lock(this);` 里 |
| **lv_timer 不清** | 内存泄漏、页面关了还在刷 | `HidePage()` 里 `lv_timer_delete` |
| **日志看不见** | 板级 TAG 的 ESP_LOGI 不输出 | 别依赖日志判断 UI 是否执行；直接改屏幕颜色/控件做二分 |

## 7. 上游升级

```sh
cd ~/workspace/xiaozhi-esp32
git stash            # 暂存你的 3 处改动
git pull             # 更新上游
git stash pop        # 恢复
```

因为只改了 `boards/common/gulong/`（新目录）和板级文件的 2 行，冲突概率极低。
唯一要注意的是上游如果重构了 `MipiLcdDisplay` 的构造参数，需要同步 `new GulongDisplay(...)` 那行。

#pragma once

#include "core/config.hpp"
#include "input/input_hook.hpp"
#include "zoom/zoom_engine.hpp"

#include <filesystem>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <shellapi.h>
#include <windows.h>

namespace sz {

// Pure native Win32 system-tray application controller (zero external UI framework overhead).
class TrayApp {
public:
    TrayApp(HINSTANCE hinstance, std::filesystem::path exe_path, std::filesystem::path config_path);
    ~TrayApp();

    TrayApp(const TrayApp&) = delete;
    TrayApp& operator=(const TrayApp&) = delete;

    bool initialize(const AppConfig& config);
    int run_message_loop();
    void shutdown();

    HWND hwnd() const noexcept { return hwnd_; }

private:
    static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handle_message(UINT msg, WPARAM wParam, LPARAM lParam);

    bool create_hidden_window();
    void create_icons();
    void destroy_icons();
    bool add_tray_icon();
    void remove_tray_icon();
    void update_tray_visuals(bool zoomed, float zoom_level);

    void register_hotkeys();
    void unregister_hotkeys();
    bool install_input_hook();
    void update_process_watch_timer();
    void poll_auto_disable_state();
    void set_auto_disabled_state(bool disabled, const std::string& trigger_proc);

    void show_context_menu();
    void show_custom_trigger_dialog();
    void show_auto_disable_manager_dialog();
    void handle_menu_command(UINT cmd_id);
    void apply_and_save_config(const char* reason);
    void reload_config_from_disk();

    bool is_autostart_enabled() const;
    bool set_autostart_enabled(bool enable) const;

    bool is_zh() const noexcept { return config_.language == UiLanguage::Chinese; }
    const wchar_t* tr(const wchar_t* en, const wchar_t* zh) const noexcept { return is_zh() ? zh : en; }
    std::wstring trigger_display_name(const TriggerBinding& trigger) const;
    std::wstring zoom_mode_display_name(ZoomMode mode) const;

    static HICON create_magnifier_icon(COLORREF ring_color, COLORREF fill_color) noexcept;
    static std::wstring utf8_to_wide(std::string_view utf8);
    static std::string wide_to_utf8(std::wstring_view wide);

    HINSTANCE hinstance_ = nullptr;
    std::filesystem::path exe_path_;
    std::filesystem::path config_path_;
    AppConfig config_{};

    HWND hwnd_ = nullptr;
    UINT taskbar_created_msg_ = 0;
    NOTIFYICONDATAW nid_{};
    bool tray_icon_added_ = false;

    HICON icon_idle_ = nullptr;
    HICON icon_zoomed_ = nullptr;
    HICON icon_suspended_ = nullptr;

    ZoomEngine engine_;
    InputHook input_hook_;

    bool hotkeys_registered_ = false;
    bool zoomed_state_ = false;
    float zoomed_level_ = 1.0f;
    int tray_retry_count_ = 0;
    bool initialized_ = false;
    bool auto_disabled_ = false;
    std::string auto_disabled_by_proc_;
    bool process_watch_timer_active_ = false;
    std::string menu_target_proc_;
};

} // namespace sz

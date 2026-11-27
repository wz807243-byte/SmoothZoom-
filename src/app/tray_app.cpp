#include "app/tray_app.hpp"

#include "core/logger.hpp"
#include "core/process_watcher.hpp"
#include "zoom/display_info.hpp"

#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <string>

namespace sz {

namespace {

constexpr wchar_t kWindowClassName[] = L"SmoothZoomHiddenWindowClass";
constexpr wchar_t kAutostartRegPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kAutostartValueName[] = L"SmoothZoom";

constexpr UINT kTrayIconId = 1;
constexpr UINT_PTR kTrayRetryTimerId = 1;
constexpr UINT_PTR kProcessWatchTimerId = 2;
constexpr UINT kProcessWatchIntervalMs = 2000;
constexpr int kMaxTrayRetries = 10;
constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_MASK_MODIFIER = WM_APP + 2;
constexpr UINT WM_APP_ZOOM_STATE = WM_APP + 3;
constexpr UINT WM_APP_REPLAY_XBUTTON = WM_APP + 4;

constexpr int kHotkeyReset = 1;
constexpr int kHotkeyZoomIn = 2;
constexpr int kHotkeyZoomOut = 3;

enum MenuCommandId : UINT {
    IDM_ZMODE_HYBRID = 1051,
    IDM_ZMODE_PINCH = 1052,
    IDM_ZMODE_MAGNIFIER = 1053,
    IDM_TOGGLE_APP_ZOOM = 1054,
    IDM_TOGGLE_AUTO_ELECTRON = 1055,
    IDM_GBACKEND_DXGI = 1056,
    IDM_GBACKEND_MAG = 1057,
    IDM_TOGGLE_DXGI_GPU = 1066,
    IDM_CAS_OFF = 1058,
    IDM_CAS_SOFT = 1059,
    IDM_CAS_BALANCED = 1060,
    IDM_CAS_STRONG = 1065,

    IDM_LEARN_PINCH = 1061,
    IDM_LEARN_APP_KEY = 1062,
    IDM_LEARN_CTRL_WHEEL = 1063,
    IDM_LEARN_MAG_ONLY = 1064,

    IDM_MOD_CTRL_ALT = 1101,
    IDM_MOD_WIN = 1102,
    IDM_MOD_ALT = 1103,
    IDM_MOD_CTRL_WIN = 1104,
    IDM_MOD_CTRL_SHIFT = 1105,
    IDM_MOD_XBUTTON1 = 1106,
    IDM_MOD_XBUTTON2 = 1107,
    IDM_MOD_CUSTOM = 1108,

    IDM_FOLLOW_PROPORTIONAL = 1201,
    IDM_FOLLOW_CENTERED = 1202,
    IDM_FOLLOW_EDGE_PUSH = 1203,
    IDM_FOLLOW_FIXED = 1204,

    IDM_SMOOTH_SNAPPY = 1301,
    IDM_SMOOTH_BALANCED = 1302,
    IDM_SMOOTH_CINEMATIC = 1303,

    IDM_DEBOUNCE_OFF = 1351,
    IDM_DEBOUNCE_BALANCED = 1352,
    IDM_DEBOUNCE_STRONG = 1353,

    IDM_AUTODISABLE_TOGGLE = 1411,
    IDM_AUTODISABLE_MANAGE = 1412,
    IDM_AUTODISABLE_TOGGLE_RECENT = 1413,

    IDM_LANG_EN = 1451,
    IDM_LANG_ZH = 1452,

    IDM_TOGGLE_AUTOSTART = 1502,
    IDM_OPEN_CONFIG = 1503,
    IDM_RELOAD_CONFIG = 1504,
    IDM_OPEN_LOGS = 1505,
    IDM_EXIT = 1599,
};

} // namespace

TrayApp::TrayApp(HINSTANCE hinstance, std::filesystem::path exe_path, std::filesystem::path config_path)
    : hinstance_(hinstance),
      exe_path_(std::move(exe_path)),
      config_path_(std::move(config_path)) {}

TrayApp::~TrayApp() {
    shutdown();
}

bool TrayApp::initialize(const AppConfig& config) {
    if (initialized_) {
        return true;
    }

    config_ = config;
    config_.sanitize();

    taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

    if (!create_hidden_window()) {
        return false;
    }

    create_icons();

    // Start zoom engine first so Magnification API failures are caught cleanly
    const bool engine_ok = engine_.start(config_, [this](bool zoomed, float zoom_level) {
        if (hwnd_ != nullptr) {
            const auto level_x100 = static_cast<LPARAM>(std::lround(zoom_level * 100.0f));
            PostMessageW(hwnd_, WM_APP_ZOOM_STATE, zoomed ? 1 : 0, level_x100);
        }
    });
    if (!engine_ok) {
        SZ_LOG_ERROR("TrayApp", "Failed to start ZoomEngine");
        shutdown();
        return false;
    }

    // Check if an auto-disable game/app is ALREADY running before installing mouse hooks or hotkeys
    if (config_.enable_auto_disable && !config_.auto_disable_apps.empty()) {
        const std::string active_proc = ProcessWatcher::find_active_excluded_process(config_.auto_disable_apps);
        if (!active_proc.empty()) {
            auto_disabled_ = true;
            auto_disabled_by_proc_ = active_proc;
            engine_.set_paused(true);
            SZ_LOG_INFO("TrayApp",
                        "Starting in auto-disabled state because '{}' is already running",
                        active_proc);
        }
    }

    if (!auto_disabled_) {
        if (!install_input_hook()) {
            shutdown();
            return false;
        }
        if (config_.enable_hotkeys) {
            register_hotkeys();
        }
    }

    if (!add_tray_icon() && hwnd_ != nullptr) {
        tray_retry_count_ = 0;
        SetTimer(hwnd_, kTrayRetryTimerId, 2000, nullptr);
    }

    update_process_watch_timer();

    initialized_ = true;
    SZ_LOG_INFO("TrayApp", "Application initialized successfully");
    return true;
}

bool TrayApp::install_input_hook() {
    InputHook::Callbacks hook_cb;
    hook_cb.on_wheel = [this](int raw_delta) { engine_.on_wheel_delta(raw_delta); };
    hook_cb.on_cursor_move = [this]() { engine_.on_cursor_moved(); };
    hook_cb.on_mask_modifier = [this]() {
        if (hwnd_ != nullptr) {
            PostMessageW(hwnd_, WM_APP_MASK_MODIFIER, 0, 0);
        }
    };
    hook_cb.on_replay_xbutton = [this](WORD xbtn) {
        if (hwnd_ != nullptr) {
            PostMessageW(hwnd_, WM_APP_REPLAY_XBUTTON, static_cast<WPARAM>(xbtn), 0);
        }
    };

    if (!input_hook_.install(config_.trigger, std::move(hook_cb))) {
        SZ_LOG_ERROR("TrayApp", "Failed to install InputHook");
        return false;
    }
    return true;
}

void TrayApp::update_process_watch_timer() {
    if (!hwnd_) return;
    const bool need_timer = config_.enable_auto_disable && !config_.auto_disable_apps.empty();
    if (need_timer && !process_watch_timer_active_) {
        SetTimer(hwnd_, kProcessWatchTimerId, kProcessWatchIntervalMs, nullptr);
        process_watch_timer_active_ = true;
    } else if (!need_timer && process_watch_timer_active_) {
        KillTimer(hwnd_, kProcessWatchTimerId);
        process_watch_timer_active_ = false;
    }
}

void TrayApp::poll_auto_disable_state() {
    if (!config_.enable_auto_disable || config_.auto_disable_apps.empty()) {
        if (auto_disabled_) {
            set_auto_disabled_state(false, {});
        }
        return;
    }

    const std::string active_proc = ProcessWatcher::find_active_excluded_process(config_.auto_disable_apps);
    if (!active_proc.empty()) {
        set_auto_disabled_state(true, active_proc);
    } else if (auto_disabled_) {
        set_auto_disabled_state(false, {});
    }
}

void TrayApp::set_auto_disabled_state(bool disabled, const std::string& trigger_proc) {
    if (disabled) {
        if (auto_disabled_) {
            if (auto_disabled_by_proc_ != trigger_proc) {
                auto_disabled_by_proc_ = trigger_proc;
                update_tray_visuals(false, 1.0f);
            }
            return;
        }
        auto_disabled_ = true;
        auto_disabled_by_proc_ = trigger_proc;
        unregister_hotkeys();
        input_hook_.uninstall();
        engine_.set_paused(true);
        update_tray_visuals(false, 1.0f);
        SZ_LOG_INFO("TrayApp",
                    "Auto-disabled SmoothZoom because '{}' is running (mouse hook & hotkeys suspended)",
                    trigger_proc);
    } else {
        if (!auto_disabled_) {
            return;
        }
        const std::string prev = auto_disabled_by_proc_;
        auto_disabled_ = false;
        auto_disabled_by_proc_.clear();
        engine_.set_paused(false);
        install_input_hook();
        if (config_.enable_hotkeys) {
            register_hotkeys();
        }
        update_tray_visuals(zoomed_state_, zoomed_level_);
        SZ_LOG_INFO("TrayApp",
                    "Auto-restored SmoothZoom after '{}' exited (mouse hook & hotkeys restored)",
                    prev.empty() ? "excluded app" : prev);
    }
}

int TrayApp::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void TrayApp::shutdown() {
    if (hwnd_ != nullptr) {
        KillTimer(hwnd_, kTrayRetryTimerId);
        KillTimer(hwnd_, kProcessWatchTimerId);
        process_watch_timer_active_ = false;
    }
    unregister_hotkeys();
    input_hook_.uninstall();
    engine_.stop();
    remove_tray_icon();
    destroy_icons();

    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    UnregisterClassW(kWindowClassName, hinstance_);
    initialized_ = false;
}

bool TrayApp::create_hidden_window() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = window_proc;
    wc.hInstance = hinstance_;
    wc.lpszClassName = kWindowClassName;

    if (!RegisterClassExW(&wc)) {
        const DWORD err = GetLastError();
        if (err != ERROR_CLASS_ALREADY_EXISTS) {
            SZ_LOG_ERROR("TrayApp", "RegisterClassExW failed (Win32 error {})", err);
            return false;
        }
    }

    // Use a zero-size invisible top-level WS_POPUP window (NOT HWND_MESSAGE)
    // so it receives broadcast messages like TaskbarCreated and WM_DISPLAYCHANGE.
    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kWindowClassName,
        L"SmoothZoom",
        WS_POPUP,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        hinstance_,
        this);

    if (!hwnd_) {
        SZ_LOG_ERROR("TrayApp", "CreateWindowExW failed (Win32 error {})", GetLastError());
        return false;
    }
    return true;
}

HICON TrayApp::create_magnifier_icon(COLORREF ring_color, COLORREF fill_color) noexcept {
    constexpr int kSize = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = kSize;
    bi.bV5Height = -kSize; // top-down DIB
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP color_bmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!color_bmp || !bits) {
        if (color_bmp) DeleteObject(color_bmp);
        return LoadIconW(nullptr, IDI_APPLICATION);
    }

    auto* pixels = static_cast<std::uint32_t*>(bits);
    std::memset(pixels, 0, static_cast<std::size_t>(kSize * kSize) * sizeof(std::uint32_t));

    const double ring_r = GetRValue(ring_color);
    const double ring_g = GetGValue(ring_color);
    const double ring_b = GetBValue(ring_color);
    const double fill_r = GetRValue(fill_color);
    const double fill_g = GetGValue(fill_color);
    const double fill_b = GetBValue(fill_color);

    const double cx = 13.0;
    const double cy = 13.0;
    const double outer_r = 10.5;
    const double inner_r = 7.2;

    auto blend_pixel = [&](int x, int y, double r, double g, double b, double alpha) {
        if (x < 0 || x >= kSize || y < 0 || y >= kSize || alpha <= 0.0) return;
        alpha = std::clamp(alpha, 0.0, 1.0);
        auto& dst = pixels[y * kSize + x];
        const double da = static_cast<double>((dst >> 24) & 0xFF) / 255.0;
        const double dr = static_cast<double>((dst >> 16) & 0xFF);
        const double dg = static_cast<double>((dst >> 8) & 0xFF);
        const double db = static_cast<double>(dst & 0xFF);

        const double out_a = alpha + da * (1.0 - alpha);
        if (out_a <= 1e-6) return;
        const double out_r = (r * alpha + dr * da * (1.0 - alpha)) / out_a;
        const double out_g = (g * alpha + dg * da * (1.0 - alpha)) / out_a;
        const double out_b = (b * alpha + db * da * (1.0 - alpha)) / out_a;

        dst = (static_cast<std::uint32_t>(std::lround(out_a * 255.0)) << 24) |
              (static_cast<std::uint32_t>(std::lround(out_r)) << 16) |
              (static_cast<std::uint32_t>(std::lround(out_g)) << 8) |
              static_cast<std::uint32_t>(std::lround(out_b));
    };

    // Draw anti-aliased lens fill, ring, and diagonal handle
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const double px = static_cast<double>(x) + 0.5;
            const double py = static_cast<double>(y) + 0.5;

            // Lens circle
            const double d = std::hypot(px - cx, py - cy);
            if (d < inner_r + 1.0) {
                const double fill_cov = std::clamp(inner_r + 0.5 - d, 0.0, 1.0);
                blend_pixel(x, y, fill_r, fill_g, fill_b, fill_cov * 0.42);
            }
            if (d >= inner_r - 1.0 && d <= outer_r + 1.0) {
                const double outer_cov = std::clamp(outer_r + 0.5 - d, 0.0, 1.0);
                const double inner_cov = std::clamp(d - (inner_r - 0.5), 0.0, 1.0);
                blend_pixel(x, y, ring_r, ring_g, ring_b, outer_cov * inner_cov);
            }

            // Plus sign inside lens (tiny crisp crosshair)
            const double adx = std::abs(px - cx);
            const double ady = std::abs(py - cy);
            if ((adx <= 1.0 && ady <= 3.6) || (ady <= 1.0 && adx <= 3.6)) {
                blend_pixel(x, y, ring_r, ring_g, ring_b, 0.92);
            }

            // Diagonal handle from (19.5, 19.5) to (28.5, 28.5)
            const double ax = 19.5, ay = 19.5, bx = 28.5, by = 28.5;
            const double abx = bx - ax, aby = by - ay;
            const double t = std::clamp(((px - ax) * abx + (py - ay) * aby) / (abx * abx + aby * aby), 0.0, 1.0);
            const double hx = ax + t * abx;
            const double hy = ay + t * aby;
            const double hd = std::hypot(px - hx, py - hy);
            if (hd < 2.6) {
                const double cov = std::clamp(2.3 - hd, 0.0, 1.0);
                blend_pixel(x, y, ring_r, ring_g, ring_b, cov);
            }
        }
    }

    HBITMAP mask_bmp = CreateBitmap(kSize, kSize, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(color_bmp);
    if (mask_bmp) DeleteObject(mask_bmp);

    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

void TrayApp::create_icons() {
    icon_idle_ = create_magnifier_icon(RGB(56, 189, 248), RGB(14, 165, 233));       // Crisp sky blue
    icon_zoomed_ = create_magnifier_icon(RGB(34, 197, 94), RGB(22, 163, 74));       // Vibrant green when zoomed
    icon_suspended_ = create_magnifier_icon(RGB(148, 163, 184), RGB(100, 116, 139)); // Slate gray when auto-disabled
}

void TrayApp::destroy_icons() {
    if (icon_idle_) { DestroyIcon(icon_idle_); icon_idle_ = nullptr; }
    if (icon_zoomed_) { DestroyIcon(icon_zoomed_); icon_zoomed_ = nullptr; }
    if (icon_suspended_) { DestroyIcon(icon_suspended_); icon_suspended_ = nullptr; }
}

bool TrayApp::add_tray_icon() {
    std::memset(&nid_, 0, sizeof(nid_));
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = kTrayIconId;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = WM_APP_TRAY;
    nid_.hIcon = auto_disabled_ ? icon_suspended_ : (zoomed_state_ ? icon_zoomed_ : icon_idle_);

    std::wstring tip;
    if (auto_disabled_) {
        const std::wstring wproc = utf8_to_wide(auto_disabled_by_proc_);
        tip = is_zh()
                  ? std::format(L"SmoothZoom - 已因 [{}] 自动关闭（退出后恢复）", wproc)
                  : std::format(L"SmoothZoom - Auto-disabled by [{}] (resumes on exit)", wproc);
    } else {
        const std::wstring mode_str = zoom_mode_display_name(config_.zoom_mode);
        const std::wstring trig_str = trigger_display_name(config_.trigger);
        tip = is_zh()
                  ? std::format(L"SmoothZoom - {} ({}+滚轮)", mode_str, trig_str)
                  : std::format(L"SmoothZoom - {} ({}+Wheel)", mode_str, trig_str);
    }
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);

    SetLastError(0);
    tray_icon_added_ = (Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE);
    if (!tray_icon_added_) {
        const DWORD err = GetLastError();
        // Retry once with V3 struct size in case of shell quirk
        nid_.cbSize = NOTIFYICONDATAW_V3_SIZE;
        SetLastError(0);
        tray_icon_added_ = (Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE);
        if (!tray_icon_added_) {
            const DWORD err2 = GetLastError();
            SZ_LOG_WARN("TrayApp",
                        "Shell_NotifyIconW(NIM_ADD) failed (err={}, retry_v3_err={}, cbSize={}, icon_valid={}, tray_wnd={})",
                        err,
                        err2,
                        sizeof(NOTIFYICONDATAW),
                        nid_.hIcon != nullptr,
                        FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr);
            nid_.cbSize = sizeof(nid_);
        }
    }
    if (tray_icon_added_) {
        SZ_LOG_INFO("TrayApp", "System tray icon registered successfully");
    }
    return tray_icon_added_;
}

void TrayApp::remove_tray_icon() {
    if (tray_icon_added_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        tray_icon_added_ = false;
    }
}

void TrayApp::update_tray_visuals(bool zoomed, float zoom_level) {
    zoomed_state_ = zoomed;
    zoomed_level_ = zoom_level;
    if (!tray_icon_added_) {
        return;
    }

    nid_.hIcon = auto_disabled_ ? icon_suspended_ : (zoomed ? icon_zoomed_ : icon_idle_);

    std::wstring tip;
    if (auto_disabled_) {
        const std::wstring wproc = utf8_to_wide(auto_disabled_by_proc_);
        tip = is_zh()
                  ? std::format(L"SmoothZoom - 已因 [{}] 自动关闭（退出后恢复）", wproc)
                  : std::format(L"SmoothZoom - Auto-disabled by [{}] (resumes on exit)", wproc);
    } else if (zoomed) {
        tip = is_zh()
                  ? std::format(L"SmoothZoom - 全局 {:.2f}x (左键点击或 Ctrl+Alt+0 复位)", zoom_level)
                  : std::format(L"SmoothZoom - Global {:.2f}x (Click or Ctrl+Alt+0 to reset)", zoom_level);
    } else {
        const std::wstring mode_str = zoom_mode_display_name(config_.zoom_mode);
        const std::wstring trig_str = trigger_display_name(config_.trigger);
        tip = is_zh()
                  ? std::format(L"SmoothZoom - {} ({}+滚轮)", mode_str, trig_str)
                  : std::format(L"SmoothZoom - {} ({}+Wheel)", mode_str, trig_str);
    }
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);

    nid_.uFlags = NIF_ICON | NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void TrayApp::register_hotkeys() {
    unregister_hotkeys();
    if (!hwnd_) return;

    const bool r0 = RegisterHotKey(hwnd_, kHotkeyReset, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '0') != FALSE;
    const bool r1 = RegisterHotKey(hwnd_, kHotkeyZoomIn, MOD_CONTROL | MOD_ALT, VK_OEM_PLUS) != FALSE;
    const bool r2 = RegisterHotKey(hwnd_, kHotkeyZoomOut, MOD_CONTROL | MOD_ALT, VK_OEM_MINUS) != FALSE;
    hotkeys_registered_ = true;

    if (!r0 || !r1 || !r2) {
        SZ_LOG_WARN("TrayApp",
                    "Some hotkeys could not be registered (Ctrl+Alt+0={}, Ctrl+Alt+=={}, Ctrl+Alt+-={})",
                    r0, r1, r2);
    } else {
        SZ_LOG_INFO("TrayApp", "Global hotkeys registered (Ctrl+Alt+0 / = / -)");
    }
}

void TrayApp::unregister_hotkeys() {
    if (!hotkeys_registered_ || !hwnd_) {
        return;
    }
    UnregisterHotKey(hwnd_, kHotkeyReset);
    UnregisterHotKey(hwnd_, kHotkeyZoomIn);
    UnregisterHotKey(hwnd_, kHotkeyZoomOut);
    hotkeys_registered_ = false;
}

std::wstring TrayApp::utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int wlen = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0) return {};
    std::wstring out(static_cast<std::size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), wlen);
    return out;
}

std::string TrayApp::wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int len = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring TrayApp::trigger_display_name(const TriggerBinding& trigger) const {
    return utf8_to_wide(format_trigger_display(trigger, config_.language));
}

std::wstring TrayApp::zoom_mode_display_name(ZoomMode mode) const {
    switch (mode) {
        case ZoomMode::HybridAuto: return tr(L"Smart Hybrid", L"智能混合");
        case ZoomMode::LosslessPinch: return tr(L"Lossless Pinch", L"无损捏合");
        case ZoomMode::GlobalMagnifier: return tr(L"Global Zoom", L"全局放大");
    }
    return tr(L"Smart Hybrid", L"智能混合");
}

void TrayApp::show_context_menu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    const float z = engine_.current_zoom();
    const wchar_t* backend_tag = engine_.is_dxgi_gpu_active()
                                     ? tr(L"GPU Sharpen", L"GPU锐化")
                                     : tr(L"Native Mag", L"原生放大");
    std::wstring header;
    if (auto_disabled_) {
        const std::wstring wproc = utf8_to_wide(auto_disabled_by_proc_);
        header = is_zh()
                     ? std::format(L"SmoothZoom v1.6.0  [已因 {} 自动关闭]", wproc)
                     : std::format(L"SmoothZoom v1.6.0  [Auto-disabled: {}]", wproc);
    } else {
        header = std::format(L"SmoothZoom v1.6.0  [{} · {} · {:.2f}x]",
                             zoom_mode_display_name(config_.zoom_mode),
                             backend_tag,
                             z);
    }

    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, header.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    const bool want_dxgi = (config_.global_backend == GlobalZoomBackend::DxgiGpu);
    const bool dxgi_active = engine_.is_dxgi_gpu_active();
    const wchar_t* dxgi_toggle_label =
        (want_dxgi && !dxgi_active)
            ? tr(L"Enable DXGI + D3D11 GPU Sharpening (Unavailable, fell back to Native)",
                 L"启用 DXGI + D3D11 GPU 锐化后端（当前不可用，已回退原生放大）")
            : tr(L"Enable DXGI + D3D11 GPU Sharpening Backend",
                 L"启用 DXGI + D3D11 GPU 锐化后端");
    AppendMenuW(menu,
                MF_STRING | (want_dxgi ? MF_CHECKED : MF_UNCHECKED),
                IDM_TOGGLE_DXGI_GPU,
                dxgi_toggle_label);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // Zoom Engine Mode submenu
    HMENU zmode_menu = CreatePopupMenu();
    const bool touch_ok = engine_.is_touch_pinch_available();
    auto add_zmode = [&](UINT id, const wchar_t* label, ZoomMode mode, bool enabled = true) {
        UINT flags = MF_STRING | (config_.zoom_mode == mode ? MF_CHECKED : MF_UNCHECKED);
        if (!enabled) flags |= MF_GRAYED;
        AppendMenuW(zmode_menu, flags, id, label);
    };
    add_zmode(IDM_ZMODE_HYBRID,
              touch_ok
                  ? tr(L"Smart Hybrid (Recommended: Lossless Pinch in browsers + Smooth Global Zoom)",
                       L"智能混合（推荐：浏览器无损捏合 + 其余满帧全局平滑放大）")
                  : tr(L"Smart Hybrid (Touch backend unavailable, using Global Zoom)",
                       L"智能混合（无损触控后端不可用，当前自动使用全局平滑放大）"),
              ZoomMode::HybridAuto);
    add_zmode(IDM_ZMODE_PINCH,
              tr(L"Lossless Touch Pinch Only (100% Native Resolution, Browsers/PDF/Photos)",
                 L"仅无损触摸捏合（100% 不降分辨率，支持浏览器/PDF/照片）"),
              ZoomMode::LosslessPinch,
              touch_ok);
    add_zmode(IDM_ZMODE_MAGNIFIER,
              tr(L"Global Fullscreen Zoom Only (Smooth Full-Desktop Zoom)",
                 L"仅全局桌面放大（全桌面满帧平滑）"),
              ZoomMode::GlobalMagnifier);
    AppendMenuW(zmode_menu, MF_SEPARATOR, 0, nullptr);

    const wchar_t* dxgi_label =
        (want_dxgi && !dxgi_active)
            ? tr(L"Global Backend: DXGI + D3D11 GPU Sharpening (Unavailable, fell back)",
                 L"全局后端：DXGI + D3D11 GPU 锐化（当前环境不可用，已自动回退）")
            : tr(L"Global Backend: DXGI + D3D11 GPU Sharpening (Bicubic + CAS, Recommended)",
                 L"全局后端：DXGI + D3D11 GPU 锐化（抗振铃双三次 + CAS，推荐）");
    AppendMenuW(zmode_menu,
                MF_STRING | (want_dxgi ? MF_CHECKED : MF_UNCHECKED),
                IDM_GBACKEND_DXGI,
                dxgi_label);
    AppendMenuW(zmode_menu,
                MF_STRING | (!want_dxgi ? MF_CHECKED : MF_UNCHECKED),
                IDM_GBACKEND_MAG,
                tr(L"Global Backend: Windows Magnification API (Native Cursor Mapping)",
                   L"全局后端：Windows Magnification API（原生光标映射）"));

    HMENU cas_menu = CreatePopupMenu();
    const double s = config_.gpu_sharpen_strength;
    const bool cas_off = (s <= 0.05);
    const bool cas_soft = (!cas_off && s < 0.60);
    const bool cas_strong = (s >= 0.90);
    const bool cas_bal = (!cas_off && !cas_soft && !cas_strong);
    const UINT cas_enable_flag = want_dxgi ? 0 : MF_GRAYED;
    AppendMenuW(cas_menu, MF_STRING | (cas_off ? MF_CHECKED : MF_UNCHECKED) | cas_enable_flag,
                IDM_CAS_OFF, tr(L"Off (Anti-Ringing Bicubic Only, 0.00)", L"关闭锐化（纯抗振铃双三次，0.00）"));
    AppendMenuW(cas_menu, MF_STRING | (cas_soft ? MF_CHECKED : MF_UNCHECKED) | cas_enable_flag,
                IDM_CAS_SOFT, tr(L"Soft (0.45)", L"柔和锐化（0.45）"));
    AppendMenuW(cas_menu, MF_STRING | (cas_bal ? MF_CHECKED : MF_UNCHECKED) | cas_enable_flag,
                IDM_CAS_BALANCED, tr(L"Balanced (0.75, Recommended)", L"均衡锐利（0.75，推荐）"));
    AppendMenuW(cas_menu, MF_STRING | (cas_strong ? MF_CHECKED : MF_UNCHECKED) | cas_enable_flag,
                IDM_CAS_STRONG, tr(L"Strong (1.00)", L"强力锐利（1.00）"));
    AppendMenuW(zmode_menu, MF_POPUP | cas_enable_flag, reinterpret_cast<UINT_PTR>(cas_menu),
                tr(L"GPU Sharpening Strength (FidelityFX CAS)", L"GPU 锐化强度 (FidelityFX CAS)"));

    AppendMenuW(zmode_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(zmode_menu,
                MF_STRING | (config_.enable_app_zoom ? MF_CHECKED : MF_UNCHECKED) |
                    (config_.zoom_mode == ZoomMode::HybridAuto ? 0 : MF_GRAYED),
                IDM_TOGGLE_APP_ZOOM,
                tr(L"Enable In-App Stepped Vector Zoom (Ctrl+=/− & Ctrl+Wheel, crisp but stepped)",
                   L"启用应用内分档矢量缩放（Ctrl+=/− 与 Ctrl+滚轮，清晰但非平滑动画）"));
    AppendMenuW(zmode_menu,
                MF_STRING | (config_.auto_detect_electron_app_zoom ? MF_CHECKED : MF_UNCHECKED) |
                    ((config_.zoom_mode == ZoomMode::HybridAuto && config_.enable_app_zoom) ? 0 : MF_GRAYED),
                IDM_TOGGLE_AUTO_ELECTRON,
                tr(L"Auto-Detect Other Electron/Chromium Apps for Stepped Vector Zoom",
                   L"自动识别其余 Electron/Chromium 客户端走分档矢量缩放"));
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(zmode_menu), tr(L"Zoom Engine Mode", L"缩放引擎模式"));

    // One-click per-app learning submenu for the most recently zoomed app
    menu_target_proc_ = engine_.last_target_process();
    if (!menu_target_proc_.empty()) {
        const std::wstring wproc = utf8_to_wide(menu_target_proc_);
        auto list_has = [&](const std::vector<std::string>& v) {
            return std::find(v.begin(), v.end(), menu_target_proc_) != v.end();
        };

        HMENU learn_menu = CreatePopupMenu();
        AppendMenuW(learn_menu,
                    MF_STRING | (list_has(config_.pinch_apps) ? MF_CHECKED : MF_UNCHECKED),
                    IDM_LEARN_PINCH,
                    tr(L"Lossless Two-Finger Pinch (Browsers/PDF/Photos)",
                       L"无损双指捏合（浏览器/PDF/看图类，不降分辨率）"));
        AppendMenuW(learn_menu,
                    MF_STRING | (list_has(config_.app_zoom_apps) ? MF_CHECKED : MF_UNCHECKED),
                    IDM_LEARN_APP_KEY,
                    tr(L"In-App Vector Zoom Ctrl+=/− (Electron/IDE/Terminal)",
                       L"应用内矢量缩放 Ctrl+=/−（Electron/IDE/终端类，不降分辨率）"));
        AppendMenuW(learn_menu,
                    MF_STRING | (list_has(config_.ctrl_wheel_apps) ? MF_CHECKED : MF_UNCHECKED),
                    IDM_LEARN_CTRL_WHEEL,
                    tr(L"In-App Ctrl+Wheel Zoom (JetBrains/VS/Editors)",
                       L"应用内 Ctrl+滚轮 缩放（JetBrains/VS/微信/编辑器类，不降分辨率）"));
        AppendMenuW(learn_menu,
                    MF_STRING | (list_has(config_.mag_only_apps) ? MF_CHECKED : MF_UNCHECKED),
                    IDM_LEARN_MAG_ONLY,
                    tr(L"Force Global Smooth Zoom",
                       L"强制全局平滑放大（Magnification API / GPU）"));

        const std::wstring learn_title = is_zh()
            ? std::format(L"最近软件 [{}] 缩放方式", wproc)
            : std::format(L"Recent App [{}] Zoom Mode", wproc);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(learn_menu), learn_title.c_str());
    }

    // Trigger key submenu (presets + mouse side buttons + custom recorder)
    HMENU mod_menu = CreatePopupMenu();
    auto add_trig = [&](UINT id, const wchar_t* label, const TriggerBinding& target) {
        UINT flags = MF_STRING | (config_.trigger == target ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(mod_menu, flags, id, label);
    };
    add_trig(IDM_MOD_CTRL_ALT, tr(L"Ctrl + Alt + Wheel (Default)", L"Ctrl + Alt + 滚轮（默认）"), TriggerBinding::preset_ctrl_alt());
    add_trig(IDM_MOD_XBUTTON1, tr(L"Mouse Side 1 (Back) + Wheel", L"鼠标侧键1 (后退) + 滚轮"), TriggerBinding::preset_xbutton1());
    add_trig(IDM_MOD_XBUTTON2, tr(L"Mouse Side 2 (Forward) + Wheel", L"鼠标侧键2 (前进) + 滚轮"), TriggerBinding::preset_xbutton2());
    add_trig(IDM_MOD_ALT, tr(L"Alt + Wheel", L"Alt + 滚轮"), TriggerBinding::preset_alt());
    add_trig(IDM_MOD_WIN, tr(L"Win + Wheel", L"Win + 滚轮"), TriggerBinding::preset_win());
    add_trig(IDM_MOD_CTRL_WIN, tr(L"Ctrl + Win + Wheel", L"Ctrl + Win + 滚轮"), TriggerBinding::preset_ctrl_win());
    add_trig(IDM_MOD_CTRL_SHIFT, tr(L"Ctrl + Shift + Wheel", L"Ctrl + Shift + 滚轮"), TriggerBinding::preset_ctrl_shift());
    AppendMenuW(mod_menu, MF_SEPARATOR, 0, nullptr);

    const bool is_preset =
        config_.trigger == TriggerBinding::preset_ctrl_alt() ||
        config_.trigger == TriggerBinding::preset_xbutton1() ||
        config_.trigger == TriggerBinding::preset_xbutton2() ||
        config_.trigger == TriggerBinding::preset_alt() ||
        config_.trigger == TriggerBinding::preset_win() ||
        config_.trigger == TriggerBinding::preset_ctrl_win() ||
        config_.trigger == TriggerBinding::preset_ctrl_shift();
    std::wstring custom_label;
    if (is_preset) {
        custom_label = tr(L"Record Custom Trigger Key (Keyboard / Mouse Side)...",
                          L"自定义录制触发键（键盘/鼠标侧键）…");
    } else {
        const std::wstring cur_t = trigger_display_name(config_.trigger);
        custom_label = is_zh()
                           ? std::format(L"自定义录制触发键… [当前: {}]", cur_t)
                           : std::format(L"Record Custom Trigger... [Current: {}]", cur_t);
    }
    AppendMenuW(mod_menu, MF_STRING | (!is_preset ? MF_CHECKED : MF_UNCHECKED), IDM_MOD_CUSTOM, custom_label.c_str());
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(mod_menu), tr(L"Trigger Key", L"触发修饰键"));

    // Follow mode submenu
    HMENU follow_menu = CreatePopupMenu();
    auto add_follow = [&](UINT id, const wchar_t* label, FollowMode mode) {
        UINT flags = MF_STRING | (config_.follow_mode == mode ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(follow_menu, flags, id, label);
    };
    add_follow(IDM_FOLLOW_PROPORTIONAL,
               tr(L"Proportional Follow (Cursor-Anchored, Recommended)", L"连续比例跟随（鼠标锚点，推荐）"),
               FollowMode::Proportional);
    add_follow(IDM_FOLLOW_CENTERED,
               tr(L"Centered on Cursor", L"鼠标居中跟随"),
               FollowMode::Centered);
    add_follow(IDM_FOLLOW_EDGE_PUSH,
               tr(L"Edge Push Follow", L"触边推动跟随"),
               FollowMode::EdgePush);
    add_follow(IDM_FOLLOW_FIXED,
               tr(L"Disable Follow (Fixed Viewport, Anchor on Wheel Only)", L"关闭跟随（固定视野，仅缩放时以鼠标为锚点）"),
               FollowMode::Fixed);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(follow_menu), tr(L"Viewport Follow Mode", L"视野跟随模式"));

    // Smoothness submenu
    HMENU smooth_menu = CreatePopupMenu();
    const bool is_snappy = (config_.zoom_smooth_ms <= 45.0);
    const bool is_cinematic = (config_.zoom_smooth_ms >= 110.0);
    const bool is_balanced = (!is_snappy && !is_cinematic);
    AppendMenuW(smooth_menu, MF_STRING | (is_snappy ? MF_CHECKED : MF_UNCHECKED),
                IDM_SMOOTH_SNAPPY, tr(L"Snappy (35ms / 20ms)", L"极速跟手 (35ms / 20ms)"));
    AppendMenuW(smooth_menu, MF_STRING | (is_balanced ? MF_CHECKED : MF_UNCHECKED),
                IDM_SMOOTH_BALANCED, tr(L"Balanced Smooth (75ms / 45ms, Recommended)", L"均衡丝滑 (75ms / 45ms，推荐)"));
    AppendMenuW(smooth_menu, MF_STRING | (is_cinematic ? MF_CHECKED : MF_UNCHECKED),
                IDM_SMOOTH_CINEMATIC, tr(L"Cinematic Soft (130ms / 85ms)", L"影院柔和 (130ms / 85ms)"));
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(smooth_menu), tr(L"Smoothing Preset", L"平滑阻尼预设"));

    // Debounce preset submenu
    HMENU debounce_menu = CreatePopupMenu();
    const bool deb_off = (config_.wheel_debounce_ms <= 0.5 && config_.cursor_deadzone_px <= 0.5);
    const bool deb_strong = (config_.wheel_debounce_ms >= 30.0 || config_.cursor_deadzone_px >= 5.0);
    const bool deb_balanced = (!deb_off && !deb_strong);
    AppendMenuW(debounce_menu, MF_STRING | (deb_off ? MF_CHECKED : MF_UNCHECKED),
                IDM_DEBOUNCE_OFF, tr(L"Off (0ms / 0px)", L"关闭防抖 (0ms / 0px)"));
    AppendMenuW(debounce_menu, MF_STRING | (deb_balanced ? MF_CHECKED : MF_UNCHECKED),
                IDM_DEBOUNCE_BALANCED, tr(L"Balanced (18ms Wheel / 3px Deadzone, Recommended)", L"均衡防抖 (18ms 滚轮 / 3px 死区，推荐)"));
    AppendMenuW(debounce_menu, MF_STRING | (deb_strong ? MF_CHECKED : MF_UNCHECKED),
                IDM_DEBOUNCE_STRONG, tr(L"Strong (35ms Wheel / 6px Deadzone)", L"强力防抖 (35ms 滚轮 / 6px 死区，防老滚轮回跳)"));
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(debounce_menu), tr(L"Anti-Jitter Debounce", L"防抖强度"));

    // Game / App Auto-Disable submenu (suspends hooks & zoom while listed apps run in foreground OR background)
    HMENU autodisable_menu = CreatePopupMenu();
    std::wstring ad_status;
    if (auto_disabled_) {
        const std::wstring wproc = utf8_to_wide(auto_disabled_by_proc_);
        ad_status = is_zh()
                        ? std::format(L"当前状态：已自动关闭（检测到 {}，退出后恢复）", wproc)
                        : std::format(L"Status: Auto-disabled ({} running, resumes on exit)", wproc);
    } else if (config_.enable_auto_disable) {
        ad_status = is_zh()
                        ? std::format(L"当前状态：监控中（已配置 {} 个游戏/软件，含后台运行）", config_.auto_disable_apps.size())
                        : std::format(L"Status: Monitoring ({} apps, foreground & background)", config_.auto_disable_apps.size());
    } else {
        ad_status = tr(L"Status: Disabled", L"当前状态：未启用");
    }
    AppendMenuW(autodisable_menu, MF_STRING | MF_GRAYED, 0, ad_status.c_str());
    AppendMenuW(autodisable_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(autodisable_menu,
                MF_STRING | (config_.enable_auto_disable ? MF_CHECKED : MF_UNCHECKED),
                IDM_AUTODISABLE_TOGGLE,
                tr(L"Auto-Disable While Listed Games/Apps Run (Incl. Background)",
                   L"启用游戏/软件运行时自动关闭（含后台运行）"));
    AppendMenuW(autodisable_menu,
                MF_STRING,
                IDM_AUTODISABLE_MANAGE,
                tr(L"Manage Auto-Disable List (Apex, Custom Games/Apps)...",
                   L"管理自动关闭名单（自定义添加/删除 Apex 等）…"));
    if (!menu_target_proc_.empty()) {
        const bool already_blocked =
            std::find(config_.auto_disable_apps.begin(), config_.auto_disable_apps.end(), menu_target_proc_) !=
            config_.auto_disable_apps.end();
        const std::wstring wproc = utf8_to_wide(menu_target_proc_);
        const std::wstring recent_ad_lbl = is_zh()
            ? std::format(L"将最近软件 [{}] 加入自动关闭名单", wproc)
            : std::format(L"Auto-Disable When [{}] Runs", wproc);
        AppendMenuW(autodisable_menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(autodisable_menu,
                    MF_STRING | (already_blocked ? MF_CHECKED : MF_UNCHECKED),
                    IDM_AUTODISABLE_TOGGLE_RECENT,
                    recent_ad_lbl.c_str());
    }
    const wchar_t* ad_title = auto_disabled_
        ? tr(L"Auto-Disable for Games/Apps [Active]", L"游戏/软件自动关闭 [已触发]")
        : tr(L"Auto-Disable for Games/Apps", L"游戏/软件自动关闭");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(autodisable_menu), ad_title);

    // Language submenu (always displays "Language" so user can switch back from any locale)
    HMENU lang_menu = CreatePopupMenu();
    AppendMenuW(lang_menu,
                MF_STRING | (config_.language == UiLanguage::English ? MF_CHECKED : MF_UNCHECKED),
                IDM_LANG_EN,
                L"English");
    AppendMenuW(lang_menu,
                MF_STRING | (config_.language == UiLanguage::Chinese ? MF_CHECKED : MF_UNCHECKED),
                IDM_LANG_ZH,
                L"简体中文");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(lang_menu),
                tr(L"Language", L"语言 (Language)"));

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu,
                MF_STRING | (is_autostart_enabled() ? MF_CHECKED : MF_UNCHECKED),
                IDM_TOGGLE_AUTOSTART,
                tr(L"Launch at Startup", L"开机自动启动"));
    AppendMenuW(menu, MF_STRING, IDM_OPEN_CONFIG, tr(L"Edit Config File (config.ini)", L"编辑配置文件 (config.ini)"));
    AppendMenuW(menu, MF_STRING, IDM_RELOAD_CONFIG, tr(L"Reload Config", L"重新加载配置"));
    AppendMenuW(menu, MF_STRING, IDM_OPEN_LOGS, tr(L"Open Logs Folder", L"打开日志目录"));

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, tr(L"Exit (Restore 1.0x)", L"退出 (还原 1.0x)"));

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    const UINT cmd = TrackPopupMenu(menu,
                                    TPM_RIGHTBUTTON | TPM_NONOTIFY | TPM_RETURNCMD,
                                    pt.x,
                                    pt.y,
                                    0,
                                    hwnd_,
                                    nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd != 0) {
        handle_menu_command(cmd);
    }
}

void TrayApp::handle_menu_command(UINT cmd_id) {
    switch (cmd_id) {
        case IDM_ZMODE_HYBRID:
            config_.zoom_mode = ZoomMode::HybridAuto;
            apply_and_save_config("zoom_mode=auto");
            break;
        case IDM_ZMODE_PINCH:
            config_.zoom_mode = ZoomMode::LosslessPinch;
            apply_and_save_config("zoom_mode=pinch");
            break;
        case IDM_ZMODE_MAGNIFIER:
            config_.zoom_mode = ZoomMode::GlobalMagnifier;
            apply_and_save_config("zoom_mode=magnifier");
            break;
        case IDM_TOGGLE_APP_ZOOM:
            config_.enable_app_zoom = !config_.enable_app_zoom;
            apply_and_save_config("enable_app_zoom_toggle");
            break;
        case IDM_TOGGLE_AUTO_ELECTRON:
            config_.auto_detect_electron_app_zoom = !config_.auto_detect_electron_app_zoom;
            apply_and_save_config("auto_detect_electron_toggle");
            break;
        case IDM_TOGGLE_DXGI_GPU:
            config_.global_backend = (config_.global_backend == GlobalZoomBackend::DxgiGpu)
                                         ? GlobalZoomBackend::Magnification
                                         : GlobalZoomBackend::DxgiGpu;
            apply_and_save_config(config_.global_backend == GlobalZoomBackend::DxgiGpu
                                      ? "global_backend=dxgi_gpu"
                                      : "global_backend=magnification");
            break;
        case IDM_GBACKEND_DXGI:
            config_.global_backend = GlobalZoomBackend::DxgiGpu;
            apply_and_save_config("global_backend=dxgi_gpu");
            break;
        case IDM_GBACKEND_MAG:
            config_.global_backend = GlobalZoomBackend::Magnification;
            apply_and_save_config("global_backend=magnification");
            break;
        case IDM_CAS_OFF:
            config_.gpu_sharpen_strength = 0.0;
            apply_and_save_config("gpu_sharpen=0.00");
            break;
        case IDM_CAS_SOFT:
            config_.gpu_sharpen_strength = 0.45;
            apply_and_save_config("gpu_sharpen=0.45");
            break;
        case IDM_CAS_BALANCED:
            config_.gpu_sharpen_strength = 0.75;
            apply_and_save_config("gpu_sharpen=0.75");
            break;
        case IDM_CAS_STRONG:
            config_.gpu_sharpen_strength = 1.0;
            apply_and_save_config("gpu_sharpen=1.00");
            break;
        case IDM_LEARN_PINCH:
            if (!menu_target_proc_.empty()) {
                config_.assign_app_override(menu_target_proc_, AppConfig::AppRouteOverride::Pinch);
                apply_and_save_config(("learn_pinch:" + menu_target_proc_).c_str());
            }
            break;
        case IDM_LEARN_APP_KEY:
            if (!menu_target_proc_.empty()) {
                config_.assign_app_override(menu_target_proc_, AppConfig::AppRouteOverride::AppKeyZoom);
                apply_and_save_config(("learn_app_zoom:" + menu_target_proc_).c_str());
            }
            break;
        case IDM_LEARN_CTRL_WHEEL:
            if (!menu_target_proc_.empty()) {
                config_.assign_app_override(menu_target_proc_, AppConfig::AppRouteOverride::CtrlWheelZoom);
                apply_and_save_config(("learn_ctrl_wheel:" + menu_target_proc_).c_str());
            }
            break;
        case IDM_LEARN_MAG_ONLY:
            if (!menu_target_proc_.empty()) {
                config_.assign_app_override(menu_target_proc_, AppConfig::AppRouteOverride::GlobalMagnifierOnly);
                apply_and_save_config(("learn_mag_only:" + menu_target_proc_).c_str());
            }
            break;
        case IDM_MOD_CTRL_ALT:
            config_.trigger = TriggerBinding::preset_ctrl_alt();
            apply_and_save_config("trigger=ctrl_alt");
            break;
        case IDM_MOD_WIN:
            config_.trigger = TriggerBinding::preset_win();
            apply_and_save_config("trigger=win");
            break;
        case IDM_MOD_ALT:
            config_.trigger = TriggerBinding::preset_alt();
            apply_and_save_config("trigger=alt");
            break;
        case IDM_MOD_CTRL_WIN:
            config_.trigger = TriggerBinding::preset_ctrl_win();
            apply_and_save_config("trigger=ctrl_win");
            break;
        case IDM_MOD_CTRL_SHIFT:
            config_.trigger = TriggerBinding::preset_ctrl_shift();
            apply_and_save_config("trigger=ctrl_shift");
            break;
        case IDM_MOD_XBUTTON1:
            config_.trigger = TriggerBinding::preset_xbutton1();
            apply_and_save_config("trigger=xbutton1");
            break;
        case IDM_MOD_XBUTTON2:
            config_.trigger = TriggerBinding::preset_xbutton2();
            apply_and_save_config("trigger=xbutton2");
            break;
        case IDM_MOD_CUSTOM:
            show_custom_trigger_dialog();
            break;
        case IDM_FOLLOW_PROPORTIONAL:
            config_.follow_mode = FollowMode::Proportional;
            apply_and_save_config("follow_mode=proportional");
            break;
        case IDM_FOLLOW_CENTERED:
            config_.follow_mode = FollowMode::Centered;
            apply_and_save_config("follow_mode=centered");
            break;
        case IDM_FOLLOW_EDGE_PUSH:
            config_.follow_mode = FollowMode::EdgePush;
            apply_and_save_config("follow_mode=edge_push");
            break;
        case IDM_FOLLOW_FIXED:
            config_.follow_mode = FollowMode::Fixed;
            apply_and_save_config("follow_mode=fixed");
            break;
        case IDM_SMOOTH_SNAPPY:
            config_.zoom_smooth_ms = 35.0;
            config_.pan_smooth_ms = 20.0;
            apply_and_save_config("smoothness=snappy");
            break;
        case IDM_SMOOTH_BALANCED:
            config_.zoom_smooth_ms = 75.0;
            config_.pan_smooth_ms = 45.0;
            apply_and_save_config("smoothness=balanced");
            break;
        case IDM_SMOOTH_CINEMATIC:
            config_.zoom_smooth_ms = 130.0;
            config_.pan_smooth_ms = 85.0;
            apply_and_save_config("smoothness=cinematic");
            break;
        case IDM_DEBOUNCE_OFF:
            config_.wheel_debounce_ms = 0.0;
            config_.wheel_reverse_debounce_ms = 0.0;
            config_.cursor_deadzone_px = 0.0;
            apply_and_save_config("debounce=off");
            break;
        case IDM_DEBOUNCE_BALANCED:
            config_.wheel_debounce_ms = 18.0;
            config_.wheel_reverse_debounce_ms = 65.0;
            config_.cursor_deadzone_px = 3.0;
            apply_and_save_config("debounce=balanced");
            break;
        case IDM_DEBOUNCE_STRONG:
            config_.wheel_debounce_ms = 35.0;
            config_.wheel_reverse_debounce_ms = 110.0;
            config_.cursor_deadzone_px = 6.0;
            apply_and_save_config("debounce=strong");
            break;
        case IDM_AUTODISABLE_TOGGLE:
            config_.enable_auto_disable = !config_.enable_auto_disable;
            apply_and_save_config("enable_auto_disable_toggle");
            break;
        case IDM_AUTODISABLE_MANAGE:
            show_auto_disable_manager_dialog();
            break;
        case IDM_AUTODISABLE_TOGGLE_RECENT:
            if (!menu_target_proc_.empty()) {
                auto& list = config_.auto_disable_apps;
                auto it = std::find(list.begin(), list.end(), menu_target_proc_);
                if (it != list.end()) {
                    list.erase(it);
                } else {
                    list.push_back(menu_target_proc_);
                }
                apply_and_save_config(("auto_disable_recent:" + menu_target_proc_).c_str());
            }
            break;
        case IDM_LANG_EN:
            config_.language = UiLanguage::English;
            apply_and_save_config("language=en");
            break;
        case IDM_LANG_ZH:
            config_.language = UiLanguage::Chinese;
            apply_and_save_config("language=zh");
            break;
        case IDM_TOGGLE_AUTOSTART: {
            const bool target = !is_autostart_enabled();
            if (set_autostart_enabled(target)) {
                SZ_LOG_INFO("TrayApp", "Autostart {}", target ? "ENABLED" : "DISABLED");
            }
            break;
        }
        case IDM_OPEN_CONFIG: {
            if (!std::filesystem::exists(config_path_)) {
                ConfigStore::save(config_path_, config_);
            }
            ShellExecuteW(hwnd_, L"open", config_path_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case IDM_RELOAD_CONFIG:
            reload_config_from_disk();
            break;
        case IDM_OPEN_LOGS: {
            const auto log_dir = Logger::instance().log_directory();
            ShellExecuteW(hwnd_, L"open", log_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case IDM_EXIT:
            SZ_LOG_INFO("TrayApp", "Exit requested from tray menu");
            PostQuitMessage(0);
            break;
        default:
            break;
    }
}

void TrayApp::show_custom_trigger_dialog() {
    struct RecorderState {
        TriggerBinding captured;
        bool confirmed = false;
        bool done = false;
        HWND preview_lbl = nullptr;
    };

    RecorderState state;
    state.captured = config_.trigger;

    constexpr wchar_t kDlgClass[] = L"SmoothZoomTriggerRecorderClass";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = [](HWND wnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        auto* st = reinterpret_cast<RecorderState*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        switch (msg) {
            case WM_COMMAND:
                if (st) {
                    if (LOWORD(wp) == IDOK) {
                        st->confirmed = true;
                        st->done = true;
                    } else if (LOWORD(wp) == IDCANCEL) {
                        st->confirmed = false;
                        st->done = true;
                    }
                }
                return 0;
            case WM_CLOSE:
                if (st) {
                    st->confirmed = false;
                    st->done = true;
                }
                return 0;
            default:
                return DefWindowProcW(wnd, msg, wp, lp);
        }
    };
    wc.hInstance = hinstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kDlgClass;
    RegisterClassExW(&wc);

    // Pause hook while recording so side buttons and keys reach this dialog cleanly
    input_hook_.set_paused(true);

    POINT cur{0, 0};
    GetCursorPos(&cur);
    RECT work{0, 0, 1920, 1080};
    if (HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST)) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            work = mi.rcWork;
        }
    }

    HDC screen_dc = GetDC(nullptr);
    const int dpi = screen_dc ? GetDeviceCaps(screen_dc, LOGPIXELSX) : 96;
    if (screen_dc) ReleaseDC(nullptr, screen_dc);
    auto sc = [&](int px) -> int { return MulDiv(px, dpi, 96); };

    const int dlg_w = sc(420);
    const int dlg_h = sc(215);
    const int dlg_x = work.left + (work.right - work.left - dlg_w) / 2;
    const int dlg_y = work.top + (work.bottom - work.top - dlg_h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_DLGMODALFRAME,
        kDlgClass,
        tr(L"Record Custom Zoom Trigger - SmoothZoom", L"自定义缩放触发键 - SmoothZoom"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        dlg_x, dlg_y, dlg_w, dlg_h,
        hwnd_,
        nullptr,
        hinstance_,
        &state);

    if (!dlg) {
        input_hook_.set_paused(auto_disabled_);
        return;
    }

    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    HFONT ui_font = nullptr;
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        ui_font = CreateFontIndirectW(&ncm.lfMessageFont);
    }

    HWND hint_lbl = CreateWindowExW(
        0, L"STATIC",
        tr(L"Press the desired trigger key (single key, combo, or mouse side button):\r\n"
           L"Examples: Mouse Side 1/2, Alt, Win, Ctrl+Space, CapsLock, F8\r\n"
           L"Click Save to confirm, or press Esc to cancel.",
           L"请直接按下想要绑定的触发键（支持单键、组合键或鼠标侧键）：\r\n"
           L"例如：鼠标侧键1/2、Alt、Win、Ctrl+Space、CapsLock、F8 等\r\n"
           L"确认后点击「确定保存」，按 Esc 取消。"),
        WS_CHILD | WS_VISIBLE,
        sc(16), sc(14), sc(375), sc(62),
        dlg, nullptr, hinstance_, nullptr);

    const std::wstring init_trig = trigger_display_name(state.captured);
    const std::wstring init_preview = is_zh()
        ? std::format(L"当前捕获：{} + 滚轮", init_trig)
        : std::format(L"Captured: {} + Wheel", init_trig);
    state.preview_lbl = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"STATIC",
        init_preview.c_str(),
        WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
        sc(16), sc(84), sc(375), sc(34),
        dlg, nullptr, hinstance_, nullptr);

    HWND ok_btn = CreateWindowExW(
        0, L"BUTTON", tr(L"Save", L"确定保存"),
        WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
        sc(195), sc(132), sc(92), sc(30),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), hinstance_, nullptr);

    HWND cancel_btn = CreateWindowExW(
        0, L"BUTTON", tr(L"Cancel", L"取消"),
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        sc(299), sc(132), sc(92), sc(30),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), hinstance_, nullptr);

    if (ui_font) {
        SendMessageW(hint_lbl, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font), TRUE);
        SendMessageW(state.preview_lbl, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font), TRUE);
        SendMessageW(ok_btn, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font), TRUE);
        SendMessageW(cancel_btn, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font), TRUE);
    }

    SetForegroundWindow(dlg);
    SetFocus(dlg);

    auto update_preview = [&](const TriggerBinding& b) {
        if (!b.is_valid()) return;
        state.captured = b;
        const std::wstring b_name = trigger_display_name(b);
        const std::wstring txt = is_zh()
            ? std::format(L"当前捕获：{} + 滚轮", b_name)
            : std::format(L"Captured: {} + Wheel", b_name);
        SetWindowTextW(state.preview_lbl, txt.c_str());
    };

    auto is_mod_vk = [](int vk) noexcept {
        return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
               vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
               vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
               vk == VK_LWIN || vk == VK_RWIN;
    };

    MSG msg{};
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        const bool for_dlg = (msg.hwnd == dlg || IsChild(dlg, msg.hwnd));
        if (for_dlg && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN)) {
            const int vk = static_cast<int>(msg.wParam);
            if (vk == VK_ESCAPE) {
                state.confirmed = false;
                state.done = true;
                continue;
            }
            if (vk == VK_RETURN) {
                state.confirmed = true;
                state.done = true;
                continue;
            }
            if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU) {
                InputHook::send_modifier_mask_key();
            }

            TriggerBinding cand{false, false, false, false, 0};
            cand.ctrl = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
                        vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL;
            cand.alt = ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) ||
                       vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU;
            cand.shift = ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) ||
                         vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
            cand.win = ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
                       ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0) ||
                       vk == VK_LWIN || vk == VK_RWIN;
            if (!is_mod_vk(vk) && vk >= 0x08 && vk <= 0xFE) {
                cand.extra_vk = vk;
            }
            update_preview(cand);
            continue;
        }

        if (for_dlg && msg.message == WM_XBUTTONDOWN) {
            const WORD xbtn = HIWORD(msg.wParam);
            TriggerBinding cand{false, false, false, false, 0};
            cand.ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            cand.alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            cand.shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            cand.win = ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
                       ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);
            cand.extra_vk = (xbtn == XBUTTON1) ? kVkXButton1 : kVkXButton2;
            update_preview(cand);
            continue;
        }

        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyWindow(dlg);
    if (ui_font) {
        DeleteObject(ui_font);
    }
    UnregisterClassW(kDlgClass, hinstance_);
    input_hook_.set_paused(auto_disabled_);

    if (state.confirmed && state.captured.is_valid()) {
        config_.trigger = state.captured;
        const std::string tag = "trigger=" + format_trigger_config(config_.trigger);
        apply_and_save_config(tag.c_str());
    }
}

void TrayApp::show_auto_disable_manager_dialog() {
    enum ControlId : int {
        IDC_LIST_APPS = 2001,
        IDC_BTN_REMOVE = 2002,
        IDC_BTN_RESTORE_DEFAULTS = 2003,
        IDC_COMBO_RUNNING = 2004,
        IDC_BTN_ADD_RUNNING = 2005,
        IDC_BTN_REFRESH_RUNNING = 2006,
        IDC_EDIT_MANUAL = 2007,
        IDC_BTN_ADD_MANUAL = 2008,
        IDC_BTN_BROWSE = 2009,
    };

    struct ManagerState {
        std::vector<std::string> apps;
        std::vector<std::string> running_apps;
        bool zh = false;
        bool confirmed = false;
        bool done = false;
        HWND hwnd = nullptr;
        HWND list_box = nullptr;
        HWND running_combo = nullptr;
        HWND manual_edit = nullptr;

        void sync_listbox() {
            if (!list_box) return;
            SendMessageW(list_box, LB_RESETCONTENT, 0, 0);
            for (const auto& app : apps) {
                const std::wstring w = TrayApp::utf8_to_wide(app);
                SendMessageW(list_box, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
            }
        }

        void sync_running_combo() {
            if (!running_combo) return;
            running_apps = ProcessWatcher::enumerate_visible_window_processes();
            SendMessageW(running_combo, CB_RESETCONTENT, 0, 0);
            for (const auto& proc : running_apps) {
                const std::wstring w = TrayApp::utf8_to_wide(proc);
                SendMessageW(running_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
            }
            if (!running_apps.empty()) {
                SendMessageW(running_combo, CB_SETCURSEL, 0, 0);
            }
        }

        void add_entry(std::string_view raw) {
            const std::string norm = AppConfig::normalize_process_entry(raw);
            if (norm.empty() || norm == "smoothzoom.exe") {
                return;
            }
            if (std::find(apps.begin(), apps.end(), norm) == apps.end()) {
                apps.push_back(norm);
                sync_listbox();
                const int idx = static_cast<int>(apps.size()) - 1;
                SendMessageW(list_box, LB_SETCURSEL, static_cast<WPARAM>(idx), 0);
            }
        }
    };

    ManagerState state;
    state.apps = config_.auto_disable_apps;
    state.zh = is_zh();

    constexpr wchar_t kDlgClass[] = L"SmoothZoomAutoDisableManagerClass";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = [](HWND wnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        auto* st = reinterpret_cast<ManagerState*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        switch (msg) {
            case WM_COMMAND:
                if (st) {
                    const int id = LOWORD(wp);
                    switch (id) {
                        case IDOK:
                            st->confirmed = true;
                            st->done = true;
                            return 0;
                        case IDCANCEL:
                            st->confirmed = false;
                            st->done = true;
                            return 0;
                        case IDC_BTN_REMOVE: {
                            const LRESULT sel = SendMessageW(st->list_box, LB_GETCURSEL, 0, 0);
                            if (sel != LB_ERR && static_cast<std::size_t>(sel) < st->apps.size()) {
                                st->apps.erase(st->apps.begin() + sel);
                                st->sync_listbox();
                                if (!st->apps.empty()) {
                                    const std::size_t next_sel = std::min<std::size_t>(sel, st->apps.size() - 1);
                                    SendMessageW(st->list_box, LB_SETCURSEL, static_cast<WPARAM>(next_sel), 0);
                                }
                            }
                            return 0;
                        }
                        case IDC_BTN_RESTORE_DEFAULTS:
                            st->apps = AppConfig::default_auto_disable_apps();
                            st->sync_listbox();
                            return 0;
                        case IDC_BTN_REFRESH_RUNNING:
                            st->sync_running_combo();
                            return 0;
                        case IDC_BTN_ADD_RUNNING: {
                            const LRESULT sel = SendMessageW(st->running_combo, CB_GETCURSEL, 0, 0);
                            if (sel != CB_ERR && static_cast<std::size_t>(sel) < st->running_apps.size()) {
                                st->add_entry(st->running_apps[static_cast<std::size_t>(sel)]);
                            }
                            return 0;
                        }
                        case IDC_BTN_ADD_MANUAL: {
                            wchar_t buf[260]{};
                            GetWindowTextW(st->manual_edit, buf, static_cast<int>(std::size(buf)));
                            const std::string utf8 = TrayApp::wide_to_utf8(buf);
                            if (!utf8.empty()) {
                                st->add_entry(utf8);
                                SetWindowTextW(st->manual_edit, L"");
                            }
                            return 0;
                        }
                        case IDC_BTN_BROWSE: {
                            wchar_t file_buf[MAX_PATH * 4]{};
                            OPENFILENAMEW ofn{};
                            ofn.lStructSize = sizeof(ofn);
                            ofn.hwndOwner = wnd;
                            ofn.lpstrFilter = st->zh
                                ? L"可执行程序 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0"
                                : L"Executable (*.exe)\0*.exe\0All Files (*.*)\0*.*\0";
                            ofn.lpstrFile = file_buf;
                            ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
                            ofn.lpstrTitle = st->zh
                                ? L"选择要自动关闭 SmoothZoom 的游戏或软件 (.exe)"
                                : L"Select Game or App Executable (.exe) for Auto-Disable";
                            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
                            if (GetOpenFileNameW(&ofn)) {
                                st->add_entry(TrayApp::wide_to_utf8(file_buf));
                            }
                            return 0;
                        }
                        default:
                            break;
                    }
                }
                return 0;
            case WM_CLOSE:
                if (st) {
                    st->confirmed = false;
                    st->done = true;
                }
                return 0;
            default:
                return DefWindowProcW(wnd, msg, wp, lp);
        }
    };
    wc.hInstance = hinstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kDlgClass;
    RegisterClassExW(&wc);

    POINT cur{0, 0};
    GetCursorPos(&cur);
    RECT work{0, 0, 1920, 1080};
    if (HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST)) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            work = mi.rcWork;
        }
    }

    HDC screen_dc = GetDC(nullptr);
    const int dpi = screen_dc ? GetDeviceCaps(screen_dc, LOGPIXELSX) : 96;
    if (screen_dc) ReleaseDC(nullptr, screen_dc);
    auto sc = [&](int px) -> int { return MulDiv(px, dpi, 96); };

    const int dlg_w = sc(510);
    const int dlg_h = sc(455);
    const int dlg_x = work.left + (work.right - work.left - dlg_w) / 2;
    const int dlg_y = work.top + (work.bottom - work.top - dlg_h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_DLGMODALFRAME,
        kDlgClass,
        tr(L"Auto-Disable List for Games/Apps - SmoothZoom", L"游戏/软件运行时自动关闭名单 - SmoothZoom"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        dlg_x, dlg_y, dlg_w, dlg_h,
        hwnd_,
        nullptr,
        hinstance_,
        &state);
    if (!dlg) {
        return;
    }
    state.hwnd = dlg;

    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    HFONT ui_font = nullptr;
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        ui_font = CreateFontIndirectW(&ncm.lfMessageFont);
    }

    auto set_font = [&](HWND ctrl) {
        if (ui_font && ctrl) {
            SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font), TRUE);
        }
    };

    HWND hint = CreateWindowExW(
        0, L"STATIC",
        tr(L"While any listed process is running (foreground OR background), SmoothZoom automatically\r\n"
           L"suspends mouse hooks and zoom, then restores on exit (e.g. Apex: r5apex.exe / r5apex_dx12.exe):",
           L"当以下任意进程正在运行（无论前台还是后台）时，SmoothZoom 会自动卸载鼠标钩子并关闭缩放，\r\n"
           L"待游戏或软件完全退出后自动恢复（如 Apex Legends 为 r5apex.exe / r5apex_dx12.exe）："),
        WS_CHILD | WS_VISIBLE,
        sc(16), sc(12), sc(465), sc(36),
        dlg, nullptr, hinstance_, nullptr);
    set_font(hint);

    state.list_box = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"LISTBOX", nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        sc(16), sc(54), sc(340), sc(182),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_LIST_APPS)), hinstance_, nullptr);
    set_font(state.list_box);

    HWND btn_remove = CreateWindowExW(
        0, L"BUTTON", tr(L"Remove", L"移除选中"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        sc(368), sc(54), sc(112), sc(30),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_REMOVE)), hinstance_, nullptr);
    set_font(btn_remove);

    HWND btn_defaults = CreateWindowExW(
        0, L"BUTTON", tr(L"Reset Defaults", L"恢复默认游戏名单"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        sc(368), sc(94), sc(112), sc(30),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_RESTORE_DEFAULTS)), hinstance_, nullptr);
    set_font(btn_defaults);

    HWND lbl_run = CreateWindowExW(
        0, L"STATIC", tr(L"Quick-add from currently running apps:", L"从当前正在运行的软件中快速添加："),
        WS_CHILD | WS_VISIBLE,
        sc(16), sc(248), sc(300), sc(18),
        dlg, nullptr, hinstance_, nullptr);
    set_font(lbl_run);

    state.running_combo = CreateWindowExW(
        0, L"COMBOBOX", nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | CBS_DROPDOWNLIST,
        sc(16), sc(270), sc(290), sc(220),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COMBO_RUNNING)), hinstance_, nullptr);
    set_font(state.running_combo);

    HWND btn_add_run = CreateWindowExW(
        0, L"BUTTON", tr(L"Add", L"添加所选"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        sc(314), sc(269), sc(84), sc(26),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_ADD_RUNNING)), hinstance_, nullptr);
    set_font(btn_add_run);

    HWND btn_refresh = CreateWindowExW(
        0, L"BUTTON", tr(L"Refresh", L"刷新"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        sc(406), sc(269), sc(74), sc(26),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_REFRESH_RUNNING)), hinstance_, nullptr);
    set_font(btn_refresh);

    HWND lbl_man = CreateWindowExW(
        0, L"STATIC",
        tr(L"Enter process name manually (e.g. r5apex.exe) or browse for an executable:",
           L"手动输入进程名（例如 r5apex.exe）或浏览选择程序文件："),
        WS_CHILD | WS_VISIBLE,
        sc(16), sc(308), sc(450), sc(18),
        dlg, nullptr, hinstance_, nullptr);
    set_font(lbl_man);

    state.manual_edit = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        sc(16), sc(330), sc(290), sc(26),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_EDIT_MANUAL)), hinstance_, nullptr);
    set_font(state.manual_edit);

    HWND btn_add_man = CreateWindowExW(
        0, L"BUTTON", tr(L"Add", L"添加"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        sc(314), sc(329), sc(70), sc(28),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_ADD_MANUAL)), hinstance_, nullptr);
    set_font(btn_add_man);

    HWND btn_browse = CreateWindowExW(
        0, L"BUTTON", tr(L"Browse .exe...", L"浏览 .exe…"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        sc(392), sc(329), sc(88), sc(28),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_BROWSE)), hinstance_, nullptr);
    set_font(btn_browse);

    HWND ok_btn = CreateWindowExW(
        0, L"BUTTON", tr(L"Save", L"确定保存"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        sc(278), sc(374), sc(96), sc(32),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), hinstance_, nullptr);
    set_font(ok_btn);

    HWND cancel_btn = CreateWindowExW(
        0, L"BUTTON", tr(L"Cancel", L"取消"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        sc(384), sc(374), sc(96), sc(32),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), hinstance_, nullptr);
    set_font(cancel_btn);

    state.sync_listbox();
    state.sync_running_combo();
    SetForegroundWindow(dlg);
    SetFocus(state.manual_edit);

    MSG msg{};
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE &&
            (msg.hwnd == dlg || IsChild(dlg, msg.hwnd))) {
            state.confirmed = false;
            state.done = true;
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && msg.hwnd == state.manual_edit) {
            SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_BTN_ADD_MANUAL, BN_CLICKED), 0);
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    DestroyWindow(dlg);
    if (ui_font) {
        DeleteObject(ui_font);
    }
    UnregisterClassW(kDlgClass, hinstance_);

    if (state.confirmed) {
        config_.auto_disable_apps = std::move(state.apps);
        apply_and_save_config("auto_disable_apps_updated");
    }
}

void TrayApp::apply_and_save_config(const char* reason) {
    config_.sanitize();
    input_hook_.set_trigger(config_.trigger);
    engine_.update_config(config_);
    Logger::instance().configure(config_.log_level, config_.log_max_file_size_kb, config_.log_max_files);

    if (!auto_disabled_ && config_.enable_hotkeys) {
        if (!hotkeys_registered_) register_hotkeys();
    } else {
        unregister_hotkeys();
    }

    update_process_watch_timer();
    poll_auto_disable_state();
    update_tray_visuals(zoomed_state_, zoomed_level_);

    std::string err;
    if (ConfigStore::save(config_path_, config_, &err)) {
        SZ_LOG_INFO("TrayApp", "Config updated & saved ({})", reason);
    } else {
        SZ_LOG_WARN("TrayApp", "Config updated ({}) but failed to save: {}", reason, err);
    }
}

void TrayApp::reload_config_from_disk() {
    AppConfig loaded;
    std::string err;
    if (!ConfigStore::load(config_path_, loaded, &err)) {
        SZ_LOG_WARN("TrayApp", "Failed to reload config: {}", err);
        return;
    }

    config_ = loaded;
    input_hook_.set_trigger(config_.trigger);
    engine_.update_config(config_);
    Logger::instance().configure(config_.log_level, config_.log_max_file_size_kb, config_.log_max_files);

    if (!auto_disabled_ && config_.enable_hotkeys) {
        register_hotkeys();
    } else {
        unregister_hotkeys();
    }

    update_process_watch_timer();
    poll_auto_disable_state();
    update_tray_visuals(zoomed_state_, zoomed_level_);
    SZ_LOG_INFO("TrayApp", "Reloaded config.ini from disk");
}

bool TrayApp::is_autostart_enabled() const {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAutostartRegPath, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return false;
    }
    const LONG status = RegQueryValueExW(hkey, kAutostartValueName, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(hkey);
    return status == ERROR_SUCCESS;
}

bool TrayApp::set_autostart_enabled(bool enable) const {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAutostartRegPath, 0, KEY_SET_VALUE, &hkey) != ERROR_SUCCESS) {
        SZ_LOG_WARN("TrayApp", "Failed to open HKCU Run registry key");
        return false;
    }

    LONG status = ERROR_SUCCESS;
    if (enable) {
        const std::wstring cmd = L"\"" + exe_path_.wstring() + L"\"";
        const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        status = RegSetValueExW(hkey,
                                kAutostartValueName,
                                0,
                                REG_SZ,
                                reinterpret_cast<const BYTE*>(cmd.c_str()),
                                bytes);
    } else {
        status = RegDeleteValueW(hkey, kAutostartValueName);
        if (status == ERROR_FILE_NOT_FOUND) {
            status = ERROR_SUCCESS;
        }
    }

    RegCloseKey(hkey);
    if (status != ERROR_SUCCESS) {
        SZ_LOG_WARN("TrayApp", "Failed to update autostart registry value (error {})", status);
        return false;
    }
    return true;
}

LRESULT CALLBACK TrayApp::window_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<TrayApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handle_message(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayApp::handle_message(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
        SZ_LOG_INFO("TrayApp", "Explorer taskbar recreated; re-registering tray icon");
        add_tray_icon();
        return 0;
    }

    switch (msg) {
        case WM_APP_TRAY: {
            const UINT mouse_msg = LOWORD(lParam);
            if (mouse_msg == WM_RBUTTONUP || mouse_msg == WM_CONTEXTMENU) {
                show_context_menu();
            } else if (mouse_msg == WM_LBUTTONUP) {
                if (engine_.is_zoomed()) {
                    engine_.request_reset();
                } else {
                    show_context_menu();
                }
            }
            return 0;
        }

        case WM_APP_MASK_MODIFIER:
            InputHook::send_modifier_mask_key();
            return 0;

        case WM_APP_REPLAY_XBUTTON:
            InputHook::replay_xbutton_click(static_cast<WORD>(wParam));
            return 0;

        case WM_APP_ZOOM_STATE: {
            const bool zoomed = (wParam != 0);
            const float level = static_cast<float>(lParam) / 100.0f;
            update_tray_visuals(zoomed, level);
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTrayRetryTimerId) {
                ++tray_retry_count_;
                if (add_tray_icon() || tray_retry_count_ >= kMaxTrayRetries) {
                    KillTimer(hwnd_, kTrayRetryTimerId);
                }
                return 0;
            }
            if (wParam == kProcessWatchTimerId) {
                poll_auto_disable_state();
                return 0;
            }
            return DefWindowProcW(hwnd_, msg, wParam, lParam);

        case WM_HOTKEY:
            switch (static_cast<int>(wParam)) {
                case kHotkeyReset:
                    engine_.request_reset();
                    break;
                case kHotkeyZoomIn:
                    engine_.request_zoom_step(1);
                    break;
                case kHotkeyZoomOut:
                    engine_.request_zoom_step(-1);
                    break;
                default:
                    break;
            }
            return 0;

        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED: {
            const Rect vs = DisplayInfo::query_virtual_screen();
            SZ_LOG_INFO("TrayApp",
                        "Display configuration changed: virtual_screen=[{}, {} -> {}, {}] ({}x{})",
                        vs.left, vs.top, vs.right, vs.bottom, vs.width(), vs.height());
            engine_.notify_display_changed();
            return 0;
        }

        case WM_QUERYENDSESSION:
            return TRUE;

        case WM_ENDSESSION:
            if (wParam != FALSE) {
                SZ_LOG_INFO("TrayApp", "Windows session ending; shutting down cleanly");
                shutdown();
            }
            return 0;

        case WM_CLOSE:
            SZ_LOG_INFO("TrayApp", "WM_CLOSE received; exiting");
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

} // namespace sz

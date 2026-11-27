#include "core/config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <fstream>
#include <sstream>

namespace sz {

namespace {

std::string trim(std::string_view sv) {
    std::size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
        ++start;
    }
    std::size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string strip_inline_comment(std::string_view sv) {
    for (std::size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == ';' || sv[i] == '#') {
            return trim(sv.substr(0, i));
        }
    }
    return trim(sv);
}

std::vector<std::string> parse_csv_lower(std::string_view sv) {
    std::vector<std::string> items;
    std::size_t pos = 0;
    while (pos <= sv.size()) {
        std::size_t comma = sv.find(',', pos);
        std::string_view token = (comma == std::string_view::npos)
                                     ? sv.substr(pos)
                                     : sv.substr(pos, comma - pos);
        std::string cleaned = to_lower(trim(token));
        if (!cleaned.empty()) {
            if (std::find(items.begin(), items.end(), cleaned) == items.end()) {
                items.push_back(std::move(cleaned));
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return items;
}

std::string join_csv(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += items[i];
    }
    return out;
}

bool parse_double(const std::string& value, double& out) {
    try {
        std::size_t idx = 0;
        double parsed = std::stod(value, &idx);
        if (idx == 0 || !std::isfinite(parsed)) {
            return false;
        }
        out = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

bool parse_size(const std::string& value, std::size_t& out) {
    std::size_t parsed = 0;
    const auto* begin = value.data();
    const auto* end = value.data() + value.size();
    auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = parsed;
    return true;
}

bool parse_bool(const std::string& value, bool& out) {
    const std::string lower = to_lower(value);
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
        out = true;
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_zoom_mode(const std::string& value, ZoomMode& out) {
    const std::string lower = to_lower(value);
    if (lower == "auto" || lower == "hybrid" || lower == "hybrid_auto") {
        out = ZoomMode::HybridAuto;
        return true;
    }
    if (lower == "pinch" || lower == "lossless" || lower == "touch") {
        out = ZoomMode::LosslessPinch;
        return true;
    }
    if (lower == "magnifier" || lower == "global" || lower == "mag") {
        out = ZoomMode::GlobalMagnifier;
        return true;
    }
    return false;
}

bool parse_global_backend(const std::string& value, GlobalZoomBackend& out) {
    const std::string lower = to_lower(value);
    if (lower == "dxgi_gpu" || lower == "dxgi" || lower == "gpu" || lower == "d3d11") {
        out = GlobalZoomBackend::DxgiGpu;
        return true;
    }
    if (lower == "magnification" || lower == "magnifier" || lower == "mag" || lower == "win32") {
        out = GlobalZoomBackend::Magnification;
        return true;
    }
    return false;
}

bool parse_language(const std::string& value, UiLanguage& out) {
    const std::string lower = to_lower(value);
    if (lower == "en" || lower == "en-us" || lower == "en_us" || lower == "english") {
        out = UiLanguage::English;
        return true;
    }
    if (lower == "zh" || lower == "zh-cn" || lower == "zh_cn" || lower == "cn" || lower == "chinese") {
        out = UiLanguage::Chinese;
        return true;
    }
    return false;
}

bool parse_follow_mode(const std::string& value, FollowMode& out) {
    const std::string lower = to_lower(value);
    if (lower == "proportional") {
        out = FollowMode::Proportional;
        return true;
    }
    if (lower == "centered") {
        out = FollowMode::Centered;
        return true;
    }
    if (lower == "edge_push" || lower == "edgepush") {
        out = FollowMode::EdgePush;
        return true;
    }
    if (lower == "fixed" || lower == "none" || lower == "off") {
        out = FollowMode::Fixed;
        return true;
    }
    return false;
}

bool parse_extra_vk_token(const std::string& token, int& out_vk) noexcept {
    if (token == "xbutton1" || token == "mouse4" || token == "side1" || token == "back") {
        out_vk = kVkXButton1;
        return true;
    }
    if (token == "xbutton2" || token == "mouse5" || token == "side2" || token == "forward") {
        out_vk = kVkXButton2;
        return true;
    }
    if (token == "space") { out_vk = 0x20; return true; }
    if (token == "tab") { out_vk = 0x09; return true; }
    if (token == "capslock" || token == "caps") { out_vk = 0x14; return true; }
    if (token == "tilde" || token == "grave" || token == "`") { out_vk = 0xC0; return true; }
    if (token == "insert" || token == "ins") { out_vk = 0x2D; return true; }
    if (token == "delete" || token == "del") { out_vk = 0x2E; return true; }
    if (token == "home") { out_vk = 0x24; return true; }
    if (token == "end") { out_vk = 0x23; return true; }
    if (token == "pageup" || token == "pgup") { out_vk = 0x21; return true; }
    if (token == "pagedown" || token == "pgdn") { out_vk = 0x22; return true; }

    // Function keys F1..F24
    if (token.size() >= 2 && token[0] == 'f') {
        int num = 0;
        const auto* b = token.data() + 1;
        const auto* e = token.data() + token.size();
        auto [ptr, ec] = std::from_chars(b, e, num);
        if (ec == std::errc{} && ptr == e && num >= 1 && num <= 24) {
            out_vk = 0x70 + (num - 1);
            return true;
        }
    }

    // Single ASCII letter A-Z or digit 0-9
    if (token.size() == 1) {
        const unsigned char ch = static_cast<unsigned char>(token[0]);
        if (ch >= 'a' && ch <= 'z') {
            out_vk = static_cast<int>(std::toupper(ch));
            return true;
        }
        if (ch >= '0' && ch <= '9') {
            out_vk = static_cast<int>(ch);
            return true;
        }
    }

    // Generic hex VK syntax: vk_0xXX or 0xXX
    std::string_view hex = token;
    if (hex.starts_with("vk_")) hex.remove_prefix(3);
    if (hex.starts_with("0x")) {
        hex.remove_prefix(2);
        unsigned int val = 0;
        auto [ptr, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), val, 16);
        if (ec == std::errc{} && ptr == hex.data() + hex.size() && val >= 0x05 && val <= 0xFE) {
            out_vk = static_cast<int>(val);
            return true;
        }
    }

    return false;
}

std::string extra_vk_token_name(int vk) {
    if (vk == kVkXButton1) return "xbutton1";
    if (vk == kVkXButton2) return "xbutton2";
    if (vk == 0x20) return "space";
    if (vk == 0x09) return "tab";
    if (vk == 0x14) return "capslock";
    if (vk == 0xC0) return "grave";
    if (vk == 0x2D) return "insert";
    if (vk == 0x2E) return "delete";
    if (vk == 0x24) return "home";
    if (vk == 0x23) return "end";
    if (vk == 0x21) return "pageup";
    if (vk == 0x22) return "pagedown";
    if (vk >= 0x70 && vk <= 0x87) return std::format("f{}", vk - 0x70 + 1);
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::string(1, static_cast<char>(std::tolower(vk)));
    }
    return std::format("vk_0x{:02x}", vk);
}

std::string extra_vk_display_name(int vk, UiLanguage lang) {
    const bool zh = (lang == UiLanguage::Chinese);
    if (vk == kVkXButton1) return zh ? "鼠标侧键1(后退)" : "Mouse Side 1 (Back)";
    if (vk == kVkXButton2) return zh ? "鼠标侧键2(前进)" : "Mouse Side 2 (Forward)";
    if (vk == 0x20) return "Space";
    if (vk == 0x09) return "Tab";
    if (vk == 0x14) return "CapsLock";
    if (vk == 0xC0) return "`";
    if (vk == 0x2D) return "Insert";
    if (vk == 0x2E) return "Delete";
    if (vk == 0x24) return "Home";
    if (vk == 0x23) return "End";
    if (vk == 0x21) return "PageUp";
    if (vk == 0x22) return "PageDown";
    if (vk >= 0x70 && vk <= 0x87) return std::format("F{}", vk - 0x70 + 1);
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::string(1, static_cast<char>(vk));
    }
    return std::format("VK(0x{:02X})", vk);
}

bool parse_log_level(const std::string& value, LogLevel& out) {
    const std::string lower = to_lower(value);
    if (lower == "trace") { out = LogLevel::Trace; return true; }
    if (lower == "debug") { out = LogLevel::Debug; return true; }
    if (lower == "info")  { out = LogLevel::Info;  return true; }
    if (lower == "warn" || lower == "warning") { out = LogLevel::Warn; return true; }
    if (lower == "error") { out = LogLevel::Error; return true; }
    if (lower == "fatal") { out = LogLevel::Fatal; return true; }
    return false;
}

} // namespace

bool parse_trigger_binding(std::string_view text, TriggerBinding& out) noexcept {
    std::string cleaned = to_lower(trim(text));
    if (cleaned.empty()) {
        return false;
    }

    // Legacy preset aliases
    if (cleaned == "ctrl_alt")   { out = TriggerBinding::preset_ctrl_alt(); return true; }
    if (cleaned == "win")        { out = TriggerBinding::preset_win(); return true; }
    if (cleaned == "alt")        { out = TriggerBinding::preset_alt(); return true; }
    if (cleaned == "ctrl_win")   { out = TriggerBinding::preset_ctrl_win(); return true; }
    if (cleaned == "ctrl_shift") { out = TriggerBinding::preset_ctrl_shift(); return true; }
    if (cleaned == "xbutton1")   { out = TriggerBinding::preset_xbutton1(); return true; }
    if (cleaned == "xbutton2")   { out = TriggerBinding::preset_xbutton2(); return true; }

    // Generic '+' separated format: e.g. "ctrl+alt", "ctrl+xbutton1", "alt+space", "f8", "capslock"
    TriggerBinding parsed{false, false, false, false, 0};
    std::size_t pos = 0;
    while (pos <= cleaned.size()) {
        std::size_t sep = cleaned.find('+', pos);
        std::string_view part = (sep == std::string_view::npos)
                                    ? std::string_view(cleaned).substr(pos)
                                    : std::string_view(cleaned).substr(pos, sep - pos);
        std::string tok = trim(part);
        if (!tok.empty()) {
            if (tok == "ctrl" || tok == "control") {
                parsed.ctrl = true;
            } else if (tok == "alt" || tok == "menu") {
                parsed.alt = true;
            } else if (tok == "shift") {
                parsed.shift = true;
            } else if (tok == "win" || tok == "super" || tok == "meta") {
                parsed.win = true;
            } else {
                int vk = 0;
                if (!parse_extra_vk_token(tok, vk) || parsed.extra_vk != 0) {
                    return false;
                }
                parsed.extra_vk = vk;
            }
        }
        if (sep == std::string_view::npos) {
            break;
        }
        pos = sep + 1;
    }

    if (!parsed.is_valid()) {
        return false;
    }
    out = parsed;
    return true;
}

std::string format_trigger_config(const TriggerBinding& binding) {
    if (binding == TriggerBinding::preset_ctrl_alt()) return "ctrl_alt";
    if (binding == TriggerBinding::preset_win()) return "win";
    if (binding == TriggerBinding::preset_alt()) return "alt";
    if (binding == TriggerBinding::preset_ctrl_win()) return "ctrl_win";
    if (binding == TriggerBinding::preset_ctrl_shift()) return "ctrl_shift";
    if (binding == TriggerBinding::preset_xbutton1()) return "xbutton1";
    if (binding == TriggerBinding::preset_xbutton2()) return "xbutton2";

    std::string out;
    auto append = [&](std::string_view tok) {
        if (!out.empty()) out.push_back('+');
        out += tok;
    };
    if (binding.ctrl) append("ctrl");
    if (binding.alt) append("alt");
    if (binding.shift) append("shift");
    if (binding.win) append("win");
    if (binding.extra_vk != 0) append(extra_vk_token_name(binding.extra_vk));
    return out.empty() ? "ctrl_alt" : out;
}

std::string format_trigger_display(const TriggerBinding& binding, UiLanguage lang) {
    std::string out;
    auto append = [&](std::string_view tok) {
        if (!out.empty()) out += "+";
        out += tok;
    };
    if (binding.ctrl) append("Ctrl");
    if (binding.alt) append("Alt");
    if (binding.shift) append("Shift");
    if (binding.win) append("Win");
    if (binding.extra_vk != 0) append(extra_vk_display_name(binding.extra_vk, lang));
    return out.empty() ? "Ctrl+Alt" : out;
}

AppConfig::AppConfig()
    : pinch_apps(default_pinch_apps()),
      app_zoom_apps(default_app_zoom_apps()),
      ctrl_wheel_apps(default_ctrl_wheel_apps()),
      auto_disable_apps(default_auto_disable_apps()) {}

std::vector<std::string> AppConfig::default_pinch_apps() {
    return {
        "chrome.exe",
        "msedge.exe",
        "firefox.exe",
        "brave.exe",
        "vivaldi.exe",
        "opera.exe",
        "arc.exe",
        "360chrome.exe",
        "360se.exe",
        "qqbrowser.exe",
        "photos.exe",
        "photosapp.exe",
        "microsoft.photos.exe",
        "maps.exe",
        "onenote.exe",
        "acrobat.exe",
        "acrord32.exe",
        "foxitpdfreader.exe",
        "sumatrapdf.exe",
        "wps.exe",
        "winword.exe",
        "excel.exe",
        "powerpnt.exe",
        "figma.exe",
    };
}

std::vector<std::string> AppConfig::default_app_zoom_apps() {
    return {
        "antigravity.exe",
        "chatgpt.exe",
        "codex.exe",
        "code.exe",
        "code - insiders.exe",
        "cursor.exe",
        "windsurf.exe",
        "trae.exe",
        "claude.exe",
        "obsidian.exe",
        "notion.exe",
        "slack.exe",
        "discord.exe",
        "teams.exe",
        "ms-teams.exe",
        "feishu.exe",
        "dingtalk.exe",
        "windowsterminal.exe",
        "notepad.exe",
        "ocs desktop.exe",
        "postman.exe",
        "typora.exe",
    };
}

std::vector<std::string> AppConfig::default_ctrl_wheel_apps() {
    return {
        "devenv.exe",
        "notepad++.exe",
        "sublime_text.exe",
        "idea64.exe",
        "pycharm64.exe",
        "clion64.exe",
        "webstorm64.exe",
        "rider64.exe",
        "goland64.exe",
        "datagrip64.exe",
        "studio64.exe",
        "wechat.exe",
        "weixin.exe",
    };
}

std::vector<std::string> AppConfig::default_auto_disable_apps() {
    return {
        "r5apex.exe",
        "r5apex_dx12.exe",
        "cs2.exe",
        "valorant-win64-shipping.exe",
        "tslgame.exe",
        "overwatch.exe",
        "rainbowsix.exe",
        "fortniteclient-win64-shipping.exe",
        "deltaforceclient-win64-shipping.exe",
        "naraka.exe",
        "cod.exe",
        "league of legends.exe",
        "dota2.exe",
        "yuanshen.exe",
        "genshinimpact.exe",
        "starrail.exe",
        "zenlesszonezero.exe",
    };
}

std::string AppConfig::normalize_process_entry(std::string_view raw) {
    std::string s = trim(raw);
    if (s.empty()) {
        return {};
    }
    // Strip surrounding quotes if pasted from path
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        s = trim(std::string_view(s).substr(1, s.size() - 2));
    }
    // Extract basename if a full path was provided
    const std::size_t slash = s.find_last_of("\\/");
    if (slash != std::string::npos) {
        s = s.substr(slash + 1);
    }
    s = to_lower(trim(s));
    if (s.empty()) {
        return {};
    }
    // Append .exe automatically if user typed e.g. "r5apex"
    if (s.find('.') == std::string::npos) {
        s += ".exe";
    }
    return s;
}

void AppConfig::assign_app_override(std::string_view process_name, AppRouteOverride target) {
    std::string proc = to_lower(trim(process_name));
    if (proc.empty()) {
        return;
    }

    auto remove_from = [&](std::vector<std::string>& vec) {
        vec.erase(std::remove(vec.begin(), vec.end(), proc), vec.end());
    };
    auto add_unique = [&](std::vector<std::string>& vec) {
        if (std::find(vec.begin(), vec.end(), proc) == vec.end()) {
            vec.push_back(proc);
        }
    };

    remove_from(pinch_apps);
    remove_from(app_zoom_apps);
    remove_from(ctrl_wheel_apps);
    remove_from(mag_only_apps);

    switch (target) {
        case AppRouteOverride::Pinch:
            add_unique(pinch_apps);
            break;
        case AppRouteOverride::AppKeyZoom:
            add_unique(app_zoom_apps);
            break;
        case AppRouteOverride::CtrlWheelZoom:
            add_unique(ctrl_wheel_apps);
            break;
        case AppRouteOverride::GlobalMagnifierOnly:
            add_unique(mag_only_apps);
            break;
    }
}

void AppConfig::sanitize() noexcept {
    pinch_zoom_step = std::clamp(pinch_zoom_step, 1.04, 2.5);
    pinch_smooth_ms = std::clamp(pinch_smooth_ms, 0.0, 350.0);
    pinch_release_delay_ms = std::clamp(pinch_release_delay_ms, 80.0, 600.0);
    app_zoom_min_interval_ms = std::clamp(app_zoom_min_interval_ms, 0.0, 300.0);
    wheel_debounce_ms = std::clamp(wheel_debounce_ms, 0.0, 150.0);
    wheel_reverse_debounce_ms = std::clamp(wheel_reverse_debounce_ms, 0.0, 250.0);
    cursor_deadzone_px = std::clamp(cursor_deadzone_px, 0.0, 20.0);

    if (!trigger.is_valid()) {
        trigger = TriggerBinding::preset_ctrl_alt();
    }
    min_zoom = 1.0; // Windows full-screen magnification minimum is 1.0x
    max_zoom = std::clamp(max_zoom, 1.5, 32.0);
    zoom_step = std::clamp(zoom_step, 1.03, 3.0);
    zoom_smooth_ms = std::clamp(zoom_smooth_ms, 0.0, 500.0);
    pan_smooth_ms = std::clamp(pan_smooth_ms, 0.0, 500.0);
    gpu_sharpen_strength = std::clamp(gpu_sharpen_strength, 0.0, 1.0);
    snap_to_one_threshold = std::clamp(snap_to_one_threshold, 1.0, 1.15);
    edge_margin_ratio = std::clamp(edge_margin_ratio, 0.05, 0.45);
    log_max_file_size_kb = std::clamp<std::size_t>(log_max_file_size_kb, 16, 65536);
    log_max_files = std::clamp<std::size_t>(log_max_files, 1, 50);

    auto clean_list = [](std::vector<std::string>& list) {
        std::vector<std::string> dedup;
        dedup.reserve(list.size());
        for (auto& app : list) {
            std::string cleaned = to_lower(trim(app));
            if (!cleaned.empty() && std::find(dedup.begin(), dedup.end(), cleaned) == dedup.end()) {
                dedup.push_back(std::move(cleaned));
            }
        }
        list = std::move(dedup);
    };
    clean_list(pinch_apps);
    clean_list(app_zoom_apps);
    clean_list(ctrl_wheel_apps);
    clean_list(mag_only_apps);
    clean_list(auto_disable_apps);
}

AppConfig ConfigStore::parse_ini(std::string_view content) {
    AppConfig cfg;
    std::string section;

    std::size_t pos = 0;
    // Skip UTF-8 BOM if present
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        pos = 3;
    }

    while (pos < content.size()) {
        std::size_t next = content.find('\n', pos);
        std::string_view raw_line = (next == std::string_view::npos)
                                        ? content.substr(pos)
                                        : content.substr(pos, next - pos);
        pos = (next == std::string_view::npos) ? content.size() : next + 1;

        std::string line = trim(raw_line);
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            section = to_lower(trim(std::string_view(line).substr(1, line.size() - 2)));
            continue;
        }

        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        const std::string key = to_lower(trim(std::string_view(line).substr(0, eq)));
        const std::string val = strip_inline_comment(std::string_view(line).substr(eq + 1));

        if (section == "engine" || section == "ui" || section == "general") {
            if (key == "language") parse_language(val, cfg.language);
            else if (key == "zoom_mode") parse_zoom_mode(val, cfg.zoom_mode);
            else if (key == "global_backend") parse_global_backend(val, cfg.global_backend);
        } else if (section == "pinch") {
            if (key == "pinch_zoom_step") parse_double(val, cfg.pinch_zoom_step);
            else if (key == "pinch_smooth_ms") parse_double(val, cfg.pinch_smooth_ms);
            else if (key == "pinch_release_delay_ms") parse_double(val, cfg.pinch_release_delay_ms);
            else if (key == "pinch_apps") cfg.pinch_apps = parse_csv_lower(val);
        } else if (section == "appzoom") {
            if (key == "enable_app_zoom") parse_bool(val, cfg.enable_app_zoom);
            else if (key == "auto_detect_electron_app_zoom") parse_bool(val, cfg.auto_detect_electron_app_zoom);
            else if (key == "app_zoom_min_interval_ms") parse_double(val, cfg.app_zoom_min_interval_ms);
            else if (key == "app_zoom_apps") cfg.app_zoom_apps = parse_csv_lower(val);
            else if (key == "ctrl_wheel_apps") cfg.ctrl_wheel_apps = parse_csv_lower(val);
            else if (key == "mag_only_apps") cfg.mag_only_apps = parse_csv_lower(val);
        } else if (section == "debounce") {
            if (key == "wheel_debounce_ms") parse_double(val, cfg.wheel_debounce_ms);
            else if (key == "wheel_reverse_debounce_ms") parse_double(val, cfg.wheel_reverse_debounce_ms);
            else if (key == "cursor_deadzone_px") parse_double(val, cfg.cursor_deadzone_px);
        } else if (section == "zoom") {
            if (key == "max_zoom") parse_double(val, cfg.max_zoom);
            else if (key == "zoom_step") parse_double(val, cfg.zoom_step);
            else if (key == "zoom_smooth_ms") parse_double(val, cfg.zoom_smooth_ms);
            else if (key == "pan_smooth_ms") parse_double(val, cfg.pan_smooth_ms);
            else if (key == "bitmap_smoothing") parse_bool(val, cfg.bitmap_smoothing);
            else if (key == "gpu_sharpen_strength") parse_double(val, cfg.gpu_sharpen_strength);
            else if (key == "snap_to_one_threshold") parse_double(val, cfg.snap_to_one_threshold);
        } else if (section == "behavior") {
            if (key == "follow_mode") parse_follow_mode(val, cfg.follow_mode);
            else if (key == "edge_margin_ratio") parse_double(val, cfg.edge_margin_ratio);
            else if (key == "invert_wheel") parse_bool(val, cfg.invert_wheel);
        } else if (section == "input") {
            if (key == "modifier" || key == "trigger") parse_trigger_binding(val, cfg.trigger);
            else if (key == "enable_hotkeys") parse_bool(val, cfg.enable_hotkeys);
        } else if (section == "autodisable") {
            if (key == "enable_auto_disable") parse_bool(val, cfg.enable_auto_disable);
            else if (key == "auto_disable_apps") cfg.auto_disable_apps = parse_csv_lower(val);
        } else if (section == "logging") {
            if (key == "level") parse_log_level(val, cfg.log_level);
            else if (key == "max_file_size_kb") parse_size(val, cfg.log_max_file_size_kb);
            else if (key == "max_files") parse_size(val, cfg.log_max_files);
        }
    }

    cfg.sanitize();
    return cfg;
}

std::string ConfigStore::serialize_ini(const AppConfig& config) {
    AppConfig c = config;
    c.sanitize();

    return std::format(
        "; SmoothZoom Configuration (UTF-8)\n"
        "; After editing, click 'Reload Config' in the system tray menu to apply immediately.\n"
        "\n"
        "[Engine]\n"
        "; UI language: en (English, default) | zh (Simplified Chinese)\n"
        "language = {}\n"
        "; Zoom routing mode:\n"
        ";   auto      = Smart Hybrid (Recommended: lossless touch pinch in browsers/PDF/photos + global zoom elsewhere)\n"
        ";   pinch     = Lossless touch pinch only (100% native resolution, touch-capable apps only)\n"
        ";   magnifier = Global fullscreen zoom only (all apps/desktop)\n"
        "zoom_mode = {}\n"
        "; Global zoom rendering backend:\n"
        ";   dxgi_gpu      = DXGI Desktop Duplication + D3D11 Anti-Ringing Bicubic + FidelityFX CAS GPU Sharpening (Recommended)\n"
        ";   magnification = Native Windows Magnification API (ultra-low VRAM, native OS cursor mapping)\n"
        "global_backend = {}\n"
        "\n"
        "[Pinch]\n"
        "; Lossless two-finger pinch zoom multiplier per wheel notch (1.04 - 2.5, recommended 1.20)\n"
        "pinch_zoom_step = {:.3f}\n"
        "; Lossless pinch smoothing time constant in ms (recommended 50 - 85)\n"
        "pinch_smooth_ms = {:.1f}\n"
        "; Auto-lift delay after scrolling stops in ms (recommended 180 - 260)\n"
        "pinch_release_delay_ms = {:.1f}\n"
        "; Process allowlist routed to lossless two-finger pinch in auto mode (comma-separated, case-insensitive)\n"
        "pinch_apps = {}\n"
        "\n"
        "[AppZoom]\n"
        "; Enable in-app stepped vector zoom (default false for 60-144Hz smoothness; set true for crisp stepped DOM/font zoom)\n"
        "enable_app_zoom = {}\n"
        "; Auto-detect other Electron / Chromium desktop apps for stepped vector zoom (requires enable_app_zoom = true)\n"
        "auto_detect_electron_app_zoom = {}\n"
        "; Minimum interval between stepped in-app zoom events in ms (recommended 30 - 65)\n"
        "app_zoom_min_interval_ms = {:.1f}\n"
        "; Process allowlist for native Ctrl+=/−/0 vector zoom (comma-separated, case-insensitive)\n"
        "app_zoom_apps = {}\n"
        "; Process allowlist for native Ctrl+Wheel zoom (JetBrains/VS/Notepad++/WeChat, etc.)\n"
        "ctrl_wheel_apps = {}\n"
        "; Highest-priority override list forcing global smooth zoom only\n"
        "mag_only_apps = {}\n"
        "\n"
        "[Debounce]\n"
        "; Same-direction mechanical wheel switch debounce window in ms (0 = off, recommended 15 - 25)\n"
        "wheel_debounce_ms = {:.1f}\n"
        "; Reverse-direction wheel encoder glitch filter window in ms (0 = off, recommended 50 - 80)\n"
        "wheel_reverse_debounce_ms = {:.1f}\n"
        "; Optical mouse micro-jitter deadzone radius in physical pixels while zoomed (0 = off, recommended 2 - 5)\n"
        "cursor_deadzone_px = {:.1f}\n"
        "\n"
        "[Zoom]\n"
        "; Maximum global zoom factor (1.5 - 32.0)\n"
        "max_zoom = {:.2f}\n"
        "; Global zoom multiplier per wheel notch (1.03 - 3.0, recommended 1.25)\n"
        "zoom_step = {:.3f}\n"
        "; Global zoom smoothing time constant in ms (0 = instant, recommended 55 - 95)\n"
        "zoom_smooth_ms = {:.1f}\n"
        "; Global viewport pan smoothing time constant in ms (0 = instant, recommended 30 - 65)\n"
        "pan_smooth_ms = {:.1f}\n"
        "; Windows Magnification API bilinear smoothing (Magnification backend only; false = crisp nearest, true = bilinear)\n"
        "bitmap_smoothing = {}\n"
        "; DXGI GPU backend AMD FidelityFX CAS sharpening strength (0.0 = bicubic only, 0.75 = balanced recommended, 1.0 = strong)\n"
        "gpu_sharpen_strength = {:.2f}\n"
        "; Auto-snap back to 1.0x when zooming out below this threshold\n"
        "snap_to_one_threshold = {:.3f}\n"
        "\n"
        "[Behavior]\n"
        "; Global zoom viewport follow mode: proportional | centered | edge_push | fixed (no mouse follow)\n"
        "follow_mode = {}\n"
        "; Edge push margin ratio (0.05 - 0.45, edge_push mode only)\n"
        "edge_margin_ratio = {:.2f}\n"
        "; Invert mouse wheel zoom direction (true/false)\n"
        "invert_wheel = {}\n"
        "\n"
        "[Input]\n"
        "; Zoom trigger key: ctrl_alt | win | alt | ctrl_win | ctrl_shift | xbutton1 | xbutton2 or custom e.g. ctrl+space / alt+xbutton1 / capslock / f8\n"
        "modifier = {}\n"
        "; Register global hotkeys: Ctrl+Alt+0 (Reset), Ctrl+Alt+= (Zoom In), Ctrl+Alt+- (Zoom Out)\n"
        "enable_hotkeys = {}\n"
        "\n"
        "[AutoDisable]\n"
        "; Auto-suspend mouse hook, hotkeys, and zoom whenever any listed game/app is running (foreground OR background); auto-resumes on exit\n"
        "enable_auto_disable = {}\n"
        "; Process names that trigger auto-disable (comma-separated, case-insensitive; e.g. Apex Legends = r5apex.exe,r5apex_dx12.exe)\n"
        "auto_disable_apps = {}\n"
        "\n"
        "[Logging]\n"
        "; Log level: trace | debug | info | warn | error\n"
        "level = {}\n"
        "; Maximum single log file size before rotation (KB)\n"
        "max_file_size_kb = {}\n"
        "; Maximum rotated log files to retain\n"
        "max_files = {}\n",
        to_string(c.language),
        to_string(c.zoom_mode),
        to_string(c.global_backend),
        c.pinch_zoom_step,
        c.pinch_smooth_ms,
        c.pinch_release_delay_ms,
        join_csv(c.pinch_apps),
        c.enable_app_zoom ? "true" : "false",
        c.auto_detect_electron_app_zoom ? "true" : "false",
        c.app_zoom_min_interval_ms,
        join_csv(c.app_zoom_apps),
        join_csv(c.ctrl_wheel_apps),
        join_csv(c.mag_only_apps),
        c.wheel_debounce_ms,
        c.wheel_reverse_debounce_ms,
        c.cursor_deadzone_px,
        c.max_zoom,
        c.zoom_step,
        c.zoom_smooth_ms,
        c.pan_smooth_ms,
        c.bitmap_smoothing ? "true" : "false",
        c.gpu_sharpen_strength,
        c.snap_to_one_threshold,
        to_string(c.follow_mode),
        c.edge_margin_ratio,
        c.invert_wheel ? "true" : "false",
        format_trigger_config(c.trigger),
        c.enable_hotkeys ? "true" : "false",
        c.enable_auto_disable ? "true" : "false",
        join_csv(c.auto_disable_apps),
        to_string(c.log_level),
        c.log_max_file_size_kb,
        c.log_max_files);
}

bool ConfigStore::load(const std::filesystem::path& path, AppConfig& out_config, std::string* error_msg) {
    std::ifstream ifs(path, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        if (error_msg) *error_msg = "Could not open config file for reading";
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out_config = parse_ini(oss.str());
    return true;
}

bool ConfigStore::save(const std::filesystem::path& path, const AppConfig& config, std::string* error_msg) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    const std::string content = serialize_ini(config);
    std::filesystem::path tmp_path = path;
    tmp_path += ".tmp";

    {
        std::ofstream ofs(tmp_path, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!ofs.is_open()) {
            if (error_msg) *error_msg = "Could not open temporary config file for writing";
            return false;
        }
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            if (error_msg) *error_msg = "Failed while writing temporary config file";
            return false;
        }
    }

    std::filesystem::rename(tmp_path, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp_path, path, ec);
        if (ec) {
            if (error_msg) *error_msg = "Failed to replace config file: " + ec.message();
            return false;
        }
    }
    return true;
}

} // namespace sz

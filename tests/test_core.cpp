#include "core/config.hpp"
#include "core/logger.hpp"
#include "core/process_watcher.hpp"
#include "input/wheel_debouncer.hpp"
#include "zoom/app_zoom_controller.hpp"
#include "zoom/pinch_controller.hpp"
#include "zoom/window_target.hpp"
#include "zoom/zoom_controller.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_proportional_cursor_anchoring() {
    sz::AppConfig cfg;
    cfg.follow_mode = sz::FollowMode::Proportional;
    cfg.zoom_step = 1.25;
    cfg.zoom_smooth_ms = 75.0;
    cfg.pan_smooth_ms = 45.0;
    sz::ZoomController ctrl(cfg);

    const sz::Rect vscreen{0, 0, 2560, 1440};
    const sz::Rect monitor{0, 0, 2560, 1440};
    const sz::PointD cursor{1780.0, 410.0};

    CHECK(!ctrl.apply_wheel(-1.0, cursor, vscreen, monitor));
    CHECK(ctrl.should_sleep());

    CHECK(ctrl.apply_wheel(4.0, cursor, vscreen, monitor));
    CHECK(!ctrl.should_sleep());

    for (int i = 0; i < 120; ++i) {
        const auto tf = ctrl.step(1.0 / 60.0, cursor, vscreen, monitor);
        CHECK(tf.zoom >= 1.0f);
        const double vis_x = (cursor.x - static_cast<double>(tf.offset_x)) * static_cast<double>(tf.zoom);
        const double vis_y = (cursor.y - static_cast<double>(tf.offset_y)) * static_cast<double>(tf.zoom);
        CHECK(std::abs(vis_x - cursor.x) <= static_cast<double>(tf.zoom) * 0.55 + 1e-3);
        CHECK(std::abs(vis_y - cursor.y) <= static_cast<double>(tf.zoom) * 0.55 + 1e-3);
    }

    CHECK(std::abs(ctrl.current_zoom() - std::pow(1.25, 4.0)) < 0.01);
    CHECK(ctrl.should_sleep());

    CHECK(ctrl.request_reset());
    CHECK(!ctrl.should_sleep());
    for (int i = 0; i < 180; ++i) {
        ctrl.step(1.0 / 60.0, cursor, vscreen, monitor);
    }
    CHECK(std::abs(ctrl.current_zoom() - 1.0) < 1e-6);
    CHECK(!ctrl.is_zoomed());
    CHECK(ctrl.should_sleep());
}

void test_multimonitor_negative_coordinates() {
    sz::AppConfig cfg;
    cfg.follow_mode = sz::FollowMode::Proportional;
    cfg.zoom_smooth_ms = 0.0;
    cfg.pan_smooth_ms = 0.0;
    cfg.zoom_step = 2.0;
    sz::ZoomController ctrl(cfg);

    const sz::Rect vscreen{-1920, 0, 1920, 1080};
    const sz::Rect left_mon{-1920, 0, 0, 1080};
    const sz::PointD cursor{-960.0, 540.0};

    CHECK(ctrl.apply_wheel(1.0, cursor, vscreen, left_mon));
    const auto tf = ctrl.step(1.0 / 60.0, cursor, vscreen, left_mon);
    CHECK(std::abs(tf.zoom - 2.0f) < 1e-4f);
    CHECK(tf.offset_x == -480);
    CHECK(tf.offset_y == 270);
    CHECK(std::abs(tf.offset_xf - (-480.0f)) < 1e-3f);
    CHECK(std::abs(tf.offset_yf - 270.0f) < 1e-3f);

    const auto tf_left = ctrl.step(1.0 / 60.0, {-1920.0, 0.0}, vscreen, left_mon);
    CHECK(tf_left.offset_x == -960);
    CHECK(tf_left.offset_y == 0);
}

void test_centered_and_edge_push_modes() {
    sz::AppConfig cfg;
    cfg.follow_mode = sz::FollowMode::Centered;
    cfg.zoom_step = 2.0;
    cfg.zoom_smooth_ms = 0.0;
    cfg.pan_smooth_ms = 0.0;
    sz::ZoomController ctrl(cfg);

    const sz::Rect vscreen{0, 0, 3840, 1080};
    const sz::Rect right_mon{1920, 0, 3840, 1080};
    const sz::PointD cursor{2880.0, 540.0};

    CHECK(ctrl.apply_wheel(1.0, cursor, vscreen, right_mon));
    const auto tf = ctrl.step(1.0 / 60.0, cursor, vscreen, right_mon);
    CHECK(tf.offset_x == 1440);
    CHECK(tf.offset_y == 270);

    cfg.follow_mode = sz::FollowMode::EdgePush;
    cfg.edge_margin_ratio = 0.20;
    sz::ZoomController edge_ctrl(cfg);
    const sz::Rect single{0, 0, 1000, 1000};
    CHECK(edge_ctrl.apply_wheel(1.0, {500.0, 500.0}, single, single));
    const auto tf0 = edge_ctrl.step(1.0 / 60.0, {500.0, 500.0}, single, single);
    CHECK(tf0.offset_x == 250 && tf0.offset_y == 250);

    const auto tf1 = edge_ctrl.step(1.0 / 60.0, {550.0, 500.0}, single, single);
    CHECK(tf1.offset_x == 250 && tf1.offset_y == 250);

    const auto tf2 = edge_ctrl.step(1.0 / 60.0, {720.0, 500.0}, single, single);
    CHECK(tf2.offset_x > 250);
    CHECK(tf2.offset_x <= 500);

    // Fixed (no mouse follow): zooms anchored at wheel point, never moves when cursor moves anywhere!
    cfg.follow_mode = sz::FollowMode::Fixed;
    sz::ZoomController fixed_ctrl(cfg);
    CHECK(fixed_ctrl.apply_wheel(1.0, {600.0, 400.0}, single, single));
    const auto fix0 = fixed_ctrl.step(1.0 / 60.0, {600.0, 400.0}, single, single);
    CHECK(fix0.offset_x == 300 && fix0.offset_y == 200);
    // Moving cursor all the way to (950, 950) or (10, 10) MUST NOT pan viewport!
    const auto fix1 = fixed_ctrl.step(1.0 / 60.0, {950.0, 950.0}, single, single);
    const auto fix2 = fixed_ctrl.step(1.0 / 60.0, {10.0, 10.0}, single, single);
    CHECK(fix1.offset_x == 300 && fix1.offset_y == 200);
    CHECK(fix2.offset_x == 300 && fix2.offset_y == 200);
}

void test_frame_rate_independence() {
    sz::AppConfig cfg;
    cfg.zoom_step = 2.0;
    cfg.zoom_smooth_ms = 80.0;
    cfg.pan_smooth_ms = 40.0;

    const sz::Rect scr{0, 0, 1920, 1080};
    sz::ZoomController c60(cfg);
    sz::ZoomController c144(cfg);

    c60.apply_wheel(1.5, {960.0, 540.0}, scr, scr);
    c144.apply_wheel(1.5, {960.0, 540.0}, scr, scr);

    for (int i = 0; i < 9; ++i) {
        c60.step(0.15 / 9.0, {1200.0, 700.0}, scr, scr);
    }
    for (int i = 0; i < 22; ++i) {
        c144.step(0.15 / 22.0, {1200.0, 700.0}, scr, scr);
    }

    CHECK(std::abs(c60.current_zoom() - c144.current_zoom()) < 1e-3);
}

void test_pinch_controller_cursor_anchor_and_bounds() {
    sz::AppConfig cfg;
    cfg.pinch_zoom_step = 1.25;
    cfg.pinch_smooth_ms = 50.0;
    cfg.pinch_release_delay_ms = 180.0;
    sz::PinchController pinch(cfg);

    // Too small window must be rejected cleanly
    CHECK(!sz::PinchController::can_fit_in_bounds(sz::Rect{0, 0, 100, 40}));
    CHECK(!pinch.apply_wheel(1.0, {50.0, 20.0}, sz::Rect{0, 0, 100, 40}));
    CHECK(pinch.should_sleep());

    // Normal browser viewport [0, 100 -> 2560, 1440]
    const sz::Rect win{0, 100, 2560, 1440};
    const sz::PointD cursor{1280.0, 720.0};
    CHECK(pinch.apply_wheel(2.0, cursor, win));
    CHECK(pinch.is_active());

    // Frame 1 must emit DOWN centered strictly on cursor
    const auto down = pinch.step(1.0 / 60.0, cursor, true);
    CHECK(down.action == sz::TouchAction::Down);
    CHECK(pinch.has_contacts_down());
    const double mid_x = (down.finger0.x + down.finger1.x) * 0.5;
    const double mid_y = (down.finger0.y + down.finger1.y) * 0.5;
    CHECK(std::abs(mid_x - cursor.x) <= 1.0);
    CHECK(std::abs(mid_y - cursor.y) <= 1.0);

    const double dist_down = std::hypot(down.finger1.x - down.finger0.x, down.finger1.y - down.finger0.y);
    double last_dist = dist_down;
    int update_count = 0;

    // Subsequent frames while modifier held (200ms) must smoothly expand fingers inside window bounds
    for (int i = 0; i < 12; ++i) {
        const auto f = pinch.step(1.0 / 60.0, cursor, true);
        CHECK(f.action != sz::TouchAction::Up);
        if (f.action == sz::TouchAction::Update) {
            ++update_count;
            const double d = std::hypot(f.finger1.x - f.finger0.x, f.finger1.y - f.finger0.y);
            CHECK(d >= last_dist - 1e-6);
            last_dist = d;
            // Both fingers must stay strictly inside window bounds
            CHECK(f.finger0.x > win.left && f.finger0.x < win.right);
            CHECK(f.finger1.x > win.left && f.finger1.x < win.right);
            CHECK(f.finger0.y > win.top && f.finger0.y < win.bottom);
            CHECK(f.finger1.y > win.top && f.finger1.y < win.bottom);
        }
    }
    CHECK(update_count >= 5);
    CHECK(pinch.has_contacts_down());
    CHECK(last_dist > dist_down * 1.35);

    // Reversing direction while fingers are STILL down should shrink smoothly with ZERO lift!
    CHECK(pinch.apply_wheel(-1.5, cursor, win));
    bool saw_shrink = false;
    for (int i = 0; i < 12; ++i) {
        const auto f = pinch.step(1.0 / 60.0, cursor, true);
        CHECK(f.action != sz::TouchAction::Up);
        if (f.action == sz::TouchAction::Update) {
            const double d = std::hypot(f.finger1.x - f.finger0.x, f.finger1.y - f.finger0.y);
            if (d < last_dist) saw_shrink = true;
            last_dist = d;
        }
    }
    CHECK(saw_shrink);
    CHECK(pinch.has_contacts_down());

    // Releasing modifier key once converged must cleanly lift fingers (TouchAction::Up) & sleep
    bool saw_up = false;
    for (int i = 0; i < 40; ++i) {
        const auto f = pinch.step(1.0 / 60.0, cursor, false);
        if (f.action == sz::TouchAction::Up) {
            saw_up = true;
            break;
        }
    }
    CHECK(saw_up);
    CHECK(!pinch.has_contacts_down());
    CHECK(pinch.should_sleep());
}

void test_pinch_boundary_ratchet_and_edge_clamping() {
    sz::AppConfig cfg;
    cfg.pinch_zoom_step = 1.5;
    cfg.pinch_smooth_ms = 10.0;
    sz::PinchController pinch(cfg);

    // Cursor very close to top-left corner of window: fingers must still clamp inside window!
    const sz::Rect win{0, 100, 1200, 900};
    const sz::PointD edge_cursor{18.0, 118.0};
    CHECK(pinch.apply_wheel(6.0, edge_cursor, win)); // Large zoom (1.5^6 = 11.4x) forces ratchet

    int down_count = 0;
    int up_count = 0;
    for (int i = 0; i < 120; ++i) {
        const auto f = pinch.step(1.0 / 60.0, edge_cursor, true);
        if (f.action == sz::TouchAction::Down) ++down_count;
        if (f.action == sz::TouchAction::Up) ++up_count;
        if (f.action != sz::TouchAction::None) {
            CHECK(f.finger0.x >= win.left && f.finger0.x <= win.right);
            CHECK(f.finger1.x >= win.left && f.finger1.x <= win.right);
            CHECK(f.finger0.y >= win.top && f.finger0.y <= win.bottom);
            CHECK(f.finger1.y >= win.top && f.finger1.y <= win.bottom);
        }
    }

    // Must have ratcheted (at least 2 DOWN strokes and 1+ UP re-grip)
    CHECK(down_count >= 2);
    CHECK(up_count >= 1);

    // Regression test: over-scrolling past max zoom and releasing modifier MUST:
    //  1) immediately cancel queued ratchets (never start another DOWN after modifier release),
    //  2) emit stationary zero-velocity brake frames before UP (eliminates top-left touch-inertia fling!).
    sz::PinchController max_pinch(cfg);
    const sz::Rect browser{0, 100, 2560, 1440};
    const sz::PointD mid{1280.0, 720.0};
    CHECK(max_pinch.apply_wheel(12.0, mid, browser)); // Huge overscroll past max zoom
    sz::PinchFrame prev{};
    int stationary_before_up = 0;
    int downs_after_release = 0;
    bool released = false;
    bool finished_up = false;

    for (int i = 0; i < 80; ++i) {
        const bool mod_held = (i < 10);
        if (!mod_held) released = true;
        const auto f = max_pinch.step(1.0 / 60.0, mid, mod_held);
        if (released && f.action == sz::TouchAction::Down) {
            ++downs_after_release;
        }
        if (f.action == sz::TouchAction::Update && prev.action != sz::TouchAction::None &&
            f.finger0 == prev.finger0 && f.finger1 == prev.finger1) {
            ++stationary_before_up;
        } else if (f.action == sz::TouchAction::Update) {
            stationary_before_up = 0;
        }
        if (f.action == sz::TouchAction::Up) {
            // Must have zero-velocity stationary frames right before lifting!
            CHECK(stationary_before_up >= 2);
            if (released) {
                finished_up = true;
                break;
            }
        }
        if (f.action != sz::TouchAction::None) {
            prev = f;
        }
    }
    CHECK(downs_after_release == 0);
    CHECK(finished_up);
    CHECK(!max_pinch.has_contacts_down());
    CHECK(max_pinch.should_sleep());

    // Force release must guarantee clean UP if contacts are still down
    if (pinch.has_contacts_down()) {
        const auto rel = pinch.force_release();
        CHECK(rel.action == sz::TouchAction::Up);
    }
    CHECK(!pinch.has_contacts_down());
    CHECK(pinch.should_sleep());
}

void test_window_target_matcher() {
    const auto allowlist = sz::AppConfig::default_pinch_apps();

    sz::WindowTargetInfo chrome;
    chrome.valid = true;
    chrome.process_name = "chrome.exe";
    chrome.class_name = "chrome_renderwidgethosthwnd";
    CHECK(sz::WindowTargetMatcher::matches_pinch_target(chrome, allowlist));

    sz::WindowTargetInfo uwp_photos;
    uwp_photos.valid = true;
    uwp_photos.process_name = "photosapp.exe";
    uwp_photos.root_process_name = "applicationframehost.exe";
    uwp_photos.class_name = "windows.ui.core.corewindow";
    CHECK(sz::WindowTargetMatcher::matches_pinch_target(uwp_photos, allowlist));

    // Electron apps sharing Chrome_RenderWidgetHostHWND (Antigravity, ChatGPT/Codex, VS Code)
    // MUST NOT match lossless pinch so they fall back cleanly to Global Magnification!
    sz::WindowTargetInfo antigravity;
    antigravity.valid = true;
    antigravity.process_name = "antigravity.exe";
    antigravity.root_process_name = "antigravity.exe";
    antigravity.class_name = "chrome_renderwidgethosthwnd";
    CHECK(!sz::WindowTargetMatcher::matches_pinch_target(antigravity, allowlist));

    sz::WindowTargetInfo chatgpt;
    chatgpt.valid = true;
    chatgpt.process_name = "chatgpt.exe";
    chatgpt.root_process_name = "chatgpt.exe";
    chatgpt.class_name = "chrome_renderwidgethosthwnd";
    CHECK(!sz::WindowTargetMatcher::matches_pinch_target(chatgpt, allowlist));

    // Both Antigravity & ChatGPT/Codex MUST match the Tier-2 AppZoom vector allowlist
    const auto app_zoom_list = sz::AppConfig::default_app_zoom_apps();
    CHECK(sz::WindowTargetMatcher::matches_app_zoom_target(antigravity, app_zoom_list));
    CHECK(sz::WindowTargetMatcher::matches_app_zoom_target(chatgpt, app_zoom_list));
    CHECK(!sz::WindowTargetMatcher::matches_app_zoom_target(chrome, app_zoom_list));

    sz::WindowTargetInfo notepad;
    notepad.valid = true;
    notepad.process_name = "notepad.exe";
    notepad.class_name = "richeditd2dpt";
    CHECK(!sz::WindowTargetMatcher::matches_pinch_target(notepad, allowlist));
    CHECK(sz::WindowTargetMatcher::matches_app_zoom_target(notepad, app_zoom_list));

    sz::WindowTargetInfo desktop;
    desktop.valid = true;
    desktop.process_name = "explorer.exe";
    desktop.class_name = "workerw";
    CHECK(!sz::WindowTargetMatcher::matches_pinch_target(desktop, allowlist));
    CHECK(!sz::WindowTargetMatcher::matches_app_zoom_target(desktop, app_zoom_list));

    // Unified 6-step HybridAuto resolver checks:
    sz::AppConfig cfg;
    // Default smooth-first policy: Chrome -> LosslessPinch, Antigravity/Codex -> GlobalMagnifier (60/144Hz smooth!)
    CHECK(!cfg.enable_app_zoom);
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(chrome, cfg, true, true) ==
          sz::HybridRouteKind::LosslessPinch);
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(antigravity, cfg, true, true) ==
          sz::HybridRouteKind::GlobalMagnifier);
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(chatgpt, cfg, true, true) ==
          sz::HybridRouteKind::GlobalMagnifier);

    // When user opts in to enable_app_zoom + auto_detect_electron_app_zoom:
    cfg.enable_app_zoom = true;
    cfg.auto_detect_electron_app_zoom = true;
    // 1) Chrome -> still LosslessPinch
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(chrome, cfg, true, true) ==
          sz::HybridRouteKind::LosslessPinch);
    // 2) Unknown Electron client -> auto AppKeyZoom!
    sz::WindowTargetInfo unknown_electron;
    unknown_electron.valid = true;
    unknown_electron.process_name = "doubao.exe";
    unknown_electron.class_name = "chrome_renderwidgethosthwnd";
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(unknown_electron, cfg, true, true) ==
          sz::HybridRouteKind::AppKeyZoom);
    // 3) JetBrains / WeChat -> AppCtrlWheel
    sz::WindowTargetInfo idea;
    idea.valid = true;
    idea.process_name = "idea64.exe";
    idea.class_name = "sunawtframe";
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(idea, cfg, true, true) ==
          sz::HybridRouteKind::AppCtrlWheel);
    // 4) One-click tray override to mag_only_apps MUST override Electron auto-detect and Pinch!
    cfg.assign_app_override("doubao.exe", sz::AppConfig::AppRouteOverride::GlobalMagnifierOnly);
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(unknown_electron, cfg, true, true) ==
          sz::HybridRouteKind::GlobalMagnifier);
    cfg.assign_app_override("doubao.exe", sz::AppConfig::AppRouteOverride::CtrlWheelZoom);
    CHECK(sz::WindowTargetMatcher::resolve_hybrid_route(unknown_electron, cfg, true, true) ==
          sz::HybridRouteKind::AppCtrlWheel);
    CHECK(cfg.mag_only_apps.empty());
}

void test_app_zoom_controller() {
    sz::AppConfig cfg;
    cfg.app_zoom_min_interval_ms = 40.0;
    sz::AppZoomController ctrl(cfg);

    // Standard single wheel detent -> immediate +1 step
    CHECK(ctrl.feed_wheel(1.0, 100.0) == 1);
    // High-res touchpad fractional deltas (4 x 0.25 = 1.0)
    CHECK(ctrl.feed_wheel(0.25, 200.0) == 0);
    CHECK(ctrl.feed_wheel(0.25, 210.0) == 0);
    CHECK(ctrl.feed_wheel(0.25, 220.0) == 0);
    CHECK(ctrl.feed_wheel(0.25, 230.0) == 1);

    // Rate limit within min_interval_ms (40ms): holds in accumulator until next eligible tick
    CHECK(ctrl.feed_wheel(1.0, 240.0) == 0);
    CHECK(ctrl.feed_wheel(0.1, 280.0) == 1);

    // Direction reversal discards opposite fractional residue
    CHECK(ctrl.feed_wheel(0.6, 400.0) == 0);
    CHECK(ctrl.feed_wheel(-1.0, 460.0) == -1);

    // Stale fractional remainder decays after >350ms idle pause
    CHECK(ctrl.feed_wheel(0.7, 600.0) == 0);
    CHECK(ctrl.feed_wheel(0.5, 1100.0) == 0); // 0.7 decayed, only 0.5 remains
    CHECK(ctrl.feed_wheel(0.5, 1150.0) == 1);
}

void test_wheel_debouncer_and_cursor_deadzone() {
    sz::AppConfig cfg;
    cfg.wheel_debounce_ms = 20.0;
    cfg.wheel_reverse_debounce_ms = 70.0;
    sz::WheelDebouncer deb(cfg);

    // First click passes
    CHECK(deb.filter(120, 100.0) == 120);
    // Mechanical same-direction switch bounce at +8ms MUST be suppressed
    CHECK(deb.filter(120, 108.0) == 0);
    // Genuine second click at +30ms passes
    CHECK(deb.filter(120, 130.0) == 120);
    // Stray encoder reverse glitch at +20ms after UP MUST be suppressed
    CHECK(deb.filter(-120, 150.0) == 0);
    // Intentional 2nd consecutive opposite click overrides glitch filter immediately
    CHECK(deb.filter(-120, 175.0) == -120);
    // High-res touchpad fractional deltas (< 120) pass smoothly
    CHECK(deb.filter(-20, 185.0) == -20);
    CHECK(deb.filter(-25, 193.0) == -25);

    // Cursor micro-jitter deadzone in ZoomController
    sz::AppConfig zcfg;
    zcfg.follow_mode = sz::FollowMode::Proportional;
    zcfg.zoom_step = 2.0;
    zcfg.zoom_smooth_ms = 0.0;
    zcfg.pan_smooth_ms = 0.0;
    zcfg.cursor_deadzone_px = 4.0;
    sz::ZoomController zctrl(zcfg);
    const sz::Rect scr{0, 0, 2000, 1000};
    CHECK(zctrl.apply_wheel(1.0, {1000.0, 500.0}, scr, scr));
    const auto base = zctrl.step(1.0 / 60.0, {1000.0, 500.0}, scr, scr);
    CHECK(base.offset_x == 500 && base.offset_y == 250);

    // Tiny ±2px optical mouse jitter while resting hand MUST keep viewport rock-solid still!
    const auto jitter1 = zctrl.step(1.0 / 60.0, {1002.0, 502.0}, scr, scr);
    const auto jitter2 = zctrl.step(1.0 / 60.0, {998.0, 499.0}, scr, scr);
    CHECK(jitter1.offset_x == base.offset_x && jitter1.offset_y == base.offset_y);
    CHECK(jitter2.offset_x == base.offset_x && jitter2.offset_y == base.offset_y);

    // Real move past deadzone (>4px) immediately unlocks smooth tracking
    const auto moved = zctrl.step(1.0 / 60.0, {1020.0, 500.0}, scr, scr);
    CHECK(moved.offset_x == 510);

    // Fixed mode anchor MUST ignore finger-on-wheel micro-tremor within cursor_deadzone_px across wheel notches
    sz::AppConfig fcfg;
    fcfg.follow_mode = sz::FollowMode::Fixed;
    fcfg.zoom_step = 1.5;
    fcfg.zoom_smooth_ms = 0.0;
    fcfg.pan_smooth_ms = 0.0;
    fcfg.cursor_deadzone_px = 6.0;
    sz::ZoomController fctrl(fcfg);
    CHECK(fctrl.apply_wheel(1.0, {1000.0, 500.0}, scr, scr));
    const auto f0 = fctrl.step(1.0 / 60.0, {1000.0, 500.0}, scr, scr);
    // Slight 3px finger shake while scrolling 2nd notch must stay anchored to (1000, 500)
    CHECK(fctrl.apply_wheel(1.0, {1003.0, 498.0}, scr, scr));
    const auto f1 = fctrl.step(1.0 / 60.0, {1003.0, 498.0}, scr, scr);
    const double expected_ox = 1000.0 * (1.0 - 1.0 / 2.25);
    const double expected_oy = 500.0 * (1.0 - 1.0 / 2.25);
    CHECK(std::abs(static_cast<double>(f1.offset_xf) - expected_ox) < 0.05);
    CHECK(std::abs(static_cast<double>(f1.offset_yf) - expected_oy) < 0.05);
    (void)f0;

    // Magnification API least-squares stabilizer must drastically reduce sawtooth cursor jitter at high zoom
    sz::AppConfig mcfg;
    mcfg.follow_mode = sz::FollowMode::Proportional;
    mcfg.zoom_step = 4.0;
    mcfg.zoom_smooth_ms = 75.0;
    mcfg.pan_smooth_ms = 45.0;
    sz::ZoomController mctrl(mcfg);
    const sz::Rect scr2k{0, 0, 2560, 1440};
    const sz::PointD pt{1437.0, 619.0};
    CHECK(mctrl.apply_wheel(1.0, pt, scr2k, scr2k));
    double max_naive_err = 0.0;
    double max_stab_err = 0.0;
    for (int i = 0; i < 45; ++i) {
        const auto tf = mctrl.step(1.0 / 60.0, pt, scr2k, scr2k);
        const double naive_err = std::hypot((pt.x - tf.offset_x) * tf.zoom - pt.x,
                                            (pt.y - tf.offset_y) * tf.zoom - pt.y);
        const double stab_err = std::hypot((pt.x - tf.mag_offset_x) * tf.mag_zoom - pt.x,
                                           (pt.y - tf.mag_offset_y) * tf.mag_zoom - pt.y);
        max_naive_err = std::max(max_naive_err, naive_err);
        max_stab_err = std::max(max_stab_err, stab_err);
    }
    CHECK(max_stab_err < max_naive_err);
    CHECK(max_stab_err < 1.2);

    // Menu mask check: Ctrl+Alt must NEVER inject synthetic keystrokes (prevents MouseVanish cursor flicker)
    CHECK(!sz::TriggerBinding::preset_ctrl_alt().needs_menu_mask());
    CHECK(!sz::TriggerBinding::preset_ctrl_win().needs_menu_mask());
    CHECK(!sz::TriggerBinding::preset_ctrl_shift().needs_menu_mask());
    CHECK(sz::TriggerBinding::preset_alt().needs_menu_mask());
    CHECK(sz::TriggerBinding::preset_win().needs_menu_mask());
}

void test_config_roundtrip_and_sanitization() {
    sz::AppConfig cfg;
    CHECK(cfg.language == sz::UiLanguage::English);
    CHECK(cfg.global_backend == sz::GlobalZoomBackend::DxgiGpu);
    CHECK(std::abs(cfg.gpu_sharpen_strength - 0.75) < 1e-6);

    cfg.language = sz::UiLanguage::Chinese;
    cfg.zoom_mode = sz::ZoomMode::LosslessPinch;
    cfg.global_backend = sz::GlobalZoomBackend::Magnification;
    cfg.gpu_sharpen_strength = 1.8; // should clamp to 1.0
    cfg.pinch_zoom_step = 1.35;
    cfg.pinch_smooth_ms = 55.0;
    cfg.pinch_release_delay_ms = 240.0;
    cfg.pinch_apps = {"chrome.exe", "customviewer.exe"};
    cfg.enable_app_zoom = true;
    cfg.auto_detect_electron_app_zoom = true;
    cfg.app_zoom_min_interval_ms = 55.0;
    cfg.app_zoom_apps = {"antigravity.exe", "chatgpt.exe"};
    cfg.ctrl_wheel_apps = {"idea64.exe", "wechat.exe"};
    cfg.mag_only_apps = {"game.exe"};
    cfg.wheel_debounce_ms = 25.0;
    cfg.wheel_reverse_debounce_ms = 90.0;
    cfg.cursor_deadzone_px = 4.5;
    cfg.max_zoom = 999.0;
    cfg.zoom_smooth_ms = -10.0;
    cfg.follow_mode = sz::FollowMode::EdgePush;
    cfg.trigger = sz::TriggerBinding::preset_xbutton1();
    cfg.bitmap_smoothing = true;
    cfg.log_level = sz::LogLevel::Debug;

    const std::string ini = sz::ConfigStore::serialize_ini(cfg);
    const sz::AppConfig parsed = sz::ConfigStore::parse_ini(ini);

    CHECK(parsed.language == sz::UiLanguage::Chinese);
    CHECK(parsed.zoom_mode == sz::ZoomMode::LosslessPinch);
    CHECK(sz::format_trigger_display(sz::TriggerBinding::preset_xbutton1(), sz::UiLanguage::English) ==
          "Mouse Side 1 (Back)");
    CHECK(sz::format_trigger_display(sz::TriggerBinding::preset_xbutton1(), sz::UiLanguage::Chinese) ==
          "鼠标侧键1(后退)");
    CHECK(parsed.global_backend == sz::GlobalZoomBackend::Magnification);
    CHECK(std::abs(parsed.gpu_sharpen_strength - 1.0) < 1e-3);
    CHECK(std::abs(parsed.pinch_zoom_step - 1.35) < 1e-3);
    CHECK(std::abs(parsed.pinch_smooth_ms - 55.0) < 1e-3);
    CHECK(std::abs(parsed.pinch_release_delay_ms - 240.0) < 1e-3);
    CHECK(parsed.pinch_apps.size() == 2);
    CHECK(parsed.pinch_apps[1] == "customviewer.exe");
    CHECK(parsed.enable_app_zoom == true);
    CHECK(parsed.auto_detect_electron_app_zoom == true);
    CHECK(std::abs(parsed.app_zoom_min_interval_ms - 55.0) < 1e-3);
    CHECK(parsed.app_zoom_apps.size() == 2);
    CHECK(parsed.app_zoom_apps[0] == "antigravity.exe");
    CHECK(parsed.ctrl_wheel_apps.size() == 2);
    CHECK(parsed.ctrl_wheel_apps[1] == "wechat.exe");
    CHECK(parsed.mag_only_apps.size() == 1);
    CHECK(parsed.mag_only_apps[0] == "game.exe");
    CHECK(std::abs(parsed.wheel_debounce_ms - 25.0) < 1e-3);
    CHECK(std::abs(parsed.wheel_reverse_debounce_ms - 90.0) < 1e-3);
    CHECK(std::abs(parsed.cursor_deadzone_px - 4.5) < 1e-3);
    CHECK(std::abs(parsed.max_zoom - 32.0) < 1e-6);
    CHECK(std::abs(parsed.zoom_smooth_ms - 0.0) < 1e-6);
    CHECK(parsed.follow_mode == sz::FollowMode::EdgePush);
    CHECK(parsed.trigger == sz::TriggerBinding::preset_xbutton1());

    // Custom trigger binding parsing & formatting (keyboard combos + mouse side buttons + invalid rejection)
    sz::TriggerBinding tb{};
    CHECK(sz::parse_trigger_binding("xbutton2", tb) && tb == sz::TriggerBinding::preset_xbutton2());
    CHECK(sz::parse_trigger_binding("ctrl+xbutton1", tb) && tb.ctrl && tb.uses_xbutton1() && !tb.alt);
    CHECK(sz::format_trigger_config(tb) == "ctrl+xbutton1");
    CHECK(sz::parse_trigger_binding("alt+space", tb) && tb.alt && tb.extra_vk == 0x20);
    CHECK(sz::parse_trigger_binding("capslock", tb) && !tb.ctrl && tb.extra_vk == 0x14);
    CHECK(sz::parse_trigger_binding("f8", tb) && tb.extra_vk == 0x77);
    CHECK(sz::parse_trigger_binding("vk_0xc0", tb) && tb.extra_vk == 0xC0);
    CHECK(!sz::parse_trigger_binding("", tb));
    CHECK(!sz::parse_trigger_binding("not_a_key", tb));
    CHECK(sz::AppConfig{}.bitmap_smoothing == false);
    CHECK(parsed.bitmap_smoothing == true);
    CHECK(parsed.log_level == sz::LogLevel::Debug);

    // AutoDisable config defaults (including Apex Legends), normalization, INI roundtrip, and process watcher
    sz::AppConfig ad_def;
    CHECK(ad_def.enable_auto_disable == true);
    CHECK(!sz::ProcessWatcher::find_matching_process({"R5Apex.exe"}, ad_def.auto_disable_apps).empty());
    CHECK(!sz::ProcessWatcher::find_matching_process({"r5apex_dx12.exe"}, ad_def.auto_disable_apps).empty());
    CHECK(sz::ProcessWatcher::find_matching_process({"notepad.exe", "chrome.exe"}, ad_def.auto_disable_apps).empty());

    CHECK(sz::AppConfig::normalize_process_entry("r5apex") == "r5apex.exe");
    CHECK(sz::AppConfig::normalize_process_entry("\"C:\\Games\\Apex\\R5Apex_DX12.EXE\"") == "r5apex_dx12.exe");
    CHECK(sz::AppConfig::normalize_process_entry("  Valorant-Win64-Shipping.exe  ") == "valorant-win64-shipping.exe");
    CHECK(sz::AppConfig::normalize_process_entry("   ").empty());

    ad_def.enable_auto_disable = false;
    ad_def.auto_disable_apps = {"r5apex.exe", "customgame.exe"};
    const sz::AppConfig ad_parsed = sz::ConfigStore::parse_ini(sz::ConfigStore::serialize_ini(ad_def));
    CHECK(ad_parsed.enable_auto_disable == false);
    CHECK(ad_parsed.auto_disable_apps.size() == 2);
    CHECK(ad_parsed.auto_disable_apps[1] == "customgame.exe");

    // Live Toolhelp32 process enumeration self-check (never uses OpenProcess)
    const auto live_procs = sz::ProcessWatcher::enumerate_running_processes();
    CHECK(!live_procs.empty());
    CHECK(sz::ProcessWatcher::find_matching_process(live_procs, {"smoothzoom_tests.exe"}) == "smoothzoom_tests.exe");
}

void test_logger_rotation() {
    const auto temp_dir = std::filesystem::temp_directory_path() / "smoothzoom_test_logs";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);

    const auto log_file = temp_dir / "test.log";
    CHECK(sz::Logger::instance().init(log_file, sz::LogLevel::Info, 16, 2));

    const std::string payload(512, 'A');
    for (int i = 0; i < 50; ++i) {
        SZ_LOG_INFO("Test", "Entry #{}: {}", i, payload);
    }
    sz::Logger::instance().shutdown();

    CHECK(std::filesystem::exists(log_file));
    CHECK(std::filesystem::exists(temp_dir / "test.1.log"));

    std::filesystem::remove_all(temp_dir, ec);
}

} // namespace

int main() {
    test_proportional_cursor_anchoring();
    test_multimonitor_negative_coordinates();
    test_centered_and_edge_push_modes();
    test_frame_rate_independence();
    test_pinch_controller_cursor_anchor_and_bounds();
    test_pinch_boundary_ratchet_and_edge_clamping();
    test_window_target_matcher();
    test_app_zoom_controller();
    test_wheel_debouncer_and_cursor_deadzone();
    test_config_roundtrip_and_sanitization();
    test_logger_rotation();

    if (g_failures == 0) {
        std::cout << "ALL SMOOTHZOOM CORE TESTS PASSED!\n";
        return 0;
    }
    std::cerr << g_failures << " test assertion(s) failed.\n";
    return 1;
}

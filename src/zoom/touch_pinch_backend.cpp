#include "zoom/touch_pinch_backend.hpp"

#include "core/logger.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>

namespace sz {

namespace {

template <typename Fn>
Fn load_proc(HMODULE mod, const char* symbol) noexcept {
    FARPROC proc = GetProcAddress(mod, symbol);
    Fn fn = nullptr;
    if (proc) {
        std::memcpy(&fn, &proc, sizeof(fn));
    }
    return fn;
}

constexpr LONG kContactHalfSize = 4;

void fill_touch_contact(POINTER_TOUCH_INFO& info,
                        UINT32 pointer_id,
                        PointI pt,
                        POINTER_FLAGS flags,
                        UINT32 pressure) noexcept {
    std::memset(&info, 0, sizeof(info));
    info.pointerInfo.pointerType = PT_TOUCH;
    info.pointerInfo.pointerId = pointer_id;
    info.pointerInfo.ptPixelLocation.x = pt.x;
    info.pointerInfo.ptPixelLocation.y = pt.y;
    info.pointerInfo.pointerFlags = flags;
    info.touchFlags = TOUCH_FLAG_NONE;
    info.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
    info.rcContact.left = pt.x - kContactHalfSize;
    info.rcContact.top = pt.y - kContactHalfSize;
    info.rcContact.right = pt.x + kContactHalfSize;
    info.rcContact.bottom = pt.y + kContactHalfSize;
    info.pressure = pressure;
}

POINTER_FLAGS flags_for_action(TouchAction action) noexcept {
    switch (action) {
        case TouchAction::Down:
            return POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        case TouchAction::Update:
            return POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        case TouchAction::Up:
            return POINTER_FLAG_UP;
        case TouchAction::None:
            break;
    }
    return POINTER_FLAG_NONE;
}

} // namespace

struct TouchPinchBackend::Impl {
    using CreateSyntheticFn = HSYNTHETICPOINTERDEVICE(WINAPI*)(POINTER_INPUT_TYPE, ULONG, POINTER_FEEDBACK_MODE);
    using InjectSyntheticFn = BOOL(WINAPI*)(HSYNTHETICPOINTERDEVICE, const POINTER_TYPE_INFO*, UINT32);
    using DestroySyntheticFn = VOID(WINAPI*)(HSYNTHETICPOINTERDEVICE);

    using InitTouchInjFn = BOOL(WINAPI*)(UINT32, DWORD);
    using InjectTouchFn = BOOL(WINAPI*)(UINT32, const POINTER_TOUCH_INFO*);

    bool use_synthetic_api = false;
    HSYNTHETICPOINTERDEVICE synthetic_device = nullptr;

    CreateSyntheticFn CreateSyntheticPointerDeviceFn = nullptr;
    InjectSyntheticFn InjectSyntheticPointerInputFn = nullptr;
    DestroySyntheticFn DestroySyntheticPointerDeviceFn = nullptr;

    InitTouchInjFn InitializeTouchInjectionFn = nullptr;
    InjectTouchFn InjectTouchInputFn = nullptr;
};

TouchPinchBackend::~TouchPinchBackend() {
    shutdown();
}

bool TouchPinchBackend::initialize() {
    if (available_) {
        return true;
    }

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) {
        SZ_LOG_ERROR("TouchPinch", "GetModuleHandleW(user32.dll) failed");
        return false;
    }

    auto* impl = new Impl();
    impl->CreateSyntheticPointerDeviceFn = load_proc<Impl::CreateSyntheticFn>(user32, "CreateSyntheticPointerDevice");
    impl->InjectSyntheticPointerInputFn = load_proc<Impl::InjectSyntheticFn>(user32, "InjectSyntheticPointerInput");
    impl->DestroySyntheticPointerDeviceFn = load_proc<Impl::DestroySyntheticFn>(user32, "DestroySyntheticPointerDevice");
    impl->InitializeTouchInjectionFn = load_proc<Impl::InitTouchInjFn>(user32, "InitializeTouchInjection");
    impl->InjectTouchInputFn = load_proc<Impl::InjectTouchFn>(user32, "InjectTouchInput");

    // 1. Prefer modern Windows 10 1809+ Synthetic Pointer Device API
    if (impl->CreateSyntheticPointerDeviceFn &&
        impl->InjectSyntheticPointerInputFn &&
        impl->DestroySyntheticPointerDeviceFn) {
        impl->synthetic_device = impl->CreateSyntheticPointerDeviceFn(PT_TOUCH, 2, POINTER_FEEDBACK_NONE);
        if (impl->synthetic_device != nullptr) {
            impl->use_synthetic_api = true;
            impl_ = impl;
            available_ = true;
            consecutive_failures_ = 0;
            SZ_LOG_INFO("TouchPinch", "Initialized Windows Synthetic Pointer Device (PT_TOUCH, 2 contacts, feedback=none)");
            return true;
        }
        SZ_LOG_WARN("TouchPinch",
                    "CreateSyntheticPointerDevice failed (error={}); trying InitializeTouchInjection fallback",
                    GetLastError());
    }

    // 2. Fallback to Win8+ InitializeTouchInjection
    if (impl->InitializeTouchInjectionFn && impl->InjectTouchInputFn) {
        if (impl->InitializeTouchInjectionFn(2, TOUCH_FEEDBACK_NONE)) {
            impl->use_synthetic_api = false;
            impl_ = impl;
            available_ = true;
            consecutive_failures_ = 0;
            SZ_LOG_INFO("TouchPinch", "Initialized Windows Touch Injection fallback (2 contacts, feedback=none)");
            return true;
        }
        SZ_LOG_WARN("TouchPinch", "InitializeTouchInjection failed (error={})", GetLastError());
    }

    delete impl;
    available_ = false;
    SZ_LOG_WARN("TouchPinch", "Lossless touch pinch backend unavailable; will fall back to Magnification API");
    return false;
}

void TouchPinchBackend::shutdown() {
    if (!impl_) {
        available_ = false;
        return;
    }

    if (impl_->use_synthetic_api && impl_->synthetic_device && impl_->DestroySyntheticPointerDeviceFn) {
        impl_->DestroySyntheticPointerDeviceFn(impl_->synthetic_device);
        impl_->synthetic_device = nullptr;
    }

    delete impl_;
    impl_ = nullptr;
    available_ = false;
    SZ_LOG_INFO("TouchPinch", "Touch pinch backend shut down");
}

bool TouchPinchBackend::inject(const PinchFrame& frame) {
    if (!available_ || !impl_ || frame.action == TouchAction::None) {
        return frame.action == TouchAction::None;
    }

    const POINTER_FLAGS flags = flags_for_action(frame.action);
    const UINT32 pressure = (frame.action == TouchAction::Up) ? 0 : 512;

    BOOL ok = FALSE;
    if (impl_->use_synthetic_api) {
        POINTER_TYPE_INFO inputs[2]{};
        inputs[0].type = PT_TOUCH;
        fill_touch_contact(inputs[0].touchInfo, 0, frame.finger0, flags, pressure);
        inputs[1].type = PT_TOUCH;
        fill_touch_contact(inputs[1].touchInfo, 1, frame.finger1, flags, pressure);
        ok = impl_->InjectSyntheticPointerInputFn(impl_->synthetic_device, inputs, 2);
    } else {
        POINTER_TOUCH_INFO contacts[2]{};
        fill_touch_contact(contacts[0], 0, frame.finger0, flags, pressure);
        fill_touch_contact(contacts[1], 1, frame.finger1, flags, pressure);
        ok = impl_->InjectTouchInputFn(2, contacts);
    }

    if (!ok) {
        ++consecutive_failures_;
        if (consecutive_failures_ == 1 || (consecutive_failures_ % 30) == 0) {
            SZ_LOG_WARN("TouchPinch",
                        "Touch injection failed (action={}, f0=({},{}), f1=({},{}), err={}, streak={})",
                        static_cast<int>(frame.action),
                        frame.finger0.x, frame.finger0.y,
                        frame.finger1.x, frame.finger1.y,
                        GetLastError(),
                        consecutive_failures_);
        }
        return false;
    }

    if (consecutive_failures_ > 0) {
        SZ_LOG_INFO("TouchPinch", "Touch injection recovered after {} failure(s)", consecutive_failures_);
        consecutive_failures_ = 0;
    }
    return true;
}

std::string_view TouchPinchBackend::name() const noexcept {
    if (!impl_) return "Touch Pinch (Uninitialized)";
    return impl_->use_synthetic_api ? "Windows Synthetic Pointer (PT_TOUCH)" : "Windows Touch Injection (PT_TOUCH)";
}

} // namespace sz

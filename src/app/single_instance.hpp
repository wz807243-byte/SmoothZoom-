#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace sz {

class SingleInstanceGuard {
public:
    explicit SingleInstanceGuard(const wchar_t* mutex_name) noexcept {
        mutex_ = CreateMutexW(nullptr, FALSE, mutex_name);
        if (mutex_ != nullptr) {
            already_running_ = (GetLastError() == ERROR_ALREADY_EXISTS);
        }
    }

    ~SingleInstanceGuard() {
        if (mutex_ != nullptr) {
            CloseHandle(mutex_);
            mutex_ = nullptr;
        }
    }

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    bool is_already_running() const noexcept { return already_running_; }
    bool is_valid() const noexcept { return mutex_ != nullptr; }

private:
    HANDLE mutex_ = nullptr;
    bool already_running_ = false;
};

} // namespace sz

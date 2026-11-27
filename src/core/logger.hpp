#pragma once

#include "core/types.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

namespace sz {

class Logger {
public:
    static Logger& instance() noexcept;

    bool init(const std::filesystem::path& log_file_path,
              LogLevel min_level = LogLevel::Info,
              std::size_t max_file_size_kb = 1024,
              std::size_t max_files = 5);

    void configure(LogLevel min_level, std::size_t max_file_size_kb, std::size_t max_files);
    void shutdown();
    void flush();

    bool should_log(LogLevel level) const noexcept {
        return static_cast<int>(level) >= min_level_.load(std::memory_order_relaxed);
    }

    void write_raw(LogLevel level, std::string_view tag, std::string_view message);

    template <typename... Args>
    void log(LogLevel level, std::string_view tag, std::format_string<Args...> fmt, Args&&... args) {
        if (!should_log(level)) {
            return;
        }
        try {
            std::string formatted = std::format(fmt, std::forward<Args>(args)...);
            write_raw(level, tag, formatted);
        } catch (...) {
            write_raw(level, tag, "<log format error>");
        }
    }

    std::filesystem::path log_directory() const;
    std::filesystem::path log_file_path() const;

private:
    Logger() = default;
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    void rotate_if_needed_locked(std::size_t incoming_bytes);
    bool open_stream_locked();
    static std::string format_timestamp();
    static std::string_view level_label(LogLevel level) noexcept;

    mutable std::mutex mutex_;
    std::atomic<int> min_level_{static_cast<int>(LogLevel::Info)};
    std::filesystem::path log_path_;
    std::ofstream stream_;
    std::size_t current_size_ = 0;
    std::size_t max_file_size_bytes_ = 1024 * 1024;
    std::size_t max_files_ = 5;
    bool initialized_ = false;
};

#define SZ_LOG_TRACE(tag, ...) ::sz::Logger::instance().log(::sz::LogLevel::Trace, (tag), __VA_ARGS__)
#define SZ_LOG_DEBUG(tag, ...) ::sz::Logger::instance().log(::sz::LogLevel::Debug, (tag), __VA_ARGS__)
#define SZ_LOG_INFO(tag, ...)  ::sz::Logger::instance().log(::sz::LogLevel::Info,  (tag), __VA_ARGS__)
#define SZ_LOG_WARN(tag, ...)  ::sz::Logger::instance().log(::sz::LogLevel::Warn,  (tag), __VA_ARGS__)
#define SZ_LOG_ERROR(tag, ...) ::sz::Logger::instance().log(::sz::LogLevel::Error, (tag), __VA_ARGS__)
#define SZ_LOG_FATAL(tag, ...) ::sz::Logger::instance().log(::sz::LogLevel::Fatal, (tag), __VA_ARGS__)

} // namespace sz

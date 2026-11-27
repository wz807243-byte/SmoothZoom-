#include "core/logger.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace sz {

namespace {

std::uint64_t current_thread_id() noexcept {
#ifdef _WIN32
    return static_cast<std::uint64_t>(GetCurrentThreadId());
#else
    return static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}

} // namespace

Logger& Logger::instance() noexcept {
    static Logger inst;
    return inst;
}

Logger::~Logger() {
    shutdown();
}

bool Logger::init(const std::filesystem::path& log_file_path,
                  LogLevel min_level,
                  std::size_t max_file_size_kb,
                  std::size_t max_files) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (stream_.is_open()) {
        stream_.flush();
        stream_.close();
    }

    log_path_ = log_file_path;
    min_level_.store(static_cast<int>(min_level), std::memory_order_relaxed);
    max_file_size_bytes_ = std::max<std::size_t>(max_file_size_kb, 16) * 1024;
    max_files_ = std::clamp<std::size_t>(max_files, 1, 50);

    std::error_code ec;
    if (log_path_.has_parent_path()) {
        std::filesystem::create_directories(log_path_.parent_path(), ec);
        if (ec) {
            initialized_ = false;
            return false;
        }
    }

    initialized_ = open_stream_locked();
    return initialized_;
}

void Logger::configure(LogLevel min_level, std::size_t max_file_size_kb, std::size_t max_files) {
    std::lock_guard<std::mutex> lock(mutex_);
    min_level_.store(static_cast<int>(min_level), std::memory_order_relaxed);
    max_file_size_bytes_ = std::max<std::size_t>(max_file_size_kb, 16) * 1024;
    max_files_ = std::clamp<std::size_t>(max_files, 1, 50);
}

void Logger::shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stream_.is_open()) {
        stream_.flush();
        stream_.close();
    }
    initialized_ = false;
}

void Logger::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stream_.is_open()) {
        stream_.flush();
    }
}

void Logger::write_raw(LogLevel level, std::string_view tag, std::string_view message) {
    if (!should_log(level)) {
        return;
    }

    const std::string line = std::format("{} [{}] [T:{:05}] [{}] {}\n",
                                         format_timestamp(),
                                         level_label(level),
                                         current_thread_id(),
                                         tag,
                                         message);

    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || !stream_.is_open()) {
        return;
    }

    rotate_if_needed_locked(line.size());
    if (!stream_.is_open()) {
        return;
    }

    stream_.write(line.data(), static_cast<std::streamsize>(line.size()));
    current_size_ += line.size();

    // Flush immediately on Info and above so logs are never lost on sudden termination;
    // trace/debug stay buffered for minimal disk overhead.
    if (level >= LogLevel::Info) {
        stream_.flush();
    }
}

std::filesystem::path Logger::log_directory() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return log_path_.parent_path();
}

std::filesystem::path Logger::log_file_path() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return log_path_;
}

bool Logger::open_stream_locked() {
    std::error_code ec;
    current_size_ = std::filesystem::exists(log_path_, ec)
                        ? static_cast<std::size_t>(std::filesystem::file_size(log_path_, ec))
                        : 0;

    stream_.open(log_path_, std::ios::out | std::ios::app | std::ios::binary);
    return stream_.is_open();
}

void Logger::rotate_if_needed_locked(std::size_t incoming_bytes) {
    if (current_size_ + incoming_bytes <= max_file_size_bytes_) {
        return;
    }

    stream_.flush();
    stream_.close();

    std::error_code ec;
    const auto make_rotated_path = [&](std::size_t index) {
        std::filesystem::path dir = log_path_.parent_path();
        std::string stem = log_path_.stem().string();
        std::string ext = log_path_.extension().string();
        return dir / std::format("{}.{}{}", stem, index, ext);
    };

    // Remove the oldest rotated file
    std::filesystem::remove(make_rotated_path(max_files_), ec);

    // Shift N-1 -> N ... 1 -> 2
    for (std::size_t i = max_files_; i > 1; --i) {
        auto src = make_rotated_path(i - 1);
        auto dst = make_rotated_path(i);
        if (std::filesystem::exists(src, ec)) {
            std::filesystem::rename(src, dst, ec);
        }
    }

    // Move active log -> .1
    if (std::filesystem::exists(log_path_, ec)) {
        std::filesystem::rename(log_path_, make_rotated_path(1), ec);
    }

    current_size_ = 0;
    stream_.open(log_path_, std::ios::out | std::ios::trunc | std::ios::binary);
}

std::string Logger::format_timestamp() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t t = system_clock::to_time_t(now);

    std::tm local_tm{};
#ifdef _WIN32
    localtime_s(&local_tm, &t);
#else
    localtime_r(&t, &local_tm);
#endif

    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03}",
                       local_tm.tm_year + 1900,
                       local_tm.tm_mon + 1,
                       local_tm.tm_mday,
                       local_tm.tm_hour,
                       local_tm.tm_min,
                       local_tm.tm_sec,
                       static_cast<int>(ms.count()));
}

std::string_view Logger::level_label(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
    }
    return "INFO ";
}

} // namespace sz

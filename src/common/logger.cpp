#include "common/logger.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace desklink {

namespace {
const char* level_str(LogLevel lvl) {
    switch (lvl) {
    case LogLevel::Trace: return "TRACE";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info:  return "INFO ";
    case LogLevel::Warn:  return "WARN ";
    case LogLevel::Error: return "ERROR";
    }
    return "INFO ";
}

std::string now_timestamp() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto t = system_clock::to_time_t(now);
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    std::tm tm_val{};
    localtime_s(&tm_val, &t);
    std::ostringstream oss;
    oss << std::put_time(&tm_val, "%H:%M:%S") << '.'
        << std::setw(3) << std::setfill('0') << ms.count();
    return oss.str();
}
} // namespace

Logger& Logger::instance() {
    static Logger inst;
    return inst;
}

void Logger::set_level(LogLevel lvl) {
    std::lock_guard<std::mutex> lock(mutex_);
    min_level_ = lvl;
}

LogLevel Logger::level() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return min_level_;
}

void Logger::set_file_output(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_stream_.is_open()) {
        file_stream_.flush();
        file_stream_.close();
    }
    file_path_ = path;
    file_bytes_ = 0;
    flush_counter_ = 0;
    if (!file_path_.empty()) {
        std::error_code ec;
        const auto sz = std::filesystem::file_size(file_path_, ec);
        if (!ec) file_bytes_ = static_cast<size_t>(sz);
        file_stream_.open(file_path_, std::ios::app);
    }
}

void Logger::set_console_output(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    console_enabled_ = enabled;
}

void Logger::log(LogLevel lvl, const std::string& msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(lvl) < static_cast<int>(min_level_)) {
        return;
    }

    const unsigned long tid = static_cast<unsigned long>(GetCurrentThreadId());
    const std::string formatted = "[tid=" + std::to_string(tid) + "] " + msg;

    LogEntry entry{now_timestamp(), lvl, formatted};
    if (ring_.size() >= kMaxEntries) {
        ring_.pop_front();
    }
    ring_.push_back(entry);

    if (console_enabled_) {
        std::fprintf(stderr, "[%s] [%s] %s\n", entry.timestamp.c_str(), level_str(lvl), formatted.c_str());
    }
    if (!file_path_.empty()) {
        if (!file_stream_.is_open()) {
            file_stream_.open(file_path_, std::ios::app);
        }
        if (file_stream_) {
            const std::string line = '[' + entry.timestamp + "] [" + level_str(lvl) + "] " + formatted + '\n';
            file_stream_.write(line.data(), static_cast<std::streamsize>(line.size()));
            file_bytes_ += line.size();
            ++flush_counter_;
            if (lvl >= LogLevel::Warn || (flush_counter_ & 15u) == 0u) {
                file_stream_.flush();
            }
            constexpr size_t kMaxLogBytes = 32u * 1024u * 1024u;
            if (file_bytes_ >= kMaxLogBytes) {
                file_stream_.flush();
                file_stream_.close();
                std::error_code ec;
                std::filesystem::rename(file_path_, file_path_ + ".prev", ec);
                if (ec) {
                    std::filesystem::remove(file_path_ + ".prev", ec);
                    std::filesystem::rename(file_path_, file_path_ + ".prev", ec);
                }
                file_bytes_ = 0;
                file_stream_.open(file_path_, std::ios::trunc);
            }
        }
    }
}

std::vector<LogEntry> Logger::recent_entries(size_t max_count) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ring_.size() <= max_count) {
        return {ring_.begin(), ring_.end()};
    }
    return {ring_.end() - static_cast<std::ptrdiff_t>(max_count), ring_.end()};
}

void Logger::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    ring_.clear();
}

void log_trace(const std::string& msg) { Logger::instance().log(LogLevel::Trace, msg); }
void log_debug(const std::string& msg) { Logger::instance().log(LogLevel::Debug, msg); }
void log_info(const std::string& msg)  { Logger::instance().log(LogLevel::Info, msg); }
void log_warn(const std::string& msg)  { Logger::instance().log(LogLevel::Warn, msg); }
void log_error(const std::string& msg) { Logger::instance().log(LogLevel::Error, msg); }

} // namespace desklink

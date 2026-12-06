#include "common/logger.h"

#include <chrono>
#include <cstdio>
#include <ctime>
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
    file_path_ = path;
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

    LogEntry entry{now_timestamp(), lvl, msg};
    if (ring_.size() >= kMaxEntries) {
        ring_.pop_front();
    }
    ring_.push_back(entry);

    if (console_enabled_) {
        std::fprintf(stderr, "[%s] [%s] %s\n", entry.timestamp.c_str(), level_str(lvl), msg.c_str());
    }
    if (!file_path_.empty()) {
        std::ofstream ofs(file_path_, std::ios::app);
        if (ofs) {
            ofs << '[' << entry.timestamp << "] [" << level_str(lvl) << "] " << msg << '\n';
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

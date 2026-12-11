#pragma once

#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace desklink {

enum class LogLevel {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4
};

struct LogEntry {
    std::string timestamp;
    LogLevel level;
    std::string message;
};

class Logger {
public:
    static Logger& instance();

    void set_level(LogLevel lvl);
    LogLevel level() const;
    void set_file_output(const std::string& path);
    void set_console_output(bool enabled);

    void log(LogLevel lvl, const std::string& msg);
    std::vector<LogEntry> recent_entries(size_t max_count = 300) const;
    void clear();

private:
    Logger() = default;
    mutable std::mutex mutex_;
    LogLevel min_level_ = LogLevel::Info;
    bool console_enabled_ = false;
    std::string file_path_;
    std::ofstream file_stream_;
    size_t file_bytes_ = 0;
    uint32_t flush_counter_ = 0;
    std::deque<LogEntry> ring_;
    static constexpr size_t kMaxEntries = 1000;
};

void log_trace(const std::string& msg);
void log_debug(const std::string& msg);
void log_info(const std::string& msg);
void log_warn(const std::string& msg);
void log_error(const std::string& msg);

} // namespace desklink

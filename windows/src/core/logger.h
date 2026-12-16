#pragma once

#include <windows.h>
#include <deque>
#include <fstream>
#include <filesystem>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <chrono>
#include <cstdio>

namespace tetherxdr {

class Logger {
public:
    static Logger& Instance() {
        static Logger inst;
        return inst;
    }

    void Init(const std::wstring& logPath) {
        std::lock_guard<std::mutex> lk(mu_);
        if (file_.is_open()) file_.close();
        path_ = logPath;
        OpenFile();
    }

    void Log(const char* level, const std::string& msg) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char prefix[64];
        std::snprintf(prefix, sizeof(prefix), "%02u:%02u:%02u.%03u [%s] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level);
        constexpr size_t kMaxMessageBytes = 64 * 1024;
        std::string line = std::string(prefix) + msg.substr(0, kMaxMessageBytes);

        std::lock_guard<std::mutex> lk(mu_);
        ring_.push_back(line);
        if (ring_.size() > 200) ring_.pop_front();
        if (file_.is_open()) {
            if (file_bytes_ + line.size() + 1 > kMaxFileBytes) RotateFile();
            if (file_.is_open() && file_bytes_ + line.size() + 1 <= kMaxFileBytes) {
                file_ << line << "\n";
                file_bytes_ += line.size() + 1;
            }
            const auto now = std::chrono::steady_clock::now();
            if (level[0] != 'I' || now - last_flush_ >= std::chrono::seconds(1)) {
                file_.flush();
                last_flush_ = now;
            }
        }
        OutputDebugStringA((line + "\n").c_str());
    }

    std::vector<std::string> GetRecentLines(size_t maxCount = 60) {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<std::string> out;
        size_t start = ring_.size() > maxCount ? ring_.size() - maxCount : 0;
        for (size_t i = start; i < ring_.size(); ++i) {
            out.push_back(ring_[i]);
        }
        return out;
    }

private:
    static constexpr uint64_t kMaxFileBytes = 8ULL * 1024 * 1024;
    void OpenFile() {
        std::error_code error;
        file_bytes_ = std::filesystem::file_size(std::filesystem::path(path_), error);
        if (error) file_bytes_ = 0;
        file_.clear();
        file_.open(path_, std::ios::out | std::ios::app | std::ios::binary);
    }
    void RotateFile() {
        file_.close();
        const auto first = path_ + L".1";
        const auto second = path_ + L".2";
        // Keep the original file if rotation fails, then reopen it for append.
        MoveFileExW(first.c_str(), second.c_str(), MOVEFILE_REPLACE_EXISTING);
        MoveFileExW(path_.c_str(), first.c_str(), MOVEFILE_REPLACE_EXISTING);
        OpenFile();
    }
    std::mutex mu_;
    std::deque<std::string> ring_;
    std::ofstream file_;
    std::wstring path_;
    uint64_t file_bytes_ = 0;
    std::chrono::steady_clock::time_point last_flush_{};
};

#define TXDR_LOG_INFO(msg)  ::tetherxdr::Logger::Instance().Log("INFO", (msg))
#define TXDR_LOG_WARN(msg)  ::tetherxdr::Logger::Instance().Log("WARN", (msg))
#define TXDR_LOG_ERR(msg)   ::tetherxdr::Logger::Instance().Log("ERR ", (msg))

} // namespace tetherxdr

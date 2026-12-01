#pragma once

#include <windows.h>
#include <deque>
#include <fstream>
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
        file_.open(logPath, std::ios::out | std::ios::app);
    }

    void Log(const char* level, const std::string& msg) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char prefix[64];
        std::snprintf(prefix, sizeof(prefix), "%02u:%02u:%02u.%03u [%s] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level);
        std::string line = std::string(prefix) + msg;

        std::lock_guard<std::mutex> lk(mu_);
        ring_.push_back(line);
        if (ring_.size() > 200) ring_.pop_front();
        if (file_.is_open()) {
            file_ << line << "\n";
            file_.flush();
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
    std::mutex mu_;
    std::deque<std::string> ring_;
    std::ofstream file_;
};

#define TXDR_LOG_INFO(msg)  ::tetherxdr::Logger::Instance().Log("INFO", (msg))
#define TXDR_LOG_WARN(msg)  ::tetherxdr::Logger::Instance().Log("WARN", (msg))
#define TXDR_LOG_ERR(msg)   ::tetherxdr::Logger::Instance().Log("ERR ", (msg))

} // namespace tetherxdr

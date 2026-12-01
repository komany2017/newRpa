// ============================================================================
// AuditLog 实现 —— JSON Lines 追加写
//
// 用 <cstdio> 的 FILE* 追加模式：不引入额外依赖，写入即时落盘，
// 进程崩溃时已写出的记录不会丢（对审计场景比缓冲写更合适）。
// ============================================================================

#include "newrpa/util/AuditLog.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>

namespace fs = std::filesystem;

namespace newrpa {
namespace util {

namespace {

std::mutex g_mtx;

std::string NowStamp() {
    std::time_t t = std::time(nullptr);
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char buf[32] = {0};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                  lt.tm_hour, lt.tm_min, lt.tm_sec);
    return buf;
}

std::string TodayYmd() {
    std::time_t t = std::time(nullptr);
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char buf[16] = {0};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    return buf;
}

// 目录定位：优先传入目录；否则用 exe 所在目录的 logs/
std::string ResolveDir(const std::string& dir) {
    if (!dir.empty()) return dir;
    return (fs::current_path() / "logs").string();
}

std::string MakeRunId() {
    std::time_t t = std::time(nullptr);
    std::mt19937 rng(static_cast<unsigned>(t));
    const unsigned r = rng() % 100000;
    char buf[32] = {0};
    std::snprintf(buf, sizeof(buf), "%lld-%05u",
                  static_cast<long long>(t), r);
    return buf;
}

} // namespace

bool AuditLog::Open(const std::string& dir) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (opened_) return true;

    if (runId_.empty()) runId_ = MakeRunId();

    try {
        const std::string d = ResolveDir(dir);
        std::error_code ec;
        fs::create_directories(d, ec);
        path_ = (fs::path(d) / ("audit_" + TodayYmd() + ".jsonl")).string();
    } catch (...) {
        return false;
    }

    FILE* f = std::fopen(path_.c_str(), "ab");
    if (!f) return false;
    file_ = f;
    opened_ = true;
    return true;
}

void AuditLog::Write(const std::string& event,
                     const std::string& instance,
                     const std::string& bank,
                     const std::string& action,
                     const std::string& result,
                     const std::string& detail,
                     std::initializer_list<std::pair<const char*, std::string>> extra) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (!opened_ || !file_) return;

    nlohmann::json j;
    j["ts"]    = NowStamp();
    j["run_id"] = runId_;
    j["event"] = event;
    if (!instance.empty()) j["instance"] = instance;
    if (!bank.empty())     j["bank"]     = bank;
    if (!action.empty())   j["action"]   = action;
    if (!result.empty())   j["result"]   = result;
    if (!detail.empty())   j["detail"]   = detail;
    for (const auto& kv : extra) {
        if (kv.second.empty()) continue;
        j[kv.first] = kv.second;
    }

    // 单行 JSON + 换行；追加写，立即 flush 保证落盘
    const std::string line = j.dump(-1, ' ', false,
                                    nlohmann::json::error_handler_t::replace) + "\n";
    std::fwrite(line.data(), 1, line.size(), static_cast<FILE*>(file_));
    std::fflush(static_cast<FILE*>(file_));
}

AuditLog::~AuditLog() {
    if (file_) {
        std::fclose(static_cast<FILE*>(file_));
        file_ = nullptr;
    }
    opened_ = false;
}

AuditLog& GlobalAudit() {
    static AuditLog inst;
    return inst;
}

} // namespace util
} // namespace newrpa
// ============================================================================
// AlertSink 实现 —— 本地文件 + HTTP Webhook
//
// 原则：告警失败绝不影响主流程。所有异常在此吞掉，只记日志。
// ============================================================================

#include "newrpa/util/AlertSink.h"

#include "newrpa/net/HttpClient.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace newrpa {
namespace util {

namespace {

std::string NowStamp() {
    std::time_t t = std::time(nullptr);
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char b[32] = {0};
    std::snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                  lt.tm_hour, lt.tm_min, lt.tm_sec);
    return b;
}

std::string TodayYmd() {
    std::time_t t = std::time(nullptr);
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char b[16] = {0};
    std::snprintf(b, sizeof(b), "%04d-%02d-%02d",
                  lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    return b;
}

} // namespace

bool AlertSink::WriteLocal(const std::string& title,
                           const std::vector<AlertItem>& items,
                           const std::string& summary) {
    try {
        std::error_code ec;
        fs::create_directories(cfg_.dir, ec);

        // 1) 最新告警（覆盖写，方便人直接打开看）
        const fs::path latest = fs::path(cfg_.dir) / "latest_alert.txt";
        {
            std::ofstream o(latest, std::ios::trunc | std::ios::binary);
            if (o) {
                o << "时间: " << NowStamp() << "\n"
                  << "标题: " << title << "\n"
                  << "汇总: " << summary << "\n"
                  << "----------------------------------------\n";
                for (const auto& it : items)
                    o << "  [" << it.instance << "] " << it.action
                      << " -> " << it.reason << "\n";
                o.flush();
            }
        }

        // 2) 历史留档（按天追加 JSONL）
        const fs::path hist = fs::path(cfg_.dir) /
                              ("alerts_" + TodayYmd() + ".jsonl");
        std::ofstream o(hist, std::ios::app | std::ios::binary);
        if (o) {
            json arr = json::array();
            for (const auto& it : items)
                arr.push_back({{"instance", it.instance},
                               {"action", it.action},
                               {"reason", it.reason}});
            json rec = {{"ts", NowStamp()},
                        {"title", title},
                        {"summary", summary},
                        {"items", arr}};
            o << rec.dump(-1, ' ', false,
                          json::error_handler_t::replace) << "\n";
            o.flush();
        }
        return true;
    } catch (const std::exception& e) {
        spdlog::warn("[ALERT] 写本地告警失败: {}", e.what());
        return false;
    }
}

bool AlertSink::PostWebhook(const std::string& title,
                            const std::vector<AlertItem>& items,
                            const std::string& summary) {
    if (cfg_.webhookUrl.empty()) return false;
    try {
        json arr = json::array();
        for (const auto& it : items)
            arr.push_back({{"instance", it.instance},
                           {"action", it.action},
                           {"reason", it.reason}});
        json body = {{"ts", NowStamp()},
                     {"title", title},
                     {"summary", summary},
                     {"items", arr}};

        net::HttpClient http;
        auto resp = http.Post(cfg_.webhookUrl, body.dump());
        if (resp.status >= 200 && resp.status < 300) {
            spdlog::info("[ALERT] Webhook 已发送 (HTTP {})", resp.status);
            return true;
        }
        spdlog::warn("[ALERT] Webhook 返回 HTTP {}", resp.status);
        return false;
    } catch (const std::exception& e) {
        // 告警通道故障不能影响业务
        spdlog::warn("[ALERT] Webhook 发送失败: {}", e.what());
        return false;
    } catch (...) {
        spdlog::warn("[ALERT] Webhook 发送失败（未知异常）");
        return false;
    }
}

bool AlertSink::Send(const std::string& title,
                     const std::vector<AlertItem>& items,
                     const std::string& summary) {
    if (!cfg_.enabled) return false;
    if (static_cast<int>(items.size()) < cfg_.minFails) return false;

    const bool localOk = WriteLocal(title, items, summary);
    const bool netOk   = PostWebhook(title, items, summary);
    return localOk || netOk;
}

} // namespace util
} // namespace newrpa
#pragma once
// ============================================================================
// AlertSink — 失败告警出口
//
// 常驻巡检最怕的不是报错，而是"静默失败"：某家银行连续几天登录失败，
// 没人发现，直到月底对账才发现缺数据。这个模块负责把失败推送出去。
//
// 支持三个出口，可任意组合：
//   1. 本地告警文件  alerts/latest_alert.txt（覆盖写最新一条，便于人肉查看）
//                     + alerts/alerts_YYYY-MM-DD.jsonl（历史留档）
//   2. HTTP Webhook  POST JSON，适合接企业微信/钉钉/自建告警服务的转发器
//   3. 进程退出码    有告警时返回非 0，交给外部调度器判断
//
// 设计取舍：
//   * 告警本身失败绝不抛异常、绝不阻断业务——最坏情况只是没发出去，
//     不能因为告警通道故障把巡检搞崩。
//   * 不做重试队列：常驻模式下一轮会再发，避免引入复杂度。
// ============================================================================

#include <string>
#include <vector>

namespace newrpa {
namespace util {

struct AlertItem {
    std::string instance;   // 银行实例标识
    std::string action;     // 任务类型
    std::string reason;     // 失败原因
};

struct AlertConfig {
    bool        enabled = true;      // 总开关
    std::string dir = "alerts";      // 本地告警目录（相对工作目录）
    std::string webhookUrl;          // 空 = 不发 HTTP
    int         timeoutMs = 8000;    // Webhook 超时
    // 只有失败数达到该值才告警；1 = 任何失败都告警
    int         minFails = 1;
};

class AlertSink {
public:
    explicit AlertSink(AlertConfig cfg) : cfg_(std::move(cfg)) {}

    const AlertConfig& Config() const { return cfg_; }

    // 发送一批告警。返回 true 表示至少有一个出口成功。
    // 内部吞掉所有异常，绝不向外抛。
    bool Send(const std::string& title,
              const std::vector<AlertItem>& items,
              const std::string& summary);

private:
    bool WriteLocal(const std::string& title,
                    const std::vector<AlertItem>& items,
                    const std::string& summary);
    bool PostWebhook(const std::string& title,
                     const std::vector<AlertItem>& items,
                     const std::string& summary);

    AlertConfig cfg_;
};

} // namespace util
} // namespace newrpa
#pragma once
// ============================================================================
// AuditLog — 结构化审计日志（JSON Lines）
//
// 与技术日志（spdlog）的区别：
//   spdlog 面向排障，信息杂且随时滚动删除；
//   审计日志面向"谁在什么时候对哪家银行做了什么、结果如何"，需要可追溯、
//   可被程序解析、便于事后对账与合规检查。
//
// 格式：每行一个 JSON 对象，追加写入，UTF-8。
//   默认路径：<exe目录>/logs/audit_YYYY-MM-DD.jsonl
//
// 记录字段：
//   ts        时间戳（本地时区，YYYY-MM-DD HH:MM:SS）
//   run_id    本次进程运行标识（区分不同批次）
//   event     事件类型：batch_start / task / task_fail / reconcile / round_end / alert
//   instance  银行实例标识（见 BankConfig::InstanceKey）
//   bank      插件名（bankName）
//   action    任务类型
//   begin/end 查询区间
//   result    ok / fail / skip
//   expected  期望条数（回单对账用）
//   actual    实际条数
//   files     产出文件数
//   detail    补充说明（失败原因等）
// ============================================================================

#include <string>

namespace newrpa {
namespace util {

class AuditLog {
public:
    AuditLog() = default;
    ~AuditLog();

    AuditLog(const AuditLog&) = delete;
    AuditLog& operator=(const AuditLog&) = delete;

    // 打开审计文件。dir 为空则用 <exe目录>/logs。
    // 返回 false 表示无法写入（不阻断业务，只做一次 warn）。
    bool Open(const std::string& dir = "");

    bool IsOpen() const { return opened_; }

    // 写入一条事件。kv 为额外的 "键","值" 对（成对传入）。
    void Write(const std::string& event,
               const std::string& instance = "",
               const std::string& bank = "",
               const std::string& action = "",
               const std::string& result = "",
               const std::string& detail = "",
               std::initializer_list<std::pair<const char*, std::string>> extra = {});

    // 本次运行的唯一标识，便于把同一批次的记录串起来
    const std::string& RunId() const { return runId_; }

private:
    void*       file_ = nullptr;   // FILE*，避免头文件引入 <cstdio>
    bool        opened_ = false;
    std::string path_;
    std::string runId_;
};

// 进程级单例，便于任意位置写入而不用到处传参
AuditLog& GlobalAudit();

} // namespace util
} // namespace newrpa
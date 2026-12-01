#pragma once
// ============================================================================
// BatchRunner — 多银行批量巡检：生产者 / 消费者模型
//
// 生产者：把所有银行的四类查询任务（余额 / 今日交易 / 历史交易 / 电子回单）
//         展开成任务队列。任务粒度是「一家银行 × 一个任务」。
// 消费者：单线程按队列顺序逐个执行，执行完一个银行会切到下一个银行，
//         每完成一家银行换一个新的浏览器会话。
// 间隔：  每跑完一整轮（全部银行 × 全部任务）后，按配置等待 intervalSec 秒
//         再开下一轮；rounds=0 表示一直巡检下去。
//
// 为什么消费者是单线程串行：
//   1. 所有银行共用同一个 Chrome 调试端口，多会话并发会互相抢标签页；
//   2. 北京银行与深圳农商行的密码输入依赖同一台物理 HID 盒子（独占设备），
//      并发时两家会争抢键盘；
//   3. 真实网银对并发查询有频控风险。
//   因此这里是「多生产者 + 单消费者」队列，并发安全但对银行侧是串行请求。
//
// 配置（config.db 的 settings 表，均写在顶层）：
//   batchIntervalSec   每轮之间的间隔秒数，默认 300
//   batchRounds        计划巡检轮数，0 = 无限循环，默认 1
//   batchIntervalDays  历史交易/电子回单回溯天数，默认 30
// ============================================================================

#include "newrpa/arch/Context.h"
#include "newrpa/util/AlertSink.h"
#include "newrpa/plugin/IBankPlugin.h"
#include "newrpa/util/Config.h"

#include <cstdint>
#include <string>
#include <vector>

namespace newrpa {
namespace app {

// 单个巡检任务：一家银行实例 + 一类查询
struct BatchTask {
    std::string bank;       // bankName（决定用哪个插件），如 "BOB"
    std::string instance;   // 实例唯一标识（锁/游标/Cookie 的键），缺省等于 bank
    std::string action;     // curbal / curtran / histran / slip
    std::string label;      // 日志显示名，如 "余额"
    int         capsMask;   // 需要的插件能力位，0 = 不需要检查
    bool        incremental = false; // true = 需要按游标计算日期（histran/slip）
    // 回单对账用的文件前缀：与插件落盘时用的 dataTag 一致
    std::string reconcileTag;

    // 日志展示用：实例与插件不同名时显示成 "BOB[公司A]"
    std::string Display() const {
        return instance.empty() || instance == bank
                   ? bank
                   : bank + "[" + instance + "]";
    }
};

// 一次增量查询的日期区间
struct DateWindow {
    std::string begin;      // YYYY-MM-DD
    std::string end;        // YYYY-MM-DD
    bool        empty = false; // true = 起始日晚于结束日，已退化为查当日
};

// 增量日期策略：
//   * 有游标（非首次）           → begin = 游标 + 1 天（配置区间只影响首次）
//   * 无游标且配了 cfgBegin      → begin = cfgBegin
//   * 无游标且未配               → begin = end - intervalDays（默认回溯）
//   * 配了 cfgEnd                → 结束日用配置值；
//                                  否则回单到当天、历史交易到昨天
//   * begin 晚于 end             → 退化为查当日
DateWindow ComputeDateWindow(const std::string& cursorLastEnd,
                             int intervalDays, bool allowToday,
                             const std::string& cfgBegin = "",
                             const std::string& cfgEnd = "");

// 巡检参数（来自配置）
struct BatchOptions {
    int intervalSec  = 300; // 固定间隔模式：每轮之间间隔（秒）
    int rounds       = 1;   // 计划轮数；0 = 无限
    int intervalDays = 30;  // 历史交易/回单回溯天数

    // 每日时刻模式：非空则忽略 intervalSec，改按这些时刻触发。
    // 格式 "HH:MM"，可多个，如 {"09:00","17:30"}。空 = 用固定间隔模式。
    std::vector<std::string> dailyTimes;

    // 合法范围收敛，避免配置写错导致空转或死等
    void Sanitize() {
        if (intervalSec < 0)   intervalSec  = 0;
        if (intervalSec > 86400) intervalSec = 86400;
        if (rounds < 0)        rounds       = 0;
        if (intervalDays < 1)  intervalDays = 1;
        if (intervalDays > 3650) intervalDays = 3650;
    }

    bool UseDailyTimes() const { return !dailyTimes.empty(); }

    // ---- 审计 / 告警 ----
    bool        auditEnabled = true;         // 写审计日志
    util::AlertConfig alert;                 // 失败告警出口配置
};

// 从 GlobalConfig 读取 batch* 配置
BatchOptions LoadBatchOptions(const util::GlobalConfig& cfg);

// ---------------------------------------------------------------------------
// 程序内定时调度
//
// 两种模式二选一：
//   dailyTimes 非空 → 每日固定时刻触发（如 09:00、17:30），不受启动时间影响
//   dailyTimes 为空 → 固定间隔触发（每隔 intervalSec 秒一轮）
//
// 等待过程可被 Ctrl+C 立即中断：助手每 200ms 醒一次检查退出标志，
// 不会让用户在长 sleep 里干等。
// ---------------------------------------------------------------------------

// 安装 Ctrl+C / Ctrl+Break 处理器，置位全局退出标志
void InstallStopHandler();
// 全局退出标志是否已置位
bool StopRequested();

// 可中断等待：最多等待 totalMs，期间若收到退出请求则提前返回 false
bool InterruptibleSleepMs(int totalMs);

// 计算距离下一个执行时刻还需等待多少毫秒
//   dailyTimes 非空 → 返回距下一个 "HH:MM" 的毫秒数
//   dailyTimes 为空 → 返回 intervalSec * 1000
// 返回 -1 表示无有效时刻（配置非法）
long long NextWaitMs(const BatchOptions& opts);

// 生成 YYYY-MM-DD（今天往前回溯 days 天）
std::string BatchBeginDate(int days);

// 生成 YYYY-MM-DD（今天）
std::string BatchEndDate();

// 日期加减 / 比较（均为 YYYY-MM-DD，非法输入返回空串或 false）
std::string DateAddDays(const std::string& ymd, int days);
bool        DateLess(const std::string& a, const std::string& b);

// 生产：把银行列表展开成任务队列
//   onlyBank 为空 = 配置里所有银行（一次全量巡检，默认）
//   onlyBank 非空 = 只生产该银行的四类任务
std::vector<BatchTask> BuildBatchQueue(const util::GlobalConfig& cfg,
                                       const std::string& onlyBank = "");

// 消费：串行执行整个队列，返回成功/失败任务数
struct BatchResult {
    int okCount   = 0;
    int failCount = 0;
    int skipCount = 0;
    // 失败明细：用于告警出口汇总（实例 + 任务 + 原因）
    std::vector<util::AlertItem> failures;
    // 对账失败次数（回单数量对不上），单独计数便于告警里突出
    int reconcileFailCount = 0;
};

BatchResult RunBatchQueue(arch::AppContext& baseCtx,
                          const std::vector<BatchTask>& queue,
                          const BatchOptions& opts);

} // namespace app
} // namespace newrpa

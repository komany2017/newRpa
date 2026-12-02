// ============================================================================
// BatchRunner 实现 —— 多银行批量巡检（生产者 / 消费者，单消费者串行）
//
// 设计要点：
//   1. 生产者与消费者之间用一个受 mutex + condition_variable 保护的队列解耦，
//      消费者单线程按顺序取任务。队列结构本身是线程安全的，将来要扩成
//      多消费者只需增加线程数，无需改队列。
//   2. 每换一家银行，重新创建浏览器会话（同一端口），避免上一家银行的
//      Cookie / 登录态污染下一家。
//   3. 任务执行直接复用主控已验证的命令分发路径（MakeBankCommandBus），
//      不另写一套业务调用，保证与手工 `run --action` 行为一致。
// ============================================================================

#include "BatchRunner.h"
#include "../RunSession.h"

#include "BankCommands.h"

#include "newrpa/arch/Tuning.h"
#include "newrpa/chrome/ChromeBrowser.h"
#include "newrpa/cdp/CDPDomains.h"
#include "newrpa/plugin/IBankPlugin.h"
#include "newrpa/util/Config.h"
#include "newrpa/util/ConfigDb.h"
#include "newrpa/util/AuditLog.h"
#include "newrpa/util/SlipReconcile.h"

#include <spdlog/spdlog.h>

#include <chrono>
#include <climits>
#include <condition_variable>
#include <csignal>
#include <cctype>
#include <ctime>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <mutex>
#include <queue>
#include <set>
#include <thread>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace fs = std::filesystem;

namespace newrpa {
namespace app {

// ---------------------------------------------------------------------------
// 配置读取
// ---------------------------------------------------------------------------

BatchOptions LoadBatchOptions(const util::GlobalConfig& cfg) {
    BatchOptions o;
    o.intervalSec  = cfg.batchIntervalSec;
    o.rounds       = cfg.batchRounds;
    o.intervalDays = cfg.batchIntervalDays;
    o.dailyTimes   = cfg.batchDailyTimes;   // 非空则走每日时刻模式

    // 审计与告警
    o.auditEnabled = cfg.auditEnabled;
    o.alert.enabled    = cfg.alertEnabled;
    o.alert.dir        = cfg.alertDir.empty() ? "alerts" : cfg.alertDir;
    o.alert.webhookUrl = cfg.alertWebhook;

    o.Sanitize();
    return o;
}

// ---------------------------------------------------------------------------
// 进程内定时调度：Ctrl+C 优雅退出 + 可中断等待
// ---------------------------------------------------------------------------

namespace {
// Ctrl+C 处理器只允许做最轻量的事：置位一个 volatile 标志。
volatile std::sig_atomic_t g_stopRequested = 0;

#if defined(_WIN32)
BOOL WINAPI ConsoleCtrlHandler(DWORD t) {
    if (t == CTRL_C_EVENT || t == CTRL_BREAK_EVENT || t == CTRL_CLOSE_EVENT) {
        g_stopRequested = 1;
        return TRUE;   // 已处理，不让系统直接杀进程
    }
    return FALSE;
}
#else
void PosixSignalHandler(int) { g_stopRequested = 1; }
#endif
} // namespace

void InstallStopHandler() {
#if defined(_WIN32)
    ::SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
#else
    std::signal(SIGINT, PosixSignalHandler);
    std::signal(SIGTERM, PosixSignalHandler);
#endif
}

bool StopRequested() { return g_stopRequested != 0; }

bool InterruptibleSleepMs(int totalMs) {
    if (totalMs <= 0) return !StopRequested();
    const int kSliceMs = 200;   // 每 200ms 醒一次，保证 Ctrl+C 立即响应
    int waited = 0;
    while (waited < totalMs) {
        if (StopRequested()) return false;
        int step = std::min(kSliceMs, totalMs - waited);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        waited += step;
    }
    return !StopRequested();
}

// 解析 "HH:MM" → 当天第几分钟；非法返回 -1
static int ParseHhMm(const std::string& s) {
    if (s.size() != 5 || s[2] != ':') return -1;
    for (int i : {0, 1, 3, 4})
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return -1;
    int hh = (s[0] - '0') * 10 + (s[1] - '0');
    int mm = (s[3] - '0') * 10 + (s[4] - '0');
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return -1;
    return hh * 60 + mm;
}

long long NextWaitMs(const BatchOptions& opts) {
    if (!opts.UseDailyTimes()) {
        return static_cast<long long>(opts.intervalSec) * 1000LL;
    }

    // 收集合法的今日时刻（分钟数）
    std::vector<int> mins;
    for (const auto& t : opts.dailyTimes) {
        int m = ParseHhMm(t);
        if (m >= 0) mins.push_back(m);
    }
    if (mins.empty()) return -1;   // 配置全非法

    std::time_t now = std::time(nullptr);
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &now);
#else
    localtime_r(&now, &lt);
#endif
    const int nowMin = lt.tm_hour * 60 + lt.tm_min;
    const int nowSec = lt.tm_sec;

    // 今天还没到的最近时刻
    int best = INT_MAX;
    for (int m : mins)
        if (m > nowMin && m < best) best = m;

    long long waitMs;
    if (best != INT_MAX) {
        waitMs = static_cast<long long>(best - nowMin) * 60LL * 1000LL
                 - static_cast<long long>(nowSec) * 1000LL;
    } else {
        // 今天都过了，取明天最早的那个时刻
        int first = *std::min_element(mins.begin(), mins.end());
        long long restToday =
            (24LL * 60 - nowMin) * 60LL * 1000LL
            - static_cast<long long>(nowSec) * 1000LL;
        waitMs = restToday + static_cast<long long>(first) * 60LL * 1000LL;
    }
    return waitMs < 0 ? 0 : waitMs;
}

// ---------------------------------------------------------------------------
// 日期工具（默认按本地时区取今天）
// ---------------------------------------------------------------------------

static std::string FormatYmd(const std::tm& t) {
    char buf[16] = {0};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return buf;
}

static std::tm LocalToday() {
    std::time_t now = std::time(nullptr);
    std::tm t{};
#if defined(_WIN32)
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    return t;
}

std::string BatchEndDate() { return FormatYmd(LocalToday()); }

std::string BatchBeginDate(int days) {
    std::tm t = LocalToday();
    t.tm_hour = 12;  // 正午做减法，避开夏令时边界把日期算差一天
    t.tm_min  = 0;
    t.tm_sec  = 0;
    t.tm_mday -= days;
    std::time_t shifted = std::mktime(&t);
    std::tm out{};
#if defined(_WIN32)
    localtime_s(&out, &shifted);
#else
    localtime_r(&shifted, &out);
#endif
    return FormatYmd(out);
}

// 解析 YYYY-MM-DD → tm（正午，避免时区/夏令时干扰）；失败返回 false
static bool ParseYmd(const std::string& ymd, std::tm& out) {
    if (ymd.size() != 10 || ymd[4] != '-' || ymd[7] != '-') return false;
    try {
        out = std::tm{};
        out.tm_year = std::stoi(ymd.substr(0, 4)) - 1900;
        out.tm_mon  = std::stoi(ymd.substr(5, 2)) - 1;
        out.tm_mday = std::stoi(ymd.substr(8, 2));
        out.tm_hour = 12;
        out.tm_isdst = -1;
        // 回写规范化，过滤 2026-02-31 这类非法日期
        std::time_t tt = std::mktime(&out);
        if (tt == static_cast<std::time_t>(-1)) return false;
        std::tm norm{};
#if defined(_WIN32)
        localtime_s(&norm, &tt);
#else
        localtime_r(&tt, &norm);
#endif
        out = norm;
        return true;
    } catch (...) { return false; }
}

std::string DateAddDays(const std::string& ymd, int days) {
    std::tm t{};
    if (!ParseYmd(ymd, t)) return "";
    t.tm_mday += days;
    std::time_t shifted = std::mktime(&t);
    if (shifted == static_cast<std::time_t>(-1)) return "";
    std::tm out{};
#if defined(_WIN32)
    localtime_s(&out, &shifted);
#else
    localtime_r(&shifted, &out);
#endif
    return FormatYmd(out);
}

bool DateLess(const std::string& a, const std::string& b) {
    // YYYY-MM-DD 定长格式，字典序即日期序
    if (a.size() != 10 || b.size() != 10) return false;
    return a < b;
}

// ---------------------------------------------------------------------------
// 增量日期策略
// ---------------------------------------------------------------------------
DateWindow ComputeDateWindow(const std::string& cursorLastEnd,
                             int intervalDays, bool allowToday,
                             const std::string& cfgBegin,
                             const std::string& cfgEnd) {
    DateWindow w;

    // --- 结束日 ---
    // 配了合法日期就用配置值（视为「截止到这一天」）；否则按任务类型取默认：
    // 回单允许当天，历史交易到昨天（当天流水尚未跑完）。
    std::string end;
    if (!cfgEnd.empty()) {
        std::tm probe{};
        if (ParseYmd(cfgEnd, probe)) {
            end = cfgEnd;
        } else {
            // 配置写错不能静默忽略，否则会退化成查当日而没人发现
            spdlog::warn("[BATCH] 配置的截止日期 '{}' 格式非法（应为 YYYY-MM-DD），"
                         "本次改用默认结束日", cfgEnd);
        }
    }
    if (end.empty()) {
        end = BatchEndDate();
        if (!allowToday) {
            std::string y = DateAddDays(end, -1);
            if (!y.empty()) end = y;
        }
    }
    w.end = end;

    if (!cursorLastEnd.empty()) {
        // 非首次：从上次结束日的下一天接续。
        // 配置里的起始日只在首次生效，否则每轮都会重复拉同一段数据。
        std::string next = DateAddDays(cursorLastEnd, 1);
        w.begin = next.empty() ? end : next;
    } else {
        // 首次：优先用银行级配置的起始日，没配才回退全局回溯天数
        std::tm probe{};
        const bool cfgBeginOk = !cfgBegin.empty() && ParseYmd(cfgBegin, probe);
        if (!cfgBegin.empty() && !cfgBeginOk) {
            spdlog::warn("[BATCH] 配置的起始日期 '{}' 格式非法（应为 YYYY-MM-DD），"
                         "本次回退为默认回溯 {} 天", cfgBegin, intervalDays);
        }
        w.begin = cfgBeginOk ? cfgBegin : BatchBeginDate(intervalDays);
        if (w.begin.empty()) w.begin = end;
    }

    // 起始日晚于结束日 → 没有新数据，退化为查当日
    if (DateLess(end, w.begin)) {
        w.begin = end;
        w.empty = true;
    }
    return w;
}

// ---------------------------------------------------------------------------
// 生产：银行列表 × 四类任务 → 任务队列
// ---------------------------------------------------------------------------

std::vector<BatchTask> BuildBatchQueue(const util::GlobalConfig& cfg,
                                       const std::string& onlyBank) {
    std::vector<BatchTask> q;
    struct Kind {
        const char* action;
        const char* label;
        uint32_t    cap;
    };
    // 四类任务及其所需能力位；能力位用来提前跳过银行不支持的任务
    struct KindMeta {
        const char* action;
        const char* label;
        uint32_t    cap;
        bool        incremental;  // 是否按游标做增量查询
    };
    const KindMeta kinds[] = {
        {"curbal",  "查询余额",   plugin::IBankPlugin::CAP_CUR_BALANCE, false},
        {"curtran", "今日交易",   plugin::IBankPlugin::CAP_CUR_TRANS,   false},
        {"histran", "历史交易",   plugin::IBankPlugin::CAP_YES_TRANS,   true},
        {"slip",    "电子回单",   plugin::IBankPlugin::CAP_SLIP,        true},
    };

    for (const auto& bank : cfg.banks) {
        // 指定了银行就只产它的任务；不指定则所有银行实例全跑。
        // 匹配同时接受 bankName 与 instanceId，方便只跑同名银行中的某一家。
        if (!onlyBank.empty() &&
            bank.bankName != onlyBank &&
            bank.InstanceKey() != onlyBank) continue;
        for (const auto& k : kinds) {
            BatchTask t;
            t.bank        = bank.bankName;
            t.instance    = bank.InstanceKey();
            t.action      = k.action;
            t.label       = k.label;
            t.capsMask    = static_cast<int>(k.cap);
            t.incremental = k.incremental;
            q.push_back(std::move(t));
        }
    }
    return q;
}

// ---------------------------------------------------------------------------
// 线程安全任务队列（生产者 / 消费者之间的解耦层）
// ---------------------------------------------------------------------------

namespace {

class TaskQueue {
public:
    void Push(BatchTask t) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            q_.push(std::move(t));
        }
        cv_.notify_one();
    }

    void Close() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    // 返回 false 表示队列已关闭且取空
    bool Pop(BatchTask& out) {
        std::unique_lock<std::mutex> lk(mtx_);
        cv_.wait(lk, [this] { return !q_.empty() || closed_; });
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }

private:
    std::mutex              mtx_;
    std::condition_variable cv_;
    std::queue<BatchTask>   q_;
    bool                    closed_ = false;
};

} // namespace

// ---------------------------------------------------------------------------
// 单家银行的一次任务执行
//
// 每家银行（重新）建立浏览器会话 + 插件实例，然后交给命令总线执行。
// 返回 true 表示该任务成功。
// ---------------------------------------------------------------------------
static bool RunOneTask(const util::GlobalConfig& cfg,
                       const plugin::BankConfig& bankCfg,
                       plugin::IBankPlugin* plugin,
                       std::shared_ptr<chrome::ChromeBrowser> browser,
                       const BatchTask& task,
                       const std::string& begin,
                       const std::string& end,
                       const std::string& cfgPath,
                       std::shared_ptr<cdp::CDPSession> session,
                       std::string& failReason) {
    // 1. 注入依赖
    // 会话由调用方按浏览器实例复用（同一银行 4 个任务共用一条会话），
    // 不再每次重建——重建本身没语义问题，但会重复 Enable domain 并产生噪音日志。
    if (!session) {
        failReason = "no cdp session";
        return false;
    }
    plugin->SetSession(session, browser);
    plugin->SetConfig(bankCfg);

    // 3. 组装上下文并走命令总线（与手工 run 完全同一条路径）
    arch::AppContext ctx = arch::AppContextBuilder()
                               .WithAction(task.action)
                               .WithRange(begin, end)
                               .WithConfigPath(cfgPath)
                               .WithBank(bankCfg)
                               .WithPlugin(plugin)
                               .WithSession(session)
                               .WithBrowser(browser)
                               .WithGlobalConfig(&cfg)
                               .WithDownloadDir(fs::absolute("downloads").string())
                               .WithStateDir(fs::absolute("state").string())
                               .Build();

    // 2. 显式登录并校验结果（批量下不能靠命令内部的 LoginQuiet）
    //
    // 问题背景：curbal/curtran/histran/slip 四个命令内部都是 LoginQuiet(ctx)，
    // 即「登录失败也继续查数」。单独跑 run 时影响不大，但批量巡检会放大成：
    //   每个任务都重登一次 → 登录失败（如 hid-mouse-open-failed）→ 仍返回 OK
    //   → 日志显示成功，实际一条数据都没拿到。
    // 所以这里先登录一次拿到明确结果；失败就直接判该任务失败。
    {
        // 直接走插件 Result 接口拿明确结果（LoginOutcome.raw 为原始文本）
        auto lr = plugin->Login();
        std::string raw = lr.ok() ? lr.value().raw : lr.error().message;
        const bool loggedIn = lr.ok() && (raw == "ok" || raw == "already logged in");
        if (!loggedIn) {
            failReason = "login failed: " + (raw.empty() ? std::string("unknown") : raw);
            spdlog::warn("[BATCH] {} {} 登录失败，跳过该任务: {}",
                         task.Display(), task.label, raw);
            return false;
        }
        spdlog::info("[BATCH] {} 登录就绪（{}）", task.Display(), raw);
    }

    auto bus = MakeBankCommandBus();
    auto r = bus->Execute(task.action, ctx);

    // 注意：这里**不要**调 plugin->Close()。
    // Close() 会把插件内部登录态置为未登录，导致同一家银行的下一个任务
    // 必须重新走一遍完整登录（实测每个任务都重登一次，既慢又容易触发风控）。
    // 登录态的释放交给 teardown()：换银行或本轮结束时统一 Close。

    if (!r) {
        failReason = r.error().code;
        if (!r.error().message.empty()) failReason += ": " + r.error().message;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// 消费：串行跑完队列
// ---------------------------------------------------------------------------

BatchResult RunBatchQueue(arch::AppContext& baseCtx,
                          const std::vector<BatchTask>& queue,
                          const BatchOptions& opts) {
    BatchResult stat;
    if (!baseCtx.globalConfig) {
        spdlog::error("[BATCH] no global config, abort");
        return stat;
    }
    const util::GlobalConfig& cfg = *baseCtx.globalConfig;

    // 增量游标读写需要知道当前用的是哪个配置文件（config.db）。
    // 该路径由主控通过 AppContextBuilder::WithConfigPath 传入。
    const std::string& cfgPath = baseCtx.configPath;

    // 下载目录：与插件 DownloadDir() 保持一致（工作目录下的 downloads）
    const std::string downloadDir = fs::absolute("downloads").string();

    // ---- 生产者：把任务压进队列 ----
    TaskQueue tq;
    {
        std::thread producer([&tq, &queue] {
            for (const auto& t : queue) tq.Push(t);
            tq.Close();
        });
        producer.detach();
    }

    // ---- 消费者：单线程按序取任务 ----
    plugin::PluginLoader loader;
    loader.ScanDir(cfg.pluginDir);

    std::string currentBank;   // 当前已就绪（浏览器 + 插件）的银行
    std::unique_ptr<plugin::IBankPlugin> plugin;
    std::unique_ptr<chrome::ChromeLauncher> launcher;
    std::shared_ptr<chrome::ChromeBrowser> browser;
    // 同一浏览器实例内复用的 CDP 会话；换银行时随浏览器一起重建
    std::shared_ptr<cdp::CDPSession> currentSession;

    auto teardown = [&]() {
        // 顺序很关键：插件依赖会话，会话依赖浏览器，浏览器依赖 launcher。
        // 若 launcher 先死，后面 plugin->Close() 会访问已关闭的连接。
        // 这里显式打印每一步，便于排查"端口没释放"这类问题。
        if (plugin) {
            spdlog::info("[BATCH] teardown: 关闭插件");
            plugin->Close();
            plugin.reset();
        }
        if (currentSession) {
            spdlog::info("[BATCH] teardown: 断开 CDP 会话");
            currentSession.reset();
        }
        if (browser) {
            spdlog::info("[BATCH] teardown: 释放浏览器");
            browser.reset();
        }
        if (launcher) {
            spdlog::info("[BATCH] teardown: 关闭 Chrome 进程");
            // 记录端口，因为 launcher 析构后端口信息就没了
            const int port = launcher->GetPort();
            launcher.reset();
            // 关键：ChromeLauncher::Shutdown 只终止主进程，而 Chrome 是多进程
            // 架构，子进程可能继续占着调试端口。这里再按端口做一次彻底清理，
            // 否则下一家银行启动时会与残留实例抢同一个端口，
            // 表现为「一直登录同一家银行」。
            const int killed = chrome::ChromeLauncher::KillChromeOnPort(port);
            if (killed > 0) {
                spdlog::info("[BATCH] teardown: 额外清理了 {} 个占用端口 {} 的残留进程",
                             killed, port);
            }
        }
        currentBank.clear();
        spdlog::info("[BATCH] teardown 完成");
    };

    // 按实例唯一标识定位银行配置（同名银行也能精确区分）
    auto findBankCfg = [&](const std::string& instance) -> const plugin::BankConfig* {
        for (auto& b : cfg.banks)
            if (b.InstanceKey() == instance) return &b;
        return nullptr;
    };

    // 只加载插件（不启动浏览器）。插件对象本身不依赖浏览器，
    // 因此锁定检查、能力位检查都可以在启动 Chrome 之前完成。
    auto loadPlugin = [&](const std::string& instance) -> bool {
        const plugin::BankConfig* bankCfg = findBankCfg(instance);
        if (!bankCfg) {
            spdlog::error("[BATCH] 实例 '{}' 不在配置中", instance);
            return false;
        }
        plugin.reset(loader.Create(bankCfg->bankName).release());
        if (!plugin) {
            spdlog::error("[BATCH] plugin '{}' not found", bankCfg->bankName);
            return false;
        }
        spdlog::info("[BATCH] Plugin loaded: {} ({})  实例={}",
                     plugin->GetId(), plugin->GetDisplayName(), instance);
        return true;
    };

    // 按需启动浏览器（登录前才调用）。已启动则直接复用。
    auto ensureBrowser = [&](const std::string& instance) -> bool {
        if (browser) return true;   // 已就绪

        const plugin::BankConfig* bankCfg = findBankCfg(instance);
        if (!bankCfg) {
            spdlog::error("[BATCH] 实例 '{}' 不在配置中", instance);
            return false;
        }

        chrome::ChromeLauncher::Options o;
        o.headless = cfg.headless;
        o.port = bankCfg->chromePort > 0 ? bankCfg->chromePort : cfg.chromePort;
        o.userDataDir = !bankCfg->chromeProfileDir.empty()
                            ? bankCfg->chromeProfileDir
                            : cfg.chromeProfileDir;
        if (!cfg.chromePath.empty()) o.executablePath = cfg.chromePath;
        o.extraArgs  = cfg.chromeArgs;
        o.prefsJson  = cfg.chromePrefsJson;
        o.extensions = cfg.extensionPaths;
        // 直接打开该银行的登录页，避免先停在空白页再被插件重新导航
        if (!bankCfg->loginUrl.empty()) o.initialUrl = bankCfg->loginUrl;

        // 启动浏览器前打印，便于确认它确实只在需要时才被拉起
        spdlog::info("[BATCH] {} 需要登录，启动 Chrome（端口 {}）...",
                     instance, o.port);

        launcher = std::make_unique<chrome::ChromeLauncher>(o);
        // 登录前先杀掉占用该端口的旧浏览器再重开，确保会话干净
        if (!launcher->LaunchFresh()) {
            spdlog::error("[BATCH] Chrome launch failed for {}", instance);
            launcher.reset();
            return false;
        }
        browser = std::make_shared<chrome::ChromeBrowser>(launcher->GetPort());
        return true;
    };

    BatchTask task;
    // 本轮已判定为「不可查询」的银行（已锁定 / 准备失败）。
    // 一旦某家银行进入此集合，它本轮剩余任务全部跳过，但**不影响其他银行**。
    std::set<std::string> unusableBanks;

    while (tq.Pop(task)) {
        // 该实例本轮已不可用：跳过剩余任务，继续处理下一个实例
        if (unusableBanks.count(task.instance)) {
            ++stat.skipCount;
            continue;
        }

        // 实例切换：拆掉上一家的浏览器与插件，重新准备。
        // 用实例标识（而非 bankName）判断切换，同名银行的两个账号也会各自重登。
        // 这里**只加载插件、不启动浏览器**——浏览器要到真正登录前才拉起。
        if (task.instance != currentBank) {
            teardown();
            if (!loadPlugin(task.instance)) {
                ++stat.failCount;
                unusableBanks.insert(task.instance);
                spdlog::error("[BATCH] {} 插件加载失败，本轮跳过该实例其余任务",
                              task.Display());
                continue;
            }
            currentBank = task.instance;
        }

        // 登录锁检查：已锁定的银行实例本轮不再尝试登录，直接跳过其全部任务。
        // 锁按实例存储，同名银行的两家账号互不影响。
        // 放在启动浏览器之前，锁定的实例不会浪费一次 Chrome 启动。
        {
            util::LoginGuard g;
            std::string gerr;
            if (util::ConfigDbLoadLoginGuard(cfgPath, task.instance, g, gerr) && g.locked) {
                ++stat.skipCount;
                unusableBanks.insert(task.instance);
                spdlog::warn("[BATCH] {} 已锁定（凭证错误 {} 次），本轮跳过，"
                             "不启动浏览器。如需恢复请人工复位 login_guard 表。",
                             task.Display(), g.failCount);
                continue;
            }
        }

        // 能力位检查：银行不支持的动作直接跳过，同样不启动浏览器
        if (task.capsMask != 0 && plugin &&
            (plugin->Capabilities() & static_cast<uint32_t>(task.capsMask)) == 0) {
            ++stat.skipCount;
            spdlog::info("[BATCH] {} {} -> SKIP (not supported)",
                         task.Display(), task.label);
            continue;
        }

        // 真正要执行任务了，这时才启动浏览器（同一实例内复用同一个浏览器）
        if (!ensureBrowser(task.instance)) {
            ++stat.failCount;
            unusableBanks.insert(task.instance);
            spdlog::error("[BATCH] {} 浏览器启动失败，本轮跳过该实例其余任务",
                          task.Display());
            continue;
        }

        // 同一浏览器内只建立一次 CDP 会话，后续任务复用。
        // 换银行时 teardown() 会把它清掉，下次自然重建。
        if (!currentSession) {
            std::string attachErr;
            currentSession = AttachToBrowser(*browser, attachErr);
            if (!currentSession) {
                ++stat.failCount;
                unusableBanks.insert(task.instance);
                spdlog::error("[BATCH] {} 建立 CDP 会话失败: {}",
                              task.Display(), attachErr);
                teardown();
                continue;
            }
        }

        spdlog::info("[BATCH] ===== {} {} begin =====", task.Display(), task.label);
        // 用实例标识定位配置：同名银行也能取到各自的账号密码
        const plugin::BankConfig* bankCfg = findBankCfg(task.instance);
        if (!bankCfg) {
            ++stat.failCount;
            spdlog::error("[BATCH] 实例 '{}' 不在配置中，跳过", task.instance);
            continue;
        }

        // 计算本次查询的日期区间
        //   - 非增量任务（余额/今日交易）不使用日期；
        //   - 增量任务（历史交易/回单）读游标决定起始日，成功后回写。
        std::string begin, end;
        if (task.incremental) {
            std::string cursor, cerr;
            if (!util::ConfigDbLoadQueryCursor(cfgPath, task.instance,
                                               task.action, cursor, cerr)) {
                spdlog::warn("[BATCH] {} {} 读取增量游标失败（按首次处理）: {}",
                             task.Display(), task.label, cerr);
                cursor.clear();
            }
            // 回单允许查到当天，历史交易默认到昨天
            const bool allowToday = (task.action == "slip");

            // 该银行、该任务自己的查询区间（config.db 里按银行配置）
            const std::string& cfgBegin =
                (task.action == "slip") ? bankCfg->slipBegin : bankCfg->histranBegin;
            const std::string& cfgEnd =
                (task.action == "slip") ? bankCfg->slipEnd : bankCfg->histranEnd;

            DateWindow w = ComputeDateWindow(cursor, opts.intervalDays, allowToday,
                                             cfgBegin, cfgEnd);
            begin = w.begin;
            end   = w.end;

            // 说明区间来源，便于现场判断是「配置起点」还是「默认回溯」
            std::string srcNote;
            if (!cursor.empty())          srcNote = "（接续 " + cursor + "）";
            else if (!cfgBegin.empty())   srcNote = "（配置起点 " + cfgBegin + "）";
            else                          srcNote = "（默认回溯 " + std::to_string(opts.intervalDays) + " 天）";
            if (!cfgEnd.empty()) srcNote += "（配置截止 " + cfgEnd + "）";

            spdlog::info("[BATCH] {} {} 区间 {} ~ {}{}{}",
                         task.Display(), task.label, begin, end, srcNote,
                         w.empty ? "（无新数据，退化查当日）" : "");
        }

        std::string reason;
        bool ok = false;
        // 异常隔离：插件内部抛异常只影响当前任务，不能中断整轮巡检，
        // 否则「一次把所有银行查一遍」就会在中间某家银行处断掉。
        try {
            ok = RunOneTask(cfg, *bankCfg, plugin.get(), browser,
                            task, begin, end, cfgPath, currentSession, reason);
        } catch (const std::exception& e) {
            ok = false;
            reason = std::string("exception: ") + e.what();
            // 浏览器/会话状态可能已损坏，本银行剩余任务不再继续
            unusableBanks.insert(task.instance);
            teardown();
            currentBank.clear();
        } catch (...) {
            ok = false;
            reason = "unknown exception";
            unusableBanks.insert(task.instance);
            teardown();
            currentBank.clear();
        }
        // ---- 回单数量对账 ----
        // 插件"成功返回"不代表回单拿全了：逐条下载中任何一行失败都只是少个
        // 文件。这里用 data.json 行数核对实际落盘数，不一致就不推进游标，
        // 让下一轮自动重查这段区间。
        util::ReconcileResult recon;
        bool reconChecked = false;
        if (ok && task.action == "slip") {
            reconChecked = true;
            recon = util::ReconcileSlip(downloadDir, task.reconcileTag);
            if (recon.skipped) {
                // 没有可对账的数据（本期无回单 / 文件未生成），不判定为失败，
                // 但明确记录下来，避免"看起来通过了其实没校验"。
                spdlog::warn("[BATCH] {} {} 对账跳过: {}",
                             task.Display(), task.label, recon.detail);
            } else if (recon.matched) {
                spdlog::info("[BATCH] {} {} 对账通过: {}",
                             task.Display(), task.label, recon.detail);
            } else {
                spdlog::error("[BATCH] {} {} 对账失败: {} —— 游标不推进，下轮重查",
                              task.Display(), task.label, recon.detail);
                ok = false;                        // 视为本次任务失败
                reason = "对账失败: " + recon.detail;
                ++stat.reconcileFailCount;
            }
        }

        if (ok) {
            ++stat.okCount;
            spdlog::info("[BATCH] {} {} -> OK", task.Display(), task.label);

            // 成功才推进游标：失败时保持上次位置，下一轮会重试这段区间
            if (task.incremental && !end.empty()) {
                std::string serr;
                if (util::ConfigDbSaveQueryCursor(cfgPath, task.instance,
                                                  task.action, end, serr)) {
                    spdlog::info("[BATCH] {} {} 游标更新为 {}",
                                 task.Display(), task.label, end);
                } else {
                    spdlog::warn("[BATCH] {} {} 游标写入失败: {}",
                                 task.Display(), task.label, serr);
                }
            }
        } else {
            ++stat.failCount;
            spdlog::error("[BATCH] {} {} -> FAIL ({})",
                          task.Display(), task.label, reason);
            // 收集失败明细供告警出口使用
            stat.failures.push_back({task.instance.empty() ? task.bank
                                                           : task.instance,
                                     task.label, reason});
        }

        // ---- 审计 ----
        if (opts.auditEnabled) {
            util::GlobalAudit().Write(
                ok ? "task" : "task_fail",
                task.instance.empty() ? task.bank : task.instance,
                task.bank, task.action,
                ok ? "ok" : "fail",
                ok ? "" : reason,
                {{"begin", begin}, {"end", end},
                 {"expected", reconChecked ? std::to_string(recon.expected) : ""},
                 {"actual",   reconChecked ? std::to_string(recon.actual)   : ""},
                 {"range_src", begin.empty() ? "" : (end + "|" + begin)}});
        }
    }

    teardown();
    return stat;
}

} // namespace app
} // namespace newrpa
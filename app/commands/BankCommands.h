#pragma once
// ============================================================================
// 银行业务命令集 —— 从 app/main.cpp 的 13 个 action 分支逐字迁移
//
// P1 原则：行为完全等价。日志文本、参数校验、Login 调用时机均保持原样。
// 命令只描述"做什么"，前置的插件加载 / Chrome 启动 / CDP 连接仍在 MainRun。
// ============================================================================

#include "newrpa/arch/Command.h"
#include "newrpa/arch/Tuning.h"
#include "newrpa/util/ConfigDb.h"
#include "newrpa/util/CredentialError.h"

#include <spdlog/spdlog.h>

#include <memory>
#include <string>

namespace newrpa {
namespace app {

// 创建并注册全部命令的总线工厂
std::unique_ptr<arch::CommandBus> MakeBankCommandBus();

// 公共基类：提供与原 main.cpp 一致的 Login / 参数校验辅助
class BankCommandBase : public arch::ICommand {
protected:
    // P5：直接调用 Result<T> 唯一接口；返回原始字符串保证日志文本不变
    // 登录守卫（login_guard 表）就挂在这一层，所有登录路径都会经过：
    //   1. 进登录前先查 locked，锁定则直接拒绝（不发任何凭据出去）
    //   2. 失败时仅对「凭证错误」累计 +1，达到阈值自动锁定
    //   3. 成功后清零累计次数
    // 复位方式是人工改 config.db 的 login_guard 表，不提供自动解锁。
    static std::string LoginViaPlugin(arch::AppContext& ctx) {
        if (!ctx.bankPlugin) return "";

        const std::string& bank = ctx.bank.bankName;
        const std::string& cfgPath = ctx.configPath;
        const bool guardEnabled = !bank.empty() && !cfgPath.empty();

        // --- 1. 锁定检查 ---
        if (guardEnabled) {
            util::LoginGuard g;
            std::string gerr;
            if (util::ConfigDbLoadLoginGuard(cfgPath, bank, g, gerr)) {
                if (g.locked) {
                    spdlog::error(
                        "[GUARD] 银行 {} 已锁定（凭证错误 {} 次，末次: {}），拒绝登录。"
                        "确认凭据无误后，请人工将 config.db 的 login_guard 表中 "
                        "bank='{}' 的 locked 改为 0（或清零 fail_count）再重试。",
                        bank, g.failCount,
                        g.lastError.empty() ? "-" : g.lastError, bank);
                    return "error: bank locked (manual reset required)";
                }
            } else {
                spdlog::warn("[GUARD] 读取登录守卫失败（本次不拦截）: {}", gerr);
            }
        }

        auto r = ctx.bankPlugin->Login();
        std::string raw = r.ok() ? r.value().raw : r.error().message;

        const bool success = r.ok() && (raw == "ok" || raw == "already logged in");

        if (!guardEnabled) return raw;

        // --- 2/3. 成功清零；失败按凭证错误计数 ---
        std::string gerr;
        if (success) {
            if (!util::ConfigDbClearLoginFails(cfgPath, bank, gerr))
                spdlog::warn("[GUARD] 清零失败计数失败: {}", gerr);
            return raw;
        }

        if (util::IsCredentialErrorText(raw)) {
            util::LoginGuard after;
            if (util::ConfigDbRecordLoginFail(cfgPath, bank, raw,
                                              arch::tuning::kLoginGuardMaxFails,
                                              after, gerr)) {
                if (after.locked) {
                    spdlog::error(
                        "[GUARD] 银行 {} 凭证错误累计 {} 次，已锁定。"
                        "请人工复位 config.db 的 login_guard 表后再登录。",
                        bank, after.failCount);
                } else {
                    spdlog::warn("[GUARD] 银行 {} 凭证错误累计 {}/{} 次，"
                                 "再错 {} 次将锁定。",
                                 bank, after.failCount,
                                 arch::tuning::kLoginGuardMaxFails,
                                 arch::tuning::kLoginGuardMaxFails - after.failCount);
                }
            } else {
                spdlog::warn("[GUARD] 记录登录失败失败: {}", gerr);
            }
        } else {
            // 环境类失败（页面/超时/控件）不计入，避免误锁
            spdlog::info("[GUARD] 银行 {} 登录失败但非凭证错误，不计入锁定次数: {}",
                         bank, raw);
        }
        return raw;
    }

    // 对应原代码 "plugin->Login();"（不检查返回值）
    //
    // 注意：批量巡检下不能再用它——登录失败仍会继续查数，导致任务"秒回 OK"
    // 但实际一条数据都没拿到（日志表现为 hid-mouse-open-failed 后紧跟 OK）。
    // 批量流程改为显式登录一次 + 失败即中止，见 LoginOnce。
    static void LoginQuiet(arch::AppContext& ctx) { LoginViaPlugin(ctx); }

    // 登录且校验结果；已登录则直接返回 true，避免每个任务重复登录。
    // 供批量巡检使用：同一银行实例的 4 个任务共用一次登录。
    static bool LoginOnce(arch::AppContext& ctx, std::string& failReason) {
        if (!ctx.bankPlugin) { failReason = "no plugin"; return false; }

        // 插件内部已登录则跳过（各插件 Login() 会返回 "already logged in"，
        // 但先探一次可避免重复触发浏览器动作）
        std::string r = LoginViaPlugin(ctx);
        if (r == "ok" || r == "already logged in") return true;
        failReason = r.empty() ? "login failed" : r;
        return false;
    }

    // 对应原代码严格检查 Login 的分支（all / all-accounts / sniff / http-session）
    static bool LoginStrict(arch::AppContext& ctx, const std::string& tag) {
        if (!ctx.bankPlugin) {
            spdlog::error("[{}] No plugin", tag);
            return false;
        }
        std::string r = LoginViaPlugin(ctx);
        spdlog::info("[{}] Login result: {}", tag, r);
        if (r != "ok" && r != "already logged in") {
            spdlog::error("[{}] Login failed, abort", tag);
            return false;
        }
        return true;
    }

    static bool RequireRange(arch::AppContext& ctx) {
        if (ctx.begin.empty() || ctx.end.empty()) {
            spdlog::error("--begin and --end required");
            return false;
        }
        return true;
    }
};

// ---- 简单业务命令 ----
class LoginCommand : public BankCommandBase {
public:
    std::string name() const override { return "login"; }
    // P1 保持原行为：能力检查与错误文本在 execute 内部完成，不交给总线
    uint32_t requiredCaps() const override { return 0; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class CurBalCommand : public BankCommandBase {
public:
    std::string name() const override { return "curbal"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class CurTranCommand : public BankCommandBase {
public:
    std::string name() const override { return "curtran"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class HisTranCommand : public BankCommandBase {
public:
    std::string name() const override { return "histran"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class SlipCommand : public BankCommandBase {
public:
    std::string name() const override { return "slip"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class PaymentCommand : public BankCommandBase {
public:
    std::string name() const override { return "payment"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class ApprovalCommand : public BankCommandBase {
public:
    std::string name() const override { return "approval"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class QueryCommand : public BankCommandBase {
public:
    std::string name() const override { return "query"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

// ---- 复合流程命令 ----
class AllCommand : public BankCommandBase {
public:
    std::string name() const override { return "all"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

// 支持 "all-accounts" 与别名 "all-account"
class AllAccountsCommand : public BankCommandBase {
public:
    explicit AllAccountsCommand(std::string alias = "all-accounts")
        : alias_(std::move(alias)) {}
    std::string name() const override { return alias_; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
private:
    std::string alias_;
};

// ---- 抓包 / HTTP 模式命令 ----
class SniffCommand : public BankCommandBase {
public:
    std::string name() const override { return "sniff"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class HttpDirectCommand : public BankCommandBase {
public:
    std::string name() const override { return "http-direct"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

class HttpSessionCommand : public BankCommandBase {
public:
    std::string name() const override { return "http-session"; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

// ---- 批量巡检命令 ----
// 生产者/消费者模型：把所有银行的余额/今日交易/历史交易/电子回单
// 展开成队列，单线程串行执行；每轮之间按 batchIntervalSec 等待。
class BatchCommand : public BankCommandBase {
public:
    std::string name() const override { return "batch"; }
    uint32_t requiredCaps() const override { return 0; }
    bool needLogin() const override { return false; }
    arch::ResultVoid execute(arch::AppContext& ctx) override;
};

} // namespace app
} // namespace newrpa

// ============================================================================
// RunSession 实现 —— 从 main.cpp::MainRun 原样搬出，行为保持不变
//
// 搬迁时逐字保留了原有日志文本、重试次数与执行顺序，便于出问题时对照旧日志。
// ============================================================================

#include "RunSession.h"

#include "newrpa/arch/Tuning.h"
#include "newrpa/cdp/CDPDomains.h"
#include "newrpa/util/StringUtils.h"

#include "commands/BankCommands.h"

#include <spdlog/spdlog.h>

#include <chrono>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace newrpa {
namespace app {

using arch::MakeFail;
using arch::MakeOk;
using arch::Result;
using arch::ResultVoid;

std::shared_ptr<cdp::CDPSession>
AttachToBrowser(chrome::ChromeBrowser& browser, std::string& errOut) {
    // 复用浏览器启动自带的 page，避免 PUT /json/new
    //（Chrome 156+ 的 /json/new 在启动瞬间存在竞态）
    chrome::ChromeTarget target;
    bool foundPage = false;
    for (int attempt = 0;
         attempt < arch::tuning::kPageTargetRetries && !foundPage; ++attempt) {
        auto targets = browser.ListTargets();
        // 优先非 about:blank
        for (auto& t : targets) {
            if (t.type == "page" && !t.wsUrl.empty() && t.url != "about:blank") {
                target = t; foundPage = true; break;
            }
        }
        if (!foundPage) {
            for (auto& t : targets) {
                if (t.type == "page" && !t.wsUrl.empty()) {
                    target = t; foundPage = true; break;
                }
            }
        }
        if (!foundPage) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(arch::tuning::kShortWaitMs));
        }
    }
    // 兜底：实在没有 page 才 CreatePage，并捕获异常重试
    if (!foundPage) {
        for (int attempt = 0;
             attempt < arch::tuning::kPageCreateRetries && !foundPage; ++attempt) {
            try {
                target = browser.CreatePage("about:blank");
                foundPage = true;
            } catch (const std::exception& e) {
                spdlog::warn("[Main] CreatePage retry {}: {}", attempt + 1, e.what());
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(arch::tuning::kPlusSettleMs));
            }
        }
    }
    if (!foundPage) {
        errOut = "No usable page target after retries";
        return nullptr;
    }
    spdlog::info("Using page: {} ({})", target.id, target.url);

    auto session = browser.Connect(target);
    if (!session) {
        errOut = "CDP session failed";
        return nullptr;
    }
    spdlog::info("CDP connected: {}", target.wsUrl);

    // 开启常用 CDP domain（Chrome 156+ 部分需要显式 enable）
    try {
        session->CallNoWait("Page.enable");
        session->CallNoWait("Runtime.enable");
        session->CallNoWait("Network.enable");
        std::this_thread::sleep_for(
            std::chrono::milliseconds(arch::tuning::kPlusSettleMs));
    } catch (...) {}

    return session;
}

const plugin::BankConfig* FindBankConfig(const util::GlobalConfig& cfg,
                                         const std::string& name) {
    for (auto& b : cfg.banks) {
        if (b.bankName == name || b.displayName == name ||
            b.InstanceKey() == name) {
            return &b;
        }
    }
    if (!name.empty()) {
        spdlog::error("Bank '{}' not found in config", name);
        spdlog::info("Available banks:");
        for (auto& b : cfg.banks)
            spdlog::info("  - {} ({})", b.bankName, b.displayName);
    }
    return nullptr;
}

Result<RunSession> PrepareRunSession(const util::GlobalConfig& cfg,
                                     const plugin::BankConfig& bankCfg,
                                     int cliPort,
                                     bool noLaunch,
                                     bool headless,
                                     bool freshStart) {
    RunSession s;

    // ---- 1. 加载插件 ----
    // loader 必须存进 RunSession 一起存活：它的析构函数会 FreeLibrary
    // 卸载插件 DLL，若在函数返回时就析构，插件对象的虚表就悬空了。
    s.loader = std::make_unique<plugin::PluginLoader>();
    s.loader->ScanDir(cfg.pluginDir);
    s.plugin = s.loader->Create(bankCfg.bankName);
    if (!s.plugin) {
        return Result<RunSession>::Fail(
            "run.no_plugin",
            "Plugin '" + bankCfg.bankName + "' not found. Is DLL compiled?");
    }
    spdlog::info("Plugin loaded: {} ({})",
                 s.plugin->GetId(), s.plugin->GetDisplayName());

    // ---- 2. 启动 / 连接 Chrome ----
    if (!noLaunch) {
        chrome::ChromeLauncher::Options opts;
        opts.headless = headless || cfg.headless;
        // 银行级覆盖 > 全局：KLB 等需要专属 profile（带安全控件扩展）的银行
        opts.port = cliPort ? cliPort
                            : (bankCfg.chromePort > 0 ? bankCfg.chromePort
                                                      : cfg.chromePort);
        opts.userDataDir = !bankCfg.chromeProfileDir.empty()
                               ? bankCfg.chromeProfileDir
                               : cfg.chromeProfileDir;
        if (!cfg.chromePath.empty()) opts.executablePath = cfg.chromePath;
        opts.extraArgs  = cfg.chromeArgs;
        opts.prefsJson  = cfg.chromePrefsJson;
        opts.extensions = cfg.extensionPaths;

        s.launcher = std::make_unique<chrome::ChromeLauncher>(opts);
        // 登录前先清掉占用该端口的旧浏览器再重开，保证 profile / Cookie /
        // 会话都是干净的。noLaunch 模式不做清理（那是复用用户已开的浏览器）。
        const bool ok = freshStart ? s.launcher->LaunchFresh()
                                   : s.launcher->Launch();
        if (!ok) {
            return Result<RunSession>::Fail("run.chrome_launch_failed",
                                            "Chrome launch failed");
        }
        s.port = s.launcher->GetPort();
        s.browser = std::make_shared<chrome::ChromeBrowser>(s.port);
    } else {
        s.port = cliPort ? cliPort : cfg.chromePort;
        s.browser = std::make_shared<chrome::ChromeBrowser>(s.port);
    }

    // ---- 3. 获取页面 + CDP session（与 batch 共用同一实现）----
    spdlog::info("Opening page...");
    std::string attachErr;
    s.session = AttachToBrowser(*s.browser, attachErr);
    if (!s.session) {
        return Result<RunSession>::Fail("run.attach_failed", attachErr);
    }

    // ---- 4. 注入插件依赖 ----
    s.plugin->SetSession(s.session, s.browser);
    s.plugin->SetConfig(bankCfg);

    return Result<RunSession>::Ok(std::move(s));
}

ResultVoid ExecuteCommand(const std::string& action,
                          const std::string& configPath,
                          const util::GlobalConfig& cfg,
                          const plugin::BankConfig& bankCfg,
                          RunSession& s,
                          std::string begin,
                          std::string end,
                          std::string amount,
                          std::string nums,
                          std::string paccno,
                          std::string no,
                          bool reuseCookie) {
    spdlog::info("Running action: {}", action);

    arch::AppContext ctx = arch::AppContextBuilder()
                               .WithAction(action)
                               .WithRange(std::move(begin), std::move(end))
                               .WithPayment(std::move(amount), std::move(nums),
                                            std::move(paccno))
                               .WithNo(std::move(no))
                               .WithReuseCookie(reuseCookie)
                               .WithConfigPath(configPath)
                               .WithBank(bankCfg)
                               .WithPlugin(s.plugin.get())
                               .WithSession(s.session)
                               .WithBrowser(s.browser)
                               .WithGlobalConfig(&cfg)
                               .WithDownloadDir(fs::absolute("downloads").string())
                               .WithStateDir(fs::absolute("state").string())
                               .Build();

    auto bus = MakeBankCommandBus();
    auto result = bus->Execute(action, ctx);
    if (!result) {
        if (result.error().code == "command.unknown")
            spdlog::error("Unknown action: {}", action);
        else if (!result.error().message.empty())
            spdlog::error("{}", result.error().message);
    }
    return result;
}

} // namespace app
} // namespace newrpa
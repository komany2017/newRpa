#pragma once
// ============================================================================
// RunSession — 单银行一次运行所需的资源装配
//
// 背景：原来 main.cpp 的 MainRun 里混着「找配置 → 加载插件 → 启动 Chrome →
// 连 CDP → 注入依赖 → 分发命令」近 170 行过程式代码，batch 里又复制了一份
// 类似逻辑。这里把资源准备抽成可复用函数，让 MainRun 只剩参数解析 + 分发。
//
// 关键点：RunSession 持有 launcher 的所有权。ChromeLauncher 析构会杀 Chrome，
// 所以它必须活得比命令久——这就是不能把这段塞进 CommandBus::Execute 的原因
// （局部变量会在命令返回时被析构，浏览器立刻被关掉）。
// ============================================================================

#include "newrpa/arch/Context.h"
#include "newrpa/arch/Result.h"
#include "newrpa/chrome/ChromeBrowser.h"
#include "newrpa/cdp/CDPSession.h"
#include "newrpa/plugin/IBankPlugin.h"
#include "newrpa/util/Config.h"

#include <memory>
#include <string>

namespace newrpa {
namespace app {

// 一次运行持有的一组资源。
//
// 析构顺序很关键：成员按声明顺序构造、逆序析构，而依赖方向是
//   plugin 依赖 session 依赖 browser 依赖 launcher
// 因此想要「插件先死、launcher 后死」，声明顺序必须是 launcher 在最后。
// 反之（plugin 写在前面）会导致插件析构时访问已释放的会话，实测会段错误。
//
// 另外必须持有 PluginLoader：它的析构函数会 FreeLibrary 卸载插件 DLL，
// 一旦 loader 先于 plugin 销毁，插件对象的虚表指针就悬空，
// 之后任何虚调用（如 Capabilities()）都会崩。这是踩过的坑。
struct RunSession {
    std::unique_ptr<plugin::IBankPlugin>    plugin;    // 最先析构
    std::shared_ptr<cdp::CDPSession>        session;
    std::shared_ptr<chrome::ChromeBrowser>  browser;
    std::unique_ptr<plugin::PluginLoader>   loader;    // 必须晚于 plugin 析构
    std::unique_ptr<chrome::ChromeLauncher> launcher;  // 最后析构

    // 本次实际使用的 CDP 端口（便于日志与排查）
    int port = 0;
};

// 在已启动的浏览器上建立一条可用的 CDP 会话。
//
// 做三件事：找一个可用 page（避免 /json/new 竞态）→ Connect → 开启常用 domain。
// run 与 batch 都需要这段，抽出来避免两处各写一份、改一处忘另一处。
//
// 失败时 errOut 给出可直接展示的原因。
std::shared_ptr<cdp::CDPSession>
AttachToBrowser(chrome::ChromeBrowser& browser, std::string& errOut);

// 按名称查找银行配置。
//   匹配顺序：bankName → displayName → instanceId（同名银行靠 instanceId 区分）
//   未找到返回 nullptr，并打印可用银行列表。
const plugin::BankConfig* FindBankConfig(const util::GlobalConfig& cfg,
                                         const std::string& name);

// 准备一次单银行运行所需的全部资源（插件 + 浏览器 + CDP 会话），并注入依赖。
//
//   cliPort   命令行 --chrome-port 覆盖值，0 = 用配置
//   noLaunch   true = 不启动浏览器，连接已运行的实例
//   freshStart true = 启动前清掉占用该端口的旧浏览器（登录前清理）
//
// 失败时 Result.error().message 已包含可直接展示的中文原因。
arch::Result<RunSession> PrepareRunSession(const util::GlobalConfig& cfg,
                                           const plugin::BankConfig& bankCfg,
                                           int cliPort,
                                           bool noLaunch,
                                           bool headless,
                                           bool freshStart = true);

// 用已准备好的资源执行一次命令（组装 AppContext + 走命令总线）。
// 返回的命令结果原样透出；RunSession 仍归调用方所有。
arch::ResultVoid ExecuteCommand(const std::string& action,
                                const std::string& configPath,
                                const util::GlobalConfig& cfg,
                                const plugin::BankConfig& bankCfg,
                                RunSession& s,
                                std::string begin = "",
                                std::string end = "",
                                std::string amount = "",
                                std::string nums = "",
                                std::string paccno = "",
                                std::string no = "",
                                bool reuseCookie = false);

} // namespace app
} // namespace newrpa
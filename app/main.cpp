// ============================================================================
// NewRpa-Next — 主控程序 (CLI)
//
// 用法：
//   newrpa run --bank ICBC --action login
//   newrpa run --bank ICBC --action curbal
//   newrpa run --bank ICBC --action curtran
//   newrpa run --bank ICBC --action histran --begin 2026-11-01 --end 2026-11-20
//   newrpa run --bank ICBC --action slip --begin 2026-11-01 --end 2026-11-20
//   newrpa list                      # 列出已加载插件
//   newrpa init                      # 生成默认 config.json
//   newrpa chrome                    # 单独启动 Chrome + 调试端口
//   newrpa ocr --file a.png [--codetype 1004]   # 超级鹰打码自测
//   newrpa encrypt --value 明文       # AES 加密 → enc:v1:...（密钥: config crypto.aesKey）
//   newrpa decrypt --value enc:v1:... # AES 解密自检
//   newrpa keygen-rsa [--bits 2048]   # 生成 RSA 密钥对到 config 指定的 PEM 路径
//   newrpa sign --value 数据          # RSA 私钥签名 → base64（私钥: config crypto.rsaPrivateKeyFile）
//   newrpa verify --value 数据 --signature BASE64  # RSA 公钥验签
// ============================================================================

#include "newrpa/cdp/CDPDomains.h"
#include "newrpa/chrome/ChromeBrowser.h"
#include "newrpa/net/HttpSession.h"
#include "newrpa/ocr/ChaojiyingOcr.h"
#include "newrpa/plugin/IBankPlugin.h"
#include "newrpa/util/Config.h"
#include "newrpa/util/LogSetup.h"
#include "commands/BankCommands.h"
#include "RunSession.h"
#include "newrpa/arch/Context.h"
#include "newrpa/arch/Tuning.h"
#include "newrpa/util/StringUtils.h"
#include "newrpa/crypto/Crypto.h"
#include "newrpa/util/ConfigDb.h"
#include "newrpa/util/SingleInstance.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <cxxabi.h>

namespace fs = std::filesystem;
namespace tuning = newrpa::arch::tuning; // 时序/超时/重试集中常量

static void PrintUsage() {
    std::cout << R"(
NewRpa-Next — C++20 + CDP + Chrome 银行 RPA

Usage:
  newrpa.exe init
  newrpa.exe chrome [--port PORT] [--headless] [--profile DIR]
  newrpa.exe list
  newrpa.exe unlock --bank BANK [--config FILE]   人工复位被锁定的银行
  newrpa.exe unlock --all [--config FILE]         复位所有银行
  newrpa.exe batch [--bank BANK] [--config FILE]
                    批量巡检: 一次遍历所有银行的余额/今日交易/历史交易/电子回单
                    不指定 --bank = 全量; 指定 = 只跑该银行
                    调度参数见 config.db: batchIntervalSec / batchRounds /
                    batchIntervalDays / batchDailyTimes
                    (batchRounds=0 为常驻, Ctrl+C 可中断等待并优雅退出)
  newrpa.exe run --bank BANK_NAME --action ACTION [options]
  newrpa.exe ocr --file IMG.png [--codetype 1004]   超级鹰打码自测（公共凭据）
  newrpa.exe encrypt --value 明文     密码加密，输出 enc:v1:... （密钥: config crypto.aesKey）
  newrpa.exe decrypt --value enc:v1:... 密码解密自检
  newrpa.exe keygen-rsa [--bits 2048] 生成 RSA 密钥对到 config crypto.rsaPrivateKeyFile/rsaPublicKeyFile
  newrpa.exe sign --value 数据        RSA 私钥签名，输出 base64
  newrpa.exe verify --value 数据 --signature BASE64   RSA 公钥验签
  newrpa.exe config-import --from OLD.json [--config CONFIG.db]   JSON 迁移到加密 db
  newrpa.exe config-export --to OUT.json [--config CONFIG.db]    加密 db 导出 JSON（调试用）
  newrpa.exe config-decrypt --to OUT.db [--config CONFIG.db]     解密导出明文 sqlite（DB Browser 可打开）

Actions:
  all-accounts  所有账号: 历史交易(增量,优先)/当日交易/余额/回单
                 (别名: all-account)
  login         登录网银
  curbal        查询当日余额
  curtran       查询当日交易
  histran       查询历史交易 (需要 --begin --end)
  slip          下载电子回单 (需要 --begin --end)
  payment       发起付款 (需要 --amount --nums --paccno)
  approval      审批 (需要 --no)
  query         查询交易状态 (需要 --no)
  sniff         抓包: 真实登录后记录所有 XHR/Fetch 请求与 Cookie 到 sniff_result.json
  http-direct   混合模式: CDP 登录 + 纯 HTTP 直连下载数据 (无浏览器点击取数)
  http-session  通用模式: RPA 登录 → 抓 Cookie 持久化 → 带 Cookie 按 httpTasks 取数
                (配合 --reuse-cookie 可直接复用 Cookie，跳过登录)

Options:
  --config FILE       配置文件路径，默认 ./config.json
  --chrome-port N     Chrome 调试端口，默认从 config 读取或 9222
  --no-launch         不自动启动 Chrome，假设已有 Chrome 实例
  --begin YYYY-MM-DD
  --end   YYYY-MM-DD
  --amount STR
  --nums   STR
  --paccno STR
  --no     STR
  --bank NAME         ICBC / TZB / CZBANK ...
  --action ACTION     见上
  --log-file PATH     日志文件路径，默认 <exe目录>/logs/newrpa.log
  --reuse-cookie      http-session 时跳过登录，复用 state/cookies_<BANK>.json
)";
}

// 简易命令行解析
struct Args {
    std::string cmd; // run / list / init / chrome / ocr
    std::string bank;
    std::string action;
    std::string config = "./config.json";
    std::string begin, end;
    std::string amount, nums, paccno, no;
    std::string file, codeType; // ocr: 图片路径 / codetype
    std::string value; // encrypt/decrypt/sign/verify: 待处理的串
    std::string signature; // verify: base64 签名
    std::string fromFile, toFile; // config-import / config-export
    size_t rsaBits = 2048; // keygen-rsa: 密钥位数
    int chromePort = 0;
    bool noLaunch = false;
    bool headless = false;
    bool reuseCookie = false;
    bool        all = false;      // unlock --all：复位所有银行
    std::string profileDir;
    std::string logFile; // --log-file，空表示用默认路径

    static Args Parse(int argc, char** argv) {
        Args a;
        for (int i = 1; i < argc; ++i) {
            std::string s = argv[i];
            auto next = [&](std::string& dst) {
                if (i + 1 < argc) {
                    dst = argv[++i];
                    return true;
                }
                return false;
            };
            if (s == "init") {
                a.cmd = "init";
            } else if (s == "list") {
                a.cmd = "list";
            } else if (s == "chrome") {
                a.cmd = "chrome";
            } else if (s == "run") {
                a.cmd = "run";
            } else if (s == "batch") {
                a.cmd = "batch";
                // batch 支持可选的 --bank：不指定 = 全部银行一次跑完；
                // 指定则只跑该银行的四类任务。
                if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
                    a.bank = argv[++i];
                }
            } else if (s == "unlock") {
                a.cmd = "unlock";
            } else if (s == "ocr") {
                a.cmd = "ocr";
            } else if (s == "encrypt") {
                a.cmd = "encrypt";
            } else if (s == "decrypt") {
                a.cmd = "decrypt";
            } else if (s == "keygen-rsa") {
                a.cmd = "keygen-rsa";
            } else if (s == "sign") {
                a.cmd = "sign";
            } else if (s == "verify") {
                a.cmd = "verify";
            } else if (s == "config-import") {
                a.cmd = "config-import";
            } else if (s == "config-export") {
                a.cmd = "config-export";
            } else if (s == "--bank")
                next(a.bank);
            else if (s == "--file")
                next(a.file);
            else if (s == "--value")
                next(a.value);
            else if (s == "--signature")
                next(a.signature);
            else if (s == "--from")
                next(a.fromFile);
            else if (s == "--to")
                next(a.toFile);
            else if (s == "--bits") {
                if (i + 1 < argc) a.rsaBits = (size_t)std::stoul(argv[++i]);
            } else if (s == "--codetype")
                next(a.codeType);
            else if (s == "--action")
                next(a.action);
            else if (s == "--config")
                next(a.config);
            else if (s == "--begin")
                next(a.begin);
            else if (s == "--end")
                next(a.end);
            else if (s == "--amount")
                next(a.amount);
            else if (s == "--nums")
                next(a.nums);
            else if (s == "--paccno")
                next(a.paccno);
            else if (s == "--no")
                next(a.no);
            else if (s == "--chrome-port" || s == "--port") { // --port 是 chrome 子命令的简写
                if (i + 1 < argc) {
                    a.chromePort = std::atoi(argv[++i]);
                }
            } else if (s == "--no-launch") {
                a.noLaunch = true;
            } else if (s == "--headless") {
                a.headless = true;
            } else if (s == "--reuse-cookie") {
                a.reuseCookie = true;
            } else if (s == "--all") {
                a.all = true;
            } else if (s == "--profile")
                next(a.profileDir);
            else if (s == "--log-file")
                next(a.logFile);
            else if (s == "--help" || s == "-h") {
                a.cmd = "help";
            }
        }
        return a;
    }
};

// ----------------------------------------------------------------------------

int MainInit(const std::string& cfgPath) {
    if (fs::exists(cfgPath)) {
        spdlog::warn("{} already exists", cfgPath);
        return 0;
    }
    newrpa::util::SaveDefaultConfig(cfgPath);
    spdlog::info("Generated default config: {}", cfgPath);
    spdlog::info("Edit bank credentials in that file, then run again.");
    return 0;
}

int MainChrome(const Args& args, const newrpa::util::GlobalConfig& cfg) {
    newrpa::chrome::ChromeLauncher::Options opts;
    if (!args.profileDir.empty())
        opts.userDataDir = args.profileDir;
    else if (!cfg.chromeProfileDir.empty())
        opts.userDataDir = cfg.chromeProfileDir;
    if (args.chromePort)
        opts.port = args.chromePort;
    else if (cfg.chromePort > 0)
        opts.port = cfg.chromePort;
    if (args.headless || cfg.headless) opts.headless = true;
    if (!cfg.chromePath.empty()) opts.executablePath = cfg.chromePath;
    // 与 run 命令一致的启动参数 / prefs / 扩展
    opts.extraArgs = cfg.chromeArgs;
    opts.prefsJson = cfg.chromePrefsJson;
    opts.extensions = cfg.extensionPaths;

    newrpa::chrome::ChromeLauncher launcher(opts);
    if (!launcher.Launch()) {
        spdlog::error("Chrome launch failed");
        return 1;
    }
    spdlog::info("Chrome ready on port {}", launcher.GetPort());
    spdlog::info("Press Ctrl+C to exit...");
    for (;;) std::this_thread::sleep_for(std::chrono::milliseconds(tuning::kRowGapMs));
    return 0;
}

int MainListPlugins(const newrpa::util::GlobalConfig& cfg) {
    newrpa::plugin::PluginLoader loader;
    loader.ScanDir(cfg.pluginDir);
    auto ids = loader.ListIds();
    if (ids.empty()) {
        spdlog::warn("No plugins found in {}", cfg.pluginDir);
        return 0;
    }
    spdlog::info("Loaded {} plugin(s):", ids.size());
    for (auto& id : ids) spdlog::info("  - {}", id);
    return 0;
}
template <typename T>
std::string get_readable_type_name() {
    int status = 0;
    // 调用 ABI 解码函数
    char* demangled = abi::__cxa_demangle(typeid(T).name(), nullptr, nullptr, &status);

    // 使用 unique_ptr 自动管理内存释放
    std::unique_ptr<char, decltype(&std::free)> guard(demangled, &std::free);

    // 如果解码成功返回解码后的名称，否则回退到原始名称
    return (status == 0 && guard) ? std::string(guard.get()) : typeid(T).name();
}
// ----------------------------------------------------------------------------
// 批量巡检入口：不指定 --bank 时遍历配置里的所有银行
// ----------------------------------------------------------------------------
int MainBatch(const Args& args, const newrpa::util::GlobalConfig& cfg) {
    if (cfg.banks.empty()) {
        spdlog::error("[BATCH] 配置里没有银行，请先在配置库中添加 banks");
        return 1;
    }

    newrpa::arch::AppContext ctx =
        newrpa::arch::AppContextBuilder()
            .WithAction("batch")
            .WithConfigPath(args.config)
            .WithGlobalConfig(&cfg)
            .WithDownloadDir(fs::absolute("downloads").string())
            .WithStateDir(fs::absolute("state").string())
            .Build();
    // --bank 可选：指定时只跑该银行，未指定则全部银行一次跑完
    ctx.bank.bankName = args.bank;

    auto bus = newrpa::app::MakeBankCommandBus();
    spdlog::info("action: {}-typeof:{}", ctx.action,get_readable_type_name<decltype(bus)>());
    auto result = bus->Execute("batch", ctx);
    if (!result) {
        if (!result.error().message.empty())
            spdlog::error("{}", result.error().message);
        return 1;
    }
    return 0;
}

int MainRun(const Args& args, const newrpa::util::GlobalConfig& cfg) {
    try {
        // 1. 找到目标银行
        const newrpa::plugin::BankConfig* bankCfg =
            newrpa::app::FindBankConfig(cfg, args.bank);
        if (!bankCfg) return 1;

        // 2~5. 装配运行资源：插件 + 浏览器 + CDP 会话 + 注入依赖
        //      这段原来内联在这里近 130 行，已抽到 app/RunSession.cpp。
        auto prep = newrpa::app::PrepareRunSession(
            cfg, *bankCfg, args.chromePort, args.noLaunch,
            args.headless, /*freshStart=*/true);
        if (!prep) {
            spdlog::error("{}", prep.error().message);
            return 1;
        }
        auto session = std::move(prep.value());

        // 6. 执行 action —— 走命令总线
        auto result = newrpa::app::ExecuteCommand(
            args.action, args.config, cfg, *bankCfg, session,
            args.begin, args.end, args.amount, args.nums, args.paccno,
            args.no, args.reuseCookie);
        if (!result) return 1;

        if (session.plugin) session.plugin->Close();
        return 0;
    } catch (const std::exception& e) {
        spdlog::error("Fatal error: {}", e.what());
        return 1;
    } catch (...) {
        spdlog::error("Unknown fatal error");
        return 1;
    }
}

// ----------------------------------------------------------------------------

// 超级鹰打码自测：newrpa.exe ocr --file xxx.png [--codetype 1004]
int MainOcr(const Args& args, const newrpa::ocr::OcrCred& cred) {
    if (args.file.empty()) {
        spdlog::error("ocr: 需要 --file 图片路径");
        return 1;
    }
    if (!cred.Valid()) {
        spdlog::error("打码账号未配置: 在 config.json 顶层加 ocr 段填 user / pass / softid，"
                      "或 setx CJY_USER / CJY_PASS / CJY_SOFTID 后重开终端");
        return 1;
    }
    newrpa::ocr::ChaojiyingOcr ocr(cred);
    std::string code, err;
    if (!ocr.OcrFromFile(args.file, args.codeType, code, err)) {
        spdlog::error("[OCR] {}", err);
        return 1;
    }
    std::cout << "code=" << code << std::endl;
    return 0;
}

// ----------------------------------------------------------------------------

// 加解密自检（密钥/密钥文件全部来自 config.json 顶层 crypto 段）：
//   encrypt / decrypt  : AES-256-CBC PKCS7 密码串
//   keygen-rsa         : 生成 RSA 密钥对 PEM 文件
//   sign / verify      : RSA PKCS1v15(SHA-256) 签名 / 验签
int MainCrypt(const Args& args, const newrpa::util::GlobalConfig& cfg) {
    const std::string aesKeyRaw = newrpa::crypto::ParseAesKeyHex(cfg.aesKeyHex);

    if (args.cmd == "keygen-rsa") {
        if (cfg.rsaPrivateKeyFile.empty() || cfg.rsaPublicKeyFile.empty()) {
            spdlog::error("keygen-rsa: config 缺少 crypto.rsaPrivateKeyFile / rsaPublicKeyFile");
            return 1;
        }
        if (!newrpa::crypto::RsaGenerateKeyPair(cfg.rsaPrivateKeyFile, cfg.rsaPublicKeyFile, args.rsaBits)) return 1;
        std::cout << "rsa key pair generated" << std::endl;
        return 0;
    }

    if (args.value.empty()) {
        spdlog::error("{}: 需要 --value 参数", args.cmd);
        return 1;
    }
    if (args.cmd == "encrypt") {
        if (newrpa::crypto::IsEncryptedPassword(args.value)) {
            std::cout << args.value << std::endl; // 已是密文，幂等返回
            return 0;
        }
        const std::string enc = newrpa::crypto::EncryptPassword(args.value, aesKeyRaw);
        if (enc.empty()) return 1;
        std::cout << enc << std::endl;
        return 0;
    }
    if (args.cmd == "decrypt") {
        const std::string plain = newrpa::crypto::DecryptPassword(args.value, aesKeyRaw);
        if (plain.empty() && newrpa::crypto::IsEncryptedPassword(args.value)) return 1;
        std::cout << plain << std::endl;
        return 0;
    }
    if (args.cmd == "sign") {
        if (cfg.rsaPrivateKeyFile.empty()) {
            spdlog::error("sign: config 缺少 crypto.rsaPrivateKeyFile");
            return 1;
        }
        const std::string sig = newrpa::crypto::RsaSign(args.value, cfg.rsaPrivateKeyFile);
        if (sig.empty()) return 1;
        std::cout << sig << std::endl;
        return 0;
    }
    // verify
    if (cfg.rsaPublicKeyFile.empty() || args.signature.empty()) {
        spdlog::error("verify: 需要 config crypto.rsaPublicKeyFile 和 --signature");
        return 1;
    }
    const bool ok = newrpa::crypto::RsaVerify(args.value, args.signature, cfg.rsaPublicKeyFile);
    std::cout << (ok ? "VERIFY_OK" : "VERIFY_FAIL") << std::endl;
    return ok ? 0 : 1;
}

// ----------------------------------------------------------------------------

// JSON → 加密 db（迁移工具；不改动源文件）
int MainConfigImport(const Args& args) {
    if (args.fromFile.empty()) {
        spdlog::error("config-import: 需要 --from OLD.json");
        return 1;
    }
    std::ifstream in(args.fromFile, std::ios::binary);
    if (!in.is_open()) {
        spdlog::error("config-import: cannot open {}", args.fromFile);
        return 1;
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    // 先验证是合法 JSON
    try {
        nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        spdlog::error("config-import: invalid JSON: {}", e.what());
        return 1;
    }
    std::string err;
    if (!newrpa::util::ConfigDbWrite(args.config, text, err)) {
        spdlog::error("config-import: {}", err);
        return 1;
    }
    std::cout << "imported -> " << args.config << std::endl;
    return 0;
}

// 加密 db → JSON（仅调试；导出文件含凭据，注意保管）
int MainConfigExport(const Args& args) {
    if (args.toFile.empty()) {
        spdlog::error("config-export: 需要 --to OUT.json");
        return 1;
    }
    std::string text, err;
    if (!newrpa::util::ConfigDbRead(args.config, text, err)) {
        spdlog::error("config-export: {}", err);
        return 1;
    }
    std::ofstream out(args.toFile, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        spdlog::error("config-export: cannot write {}", args.toFile);
        return 1;
    }
    out << text;
    out.close();
    std::cout << "exported -> " << args.toFile << std::endl;
    return 0;
}

// 解密导出明文 sqlite（调试用：DB Browser 等工具可直接打开；导出文件含敏感数据）
int MainConfigDecrypt(const Args& args) {
    if (args.toFile.empty()) {
        spdlog::error("config-decrypt: 需要 --to OUT.db");
        return 1;
    }
    std::string err;
    if (!newrpa::util::ConfigDbDecryptToFile(args.config, args.toFile, err)) {
        spdlog::error("config-decrypt: {}", err);
        return 1;
    }
    std::cout << "decrypted -> " << args.toFile << " (明文 sqlite，请勿提交/外传)" << std::endl;
    return 0;
}

// ----------------------------------------------------------------------------

// 登录解锁：人工复位被锁定的银行（清零 fail_count 与 locked）
//   newrpa.exe unlock --bank BOB [--config config.db]
//   newrpa.exe unlock --all       [--config config.db]
int MainUnlock(const Args& args) {
    if (args.bank.empty() && !args.all) {
        spdlog::error("unlock: 需要 --bank BANK 或 --all");
        return 1;
    }

    std::vector<std::string> targets;
    if (args.all) {
        std::string text, err;
        if (!newrpa::util::ConfigDbRead(args.config, text, err)) {
            spdlog::error("unlock: 读取配置失败: {}", err);
            return 1;
        }
        try {
            auto root = nlohmann::json::parse(text);
            if (root.contains("banks") && root["banks"].is_array())
                for (const auto& b : root["banks"])
                    targets.push_back(b.value("bankName", ""));
        } catch (const std::exception& e) {
            spdlog::error("unlock: 配置解析失败: {}", e.what());
            return 1;
        }
    } else {
        targets.push_back(args.bank);
    }

    int failed = 0;
    for (const auto& bank : targets) {
        if (bank.empty()) continue;
        newrpa::util::LoginGuard before;
        std::string gerr;
        if (!newrpa::util::ConfigDbLoadLoginGuard(args.config, bank, before, gerr)) {
            spdlog::error("[UNLOCK] {} 读取守卫状态失败: {}", bank, gerr);
            ++failed;
            continue;
        }
        if (!before.locked && before.failCount == 0) {
            spdlog::info("[UNLOCK] {} 本来就未锁定（fail=0），无需复位", bank);
            continue;
        }

        std::string err;
        if (!newrpa::util::ConfigDbResetLoginGuard(args.config, bank, err)) {
            spdlog::error("[UNLOCK] {} 复位失败: {}", bank, err);
            ++failed;
            continue;
        }
        spdlog::info("[UNLOCK] {} 已复位：fail {} -> 0，locked {} -> 0",
                     bank, before.failCount, before.locked ? 1 : 0);
    }

    if (failed > 0) {
        spdlog::error("[UNLOCK] 完成，但有 {} 个银行复位失败", failed);
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    Args args = Args::Parse(argc, argv);
    newrpa::util::SetupLogging(args.logFile, argv[0]);

    if (args.cmd.empty() || args.cmd == "help") {
        PrintUsage();
        return args.cmd.empty() ? 0 : 1;
    }

    // ----------------------------------------------------------------
    // 单例保护：只有会启动/连接 Chrome 的命令才独占。
    // 这样定时巡检在跑的时候，仍可以并行执行 list / config-* 等只读命令。
    // 互斥量随进程退出由系统释放，不会因上次异常退出而永久锁死。
    // ----------------------------------------------------------------
    newrpa::util::SingleInstance instanceGuard;
    if (newrpa::util::CommandNeedsExclusive(args.cmd)) {
        std::string conflict;
        if (!instanceGuard.Acquire("chrome", &conflict)) {
            spdlog::error("[SINGLETON] {}", conflict);
            // 同时打到 stderr，保证重定向日志时也能看到
            std::cerr << conflict << std::endl;
            return 2;   // 2 区别于一般错误，便于脚本识别"重复启动"
        }
        spdlog::info("[SINGLETON] 已获得独占运行权（scope=chrome）");
    }

    if (args.cmd == "init") return MainInit(args.config);
    if (args.cmd == "config-import") return MainConfigImport(args);
    if (args.cmd == "config-export") return MainConfigExport(args);
    if (args.cmd == "config-decrypt") return MainConfigDecrypt(args);
    if (args.cmd == "unlock") return MainUnlock(args);
    if (args.cmd == "chrome") return MainChrome(args, newrpa::util::LoadConfig(args.config));

    auto cfg = newrpa::util::LoadConfig(args.config);

    // 加解密命令（密钥来自刚加载的 cfg.crypto）
    if (args.cmd == "encrypt" || args.cmd == "decrypt" || args.cmd == "keygen-rsa" || args.cmd == "sign" ||
        args.cmd == "verify")
        return MainCrypt(args, cfg);

    // 全局打码凭据（公共，一次设置所有插件共享）：config.json ocr 段为底，
    // 环境变量 CJY_* 优先
    newrpa::ocr::OcrCred oc;
    oc.user = cfg.ocrUser;
    oc.pass = cfg.ocrPass;
    oc.softId = cfg.ocrSoftId;
    if (!cfg.ocrUrl.empty()) oc.url = cfg.ocrUrl;
    if (!cfg.ocrCodeType.empty()) oc.codeType = cfg.ocrCodeType;
    newrpa::ocr::SetGlobalOcr(newrpa::ocr::ResolveOcrCred(oc));

    if (args.cmd == "ocr") return MainOcr(args, newrpa::ocr::GlobalOcrCred());
    if (args.cmd == "list") return MainListPlugins(cfg);
    if (args.cmd == "batch") return MainBatch(args, cfg);
    if (args.cmd == "run") return MainRun(args, cfg);

    spdlog::error("Unknown command: {}", args.cmd);
    return 1;
}

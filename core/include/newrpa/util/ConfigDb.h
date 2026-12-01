#pragma once
// ============================================================================
// ConfigDb — 结构化加密配置存储（sqlite3）
//
// 设计：config.json 的每个字段拆到 sqlite3 表里，而不是把整个 JSON 加密成 BLOB。
// 敏感字段（银行 password/certPassword、ocr.user/pass）在库内保持 "enc:v1:" 密文，
// 由 LoadConfig 用 crypto.aesKey 解密（字段级加密）。
//
// 整库透明加密：磁盘上的 db 文件是 AES-256-CBC 密文，格式为
//   "NRPAENC1"(8B) + salt(16B) + IV(16B) + 密文(sqlite 文件字节)
// 密码（NEWRPA_DB_PASS > 默认 1qazxsw2A）经 PBKDF2-HMAC-SHA256 派生密钥；
// 密码错误时解密 padding 失败 → 拒绝打开。无密码的 sqlite 工具打不开该文件。
// 读写时解密到临时文件，用标准 sqlite3 操作，写完再加密回磁盘。
// auth 表仍保留 verifier 作二次校验。
// WPF 管理工具（tools/DbConfigEditor/）使用完全相同的加密格式。
//
// schema：
//   auth(salt TEXT, verifier TEXT)                  库密码校验
//   meta(k TEXT PRIMARY KEY, v TEXT, kind TEXT)     顶层标量字段
//   list_val(section TEXT, idx INTEGER, v TEXT, kind TEXT)   顶层数组字段
//   obj_val(section TEXT, k TEXT, v TEXT, kind TEXT)         对象字段(crypto/ocr/chromePrefs/httpTasks)
//   banks(id INTEGER, k TEXT, v TEXT, kind TEXT)             银行字段(EAV)
//
// kind: str / num / bool / json —— 保证 JSON 类型无损往返。
// ============================================================================
#include "newrpa/NewRpaExport.h"
#include <string>

namespace newrpa {
namespace util {

NEWRPA_API std::string ConfigDbPassword();

NEWRPA_API bool ConfigDbRead(const std::string& dbPath, std::string& jsonOut,
                             std::string& errOut);

NEWRPA_API bool ConfigDbWrite(const std::string& dbPath, const std::string& jsonText,
                              std::string& errOut);

NEWRPA_API bool ConfigDbCheckPassword(const std::string& dbPath, std::string& errOut);

// 整库解密导出明文 sqlite 文件（调试用：可用 DB Browser 等工具直接打开）。
// 注意：导出的明文库内仍含 enc:v1: 字段级密文，且包含敏感数据，注意保管。
NEWRPA_API bool ConfigDbDecryptToFile(const std::string& dbPath, const std::string& outPath,
                                      std::string& errOut);

// ----------------------------------------------------------------------------
// 增量查询游标（query_state 表）
//
// 记录「某银行 + 某类查询」上一次成功查询到的结束日期（YYYY-MM-DD）。
// 只 UPSERT 目标那一行，不整库重写，因此可以每轮巡检结束后安全调用。
// 配置库被 config-import 整体重写时，该表不会被清空。
// ----------------------------------------------------------------------------
NEWRPA_API bool ConfigDbLoadQueryCursor(const std::string& dbPath,
                                        const std::string& bank,
                                        const std::string& action,
                                        std::string& lastEndOut,
                                        std::string& errOut);

NEWRPA_API bool ConfigDbSaveQueryCursor(const std::string& dbPath,
                                        const std::string& bank,
                                        const std::string& action,
                                        const std::string& lastEnd,
                                        std::string& errOut);

// ----------------------------------------------------------------------------
// 登录守卫（login_guard 表）—— 防止连续输错导致银行侧锁号
//
// 规则：
//   * 只有「凭证类错误」（密码错 / 用户名不存在 / 被拒）才计入 fail_count；
//     页面没加载、元素找不到、超时这类环境问题不计入，避免误锁正常账户。
//   * fail_count 达到 maxFails（约定 2）时自动置 locked=1。
//   * locked=1 时拒绝登录，必须人工把 locked 改回 0（或清零 fail_count）
//     才能恢复；这是刻意保留的人工复位闸门。
// ----------------------------------------------------------------------------
struct LoginGuard {
    int         failCount = 0;   // 凭证类错误累计次数
    bool        locked    = false; // true = 已锁定，拒绝登录
    std::string lastError;       // 最后一次凭证错误原文（便于排查）
};

// 读取守卫状态；表里没有该银行记录时返回全零（未锁定）
NEWRPA_API bool ConfigDbLoadLoginGuard(const std::string& dbPath,
                                       const std::string& bank,
                                       LoginGuard& out,
                                       std::string& errOut);

// 记录一次凭证错误（+1），达到 maxFails 自动锁定；返回写入后的状态
NEWRPA_API bool ConfigDbRecordLoginFail(const std::string& dbPath,
                                        const std::string& bank,
                                        const std::string& lastError,
                                        int maxFails,
                                        LoginGuard& out,
                                        std::string& errOut);

// 人工复位：fail_count 与 locked 全部清零
NEWRPA_API bool ConfigDbResetLoginGuard(const std::string& dbPath,
                                        const std::string& bank,
                                        std::string& errOut);

// 登录成功后清空累计次数（等价于复位，但语义上用于正常成功路径）
NEWRPA_API bool ConfigDbClearLoginFails(const std::string& dbPath,
                                        const std::string& bank,
                                        std::string& errOut);

} // namespace util
} // namespace newrpa

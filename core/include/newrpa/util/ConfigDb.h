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

} // namespace util
} // namespace newrpa

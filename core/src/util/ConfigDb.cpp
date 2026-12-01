// ============================================================================
// ConfigDb — 规范化配置存储（sqlite3）
//
// 设计：config.json 的每类字段对应一张语义清晰的表，银行/任务/OCR/crypto
// 都是"一行一个实体、列即字段"，不再用 EAV 散表拼装。
// 敏感字段（银行 password/certPassword、ocr.user/pass）保持 "enc:v1:" 密文，
// 由 LoadConfig 用 crypto.aesKey 做字段级解密。
// 库密码用 PBKDF2-HMAC-SHA256 派生 verifier 存 auth 表，打开时校验。
//
// schema：
//   auth(salt PK, verifier)                                  库密码（1 行）
//   settings(key PK, value, kind)                           顶层标量/注释
//   string_list(section, idx, value)                        chromeArgs/扩展/开关/_comment
//   crypto(id PK, aes_key, rsa_private, rsa_public)          crypto 段（1 行）
//   ocr(id PK, user, pass, softid, url, codetype)            ocr 段（1 行）
//   prefs(key PK, value_json, kind)                         chromePrefs 点号路径
//   http_task(id PK, name, url, save_as, method)            httpTasks
//   bank(id PK, bank_name, display_name, login_url,
//        operator_id, account, password, cert_password,
//        chrome_port, chrome_profile_dir, company, note,
//        extra_json)                                        banks（每银行一行）
// kind: str / num / bool / json —— JSON 类型无损；extra_json 兜底未知字段。
// ============================================================================

#include "newrpa/util/ConfigDb.h"

#include <botan/mac.h>
#include <botan/hex.h>
#include <botan/auto_rng.h>
#include <botan/cipher_mode.h>

#include <nlohmann/json.hpp>

#include <sqlite3.h>

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>

namespace fs = std::filesystem;

namespace newrpa {
namespace util {

namespace {

using json = nlohmann::json;

constexpr char kDefaultPassword[] = "1qazxsw2A";
constexpr int  kIterations = 60000;

// 前置声明（文件级加密 helper 在 Pbkdf2/ConfigDbPassword 定义之前使用）
std::vector<uint8_t> Pbkdf2(const std::string& password,
                            const std::vector<uint8_t>& salt, int iter, size_t dkLen);

struct DbCloser { void operator()(sqlite3* db) const { if (db) sqlite3_close(db); } };
using DbPtr = std::unique_ptr<sqlite3, DbCloser>;

// ---- 整库文件级加密外壳 ----
// 磁盘格式: "NRPAENC1"(8B) + salt(16B) + IV(16B) + AES-256-CBC-PKCS7(sqlite 文件字节)
// 密码由 NEWRPA_DB_PASS 决定；错误密码 → 解密 padding 失败 → 拒绝打开。
constexpr char kDbMagic[8] = {'N','R','P','A','E','N','C','1'};
constexpr size_t kDbHeaderLen = 8 + 16 + 16;

std::string TempDbPath(const std::string& dbPath) { return dbPath + ".dec.tmp"; }

bool ReadAllBytes(const std::string& path, std::vector<uint8_t>& out, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open file: " + path; return false; }
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}
bool WriteAllBytes(const std::string& path, const uint8_t* data, size_t n, std::string& err) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { err = "cannot write file: " + path; return false; }
    f.write(reinterpret_cast<const char*>(data), (std::streamsize)n);
    return true;
}

// 解密磁盘 db → 明文临时 sqlite 文件。不存在则创建空临时文件（首次初始化）。
bool DecryptDbFile(const std::string& dbPath, const std::string& tempPath, std::string& err) {
    std::ifstream probe(dbPath, std::ios::binary);
    if (!probe.good()) {
        std::ofstream empty(tempPath, std::ios::binary | std::ios::trunc);
        if (!empty) { err = "cannot create temp db"; return false; }
        return true;
    }
    probe.close();
    std::vector<uint8_t> buf;
    if (!ReadAllBytes(dbPath, buf, err)) return false;
    if (buf.size() < kDbHeaderLen + 16 || std::memcmp(buf.data(), kDbMagic, 8) != 0) {
        err = "not an encrypted config db (wrong file or old format)";
        return false;
    }
    const std::vector<uint8_t> salt(buf.begin() + 8, buf.begin() + 24);
    const std::vector<uint8_t> iv(buf.begin() + 24, buf.begin() + 40);
    const auto key = Pbkdf2(ConfigDbPassword(), salt, kIterations, 32);
    if (key.empty()) { err = "key derivation failed"; return false; }
    auto dec = Botan::Cipher_Mode::create("AES-256/CBC/PKCS7", Botan::Cipher_Dir::Decryption);
    if (!dec) { err = "AES-256/CBC/PKCS7 unavailable"; return false; }
    Botan::secure_vector<uint8_t> ct(buf.begin() + 40, buf.end());
    try {
        dec->set_key(key.data(), key.size());
        dec->start(iv.data(), iv.size());
        dec->finish(ct);
    } catch (const std::exception& e) {
        err = std::string("wrong database password or corrupted db: ") + e.what();
        return false;
    }
    return WriteAllBytes(tempPath, ct.data(), ct.size(), err);
}

// 明文临时 sqlite 文件 → 加密写回磁盘 db（salt/IV 每次随机）
bool EncryptDbFile(const std::string& tempPath, const std::string& dbPath, std::string& err) {
    std::vector<uint8_t> plain;
    if (!ReadAllBytes(tempPath, plain, err)) return false;
    Botan::AutoSeeded_RNG rng;
    auto sv = rng.random_vec<Botan::secure_vector<uint8_t>>(16);
    auto ivv = rng.random_vec<Botan::secure_vector<uint8_t>>(16);
    const std::vector<uint8_t> salt(sv.begin(), sv.end()), iv(ivv.begin(), ivv.end());
    const auto key = Pbkdf2(ConfigDbPassword(), salt, kIterations, 32);
    if (key.empty()) { err = "key derivation failed"; return false; }
    auto enc = Botan::Cipher_Mode::create("AES-256/CBC/PKCS7", Botan::Cipher_Dir::Encryption);
    if (!enc) { err = "AES-256/CBC/PKCS7 unavailable"; return false; }
    Botan::secure_vector<uint8_t> ct(plain.begin(), plain.end());
    try {
        enc->set_key(key.data(), key.size());
        enc->start(iv.data(), iv.size());
        enc->finish(ct);
    } catch (const std::exception& e) { err = std::string("encrypt failed: ") + e.what(); return false; }
    std::vector<uint8_t> out(kDbMagic, kDbMagic + 8);
    out.insert(out.end(), salt.begin(), salt.end());
    out.insert(out.end(), iv.begin(), iv.end());
    out.insert(out.end(), ct.begin(), ct.end());
    return WriteAllBytes(dbPath, out.data(), out.size(), err);
}

// 临时文件自动清理
struct TempGuard {
    std::string path;
    ~TempGuard() { if (!path.empty()) std::remove(path.c_str()); }
};

std::vector<uint8_t> Pbkdf2(const std::string& password,
                            const std::vector<uint8_t>& salt, int iter, size_t dkLen) {
    auto hmac = Botan::MessageAuthenticationCode::create("HMAC(SHA-256)");
    if (!hmac) return {};
    const size_t hlen = 32;
    const size_t blocks = (dkLen + hlen - 1) / hlen;
    std::vector<uint8_t> out;
    const auto* pw = reinterpret_cast<const uint8_t*>(password.data());
    for (size_t i = 1; i <= blocks; ++i) {
        hmac->set_key(pw, password.size());
        hmac->update(salt.data(), salt.size());
        const uint8_t be[4] = {uint8_t(i >> 24), uint8_t(i >> 16), uint8_t(i >> 8), uint8_t(i)};
        hmac->update(be, 4);
        auto u = hmac->final();
        auto t = u;
        for (int j = 1; j < iter; ++j) {
            hmac->set_key(pw, password.size());
            hmac->update(u.data(), u.size());
            u = hmac->final();
            for (size_t k = 0; k < t.size(); ++k) t[k] ^= u[k];
        }
        out.insert(out.end(), t.begin(), t.end());
    }
    out.resize(dkLen);
    return out;
}

bool Exec(sqlite3* db, const char* sql, std::string& err) {
    char* e = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &e) != SQLITE_OK) {
        err = e ? e : "sqlite exec failed";
        sqlite3_free(e);
        return false;
    }
    return true;
}

bool EnsureSchema(sqlite3* db, std::string& err) {
    static const char* kSql[] = {
        "CREATE TABLE IF NOT EXISTS auth(salt TEXT PRIMARY KEY, verifier TEXT NOT NULL);",
        "CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL, kind TEXT NOT NULL);",
        "CREATE TABLE IF NOT EXISTS string_list(section TEXT NOT NULL, idx INTEGER NOT NULL, value TEXT NOT NULL, PRIMARY KEY(section,idx));",
        "CREATE TABLE IF NOT EXISTS crypto(id INTEGER PRIMARY KEY CHECK(id=1), aes_key TEXT NOT NULL, rsa_private TEXT NOT NULL, rsa_public TEXT NOT NULL);",
        "CREATE TABLE IF NOT EXISTS ocr(id INTEGER PRIMARY KEY CHECK(id=1), user TEXT NOT NULL, pass TEXT NOT NULL, softid TEXT NOT NULL, url TEXT NOT NULL, codetype TEXT NOT NULL);",
        "CREATE TABLE IF NOT EXISTS prefs(key TEXT PRIMARY KEY, value_json TEXT NOT NULL, kind TEXT NOT NULL);",
        "CREATE TABLE IF NOT EXISTS http_task(id INTEGER PRIMARY KEY, name TEXT NOT NULL, url TEXT NOT NULL, save_as TEXT NOT NULL, method TEXT NOT NULL);",
        "CREATE TABLE IF NOT EXISTS bank(id INTEGER PRIMARY KEY, bank_name TEXT NOT NULL, display_name TEXT NOT NULL, login_url TEXT NOT NULL, operator_id TEXT NOT NULL, account TEXT NOT NULL, password TEXT NOT NULL, cert_password TEXT NOT NULL, chrome_port INTEGER NOT NULL, chrome_profile_dir TEXT NOT NULL, company TEXT NOT NULL, note TEXT NOT NULL, extra_json TEXT NOT NULL);",
        // 增量查询游标：每次成功查询后记录该银行该类任务的上次结束日期，
        // 下次查询从「上次结束日 + 1 天」接续。与业务配置分离，只增不删。
        "CREATE TABLE IF NOT EXISTS query_state(bank TEXT NOT NULL, action TEXT NOT NULL, last_end TEXT NOT NULL, updated_at TEXT NOT NULL, PRIMARY KEY(bank,action));",
        // 登录守卫：按银行记录凭证类错误累计次数。达到 2 次即 locked=1，
        // 之后拒绝登录；必须人工把 locked 改回 0（或清零 fail_count）才可再登录。
        // 只记凭证错误，页面超时/控件找不到这类环境问题不计入。
        "CREATE TABLE IF NOT EXISTS login_guard(bank TEXT PRIMARY KEY, fail_count INTEGER NOT NULL DEFAULT 0, locked INTEGER NOT NULL DEFAULT 0, last_error TEXT NOT NULL DEFAULT '', updated_at TEXT NOT NULL DEFAULT '');",
    };
    for (auto* sql : kSql)
        if (!Exec(db, sql, err)) return false;
    return true;
}

std::pair<std::string, std::string> EncodeValue(const json& v) {
    if (v.is_string())  return {v.get<std::string>(), "str"};
    if (v.is_boolean()) return {v.get<bool>() ? "true" : "false", "bool"};
    if (v.is_number())  return {v.dump(), "num"};
    return {v.dump(), "json"};
}
json DecodeValue(const std::string& s, const std::string& kind) {
    if (kind == "str")  return s;
    if (kind == "bool") return s == "true";
    return json::parse(s, nullptr, false);  // num / json
}
bool Bind(sqlite3_stmt* st, int i, const std::string& s) {
    return sqlite3_bind_text(st, i, s.c_str(), (int)s.size(), SQLITE_TRANSIENT) == SQLITE_OK;
}

bool VerifyPassword(sqlite3* db, const std::string& pw, bool& hasAuth, std::string& err) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT salt,verifier FROM auth LIMIT 1;", -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db); return false;
    }
    int rc = sqlite3_step(st);
    if (rc == SQLITE_DONE) { sqlite3_finalize(st); hasAuth = false; return true; }
    if (rc != SQLITE_ROW) { err = sqlite3_errmsg(db); sqlite3_finalize(st); return false; }
    const std::string salt((const char*)sqlite3_column_text(st, 0));
    const std::string verifier((const char*)sqlite3_column_text(st, 1));
    sqlite3_finalize(st);
    hasAuth = true;
    std::vector<uint8_t> sb(salt.begin(), salt.end());
    const auto dk = Pbkdf2(pw, sb, kIterations, 32);
    if (dk.empty()) { err = "key derivation failed"; return false; }
    return Botan::hex_encode(dk) == verifier;
}

bool WriteAuth(sqlite3* db, const std::string& pw, std::string& err) {
    Botan::AutoSeeded_RNG rng;
    auto sv = rng.random_vec<Botan::secure_vector<uint8_t>>(16);
    std::vector<uint8_t> salt(sv.begin(), sv.end());
    const auto dk = Pbkdf2(pw, salt, kIterations, 32);
    if (dk.empty()) { err = "key derivation failed"; return false; }
    Exec(db, "DELETE FROM auth;", err);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "INSERT INTO auth(salt,verifier) VALUES(?1,?2);", -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db); return false;
    }
    const std::string ss(salt.begin(), salt.end());
    const std::string v = Botan::hex_encode(dk);
    Bind(st, 1, ss); Bind(st, 2, v);
    const int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

// 从一行 sqlite 读出具名字符串列（列缺失返回空串）
std::string ColText(sqlite3_stmt* st, int i) {
    const unsigned char* p = sqlite3_column_text(st, i);
    return p ? std::string((const char*)p) : std::string();
}
int ColInt(sqlite3_stmt* st, int i, int def = 0) {
    return sqlite3_column_type(st, i) == SQLITE_NULL ? def : sqlite3_column_int(st, i);
}

// 执行 INSERT/REPLACE，返回是否成功
bool ExecStmt(sqlite3_stmt* st, sqlite3* db, std::string& err) {
    const int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { err = sqlite3_errmsg(db); return false; }
    return true;
}

// bank 固定列之外的字段 → extra_json
json BankExtra(const json& b, const std::vector<std::string>& known) {
    json ex = json::object();
    for (auto it = b.begin(); it != b.end(); ++it)
        if (std::find(known.begin(), known.end(), it.key()) == known.end())
            ex[it.key()] = it.value();
    return ex;
}

} // namespace

std::string ConfigDbPassword() {
    const char* e = std::getenv("NEWRPA_DB_PASS");
    return (e && *e) ? std::string(e) : std::string(kDefaultPassword);
}

bool ConfigDbCheckPassword(const std::string& dbPath, std::string& err) {
    // 整库加密：先用密码解密到临时文件（密码错则 padding 失败）
    const std::string tmp = TempDbPath(dbPath);
    TempGuard guard{tmp};
    if (!DecryptDbFile(dbPath, tmp, err)) return false;
    sqlite3* raw = nullptr;
    if (sqlite3_open(tmp.c_str(), &raw) != SQLITE_OK) {
        err = raw ? sqlite3_errmsg(raw) : "open failed";
        if (raw) sqlite3_close(raw);
        return false;
    }
    DbPtr db(raw);
    if (!EnsureSchema(db.get(), err)) return false;
    bool hasAuth = false;
    return VerifyPassword(db.get(), ConfigDbPassword(), hasAuth, err);
}

bool ConfigDbDecryptToFile(const std::string& dbPath, const std::string& outPath, std::string& err) {
    const std::string tmp = TempDbPath(dbPath);
    TempGuard guard{tmp};
    if (!DecryptDbFile(dbPath, tmp, err)) return false;
    sqlite3* raw = nullptr;
    if (sqlite3_open(tmp.c_str(), &raw) != SQLITE_OK) {
        err = raw ? sqlite3_errmsg(raw) : "open failed";
        if (raw) sqlite3_close(raw);
        return false;
    }
    DbPtr db(raw);
    if (!EnsureSchema(db.get(), err)) return false;
    bool hasAuth = false;
    if (!VerifyPassword(db.get(), ConfigDbPassword(), hasAuth, err) || !hasAuth) {
        err = hasAuth ? "wrong database password" : "database not initialized (run config-import)";
        return false;
    }
    db.reset();   // 关闭 sqlite，确保全部落盘
    std::vector<uint8_t> bytes;
    if (!ReadAllBytes(tmp, bytes, err)) return false;
    return WriteAllBytes(outPath, bytes.data(), bytes.size(), err);
}

bool ConfigDbRead(const std::string& dbPath, std::string& jsonOut, std::string& err) {
    // 整库加密：解密到临时文件后按标准 sqlite 读取（只读，不回写）
    const std::string tmp = TempDbPath(dbPath);
    TempGuard guard{tmp};
    if (!DecryptDbFile(dbPath, tmp, err)) return false;
    sqlite3* raw = nullptr;
    if (sqlite3_open(tmp.c_str(), &raw) != SQLITE_OK) {
        err = raw ? sqlite3_errmsg(raw) : "open failed";
        if (raw) sqlite3_close(raw);
        return false;
    }
    DbPtr db(raw);
    if (!EnsureSchema(db.get(), err)) return false;
    bool hasAuth = false;
    if (!VerifyPassword(db.get(), ConfigDbPassword(), hasAuth, err) || !hasAuth) {
        err = hasAuth ? "wrong database password" : "database not initialized (run config-import)";
        return false;
    }

    json root = json::object();
    sqlite3_stmt* st = nullptr;

    // settings
    if (sqlite3_prepare_v2(db.get(), "SELECT key,value,kind FROM settings;", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW)
            root[ColText(st,0)] = DecodeValue(ColText(st,1), ColText(st,2));
        sqlite3_finalize(st);
    }
    // string_list
    if (sqlite3_prepare_v2(db.get(), "SELECT section,idx,value FROM string_list ORDER BY section,idx;", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const std::string sec = ColText(st,0);
            if (!root.contains(sec) || !root[sec].is_array()) root[sec] = json::array();
            root[sec].push_back(ColText(st,2));
        }
        sqlite3_finalize(st);
    }
    // crypto（1 行）
    if (sqlite3_prepare_v2(db.get(), "SELECT aes_key,rsa_private,rsa_public FROM crypto WHERE id=1;", -1, &st, nullptr) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            json c = json::object();
            c["aesKey"] = ColText(st,0);
            c["rsaPrivateKeyFile"] = ColText(st,1);
            c["rsaPublicKeyFile"] = ColText(st,2);
            root["crypto"] = c;
        }
        sqlite3_finalize(st);
    }
    // ocr（1 行）
    if (sqlite3_prepare_v2(db.get(), "SELECT user,pass,softid,url,codetype FROM ocr WHERE id=1;", -1, &st, nullptr) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            json o = json::object();
            o["user"] = ColText(st,0); o["pass"] = ColText(st,1);
            o["softid"] = ColText(st,2); o["url"] = ColText(st,3); o["codetype"] = ColText(st,4);
            root["ocr"] = o;
        }
        sqlite3_finalize(st);
    }
    // prefs
    if (sqlite3_prepare_v2(db.get(), "SELECT key,value_json FROM prefs ORDER BY rowid;", -1, &st, nullptr) == SQLITE_OK) {
        json p = json::object();
        while (sqlite3_step(st) == SQLITE_ROW)
            p[ColText(st,0)] = json::parse(ColText(st,1), nullptr, false);
        sqlite3_finalize(st);
        if (!p.empty()) root["chromePrefs"] = p;
    }
    // http_task
    if (sqlite3_prepare_v2(db.get(), "SELECT name,url,save_as,method FROM http_task ORDER BY id;", -1, &st, nullptr) == SQLITE_OK) {
        json arr = json::array();
        while (sqlite3_step(st) == SQLITE_ROW) {
            json t = json::object();
            t["name"] = ColText(st,0); t["url"] = ColText(st,1);
            t["saveAs"] = ColText(st,2); t["method"] = ColText(st,3);
            arr.push_back(t);
        }
        sqlite3_finalize(st);
        if (!arr.empty()) root["httpTasks"] = arr;
    }
    // bank（每银行一行，字段为列）
    if (sqlite3_prepare_v2(db.get(), "SELECT bank_name,display_name,login_url,operator_id,account,password,cert_password,chrome_port,chrome_profile_dir,company,note,extra_json FROM bank ORDER BY id;", -1, &st, nullptr) == SQLITE_OK) {
        json arr = json::array();
        while (sqlite3_step(st) == SQLITE_ROW) {
            json b = json::object();
            b["bankName"] = ColText(st,0); b["displayName"] = ColText(st,1);
            b["loginUrl"] = ColText(st,2); b["operatorId"] = ColText(st,3);
            b["account"] = ColText(st,4); b["password"] = ColText(st,5);
            b["certPassword"] = ColText(st,6); b["chromePort"] = ColInt(st,7);
            b["chromeProfileDir"] = ColText(st,8); b["company"] = ColText(st,9);
            b["note"] = ColText(st,10);
            const std::string ex = ColText(st,11);
            if (!ex.empty()) {
                json e = json::parse(ex, nullptr, false);
                if (e.is_object())
                    for (auto it = e.begin(); it != e.end(); ++it) b[it.key()] = it.value();
            }
            arr.push_back(b);
        }
        sqlite3_finalize(st);
        root["banks"] = arr;
    }

    jsonOut = root.dump(2);
    return true;
}

bool ConfigDbWrite(const std::string& dbPath, const std::string& jsonText, std::string& err) {
    json root;
    try { root = json::parse(jsonText); }
    catch (const std::exception& e) { err = std::string("invalid JSON: ") + e.what(); return false; }

    // 整库加密：已有 db 先解密到临时文件；首次则创建空临时文件
    // （auth 校验仍保留，但这里先不校验——首次初始化需要写入 verifier）
    const std::string tmp = TempDbPath(dbPath);
    TempGuard guard{tmp};
    {
        std::ifstream probe(dbPath, std::ios::binary);
        if (probe.good()) {
            probe.close();
            if (!DecryptDbFile(dbPath, tmp, err)) return false;
        } else {
            probe.close();
            std::ofstream empty(tmp, std::ios::binary | std::ios::trunc);
            if (!empty) { err = "cannot create temp db"; return false; }
        }
    }

    sqlite3* raw = nullptr;
    if (sqlite3_open(tmp.c_str(), &raw) != SQLITE_OK) {
        err = raw ? sqlite3_errmsg(raw) : "open failed";
        if (raw) sqlite3_close(raw);
        return false;
    }
    DbPtr db(raw);
    if (!EnsureSchema(db.get(), err)) return false;
    bool hasAuth = false;
    if (!VerifyPassword(db.get(), ConfigDbPassword(), hasAuth, err)) {
        err = "wrong database password";
        return false;
    }
    if (!hasAuth && !WriteAuth(db.get(), ConfigDbPassword(), err)) return false;

    for (const char* sql : {"DELETE FROM settings;", "DELETE FROM string_list;",
                            "DELETE FROM crypto;", "DELETE FROM ocr;", "DELETE FROM prefs;",
                            "DELETE FROM http_task;", "DELETE FROM bank;"})
        if (!Exec(db.get(), sql, err)) return false;
    // 注意：query_state（增量游标）与 login_guard（登录锁）不在清理范围内——
// 配置重写不应丢掉查询进度，也不应顺手把被锁的银行解锁。

    // settings：顶层标量（含下划线注释字段）
    for (auto it = root.begin(); it != root.end(); ++it) {
        const json& v = it.value();
        if (v.is_object() || v.is_array()) continue;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db.get(), "INSERT INTO settings(key,value,kind) VALUES(?1,?2,?3);", -1, &st, nullptr) != SQLITE_OK) {
            err = sqlite3_errmsg(db.get()); return false;
        }
        auto [text, kind] = EncodeValue(v);
        Bind(st,1,it.key()); Bind(st,2,text); Bind(st,3,kind);
        if (!ExecStmt(st, db.get(), err)) return false;
    }
    // string_list：字符串数组（banks/httpTasks 是对象数组，单独处理）
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (!it.value().is_array()) continue;
        const std::string sec = it.key();
        if (sec == "banks" || sec == "httpTasks") continue;
        int idx = 0;
        for (const auto& item : it.value()) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db.get(), "INSERT INTO string_list(section,idx,value) VALUES(?1,?2,?3);", -1, &st, nullptr) != SQLITE_OK) {
                err = sqlite3_errmsg(db.get()); return false;
            }
            Bind(st,1,sec); sqlite3_bind_int(st,2,idx++);
            Bind(st,3,item.is_string() ? item.get<std::string>() : item.dump());
            if (!ExecStmt(st, db.get(), err)) return false;
        }
    }
    // crypto
    if (root.contains("crypto") && root["crypto"].is_object()) {
        const auto& c = root["crypto"];
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db.get(), "INSERT INTO crypto(id,aes_key,rsa_private,rsa_public) VALUES(1,?1,?2,?3);", -1, &st, nullptr) != SQLITE_OK) {
            err = sqlite3_errmsg(db.get()); return false;
        }
        Bind(st,1,c.value("aesKey","")); Bind(st,2,c.value("rsaPrivateKeyFile","")); Bind(st,3,c.value("rsaPublicKeyFile",""));
        if (!ExecStmt(st, db.get(), err)) return false;
    }
    // ocr
    if (root.contains("ocr") && root["ocr"].is_object()) {
        const auto& o = root["ocr"];
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db.get(), "INSERT INTO ocr(id,user,pass,softid,url,codetype) VALUES(1,?1,?2,?3,?4,?5);", -1, &st, nullptr) != SQLITE_OK) {
            err = sqlite3_errmsg(db.get()); return false;
        }
        Bind(st,1,o.value("user","")); Bind(st,2,o.value("pass","")); Bind(st,3,o.value("softid",""));
        Bind(st,4,o.value("url","")); Bind(st,5,o.value("codetype",""));
        if (!ExecStmt(st, db.get(), err)) return false;
    }
    // prefs
    if (root.contains("chromePrefs") && root["chromePrefs"].is_object()) {
        for (auto it = root["chromePrefs"].begin(); it != root["chromePrefs"].end(); ++it) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db.get(), "INSERT INTO prefs(key,value_json,kind) VALUES(?1,?2,?3);", -1, &st, nullptr) != SQLITE_OK) {
                err = sqlite3_errmsg(db.get()); return false;
            }
            auto [text, kind] = EncodeValue(it.value());
            Bind(st,1,it.key()); Bind(st,2,text); Bind(st,3,kind);
            if (!ExecStmt(st, db.get(), err)) return false;
        }
    }
    // http_task
    if (root.contains("httpTasks") && root["httpTasks"].is_array()) {
        int id = 0;
        for (const auto& t : root["httpTasks"]) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db.get(), "INSERT INTO http_task(id,name,url,save_as,method) VALUES(?1,?2,?3,?4,?5);", -1, &st, nullptr) != SQLITE_OK) {
                err = sqlite3_errmsg(db.get()); return false;
            }
            sqlite3_bind_int(st,1,id++);
            Bind(st,2,t.value("name","")); Bind(st,3,t.value("url",""));
            Bind(st,4,t.value("saveAs","")); Bind(st,5,t.value("method",""));
            if (!ExecStmt(st, db.get(), err)) return false;
        }
    }
    // bank：每银行一行，固定列 + extra_json 兜底
    const std::vector<std::string> known = {
        "bankName","displayName","loginUrl","operatorId","account","password",
        "certPassword","chromePort","chromeProfileDir","company","note"};
    if (root.contains("banks") && root["banks"].is_array()) {
        int id = 0;
        for (const auto& b : root["banks"]) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db.get(), "INSERT INTO bank(id,bank_name,display_name,login_url,operator_id,account,password,cert_password,chrome_port,chrome_profile_dir,company,note,extra_json) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13);", -1, &st, nullptr) != SQLITE_OK) {
                err = sqlite3_errmsg(db.get()); return false;
            }
            sqlite3_bind_int(st,1,id++);
            Bind(st,2,b.value("bankName","")); Bind(st,3,b.value("displayName",""));
            Bind(st,4,b.value("loginUrl","")); Bind(st,5,b.value("operatorId",""));
            Bind(st,6,b.value("account","")); Bind(st,7,b.value("password",""));
            Bind(st,8,b.value("certPassword",""));
            sqlite3_bind_int(st,9,b.value("chromePort",0));
            Bind(st,10,b.value("chromeProfileDir","")); Bind(st,11,b.value("company",""));
            Bind(st,12,b.value("note",""));
            json ex = BankExtra(b, known);
            Bind(st,13,ex.empty() ? "" : ex.dump());
            if (!ExecStmt(st, db.get(), err)) return false;
        }
    }

    // 关闭 sqlite（确保所有页落盘到临时文件），再整库加密写回磁盘
    db.reset();
    if (!EncryptDbFile(tmp, dbPath, err)) return false;
    return true;
}

// ----------------------------------------------------------------------------
// 增量查询游标（query_state 表）
//
// 与 ConfigDbWrite 分开实现：只 UPSERT 一行，不整库重写，
// 避免频繁巡检时反复解密/加密整个配置库。
// ----------------------------------------------------------------------------
bool ConfigDbLoadQueryCursor(const std::string& dbPath, const std::string& bank,
                             const std::string& action, std::string& lastEndOut,
                             std::string& err) {
    lastEndOut.clear();
    const std::string tmp = TempDbPath(dbPath);
    if (!DecryptDbFile(dbPath, tmp, err)) return false;

    std::unique_ptr<sqlite3, DbCloser> db;
    sqlite3* raw = nullptr;
    if (sqlite3_open(tmp.c_str(), &raw) != SQLITE_OK) {
        err = raw ? sqlite3_errmsg(raw) : "open failed";
        if (raw) sqlite3_close(raw);
        std::error_code ec; fs::remove(tmp, ec);
        return false;
    }
    db.reset(raw);
    if (!EnsureSchema(db.get(), err)) return false;

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db.get(),
            "SELECT last_end FROM query_state WHERE bank=?1 AND action=?2;",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db.get());
        return false;
    }
    sqlite3_bind_text(st, 1, bank.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, action.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) lastEndOut = ColText(st, 0);
    sqlite3_finalize(st);

    db.reset();
    std::error_code ec; fs::remove(tmp, ec);
    return true;
}

bool ConfigDbSaveQueryCursor(const std::string& dbPath, const std::string& bank,
                             const std::string& action, const std::string& lastEnd,
                             std::string& err) {
    const std::string tmp = TempDbPath(dbPath);
    if (!DecryptDbFile(dbPath, tmp, err)) return false;

    std::unique_ptr<sqlite3, DbCloser> db;
    sqlite3* raw = nullptr;
    if (sqlite3_open(tmp.c_str(), &raw) != SQLITE_OK) {
        err = raw ? sqlite3_errmsg(raw) : "open failed";
        if (raw) sqlite3_close(raw);
        std::error_code ec; fs::remove(tmp, ec);
        return false;
    }
    db.reset(raw);
    if (!EnsureSchema(db.get(), err)) return false;

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db.get(),
            "INSERT INTO query_state(bank,action,last_end,updated_at) "
            "VALUES(?1,?2,?3,?4) "
            "ON CONFLICT(bank,action) DO UPDATE SET last_end=?3, updated_at=?4;",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db.get());
        return false;
    }
    Bind(st, 1, bank);
    Bind(st, 2, action);
    Bind(st, 3, lastEnd);
    Bind(st, 4, std::to_string(std::time(nullptr)));
    const bool ok = ExecStmt(st, db.get(), err);
    if (!ok) return false;

    db.reset();
    if (!EncryptDbFile(tmp, dbPath, err)) return false;
    return true;
}

// ----------------------------------------------------------------------------
// 登录守卫（login_guard 表）
//
// fail_count  凭证类错误累计次数（只有凭证错误 +1）
// locked      1 = 已锁定，拒绝登录，必须人工改回 0
// 达到 kLoginGuardMaxFails 次即自动置 locked=1。
// ----------------------------------------------------------------------------
namespace {
// 打开解密后的临时库并确保 schema；失败时清理临时文件
bool OpenDecryptedDb(const std::string& dbPath, const std::string& tmp,
                     std::unique_ptr<sqlite3, DbCloser>& db, std::string& err) {
    if (!DecryptDbFile(dbPath, tmp, err)) return false;
    sqlite3* raw = nullptr;
    if (sqlite3_open(tmp.c_str(), &raw) != SQLITE_OK) {
        err = raw ? sqlite3_errmsg(raw) : "open failed";
        if (raw) sqlite3_close(raw);
        std::error_code ec; fs::remove(tmp, ec);
        return false;
    }
    db.reset(raw);
    if (!EnsureSchema(db.get(), err)) return false;
    return true;
}
} // namespace

bool ConfigDbLoadLoginGuard(const std::string& dbPath, const std::string& bank,
                            LoginGuard& out, std::string& err) {
    out = LoginGuard{};
    const std::string tmp = TempDbPath(dbPath);
    std::unique_ptr<sqlite3, DbCloser> db;
    if (!OpenDecryptedDb(dbPath, tmp, db, err)) return false;

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db.get(),
            "SELECT fail_count,locked,last_error FROM login_guard WHERE bank=?1;",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db.get());
        db.reset(); std::error_code ec; fs::remove(tmp, ec);
        return false;
    }
    sqlite3_bind_text(st, 1, bank.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) {
        out.failCount = ColInt(st, 0, 0);
        out.locked    = ColInt(st, 1, 0) != 0;
        out.lastError = ColText(st, 2);
    }
    sqlite3_finalize(st);

    db.reset();
    std::error_code ec; fs::remove(tmp, ec);
    return true;
}

bool ConfigDbRecordLoginFail(const std::string& dbPath, const std::string& bank,
                             const std::string& lastError, int maxFails,
                             LoginGuard& out, std::string& err) {
    const std::string tmp = TempDbPath(dbPath);
    std::unique_ptr<sqlite3, DbCloser> db;
    if (!OpenDecryptedDb(dbPath, tmp, db, err)) return false;

    // 先读当前值
    LoginGuard cur;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db.get(),
                "SELECT fail_count,locked FROM login_guard WHERE bank=?1;",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, bank.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                cur.failCount = ColInt(st, 0, 0);
                cur.locked    = ColInt(st, 1, 0) != 0;
            }
            sqlite3_finalize(st);
        }
    }
    // 已锁定则不再累加，保持原有描述
    if (cur.locked) {
        out = cur;
        db.reset(); std::error_code ec; fs::remove(tmp, ec);
        return true;
    }

    const int nextCount = cur.failCount + 1;
    const int locked    = (maxFails > 0 && nextCount >= maxFails) ? 1 : 0;

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db.get(),
            "INSERT INTO login_guard(bank,fail_count,locked,last_error,updated_at) "
            "VALUES(?1,?2,?3,?4,?5) "
            "ON CONFLICT(bank) DO UPDATE SET fail_count=?2, locked=?3, "
            "last_error=?4, updated_at=?5;",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db.get());
        db.reset(); std::error_code ec; fs::remove(tmp, ec);
        return false;
    }
    sqlite3_bind_text(st, 1, bank.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 2, nextCount);
    sqlite3_bind_int(st, 3, locked);
    Bind(st, 4, lastError);
    Bind(st, 5, std::to_string(std::time(nullptr)));
    const bool ok = ExecStmt(st, db.get(), err);
    if (!ok) { db.reset(); std::error_code ec; fs::remove(tmp, ec); return false; }

    db.reset();
    if (!EncryptDbFile(tmp, dbPath, err)) return false;

    out.failCount = nextCount;
    out.locked    = locked != 0;
    out.lastError = lastError;
    return true;
}

bool ConfigDbResetLoginGuard(const std::string& dbPath, const std::string& bank,
                             std::string& err) {
    const std::string tmp = TempDbPath(dbPath);
    std::unique_ptr<sqlite3, DbCloser> db;
    if (!OpenDecryptedDb(dbPath, tmp, db, err)) return false;

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db.get(),
            "INSERT INTO login_guard(bank,fail_count,locked,last_error,updated_at) "
            "VALUES(?1,0,0,'',?2) "
            "ON CONFLICT(bank) DO UPDATE SET fail_count=0, locked=0, "
            "last_error='', updated_at=?2;",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db.get());
        db.reset(); std::error_code ec; fs::remove(tmp, ec);
        return false;
    }
    sqlite3_bind_text(st, 1, bank.c_str(), -1, SQLITE_TRANSIENT);
    Bind(st, 2, std::to_string(std::time(nullptr)));
    const bool ok = ExecStmt(st, db.get(), err);
    if (!ok) { db.reset(); std::error_code ec; fs::remove(tmp, ec); return false; }

    db.reset();
    if (!EncryptDbFile(tmp, dbPath, err)) return false;
    return true;
}

// 成功登录后清空累计次数（不碰 locked：锁定状态下根本不会走到登录成功）
bool ConfigDbClearLoginFails(const std::string& dbPath, const std::string& bank,
                             std::string& err) {
    return ConfigDbResetLoginGuard(dbPath, bank, err);
}

} // namespace util
} // namespace newrpa

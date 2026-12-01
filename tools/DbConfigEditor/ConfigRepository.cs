// ============================================================================
// ConfigRepository — 对解密后的临时 sqlite 做增删改查
// 表结构与 C++ ConfigDb.cpp EnsureSchema() 完全一致
// ============================================================================

using Microsoft.Data.Sqlite;

namespace DbConfigEditor;

internal sealed class ConfigRepository : IDisposable
{
    private readonly SqliteConnection _conn;

    public ConfigRepository(string plainDbPath)
    {
        // Pooling=False 关键：Dispose 必须真正关闭文件句柄，
        // 否则连接池持有临时 sqlite 文件，导致加密写回时 "file being used by another process"
        var csb = new SqliteConnectionStringBuilder
        {
            DataSource = plainDbPath,
            Mode = SqliteOpenMode.ReadWriteCreate,
            Pooling = false
        };
        _conn = new SqliteConnection(csb.ToString());
        _conn.Open();
        EnsureSchema();
    }

    private void Exec(string sql, params (string, object)[] ps)
    {
        using var cmd = _conn.CreateCommand();
        cmd.CommandText = sql;
        foreach (var (n, v) in ps) cmd.Parameters.AddWithValue(n, v);
        cmd.ExecuteNonQuery();
    }

    private void EnsureSchema()
    {
        string[] ddl = {
            "CREATE TABLE IF NOT EXISTS auth(salt TEXT PRIMARY KEY, verifier TEXT NOT NULL);",
            "CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL, kind TEXT NOT NULL);",
            "CREATE TABLE IF NOT EXISTS string_list(section TEXT NOT NULL, idx INTEGER NOT NULL, value TEXT NOT NULL, PRIMARY KEY(section,idx));",
            "CREATE TABLE IF NOT EXISTS crypto(id INTEGER PRIMARY KEY CHECK(id=1), aes_key TEXT NOT NULL, rsa_private TEXT NOT NULL, rsa_public TEXT NOT NULL);",
            "CREATE TABLE IF NOT EXISTS ocr(id INTEGER PRIMARY KEY CHECK(id=1), user TEXT NOT NULL, pass TEXT NOT NULL, softid TEXT NOT NULL, url TEXT NOT NULL, codetype TEXT NOT NULL);",
            "CREATE TABLE IF NOT EXISTS prefs(key TEXT PRIMARY KEY, value_json TEXT NOT NULL, kind TEXT NOT NULL);",
            "CREATE TABLE IF NOT EXISTS http_task(id INTEGER PRIMARY KEY, name TEXT NOT NULL, url TEXT NOT NULL, save_as TEXT NOT NULL, method TEXT NOT NULL);",
            "CREATE TABLE IF NOT EXISTS bank(id INTEGER PRIMARY KEY, bank_name TEXT NOT NULL, display_name TEXT NOT NULL, login_url TEXT NOT NULL, operator_id TEXT NOT NULL, account TEXT NOT NULL, password TEXT NOT NULL, cert_password TEXT NOT NULL, chrome_port INTEGER NOT NULL, chrome_profile_dir TEXT NOT NULL, company TEXT NOT NULL, note TEXT NOT NULL, extra_json TEXT NOT NULL);",
            // 登录守卫：凭证错误累计次数 + 锁定标志（与 C++ ConfigDb.cpp 一致）
            "CREATE TABLE IF NOT EXISTS login_guard(bank TEXT PRIMARY KEY, fail_count INTEGER NOT NULL DEFAULT 0, locked INTEGER NOT NULL DEFAULT 0, last_error TEXT NOT NULL DEFAULT '', updated_at TEXT NOT NULL DEFAULT '');",
            // 增量查询游标：记录上次查询结束日期
            "CREATE TABLE IF NOT EXISTS query_state(bank TEXT NOT NULL, action TEXT NOT NULL, last_end TEXT NOT NULL, updated_at TEXT NOT NULL, PRIMARY KEY(bank,action));",
        };
        foreach (var sql in ddl) Exec(sql);
    }

    // ---- 通用查询 ----
    private List<T> Query<T>(string sql, Func<SqliteDataReader, T> map, params (string, object)[] ps)
    {
        var list = new List<T>();
        using var cmd = _conn.CreateCommand();
        cmd.CommandText = sql;
        foreach (var (n, v) in ps) cmd.Parameters.AddWithValue(n, v);
        using var r = cmd.ExecuteReader();
        while (r.Read()) list.Add(map(r));
        return list;
    }
    private static string S(SqliteDataReader r, int i) => r.IsDBNull(i) ? "" : r.GetString(i);

    // ---- settings ----
    public List<SettingItem> GetSettings() => Query(
        "SELECT key,value,kind FROM settings ORDER BY key;",
        r => new SettingItem { Key = S(r,0), Value = S(r,1), Kind = S(r,2) });

    public void UpsertSetting(SettingItem it) => Exec(
        "INSERT INTO settings(key,value,kind) VALUES($k,$v,$kind) ON CONFLICT(key) DO UPDATE SET value=excluded.value, kind=excluded.kind;",
        ("$k", it.Key), ("$v", it.Value), ("$kind", it.Kind));

    public void DeleteSetting(string key) => Exec("DELETE FROM settings WHERE key=$k;", ("$k", key));

    // ---- string_list ----
    public List<StringListItem> GetStringList() => Query(
        "SELECT section,idx,value FROM string_list ORDER BY section,idx;",
        r => new StringListItem { Section = S(r,0), Index = r.GetInt32(1), Value = S(r,2) });

    public void UpsertStringListItem(StringListItem it) => Exec(
        "INSERT INTO string_list(section,idx,value) VALUES($s,$i,$v) ON CONFLICT(section,idx) DO UPDATE SET value=excluded.value;",
        ("$s", it.Section), ("$i", it.Index), ("$v", it.Value));

    public void DeleteStringListItem(string section, int idx) => Exec(
        "DELETE FROM string_list WHERE section=$s AND idx=$i;", ("$s", section), ("$i", idx));

    // ---- crypto（1 行）----
    public CryptoRow? GetCrypto() => Query(
        "SELECT aes_key,rsa_private,rsa_public FROM crypto WHERE id=1;",
        r => new CryptoRow { AesKey = S(r,0), RsaPrivate = S(r,1), RsaPublic = S(r,2) }).FirstOrDefault();

    public void UpsertCrypto(CryptoRow c) => Exec(
        "INSERT INTO crypto(id,aes_key,rsa_private,rsa_public) VALUES(1,$a,$p,$u) ON CONFLICT(id) DO UPDATE SET aes_key=excluded.aes_key,rsa_private=excluded.rsa_private,rsa_public=excluded.rsa_public;",
        ("$a", c.AesKey), ("$p", c.RsaPrivate), ("$u", c.RsaPublic));

    // ---- ocr（1 行）----
    public OcrRow? GetOcr() => Query(
        "SELECT user,pass,softid,url,codetype FROM ocr WHERE id=1;",
        r => new OcrRow { User = S(r,0), Pass = S(r,1), SoftId = S(r,2), Url = S(r,3), CodeType = S(r,4) }).FirstOrDefault();

    public void UpsertOcr(OcrRow o) => Exec(
        "INSERT INTO ocr(id,user,pass,softid,url,codetype) VALUES(1,$u,$p,$s,$url,$c) ON CONFLICT(id) DO UPDATE SET user=excluded.user,pass=excluded.pass,softid=excluded.softid,url=excluded.url,codetype=excluded.codetype;",
        ("$u", o.User), ("$p", o.Pass), ("$s", o.SoftId), ("$url", o.Url), ("$c", o.CodeType));

    // ---- prefs ----
    public List<PrefItem> GetPrefs() => Query(
        "SELECT key,value_json,kind FROM prefs ORDER BY rowid;",
        r => new PrefItem { Key = S(r,0), ValueJson = S(r,1), Kind = S(r,2) });

    public void UpsertPref(PrefItem it) => Exec(
        "INSERT INTO prefs(key,value_json,kind) VALUES($k,$v,$kind) ON CONFLICT(key) DO UPDATE SET value_json=excluded.value_json,kind=excluded.kind;",
        ("$k", it.Key), ("$v", it.ValueJson), ("$kind", it.Kind));

    public void DeletePref(string key) => Exec("DELETE FROM prefs WHERE key=$k;", ("$k", key));

    // ---- http_task ----
    public List<HttpTaskRow> GetHttpTasks() => Query(
        "SELECT id,name,url,save_as,method FROM http_task ORDER BY id;",
        r => new HttpTaskRow { Id = r.GetInt32(0), Name = S(r,1), Url = S(r,2), SaveAs = S(r,3), Method = S(r,4) });

    public void UpsertHttpTask(HttpTaskRow t) => Exec(
        "INSERT INTO http_task(id,name,url,save_as,method) VALUES($id,$n,$u,$s,$m) ON CONFLICT(id) DO UPDATE SET name=excluded.name,url=excluded.url,save_as=excluded.save_as,method=excluded.method;",
        ("$id", t.Id), ("$n", t.Name), ("$u", t.Url), ("$s", t.SaveAs), ("$m", t.Method));

    public void DeleteHttpTask(int id) => Exec("DELETE FROM http_task WHERE id=$id;", ("$id", id));

    public int NextHttpTaskId()
    {
        using var cmd = _conn.CreateCommand();
        cmd.CommandText = "SELECT COALESCE(MAX(id),0)+1 FROM http_task;";
        return Convert.ToInt32(cmd.ExecuteScalar());
    }

    // ---- bank ----
    public List<BankRow> GetBanks() => Query(
        "SELECT id,bank_name,display_name,login_url,operator_id,account,password,cert_password,chrome_port,chrome_profile_dir,company,note,extra_json FROM bank ORDER BY id;",
        r => new BankRow {
            Id = r.GetInt32(0), BankName = S(r,1), DisplayName = S(r,2), LoginUrl = S(r,3),
            OperatorId = S(r,4), Account = S(r,5), Password = S(r,6), CertPassword = S(r,7),
            ChromePort = r.GetInt32(8), ChromeProfileDir = S(r,9), Company = S(r,10),
            Note = S(r,11), ExtraJson = S(r,12) });

    public void UpsertBank(BankRow b) => Exec(
        @"INSERT INTO bank(id,bank_name,display_name,login_url,operator_id,account,password,cert_password,chrome_port,chrome_profile_dir,company,note,extra_json)
          VALUES($id,$bn,$dn,$lu,$oi,$ac,$pw,$cp,$port,$dir,$co,$no,$ex)
          ON CONFLICT(id) DO UPDATE SET bank_name=excluded.bank_name,display_name=excluded.display_name,
          login_url=excluded.login_url,operator_id=excluded.operator_id,account=excluded.account,
          password=excluded.password,cert_password=excluded.cert_password,chrome_port=excluded.chrome_port,
          chrome_profile_dir=excluded.chrome_profile_dir,company=excluded.company,note=excluded.note,extra_json=excluded.extra_json;",
        ("$id", b.Id), ("$bn", b.BankName), ("$dn", b.DisplayName), ("$lu", b.LoginUrl),
        ("$oi", b.OperatorId), ("$ac", b.Account), ("$pw", b.Password), ("$cp", b.CertPassword),
        ("$port", b.ChromePort), ("$dir", b.ChromeProfileDir), ("$co", b.Company),
        ("$no", b.Note), ("$ex", b.ExtraJson));

    public void DeleteBank(int id) => Exec("DELETE FROM bank WHERE id=$id;", ("$id", id));

    public int NextBankId()
    {
        using var cmd = _conn.CreateCommand();
        cmd.CommandText = "SELECT COALESCE(MAX(id),0)+1 FROM bank;";
        return Convert.ToInt32(cmd.ExecuteScalar());
    }

    // ---- login_guard（登录锁）----
    public List<LoginGuardRow> GetLoginGuards() => Query(
        "SELECT bank,fail_count,locked,last_error,updated_at FROM login_guard ORDER BY bank;",
        r => new LoginGuardRow {
            Bank = S(r,0), FailCount = r.GetInt32(1), Locked = r.GetInt32(2),
            LastError = S(r,3), UpdatedAt = S(r,4) });

    // 解锁：fail_count 与 locked 一起清零，并清掉上次错误描述
    public void UnlockBank(string bank) => Exec(
        "INSERT INTO login_guard(bank,fail_count,locked,last_error,updated_at) VALUES($b,0,0,'',$t) " +
        "ON CONFLICT(bank) DO UPDATE SET fail_count=0, locked=0, last_error='', updated_at=$t;",
        ("$b", bank), ("$t", DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss")));

    // 锁定：便于人为预置锁定状态
    public void LockBank(string bank, int failCount) => Exec(
        "INSERT INTO login_guard(bank,fail_count,locked,last_error,updated_at) VALUES($b,$f,1,'manual lock by editor',$t) " +
        "ON CONFLICT(bank) DO UPDATE SET fail_count=$f, locked=1, last_error='manual lock by editor', updated_at=$t;",
        ("$b", bank), ("$f", failCount), ("$t", DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss")));

    public void DeleteLoginGuard(string bank) => Exec(
        "DELETE FROM login_guard WHERE bank=$b;", ("$b", bank));

    // ---- query_state（增量游标）----
    public List<QueryStateRow> GetQueryStates() => Query(
        "SELECT bank,action,last_end,updated_at FROM query_state ORDER BY bank,action;",
        r => new QueryStateRow {
            Bank = S(r,0), Action = S(r,1), LastEnd = S(r,2), UpdatedAt = S(r,3) });

    public void UpdateQueryCursor(string bank, string action, string lastEnd) => Exec(
        "INSERT INTO query_state(bank,action,last_end,updated_at) VALUES($b,$a,$e,$t) " +
        "ON CONFLICT(bank,action) DO UPDATE SET last_end=$e, updated_at=$t;",
        ("$b", bank), ("$a", action), ("$e", lastEnd),
        ("$t", DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss")));

    public void DeleteQueryState(string bank, string action) => Exec(
        "DELETE FROM query_state WHERE bank=$b AND action=$a;", ("$b", bank), ("$a", action));

    public void Dispose() => _conn.Dispose();
}

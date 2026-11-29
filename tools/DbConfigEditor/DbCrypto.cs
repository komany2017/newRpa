// ============================================================================
// DbCrypto — 整库加密格式（与 C++ ConfigDb.cpp 严格一致）
//
// 磁盘格式: "NRPAENC1"(8B) + salt(16B) + IV(16B) + AES-256-CBC-PKCS7(sqlite 文件字节)
// 密钥派生: PBKDF2-HMAC-SHA256(password, salt, 60000 iter, 32 bytes)
// 密码来源: 环境变量 NEWRPA_DB_PASS > 默认 "1qazxsw2A"
//
// WPF 工具流程：输入密码 → DecryptFile(db, 临时文件) → SqliteConnection(临时文件)
//               增删改查 → 关闭窗口 → Commit() → EncryptFile(临时文件, db)
// ============================================================================

using System.IO;
using System.Security.Cryptography;
using System.Text;

namespace DbConfigEditor;

internal static class DbCrypto
{
    public const int Iterations = 60000;
    public const int SaltLen = 16;
    public const int IvLen = 16;
    public const int HeaderLen = 8 + SaltLen + IvLen; // 40
    private static readonly byte[] Magic = Encoding.ASCII.GetBytes("NRPAENC1");

    public static string DefaultPassword => "1qazxsw2A";

    public static string PasswordFromEnv()
    {
        var v = Environment.GetEnvironmentVariable("NEWRPA_DB_PASS");
        return string.IsNullOrEmpty(v) ? DefaultPassword : v;
    }

    /// <summary>
    /// 选一个可写的临时文件路径：首选 db 同目录（与 C++ ConfigDb 的 .dec.tmp 一致，
    /// 避开部分机器 %TEMP% 根目录的 ACL 限制），不可写则回退 %TEMP%。
    /// 文件名带唯一后缀，避免多个实例/多次打开互相冲突。
    /// </summary>
    public static string MakeTempPath(string dbPath)
    {
        var uniq = Guid.NewGuid().ToString("N")[..8];
        try
        {
            var p = $"{dbPath}.edit_{uniq}.tmp";
            using (var fs = new FileStream(p, FileMode.Create, FileAccess.Write, FileShare.ReadWrite)) { }
            File.Delete(p);
            return p;
        }
        catch (UnauthorizedAccessException) { }
        catch (IOException) { }
        return Path.Combine(Path.GetTempPath(), $"newrpa_edit_{uniq}_{Guid.NewGuid():N}.db");
    }

    public static byte[] DeriveKey(string password, byte[] salt)
    {
        using var pbkdf2 = new Rfc2898DeriveBytes(
            Encoding.UTF8.GetBytes(password), salt, Iterations, HashAlgorithmName.SHA256);
        return pbkdf2.GetBytes(32);
    }

    /// <summary>
    /// 阶段追踪日志：追加写到 exe 目录 editor_error.log，定位"窗口没出来卡在哪一步"。
    /// </summary>
    public static void AppendTrace(string msg)
    {
        try
        {
            var log = Path.Combine(AppContext.BaseDirectory, "editor_error.log");
            File.AppendAllText(log, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff}] {msg}\r\n");
        }
        catch { }
    }

    // ---- 字段级 enc:v1: 加解密（与 C++ Crypto.cpp 一致）----
    // 格式: enc:v1:<base64( randomIV(16B) || AES-256-CBC-PKCS7(plain) )>，密钥为 32 字节原始 AES key

    /// <summary>64 位 hex → 32 字节原始密钥；格式错误返回 null。</summary>
    public static byte[]? ParseAesKeyHex(string? hex)
    {
        if (string.IsNullOrWhiteSpace(hex) || hex.Length != 64) return null;
        try
        {
            var key = new byte[32];
            for (int i = 0; i < 32; i++)
                key[i] = Convert.ToByte(hex.Substring(i * 2, 2), 16);
            return key;
        }
        catch { return null; }
    }

    private static Aes CreateAes(byte[] key)
    {
        var aes = Aes.Create();
        aes.KeySize = 256;
        aes.Mode = CipherMode.CBC;
        aes.Padding = PaddingMode.PKCS7;
        aes.Key = key;
        return aes;
    }

    /// <summary>
    /// "enc:v1:..." → 明文；空值/明文原样返回（兼容手工配置）。解密失败返回原值。
    /// </summary>
    public static string DecryptV1(string? value, byte[]? key)
    {
        if (string.IsNullOrEmpty(value) || key == null || !value.StartsWith("enc:v1:", StringComparison.Ordinal))
            return value ?? "";
        try
        {
            var raw = Convert.FromBase64String(value["enc:v1:".Length..]);
            if (raw.Length <= 16) return value;
            using var aes = CreateAes(key);
            aes.IV = raw[..16];
            using var dec = aes.CreateDecryptor();
            var plain = dec.TransformFinalBlock(raw, 16, raw.Length - 16);
            return Encoding.UTF8.GetString(plain);
        }
        catch { return value; }
    }

    /// <summary>明文 → "enc:v1:..."；空值原样返回；key 为 null 时抛异常由上层提示。</summary>
    public static string EncryptV1(string plain, byte[] key)
    {
        if (string.IsNullOrEmpty(plain)) return plain;
        var iv = RandomNumberGenerator.GetBytes(IvLen);
        using var aes = CreateAes(key);
        aes.IV = iv;
        using var enc = aes.CreateEncryptor();
        var ct = enc.TransformFinalBlock(Encoding.UTF8.GetBytes(plain), 0, plain.Length);
        var buf = new byte[iv.Length + ct.Length];
        iv.CopyTo(buf, 0);
        ct.CopyTo(buf, iv.Length);
        return "enc:v1:" + Convert.ToBase64String(buf);
    }

    /// <summary>
    /// 错误日志：追加写到 exe 目录 editor_error.log（GUI 弹窗之外的可追溯记录）。
    /// </summary>
    public static void AppendErrorLog(string source, Exception ex)
    {
        try
        {
            var log = Path.Combine(AppContext.BaseDirectory, "editor_error.log");
            File.AppendAllText(log,
                $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss}] [{source}] {ex.GetType().Name}: {ex.Message}\r\n{ex.StackTrace}\r\n\r\n");
        }
        catch { /* 日志失败不影响主流程 */ }
    }

    /// <summary>
    /// 解密磁盘 db → 明文 sqlite 临时文件。
    /// 密码错误时 CryptographicException → 上层提示"密码错误"。
    /// </summary>
    public static void DecryptFile(string dbPath, string tempPath, string password)
    {
        var all = File.ReadAllBytes(dbPath);
        if (all.Length < HeaderLen + 16 ||
            !all.AsSpan(0, 8).SequenceEqual(Magic))
            throw new InvalidDataException("不是有效的加密配置库（文件损坏或不是本工具生成的 db）");

        var salt = all.AsSpan(8, SaltLen).ToArray();
        var iv = all.AsSpan(24, IvLen).ToArray();
        var cipher = all.AsSpan(HeaderLen).ToArray();

        using var aes = Aes.Create();
        aes.KeySize = 256;
        aes.Mode = CipherMode.CBC;
        aes.Padding = PaddingMode.PKCS7;
        aes.Key = DeriveKey(password, salt);
        aes.IV = iv;

        using var dec = aes.CreateDecryptor();
        var plain = dec.TransformFinalBlock(cipher, 0, cipher.Length);
        File.WriteAllBytes(tempPath, plain);
    }

    /// <summary>
    /// 明文 sqlite 临时文件 → 加密写回磁盘 db（salt/IV 每次随机）。
    /// </summary>
    public static void EncryptFile(string tempPath, string dbPath, string password)
    {
        // FileShare.ReadWrite：即使本进程/其它进程有残留句柄也能读取
        byte[] plain;
        using (var fs = new FileStream(tempPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
        using (var ms = new MemoryStream())
        {
            fs.CopyTo(ms);
            plain = ms.ToArray();
        }
        var salt = RandomNumberGenerator.GetBytes(SaltLen);
        var iv = RandomNumberGenerator.GetBytes(IvLen);

        using var aes = Aes.Create();
        aes.KeySize = 256;
        aes.Mode = CipherMode.CBC;
        aes.Padding = PaddingMode.PKCS7;
        aes.Key = DeriveKey(password, salt);
        aes.IV = iv;

        using var enc = aes.CreateEncryptor();
        var cipher = enc.TransformFinalBlock(plain, 0, plain.Length);

        var outBuf = new byte[HeaderLen + cipher.Length];
        Magic.CopyTo(outBuf, 0);
        salt.CopyTo(outBuf, 8);
        iv.CopyTo(outBuf, 24);
        cipher.CopyTo(outBuf, HeaderLen);
        File.WriteAllBytes(dbPath, outBuf);
    }
}

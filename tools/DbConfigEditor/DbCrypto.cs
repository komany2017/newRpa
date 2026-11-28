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
    /// </summary>
    public static string MakeTempPath(string dbPath)
    {
        try
        {
            var p = dbPath + ".edit.tmp";
            using (var fs = new FileStream(p, FileMode.Create, FileAccess.Write, FileShare.None)) { }
            File.Delete(p);
            return p;
        }
        catch (UnauthorizedAccessException) { }
        catch (IOException) { }
        return Path.Combine(Path.GetTempPath(), "newrpa_edit_" + Guid.NewGuid().ToString("N") + ".db");
    }

    public static byte[] DeriveKey(string password, byte[] salt)
    {
        using var pbkdf2 = new Rfc2898DeriveBytes(
            Encoding.UTF8.GetBytes(password), salt, Iterations, HashAlgorithmName.SHA256);
        return pbkdf2.GetBytes(32);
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
        var plain = File.ReadAllBytes(tempPath);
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

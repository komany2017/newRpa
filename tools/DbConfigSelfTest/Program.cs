// 自测:复刻 WPF 工具的完整打开/保存链路(不含 GUI)
using DbConfigEditor;

string db = args.Length > 0 ? args[0] : @"E:\NewRpa-Next\build-mingw\bin\config.db";
string pwd = args.Length > 1 ? args[1] : "1qazxsw2A";

string temp = DbCrypto.MakeTempPath(db);
try
{
    Console.WriteLine($"[1] 解密 {db} -> {temp}");
    DbCrypto.DecryptFile(db, temp, pwd);
    Console.WriteLine($"    ok, {new FileInfo(temp).Length} bytes");

    Console.WriteLine("[2] ConfigRepository 打开临时库");
    using (var repo = new ConfigRepository(temp))
    {
        Console.WriteLine($"    banks={repo.GetBanks().Count}, settings={repo.GetSettings().Count}, " +
                          $"httpTasks={repo.GetHttpTasks().Count}, prefs={repo.GetPrefs().Count}");
        var c = repo.GetCrypto(); Console.WriteLine($"    crypto aes_key len={(c?.AesKey.Length ?? 0)}");
        var o = repo.GetOcr();    Console.WriteLine($"    ocr user={(string.IsNullOrEmpty(o?.User) ? "(空)" : "有值")}");
    }

    Console.WriteLine("[3] 加密写回测试文件");
    string outDb = temp + ".enc";
    DbCrypto.EncryptFile(temp, outDb, pwd);
    Console.WriteLine($"    ok, {new FileInfo(outDb).Length} bytes");

    Console.WriteLine("[4] 再解密回读验证");
    string temp2 = temp + ".2";
    DbCrypto.DecryptFile(outDb, temp2, pwd);
    Console.WriteLine($"    ok, {new FileInfo(temp2).Length} bytes");
    File.Delete(outDb); File.Delete(temp2);

    Console.WriteLine("SELFTEST PASS");
}
catch (Exception ex)
{
    Console.WriteLine("SELFTEST FAIL: " + ex.GetType().Name + ": " + ex.Message);
    Environment.ExitCode = 1;
}
finally
{
    try { if (File.Exists(temp)) File.Delete(temp); } catch { }
}

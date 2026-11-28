// 配置数据模型 —— 与 C++ ConfigDb 的规范化表一一对应
namespace DbConfigEditor;

internal sealed class SettingItem
{
    public string Key { get; set; } = "";
    public string Value { get; set; } = "";
    public string Kind { get; set; } = "str";
}

internal sealed class StringListItem
{
    public string Section { get; set; } = "";
    public int Index { get; set; }
    public string Value { get; set; } = "";
}

internal sealed class CryptoRow
{
    public string AesKey { get; set; } = "";
    public string RsaPrivate { get; set; } = "";
    public string RsaPublic { get; set; } = "";
}

internal sealed class OcrRow
{
    public string User { get; set; } = "";
    public string Pass { get; set; } = "";
    public string SoftId { get; set; } = "";
    public string Url { get; set; } = "";
    public string CodeType { get; set; } = "";
}

internal sealed class PrefItem
{
    public string Key { get; set; } = "";
    public string ValueJson { get; set; } = "";
    public string Kind { get; set; } = "str";
}

internal sealed class HttpTaskRow
{
    public int Id { get; set; }
    public string Name { get; set; } = "";
    public string Url { get; set; } = "";
    public string SaveAs { get; set; } = "";
    public string Method { get; set; } = "GET";
}

internal sealed class BankRow
{
    public int Id { get; set; }
    public string BankName { get; set; } = "";
    public string DisplayName { get; set; } = "";
    public string LoginUrl { get; set; } = "";
    public string OperatorId { get; set; } = "";
    public string Account { get; set; } = "";
    public string Password { get; set; } = "";
    public string CertPassword { get; set; } = "";
    public int ChromePort { get; set; }
    public string ChromeProfileDir { get; set; } = "";
    public string Company { get; set; } = "";
    public string Note { get; set; } = "";
    public string ExtraJson { get; set; } = "";
}

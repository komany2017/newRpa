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
    // 实例唯一标识：同一银行可配多个账号，靠它区分。
    // 留空时 C++ 侧自动回退为 BankName，老配置无需改动。
    public string InstanceId { get; set; } = "";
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

// ---- 登录守卫（login_guard 表）----
// 凭证错误累计达到阈值即 locked=1，之后拒绝登录。
// 把 Locked 改回 0 并清零 FailCount 即可人工解锁。
internal sealed class LoginGuardRow
{
    public string Bank { get; set; } = "";
    public int FailCount { get; set; }
    public int Locked { get; set; }        // 1 = 已锁定
    public string LastError { get; set; } = "";
    public string UpdatedAt { get; set; } = "";

    // 界面展示用：状态文字
    public string StatusText => Locked != 0 ? $"已锁定（{FailCount} 次）" : $"正常（{FailCount} 次）";
}

// ---- 增量查询游标（query_state 表）----
// 记录该银行该类任务上次查询到的结束日期，下次从 +1 天接续。
internal sealed class QueryStateRow
{
    public string Bank { get; set; } = "";
    public string Action { get; set; } = "";
    public string LastEnd { get; set; } = "";
    public string UpdatedAt { get; set; } = "";

    public string ActionText => Action switch
    {
        "histran" => "历史交易",
        "slip"    => "电子回单",
        "curbal"  => "查询余额",
        "curtran" => "今日交易",
        _         => Action
    };
}

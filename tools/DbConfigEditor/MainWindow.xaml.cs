// ============================================================================
// MainWindow — 配置库增删改查；关闭窗口时把内存编辑结果加密写回 db
// ============================================================================

using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;

namespace DbConfigEditor;

public partial class MainWindow : Window
{
    private readonly string _dbPath;
    private readonly string _password;
    private readonly string _tempPath;
    private ConfigRepository? _repo;
    private bool _saved;
    private bool _closingHandled;
    public bool LoadFailed { get; private set; }

    private byte[]? _aesKeyBytes; // crypto.aesKey 原始密钥（银行密码 enc:v1: 加解密用）

    private readonly ObservableCollection<BankRow> _banks = new();
    private readonly ObservableCollection<HttpTaskRow> _httpTasks = new();
    private readonly ObservableCollection<StringListItem> _listItems = new();
    private readonly ObservableCollection<SettingItem> _settings = new();

    public MainWindow(string dbPath, string password)
    {
        InitializeComponent();
        _dbPath = dbPath;
        _password = password;
        _tempPath = DbCrypto.MakeTempPath(dbPath);

        DbPathText.Text = "数据库: " + dbPath;
        DbCrypto.AppendTrace("ctor: begin decrypt");
        try
        {
            DbCrypto.DecryptFile(_dbPath, _tempPath, _password);
            DbCrypto.AppendTrace("ctor: decrypt ok");
            _repo = new ConfigRepository(_tempPath);
            DbCrypto.AppendTrace("ctor: repo ok");
            LoadAll();
            DbCrypto.AppendTrace("ctor: loadall ok");
        }
        catch (Exception ex)
        {
            _repo?.Dispose();
            _repo = null;
            LoadFailed = true;
            DbCrypto.AppendErrorLog("MainWindow.ctor", ex);
            MessageBox.Show("加载失败: " + ex, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    // ---- 加载所有页 ----
    private void LoadAll()
    {
        if (_repo == null) return;

        _banks.Clear();
        foreach (var b in _repo.GetBanks()) _banks.Add(b);
        BankGrid.ItemsSource = _banks;

        _httpTasks.Clear();
        foreach (var t in _repo.GetHttpTasks()) _httpTasks.Add(t);
        HttpGrid.ItemsSource = _httpTasks;

        var c = _repo.GetCrypto();
        if (c != null)
        {
            AesKey.Text = c.AesKey;
            RsaPrivate.Text = c.RsaPrivate;
            RsaPublic.Text = c.RsaPublic;
            _aesKeyBytes = DbCrypto.ParseAesKeyHex(c.AesKey);
        }

        var o = _repo.GetOcr();
        if (o != null)
        {
            OcrUser.Text = DbCrypto.DecryptV1(o.User, _aesKeyBytes);
            OcrPass.Text = DbCrypto.DecryptV1(o.Pass, _aesKeyBytes);
            OcrSoftId.Text = o.SoftId;
            OcrUrl.Text = o.Url;
            OcrCodeType.Text = o.CodeType;
        }

        // 银行密码/证书密码解密为明文展示（保存时自动加密回写）
        if (_aesKeyBytes != null)
        {
            foreach (var b in _banks)
            {
                b.Password = DbCrypto.DecryptV1(b.Password, _aesKeyBytes);
                b.CertPassword = DbCrypto.DecryptV1(b.CertPassword, _aesKeyBytes);
            }
            BankGrid.Items.Refresh(); // 刷新网格显示明文
            if (SelectedBank != null) ShowBankDetail(SelectedBank);
        }

        RefreshListGrid();

        _settings.Clear();
        foreach (var s in _repo.GetSettings()) _settings.Add(s);
        SettingGrid.ItemsSource = _settings;

        StatusText.Text = $"已加载 {_banks.Count} 个银行 / {_httpTasks.Count} 个 HTTP 任务";
    }

    // 保存前把明文密码加密回 enc:v1:（空值保持空；密钥缺失时保持原值）
    private void EnsureEncryptedBank(BankRow b)
    {
        if (_aesKeyBytes == null) return;
        if (!b.Password.StartsWith("enc:v1:", StringComparison.Ordinal) && b.Password.Length > 0)
            b.Password = DbCrypto.EncryptV1(b.Password, _aesKeyBytes);
        if (!b.CertPassword.StartsWith("enc:v1:", StringComparison.Ordinal) && b.CertPassword.Length > 0)
            b.CertPassword = DbCrypto.EncryptV1(b.CertPassword, _aesKeyBytes);
    }

    private void RefreshListGrid()
    {
        if (_repo == null) return;
        var sec = (ListSectionCombo.SelectedItem as System.Windows.Controls.ComboBoxItem)?.Content?.ToString() ?? "chromeArgs";
        _listItems.Clear();
        foreach (var it in _repo.GetStringList())
            if (it.Section == sec) _listItems.Add(it);
        ListGrid.ItemsSource = _listItems;
    }

    // ---- 保存（内存 → 临时 sqlite）----
    private bool SaveToTemp()
    {
        if (_repo == null) return false;
        try
        {
            foreach (var b in _banks) { EnsureEncryptedBank(b); _repo.UpsertBank(b); }
            foreach (var t in _httpTasks) _repo.UpsertHttpTask(t);
            foreach (var s in _settings) _repo.UpsertSetting(s);
            foreach (var it in _listItems) _repo.UpsertStringListItem(it);

            _repo.UpsertCrypto(new CryptoRow {
                AesKey = AesKey.Text.Trim(),
                RsaPrivate = RsaPrivate.Text.Trim(),
                RsaPublic = RsaPublic.Text.Trim() });

            _repo.UpsertOcr(new OcrRow {
                User = _aesKeyBytes != null ? DbCrypto.EncryptV1(OcrUser.Text.Trim(), _aesKeyBytes) : OcrUser.Text.Trim(),
                Pass = _aesKeyBytes != null ? DbCrypto.EncryptV1(OcrPass.Text.Trim(), _aesKeyBytes) : OcrPass.Text.Trim(),
                SoftId = OcrSoftId.Text.Trim(), Url = OcrUrl.Text.Trim(),
                CodeType = OcrCodeType.Text.Trim() });
            return true;
        }
        catch (Exception ex)
        {
            MessageBox.Show("保存失败: " + ex.Message, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
            return false;
        }
    }

    // ---- 写回磁盘 db（临时 sqlite → 加密文件）----
    private bool WriteBackToDb()
    {
        try
        {
            _repo?.Dispose();  // 关闭 sqlite 连接，确保数据落盘到临时文件
            _repo = null;
            Microsoft.Data.Sqlite.SqliteConnection.ClearAllPools(); // 兜底：清掉可能残留的池化句柄
            DbCrypto.EncryptFile(_tempPath, _dbPath, _password);
            _saved = true;
            return true;
        }
        catch (Exception ex)
        {
            MessageBox.Show("写回数据库失败: " + ex.Message, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
            return false;
        }
    }

    private void Window_Closing(object sender, CancelEventArgs e)
    {
        if (_closingHandled) { CleanupTemp(); return; }
        if (!_saved)
        {
            var r = MessageBox.Show("是否保存修改并写回数据库？", "确认",
                                    MessageBoxButton.YesNoCancel, MessageBoxImage.Question);
            if (r == MessageBoxResult.Cancel) { e.Cancel = true; return; }
            if (r == MessageBoxResult.Yes)
            {
                if (!SaveToTemp()) { e.Cancel = true; return; }
                if (!WriteBackToDb()) { e.Cancel = true; return; }
            }
        }
        CleanupTemp();
    }

    private void CleanupTemp()
    {
        try { if (File.Exists(_tempPath)) File.Delete(_tempPath); } catch { /* ignore */ }
    }

    // ---- 按钮事件 ----
    private void Save_Click(object sender, RoutedEventArgs e)
    {
        if (!SaveToTemp()) return;
        if (!WriteBackToDb()) return;
        // 重新打开临时库，允许继续编辑（避免保存后 _repo 为 null 导致后续操作失效）
        try
        {
            _repo = new ConfigRepository(_tempPath);
            StatusText.Text = "已保存并加密写回数据库";
        }
        catch (Exception ex)
        {
            MessageBox.Show("保存后重新打开失败: " + ex.Message, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private void Reload_Click(object sender, RoutedEventArgs e)
    {
        // 重新从磁盘解密加载（丢弃未保存修改）
        if (!_saved)
        {
            if (MessageBox.Show("未保存的修改将丢失，确定重新载入？", "确认",
                                MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes)
                return;
        }
        try
        {
            _repo?.Dispose();
            _repo = null;
            Microsoft.Data.Sqlite.SqliteConnection.ClearAllPools();
            DbCrypto.DecryptFile(_dbPath, _tempPath, _password);
            _repo = new ConfigRepository(_tempPath);
            _saved = false;
            LoadAll();
        }
        catch (Exception ex)
        {
            MessageBox.Show("重新载入失败: " + ex.Message, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    // ---- 银行：主从详情表单 ----
    private BankRow? SelectedBank => BankGrid.SelectedItem as BankRow;

    private void BankGrid_SelectionChanged(object sender, System.Windows.Controls.SelectionChangedEventArgs e)
    {
        BankDetail.IsEnabled = SelectedBank != null;
        if (SelectedBank == null) return;
        ShowBankDetail(SelectedBank);
    }

    private void ShowBankDetail(BankRow b)
    {
        BdBankName.Text = b.BankName;
        BdDisplayName.Text = b.DisplayName;
        BdLoginUrl.Text = b.LoginUrl;
        BdOperatorId.Text = b.OperatorId;
        BdAccount.Text = b.Account;
        BdPassword.Text = b.Password;
        BdCertPassword.Text = b.CertPassword;
        BdChromePort.Text = b.ChromePort.ToString();
        BdChromeProfileDir.Text = b.ChromeProfileDir;
        BdCompany.Text = b.Company;
        BdNote.Text = b.Note;
        BdExtraJson.Text = b.ExtraJson;
    }

    private void BankApply_Click(object sender, RoutedEventArgs e)
    {
        var b = SelectedBank;
        if (b == null || _repo == null) return;
        if (!int.TryParse(BdChromePort.Text.Trim(), out var port))
        {
            MessageBox.Show("Chrome 端口必须是数字。", "错误", MessageBoxButton.OK, MessageBoxImage.Error);
            return;
        }
        if (string.IsNullOrWhiteSpace(BdBankName.Text.Trim()))
        {
            MessageBox.Show("bankName 不能为空。", "错误", MessageBoxButton.OK, MessageBoxImage.Error);
            return;
        }
        b.BankName = BdBankName.Text.Trim();
        b.DisplayName = BdDisplayName.Text.Trim();
        b.LoginUrl = BdLoginUrl.Text.Trim();
        b.OperatorId = BdOperatorId.Text.Trim();
        b.Account = BdAccount.Text.Trim();
        b.Password = BdPassword.Text.Trim();
        b.CertPassword = BdCertPassword.Text.Trim();
        b.ChromePort = port;
        b.ChromeProfileDir = BdChromeProfileDir.Text.Trim();
        b.Company = BdCompany.Text.Trim();
        b.Note = BdNote.Text.Trim();
        b.ExtraJson = BdExtraJson.Text.Trim();
        EnsureEncryptedBank(b); // 明文密码加密回 enc:v1:
        try
        {
            _repo.UpsertBank(b);
            RefreshBankGridRow();
            StatusText.Text = $"银行 {b.BankName} 已写入（关闭窗口时加密写回 db）";
        }
        catch (Exception ex)
        {
            MessageBox.Show("写入失败: " + ex.Message, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private void BankRevert_Click(object sender, RoutedEventArgs e)
    {
        if (SelectedBank != null) ShowBankDetail(SelectedBank);
    }

    private void RefreshBankGridRow()
    {
        var sel = BankGrid.SelectedItem;
        BankGrid.Items.Refresh();
        BankGrid.SelectedItem = sel;
    }

    private void BankAdd_Click(object sender, RoutedEventArgs e)
    {
        var b = new BankRow { Id = _repo?.NextBankId() ?? 1, BankName = "NEW", DisplayName = "新银行" };
        _banks.Add(b);
        _repo?.UpsertBank(b);
        RefreshBankGridRow();
        BankGrid.SelectedItem = b;
        StatusText.Text = $"已新增银行（ID={b.Id}），请在右侧填写字段后点“应用修改”";
    }

    private void BankDelete_Click(object sender, RoutedEventArgs e)
    {
        if (SelectedBank is not BankRow b) return;
        if (MessageBox.Show($"确定删除银行 {b.BankName}（显示名: {b.DisplayName}）？此操作不可撤销。",
                            "确认", MessageBoxButton.YesNo, MessageBoxImage.Warning) != MessageBoxResult.Yes)
            return;
        _repo?.DeleteBank(b.Id);
        _banks.Remove(b);
        RefreshBankGridRow();
        BankDetail.IsEnabled = false;
        StatusText.Text = $"银行 {b.BankName} 已删除";
    }

    private void OcrSave_Click(object sender, RoutedEventArgs e)
    {
        if (_repo == null) return;
        if (_aesKeyBytes == null)
        {
            MessageBox.Show("crypto.aesKey 缺失或不是 64 位 hex，无法加密 OCR 凭据。", "错误",
                            MessageBoxButton.OK, MessageBoxImage.Error);
            return;
        }
        var o = new OcrRow { User = DbCrypto.EncryptV1(OcrUser.Text.Trim(), _aesKeyBytes),
                             Pass = DbCrypto.EncryptV1(OcrPass.Text.Trim(), _aesKeyBytes),
                             SoftId = OcrSoftId.Text.Trim(), Url = OcrUrl.Text.Trim(),
                             CodeType = OcrCodeType.Text.Trim() };
        _repo.UpsertOcr(o);
        MessageBox.Show("OCR 配置已加密写入临时库（关闭窗口时加密写回）。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
    }

    private void CryptoSave_Click(object sender, RoutedEventArgs e)
    {
        var key = AesKey.Text.Trim();
        if (key.Length != 64)
        {
            MessageBox.Show("AES 主密钥必须是 64 位 hex（32 字节）。", "错误", MessageBoxButton.OK, MessageBoxImage.Error);
            return;
        }
        _repo?.UpsertCrypto(new CryptoRow { AesKey = key, RsaPrivate = RsaPrivate.Text.Trim(), RsaPublic = RsaPublic.Text.Trim() });
        MessageBox.Show("密钥配置已写入临时库。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
    }

    private void RsaGen_Click(object sender, RoutedEventArgs e)
    {
        var priv = RsaPrivate.Text.Trim();
        var pub = RsaPublic.Text.Trim();
        if (string.IsNullOrEmpty(priv) || string.IsNullOrEmpty(pub))
        {
            MessageBox.Show("请先填写 RSA 私钥/公钥 PEM 路径。", "提示", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }
        try
        {
            using var rsa = System.Security.Cryptography.RSA.Create(2048);
            Directory.CreateDirectory(Path.GetDirectoryName(priv) ?? ".");
            Directory.CreateDirectory(Path.GetDirectoryName(pub) ?? ".");
            File.WriteAllText(priv, rsa.ExportRSAPrivateKeyPem());
            File.WriteAllText(pub, rsa.ExportSubjectPublicKeyInfoPem());
            MessageBox.Show("RSA 密钥对已生成。", "完成", MessageBoxButton.OK, MessageBoxImage.Information);
        }
        catch (Exception ex)
        {
            MessageBox.Show("生成失败: " + ex.Message, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private void HttpAdd_Click(object sender, RoutedEventArgs e)
    {
        var t = new HttpTaskRow { Id = _repo?.NextHttpTaskId() ?? 1, Name = "新任务", Method = "GET" };
        _httpTasks.Add(t);
        _repo?.UpsertHttpTask(t);
        HttpGrid.SelectedItem = t;
    }

    private void HttpDelete_Click(object sender, RoutedEventArgs e)
    {
        if (HttpGrid.SelectedItem is not HttpTaskRow t) return;
        _repo?.DeleteHttpTask(t.Id);
        _httpTasks.Remove(t);
    }

    private void ListSectionCombo_SelectionChanged(object sender, System.Windows.Controls.SelectionChangedEventArgs e)
    {
        if (_repo != null) RefreshListGrid();
    }

    private void ListItemAdd_Click(object sender, RoutedEventArgs e)
    {
        var sec = (ListSectionCombo.SelectedItem as System.Windows.Controls.ComboBoxItem)?.Content?.ToString() ?? "chromeArgs";
        var maxIdx = _listItems.Count == 0 ? -1 : _listItems.Max(x => x.Index);
        var it = new StringListItem { Section = sec, Index = maxIdx + 1, Value = "" };
        _repo?.UpsertStringListItem(it);
        _listItems.Add(it);
        ListGrid.SelectedItem = it;
    }

    private void ListItemDelete_Click(object sender, RoutedEventArgs e)
    {
        if (ListGrid.SelectedItem is not StringListItem it) return;
        _repo?.DeleteStringListItem(it.Section, it.Index);
        _listItems.Remove(it);
    }

    private void SettingAdd_Click(object sender, RoutedEventArgs e)
    {
        var it = new SettingItem { Key = "newKey", Value = "", Kind = "str" };
        _settings.Add(it);
        _repo?.UpsertSetting(it);
        SettingGrid.SelectedItem = it;
    }

    private void SettingDelete_Click(object sender, RoutedEventArgs e)
    {
        if (SettingGrid.SelectedItem is not SettingItem it) return;
        _repo?.DeleteSetting(it.Key);
        _settings.Remove(it);
    }
}

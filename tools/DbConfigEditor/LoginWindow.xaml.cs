using System.IO;
using System.Security.Cryptography;
using System.Windows;
using Microsoft.Win32;

namespace DbConfigEditor;

public partial class LoginWindow : Window
{
    public string DbPath { get; private set; } = "";
    public string Password { get; private set; } = "";

    public LoginWindow()
    {
        InitializeComponent();
        // 默认指向工程 build-mingw/bin/config.db（若存在）
        var guess = Path.Combine(AppContext.BaseDirectory, "config.db");
        if (!File.Exists(guess))
            guess = @"E:\NewRpa-Next\build-mingw\bin\config.db";
        DbPathBox.Text = File.Exists(guess) ? guess : "";
    }

    private void Browse_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog { Filter = "配置库 (*.db)|*.db|所有文件 (*.*)|*.*" };
        if (dlg.ShowDialog() == true) DbPathBox.Text = dlg.FileName;
    }

    private void Cancel_Click(object sender, RoutedEventArgs e)
    {
        DialogResult = false;
        Close();
    }

    private void Open_Click(object sender, RoutedEventArgs e)
    {
        var path = DbPathBox.Text.Trim();
        var pwd = PwdBox.Password;
        if (string.IsNullOrEmpty(path) || !File.Exists(path))
        {
            MessageBox.Show("请选择存在的数据库文件。", "提示", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }
        if (string.IsNullOrEmpty(pwd)) pwd = DbCrypto.DefaultPassword;
        try
        {
            // 试解密验证密码（不落盘）
            var probe = Path.Combine(Path.GetTempPath(), "newrpa_probe_" + Guid.NewGuid().ToString("N") + ".db");
            try
            {
                DbCrypto.DecryptFile(path, probe, pwd);
                if (!File.Exists(probe) || new FileInfo(probe).Length < 100)
                    throw new InvalidDataException("解密结果为空或过小");
            }
            finally { if (File.Exists(probe)) File.Delete(probe); }

            DbPath = path;
            Password = pwd;
            DialogResult = true;
            Close();
        }
        catch (CryptographicException)
        {
            MessageBox.Show("密码错误，无法解密配置库。", "错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        catch (Exception ex)
        {
            MessageBox.Show("打开失败: " + ex.Message, "错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }
}

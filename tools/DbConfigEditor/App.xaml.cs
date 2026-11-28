using System.Windows;

namespace DbConfigEditor;

public partial class App : Application
{
    // 登录窗口必须以 ShowDialog() 显示，才能用 DialogResult 传递结果
    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);

        var login = new LoginWindow();
        if (login.ShowDialog() != true) { Shutdown(); return; }

        var main = new MainWindow(login.DbPath, login.Password);
        MainWindow = main;
        main.Show();
    }
}

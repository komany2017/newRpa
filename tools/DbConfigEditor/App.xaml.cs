using System.Windows;

namespace DbConfigEditor;

public partial class App : Application
{
    // 登录窗口以 ShowDialog() 显示，用 DialogResult 传递结果
    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);

        // 全局兜底：任何未处理异常都弹窗 + 落日志，绝不静默退出
        DispatcherUnhandledException += (_, ex) =>
        {
            DbConfigEditor.DbCrypto.AppendErrorLog("App.Dispatcher", ex.Exception);
            MessageBox.Show(ex.Exception.ToString(), "未处理异常",
                            MessageBoxButton.OK, MessageBoxImage.Error);
            ex.Handled = true;
        };

        var login = new LoginWindow();
        DbCrypto.AppendTrace("login window shown");
        if (login.ShowDialog() != true) { DbCrypto.AppendTrace("login cancelled"); Shutdown(); return; }
        DbCrypto.AppendTrace($"login ok, db={login.DbPath}");

        var main = new MainWindow(login.DbPath, login.Password);

        if (main.LoadFailed) { DbCrypto.AppendTrace("main ctor FAILED"); Shutdown(); return; }
        DbCrypto.AppendTrace("main ctor ok, showing");

        // OnExplicitShutdown 模式：主窗口关闭后手动退出应用
        main.Closed += (_, __) => Shutdown();

        MainWindow = main;
        main.Show();
        DbCrypto.AppendTrace("main window shown");
    }
}

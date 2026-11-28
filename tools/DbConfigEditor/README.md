# DbConfigEditor — 加密配置库管理工具（WPF / .NET 8）

图形化管理 NewRpa-Next 的加密配置库（`config.db` / `config.ccb.db`）。

## 功能

- **密码解锁**：输入密码解密整库，密码错误无法打开（与 C++ CLI 共用格式）
- **增删改查**：银行、OCR 凭据、AES/RSA 密钥、HTTP 任务、Chrome 参数、其它标量设置
- **关闭写回**：关闭窗口时自动把内存编辑结果加密写回磁盘 db
- **立即保存**：也可随时点"立即保存"写回
- **RSA 密钥对生成**：内置 2048 位 RSA 密钥对生成（PKCS#8 私钥 + X.509 公钥）

## 编译（本机需 .NET 8 SDK）

```bash
cd tools/DbConfigEditor
dotnet build -c Release
# 产物: bin/Release/net8.0-windows/DbConfigEditor.exe
```

若未安装 .NET 8 SDK：https://dotnet.microsoft.com/download/dotnet/8.0

## 使用

1. 运行 `DbConfigEditor.exe`
2. 选择 `E:/NewRpa-Next/build-mingw/bin/config.db`（或 `config.ccb.db`）
3. 输入密码（默认 `1qazxsw2A`，可用环境变量 `NEWRPA_DB_PASS` 覆盖）
4. 在各 Tab 页增删改查；点"立即保存"或关闭窗口写回

## 与 C++ 侧的兼容性（重要）

| 项 | 格式 |
|---|---|
| 磁盘文件 | `NRPAENC1`(8B) + salt(16B) + IV(16B) + AES-256-CBC-PKCS7(sqlite 字节) |
| 密钥派生 | PBKDF2-HMAC-SHA256(password, salt, 60000 轮, 32B) |
| 表结构 | auth / settings / string_list / crypto / ocr / prefs / http_task / bank（8 张） |

工具只改**库密码**；银行密码、OCR 凭据字段的 `enc:v1:` 内容保持原样（字段级加密由 CLI `encrypt` 命令处理）。
如需修改银行密码，先用 `newrpa.exe encrypt --value "新密码"` 生成密文，再粘到对应字段。

## 安全说明

- 密码不写入程序、不写日志，只在内存中使用
- 临时明文 sqlite 文件存系统临时目录，关闭程序时删除
- 工具不生成任何明文配置备份

#pragma once
// ============================================================================
// SingleInstance — 进程级单例保护
//
// 解决的问题：两个 newrpa.exe 同时跑会抢同一个 CDP 端口（默认 9222），
// 互相踩标签页、Cookie 与登录态，导致数据错乱且很难排查。常驻巡检尤其危险：
// 误开第二个进程后，两边都"看起来正常"，实际在互相破坏。
//
// 实现：Windows 命名互斥量（创建即持有，进程退出由系统自动释放，
// 不会残留死锁）。非 Windows 平台退化为无操作，保证可编译。
//
// 作用域设计：按"是否会碰浏览器/端口"区分，而不是一律禁止多开——
// 这类只读命令应该允许在巡检运行时并行执行：
//   init / list / config-export / config-decrypt / config-import
//   encrypt / decrypt / keygen-rsa / sign / verify / ocr / unlock / help
// 需要独占的命令：run / batch / chrome（都会启动或连接 Chrome）。
// ============================================================================

#include <string>

namespace newrpa {
namespace util {

class SingleInstance {
public:
    SingleInstance() = default;
    ~SingleInstance();

    // 不可拷贝（互斥量句柄必须唯一）
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    // 尝试获取独占权。
    //   scope : 互斥量名后缀，通常传用途（如 "chrome"），不同 scope 互不影响
    //   ：
    // 返回 true  = 拿到锁，可以继续执行
    // 返回 false = 已有同 scope 的实例在运行；若 provideReason 非空，
    //             会填入一句可展示给用户的说明
    bool Acquire(const std::string& scope, std::string* conflictInfo = nullptr);

    // 主动释放（一般不需要，析构会自动处理）
    void Release();

    // 已持有则返回 true
    bool Held() const { return held_; }

private:
    void* handle_ = nullptr;   // Windows HANDLE，避免头文件污染用 void*
    bool  held_   = false;
};

// 判断某个命令是否需要独占（会启动/连接 Chrome 的命令）
// cmd 为 CLI 顶层命令名，如 "run" / "batch" / "list"
bool CommandNeedsExclusive(const std::string& cmd);

} // namespace util
} // namespace newrpa
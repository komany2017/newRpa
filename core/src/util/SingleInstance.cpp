// ============================================================================
// SingleInstance 实现 —— Windows 命名互斥量
//
// 进程退出（含崩溃、被任务管理器结束）时系统会自动释放互斥量，
// 因此不存在"上次异常退出导致永久锁死"的问题。
// ============================================================================

#include "newrpa/util/SingleInstance.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace newrpa {
namespace util {

#if defined(_WIN32)
// 互斥量名统一前缀，避免与其他软件的全局对象撞名。
// 用 Local\ 前缀：同一用户会话内互斥即可，不跨会话（多用户同时登录互不影响）。
static std::wstring MakeMutexName(const std::string& scope) {
    std::string narrow = "Local\\NewRpaNext.SingleInstance." + scope;
    // ASCII 范围内的简单转换足够（scope 由程序内部常量传入）
    return std::wstring(narrow.begin(), narrow.end());
}
#endif

bool SingleInstance::Acquire(const std::string& scope, std::string* conflictInfo) {
    if (held_) return true;   // 已持有

#if !defined(_WIN32)
    // 非 Windows：不做限制，直接放行（保证跨平台可编译）
    (void)scope;
    (void)conflictInfo;
    held_ = true;
    return true;
#else
    const std::wstring name = MakeMutexName(scope);
    HANDLE h = ::CreateMutexW(nullptr, TRUE, name.c_str());
    if (h == nullptr) {
        // 创建失败（权限等异常情况）：不阻断业务，只提示
        if (conflictInfo)
            *conflictInfo = "无法创建单例互斥量，本次不做重复运行检查";
        held_ = true;
        handle_ = nullptr;
        return true;
    }

    if (::GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已有同 scope 实例在跑：不持有，关闭句柄避免泄漏
        ::CloseHandle(h);
        if (conflictInfo) {
            *conflictInfo =
                "已有一个 NewRpa 进程正在运行（scope=" + scope + "），"
                "为避免抢占 Chrome 调试端口与登录态，本次启动已取消。\n"
                "请先关闭正在运行的程序；若确认没有在跑，"
                "可用任务管理器检查是否有残留的 newrpa.exe 进程。";
        }
        return false;
    }

    handle_ = h;
    held_ = true;
    return true;
#endif
}

void SingleInstance::Release() {
#if defined(_WIN32)
    if (handle_ != nullptr) {
        // 先释放所有权再关闭，避免其他等待者被误判
        ::ReleaseMutex(static_cast<HANDLE>(handle_));
        ::CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#endif
    held_ = false;
}

SingleInstance::~SingleInstance() { Release(); }

bool CommandNeedsExclusive(const std::string& cmd) {
    // 这三个命令都会启动或连接 Chrome，必须独占
    return cmd == "run" || cmd == "batch" || cmd == "chrome";
}

} // namespace util
} // namespace newrpa
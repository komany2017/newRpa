#pragma once
// ============================================================================
// CredentialError — 判断一次登录失败是否属于「凭证错误」
//
// 只有凭证错误才应该计入失败次数并最终锁定账户；环境类问题（页面没加载、
// 元素找不到、超时、控件没就绪）必须排除，否则会把正常账户误锁。
//
// 判定顺序：
//   1. 先排除环境类特征（出现即判定"非凭证错误"，优先于后面的凭证词）
//   2. 再匹配凭证类特征（中英文）
//
// header-only，无依赖。
// ============================================================================

#include <string>

namespace newrpa {
namespace util {

inline bool IsCredentialErrorText(const std::string& text) {
    if (text.empty()) return false;

    // --- 1. 环境类问题：一律不算凭证错误 ---
    static const char* kEnvWords[] = {
        // 页面/元素没就绪
        "not found", "not configured", "still disabled", "not ready",
        "timeout", "timed out",
        // 通用环境描述（中文）
        "未找到", "找不到", "未配置", "超时", "未就绪", "加载中",
        "验证中", "请稍候", "处理中", "正在登录",
    };
    for (const char* w : kEnvWords)
        if (text.find(w) != std::string::npos) return false;

    // --- 2. 凭证类错误 ---
    static const char* kCredWords[] = {
        // 中文（各插件实际返回过的措辞）
        "用户名或密码", "账号或密码", "用户名或口令", "密码错误",
        "用户名不存在", "账号不存在", "密码不正确", "用户不存在",
        "凭证错误", "登录名或密码", "登录连续失败", "登录已连续失败",
        "密码或账户",
        // 英文
        "invalid password", "incorrect password", "wrong password",
        "invalid credential", "invalid user", "auth failed",
        "authentication failed", "login rejected", "account locked",
    };
    for (const char* w : kCredWords)
        if (text.find(w) != std::string::npos) return true;

    return false;
}

} // namespace util
} // namespace newrpa
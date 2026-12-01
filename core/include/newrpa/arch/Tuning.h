#pragma once
// ============================================================================
// Tuning — 时序 / 超时 / 重试 / 端口的集中常量表
//
// 目的：把散落在各插件与主控里的魔法数字收口到一处，便于统一调参。
//
// 约定：
//   1. 本文件只放 constexpr 常量，不依赖任何项目头，避免循环依赖。
//   2. 每个常量的数值与迁移前调用点逐字一致，替换不改变运行行为。
//   3. 注释标明该常量的适用场景，便于将来调参时判断影响范围。
//
// 调参提示：真实网银的时序经过实测，改动任何一项都应重跑对应银行的
// slip 流程回归，确认回单数量与 data.json 行数一致。
// ============================================================================

namespace newrpa {
namespace arch {
namespace tuning {

// ----------------------------------------------------------------------------
// 1. 等待与轮询时长
// ----------------------------------------------------------------------------
// 轮询间隔：在循环里反复检查条件时的单次间隔
inline constexpr int kUltraFastPollMs = 50;   // CDP 内部消息轮询
inline constexpr int kFastPollMs      = 100;  // 元素出现与否的快速轮询
inline constexpr int kTinyPollMs      = 120;  // 单字符输入间隔（招行）
inline constexpr int kPollMs          = 200;  // 默认轮询（URL 变化检测）
inline constexpr int kNarrowPollMs    = 250;  // 表单就绪轮询（建行）
inline constexpr int kShortWaitMs     = 300;  // 短等待：菜单/按钮轮询、下拉展开后
inline constexpr int kRenderWaitMs    = 400;  // 页面渲染等待：表单就绪轮询、日期设置后
inline constexpr int kPlusSettleMs    = 500;  // 勾选后、下载触发后、页面已在目标页时
inline constexpr int kDialogSettleMs  = 600;  // 弹窗/单选项出现后
inline constexpr int kSelectSettleMs  = 800;  // 下拉切换账户后
inline constexpr int kRowGapMs        = 1000; // 逐条下载的行间停顿
inline constexpr int kRedirectPollMs  = 1000; // 登录跳转轮询间隔
inline constexpr int kPageLoadSettleMs = 1200; // 打开功能页/切换机构后等页面加载
inline constexpr int kRefreshSettleMs = 1500; // 点刷新/明细表单打开后等数据重载
inline constexpr int kPageSettleMs    = 2000; // Vue SPA 渲染、点确定后
inline constexpr int kBalanceSettleMs = 2200; // 余额页点确定后
inline constexpr int kNavigateSettleMs = 2800; // Page.navigate 之后静置
inline constexpr int kSlipGenerateMs  = 2500; // 生成回单（批量路径）
inline constexpr int kSubmitSettleMs  = 3000; // 点确定/生成回单后等后台结果
inline constexpr int kSlipTableSettleMs = 3500; // 回单表格数据加载
inline constexpr int kSlipConfirmMs   = 4500; // 点确认后等回单生成（回单核心时序）

// ----------------------------------------------------------------------------
// 2. 超时（单次调用/单步操作允许的最长时间）
// ----------------------------------------------------------------------------
inline constexpr int kEvalTimeoutShortMs = 3000;   // Runtime.evaluate 短超时
inline constexpr int kEvalTimeoutMs      = 10000;  // Runtime.evaluate 默认超时
inline constexpr int kElementWaitMs      = 10000;  // 等待元素出现
inline constexpr int kUrlWaitMs          = 15000;  // 等待 URL 变化
inline constexpr int kMenuWaitMs         = 5000;   // 等待侧边菜单项
inline constexpr int kDownloadCaptureMs  = 15000;  // 拦截下载响应
inline constexpr int kStopCaptureMs      = 10000;  // 结束拦截并取回结果
inline constexpr int kNewFilesWaitMs     = 12000;  // 轮询下载目录等新文件
inline constexpr int kSessionCallMs      = 10000;  // CDP 单条命令默认超时
inline constexpr int kNavigateCallMs     = 25000;  // Page.navigate 命令超时
inline constexpr int kNavigateWaitMs     = 15000;  // Navigate 默认等待上限
inline constexpr int kLoginNavigateMs    = 30000;  // 登录页导航超时（建行）

// 工作流策略默认值（与 arch/Workflow.h、arch/Strategy.h 对齐）
inline constexpr int kWorkflowIntervalMs = 500;    // 轮询间隔
inline constexpr int kWorkflowTimeoutMs  = 20000;  // 总超时
inline constexpr int kWorkflowSettleMs   = 1500;   // 命中后继续观察

// 验证码人工介入看门狗：5 分钟
inline constexpr int kHumanWatchdogMs = 300000;

// ----------------------------------------------------------------------------
// 3. 重试与轮询次数上限（均含首次尝试）
// ----------------------------------------------------------------------------
inline constexpr int kRetryAttempts     = 2;    // 逐条下载：首次 + 1 次重试
inline constexpr int kRetryDelayMs      = 2000; // 通用重试间隔
inline constexpr int kRetryStepAttempts = 3;    // 通用重试装饰器
inline constexpr int kFocusAttempts     = 3;    // 元素聚焦尝试次数

// 主控等待 Chrome 页面 target 出现
inline constexpr int kPageTargetRetries = 10;
inline constexpr int kPageCreateRetries = 5;

// 北京银行：表单渲染就绪轮询、下载二次确认弹窗轮询
inline constexpr int kFormRenderRetries    = 20;
inline constexpr int kDownloadConfirmPolls = 14;

// 建设银行：各阶段页面就绪轮询上限
inline constexpr int kCcbPasswordReadyRetries = 40;
inline constexpr int kCcbRedirectRetries      = 25;
inline constexpr int kCcbTaskBarRetries       = 20;
inline constexpr int kCcbBalanceRetries       = 30;
inline constexpr int kCcbResultRetries        = 40;
inline constexpr int kCcbSlipRetries          = 30;

// 深圳农商行：聚焦失败后重新导航的轮次
inline constexpr int kKlbMaxAttempts  = 2;  // 登录连续失败上限（达到即停止重试）
inline constexpr int kKlbFocusRounds  = 2;  // 聚焦失败后重新导航的轮次

// 登录守卫：凭证错误累计达到该次数即锁定，需人工复位
inline constexpr int kLoginGuardMaxFails = 2;

// 北京银行查询版滑块：非凭证类失败自动重试上限（之后转人工）
inline constexpr int kBobSliderAutoAttempts = 10;
// 北京银行查询版：提交后等待离开登录页的轮询次数
inline constexpr int kBobLoginRedirectPolls = 15;

// ----------------------------------------------------------------------------
// 4. 端口默认值
// ----------------------------------------------------------------------------
inline constexpr int kDefaultCdpPort = 9222; // Chrome 远程调试默认端口

// ----------------------------------------------------------------------------
// 5. 银行默认登录入口
//
// 仅在对应银行的 cfg.loginUrl 为空时作为兜底使用；正常情况下以配置库中的
// loginUrl 为准。集中在此是为了避免同一个地址在插件里复制多份而不一致。
// ----------------------------------------------------------------------------
// 北京银行：演示版固定 :9081；查询版不带端口
inline constexpr const char* kBobLoginUrlDemo =
    "https://cbank.bankofbeijing.com.cn:9081/login?redirect=%2F";
inline constexpr const char* kBobLoginUrlQuery =
    "https://cbank.bankofbeijing.com.cn/login?redirect=%2F&version=query";
inline constexpr const char* kBobOriginDemo =
    "https://cbank.bankofbeijing.com.cn:9081";

// 深圳农商行：查询版登录入口
inline constexpr const char* kKlbLoginUrl =
    "https://cbank-simp.klb.cn/eweb/prelogin.do?LoginType=Q&_locale=zh_CN&BankId=9999";

} // namespace tuning
} // namespace arch
} // namespace newrpa
#pragma once
// ============================================================================
// 架构基础设施汇总头
// 使用：#include "newrpa/arch/all.h"
// 全部 header-only，不改变现有 DLL 导出符号，可按需单独包含子头。
// ============================================================================

#include "newrpa/arch/Result.h"
#include "newrpa/arch/StateStore.h"
#include "newrpa/arch/Context.h"
#include "newrpa/arch/Command.h"
#include "newrpa/arch/Workflow.h"
#include "newrpa/arch/StateMachine.h"
#include "newrpa/arch/Strategy.h"
#include "newrpa/arch/PluginBase.h"
#include "newrpa/arch/Raii.h"
#include "newrpa/arch/Tuning.h"

#pragma once
// ============================================================================
// SlipReconcile — 回单数量对账
//
// 为什么需要：
//   电子回单是"逐条勾选 → 生成 → 下载"得来的，中间任何一步失败（勾选失败、
//   生成超时、文件没落盘）都只是少一个 PDF，流程本身仍然"成功返回"。
//   历史上就出现过"第 3 行回单缺失"而没人发现的情况。
//   常驻巡检无人值守，必须让程序自己判断"这次到底拿全了没有"。
//
// 对账依据：
//   期望数 = data.json 里的数据行数（页面表格抓到的流水条数）
//   实际数 = 实际落盘的回单文件数
//   两者不一致即判定对账失败 → 不推进游标，下一轮会重查这段区间。
//
// 目录布局（BCB 查询版）：
//   downloads/<dataTag>_data.json     表格数据
//   downloads/<dataTag>_NN_*.pdf      第 NN 行的回单
// ============================================================================

#include <string>
#include <vector>

namespace newrpa {
namespace util {

struct ReconcileResult {
    int  expected = 0;      // data.json 里的行数
    int  actual   = 0;      // 实际回单文件数
    bool matched  = false;  // expected == actual 且 expected > 0
    bool skipped  = false;  // 没有 data.json（可能页面本就没有数据）
    std::string detail;     // 供日志/审计展示的说明
};

// 统计指定目录下、以 dataTag 命名的回单文件与表格数据，做数量对账。
//   dir     : 下载目录
//   dataTag : 如 "电子回单_20261201"
// 不抛异常；文件缺失时给出可解释的结果而非直接失败。
ReconcileResult ReconcileSlip(const std::string& dir,
                              const std::string& dataTag);

// 读 data.json 并返回其数据行数；读不到返回 -1。
// 兼容两种结构：
//   [{ "rowCount": N, "data": [...] }]   查询版（多表）
//   [ {...}, {...} ]                     纯行数组
int CountSlipRows(const std::string& dataJsonPath);

} // namespace util
} // namespace newrpa
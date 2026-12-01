// ============================================================================
// SlipReconcile 实现
// ============================================================================

#include "newrpa/util/SlipReconcile.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace newrpa {
namespace util {

int CountSlipRows(const std::string& dataJsonPath) {
    // 注意：MinGW 下 std::ifstream 传窄字符串无法打开中文路径，
    // 而回单文件名普遍含中文（如「电子回单_xxx_data.json」）。
    // 因此统一用 filesystem::path 构造——它会走宽字符 API，
    // 中文路径可以正常打开。
    std::ifstream f(fs::path(dataJsonPath), std::ios::binary);
    if (!f) return -1;

    try {
        json j;
        f >> j;

        if (j.is_array()) {
            // 结构 A：多表包装 [{rowCount, data:[...]}, ...]
            int total = 0;
            bool usedRowCount = false;
            for (const auto& t : j) {
                if (!t.is_object()) continue;
                if (t.contains("data") && t["data"].is_array()) {
                    total += static_cast<int>(t["data"].size());
                } else if (t.contains("rowCount") && t["rowCount"].is_number_integer()) {
                    total += t["rowCount"].get<int>();
                    usedRowCount = true;
                }
            }
            // 结构 A 里若既没有 data 也没有 rowCount，退化为"每个元素算一行"
            if (total == 0 && !usedRowCount && !j.empty()) {
                // 判断是不是纯行数组：首元素为对象且没有 data/rowCount 键
                const auto& first = j.front();
                if (first.is_object() &&
                    !first.contains("data") && !first.contains("rowCount")) {
                    return static_cast<int>(j.size());
                }
            }
            return total;
        }

        if (j.is_object()) {
            // 结构 B：{ data: [...] } 或 { rows: [...] }
            for (const char* key : {"data", "rows"}) {
                if (j.contains(key) && j[key].is_array())
                    return static_cast<int>(j[key].size());
            }
            if (j.contains("rowCount") && j["rowCount"].is_number_integer())
                return j["rowCount"].get<int>();
        }
        return -1;
    } catch (...) {
        return -1;
    }
}

// 在下载目录里找「最近修改的回单 data.json」，返回去掉 _data.json 的前缀。
// 回单前缀是插件动态拼的（可能带账号/日期），调用方无法预知，因此靠时间定位。
static std::string FindLatestSlipTag(const std::string& dir) {
    std::error_code ec;
    std::string bestTag;
    fs::file_time_type bestTime{};
    bool found = false;

    for (fs::directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        const std::string name = it->path().filename().string();
        const std::string suffix = "_data.json";
        if (name.size() <= suffix.size()) continue;
        if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
            continue;
        // 排除明显不是回单的表格（余额/交易类），其余视为回单候选。
        // 不用「文件名含中文回单」判断：文件名编码受系统区域设置影响，
        // 一旦程序与系统编码不一致就会漏匹配，导致对账被静默跳过。
        if (name.find("余额") != std::string::npos) continue;
        if (name.find("交易") != std::string::npos) continue;

        std::error_code tec;
        auto t = fs::last_write_time(it->path(), tec);
        if (tec) continue;
        if (!found || t > bestTime) {
            bestTime = t;
            bestTag  = name.substr(0, name.size() - suffix.size());
            found    = true;
        }
    }
    return bestTag;
}

ReconcileResult ReconcileSlip(const std::string& dir,
                              const std::string& dataTagHint) {
    ReconcileResult r;

    std::error_code ec;
    if (!fs::exists(dir, ec)) {
        r.detail = "下载目录不存在: " + dir;
        return r;
    }

    // 确定前缀：优先用调用方给的提示，否则自动找最近生成的回单 data.json
    std::string dataTag = dataTagHint;
    if (dataTag.empty()) dataTag = FindLatestSlipTag(dir);
    if (dataTag.empty()) {
        r.skipped = true;
        r.detail = "下载目录中没有找到回单 data.json，跳过数量对账";
        return r;
    }

    // 1) 期望数：data.json 的行数
    const fs::path dataJson = fs::path(dir) / (dataTag + "_data.json");
    const int rows = CountSlipRows(dataJson.string());
    if (rows < 0) {
        // 没有 data.json：可能页面本就没有数据，不算对账失败，
        // 但要明确标出来，避免"静默通过"。
        r.skipped = true;
        r.detail = "未找到可解析的 " + dataTag + "_data.json，跳过数量对账";
        return r;
    }
    r.expected = rows;

    // 2) 实际数：以 <dataTag>_ 开头的回单文件夹数（.pdf/.zip/.dlz 等）
    int pdfs = 0;
    std::error_code iterEc;
    const std::string prefix = dataTag + "_";
    for (fs::directory_iterator it(dir, iterEc), end; it != end; it.increment(iterEc)) {
        if (iterEc) break;
        if (!it->is_regular_file(iterEc)) continue;
        const std::string name = it->path().filename().string();
        if (name.rfind(prefix, 0) != 0) continue;          // 前缀不符
        if (name.find("_data.json") != std::string::npos) continue;
        if (name.find("_fields.json") != std::string::npos) continue;
        ++pdfs;
    }
    r.actual = pdfs;

    // 3) 判定：条数为 0 时视为"本期无数据"，不算失败
    if (r.expected == 0) {
        r.matched = true;
        r.detail = "本期无回单数据（0 条），无需下载";
        return r;
    }

    r.matched = (r.expected == r.actual);
    std::ostringstream os;
    os << "期望 " << r.expected << " 条，实际 " << r.actual << " 个文件";
    if (!r.matched) {
        const int missing = r.expected - r.actual;
        if (missing > 0) os << "，缺 " << missing << " 个";
        else             os << "，多 " << (-missing) << " 个（可能含上轮残留）";
    }
    r.detail = os.str();
    return r;
}

} // namespace util
} // namespace newrpa
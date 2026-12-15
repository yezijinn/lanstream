#pragma once
#include "json.h"

namespace automation {
// The fixed bench, release and stability trials temporarily replace the
// hotkey profiles, but global per-model category filters still apply.
inline void checkBenchCategory(const json::Value& count, const json::Value& rules) {
    if (count.isNumber() && count.asDouble() > 0 && count.asDouble() < 3)
        throw std::runtime_error("当前模型没有类别 2。请改用含类别 2 的模型，或正常发送画面进行手动检查。");
    const auto rows = rules.isString() ? json::Value::parse(rules.asString()) : rules;
    if (!rows.isArray())
        throw std::runtime_error("无法读取手机类别规则，请重新连接手机。");
    for (const auto& row : rows.asArray()) {
        if (!row.isArray() || (row.size()!=9 && row.size()!=10) ||
            !row[0].isNumber() || !row[1].isBool())
            throw std::runtime_error("手机类别规则格式不兼容，请检查两端版本。");
        if (row[0].asDouble()==2 && !row[1].asBool())
            throw std::runtime_error("类别 2 已停用。请在手机「鼠标 → 所有按键共用 → 类别 2」允许跟随，或改用手动检查。");
    }
}
} // namespace automation

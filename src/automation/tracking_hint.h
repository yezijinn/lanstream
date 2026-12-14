#pragma once
#include "json.h"

namespace automation {
inline const wchar_t* trackingHint(const json::Value& data) {
    if (data.at("staticMoves").asInt() || data.at("tailMoves").asInt())
        return L"静止或急停后仍有位移，请勿触碰鼠标并重测";
    if (data.at("maxSnapshotMs").asInt()>150 || data.at("maxGapMs").asInt()>100 || data.at("probes").asInt()<7)
        return L"查询过慢或采样中断，检查连接和电脑负载后重测";
    if (!data.at("fixedFresh").asBool() || data.at("invalidProbes").asInt())
        return L"未及时确认目标，请检查收流、推理和类别 2 识别";
    if (!data.at("moves").asInt())
        return L"电脑未收到位移，请检查盒子输出线";
    if (!data.at("curveOK").asBool())
        return L"开启曲线后表现变差，先关闭曲线对照";
    return L"轨迹或误差未达标，请检查画面稳定性后再试其他倍率";
}
}

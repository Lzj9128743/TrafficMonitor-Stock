#pragma once

#include "StockModels.h"
#include <unordered_map>

namespace tmstock {

class AlertEngine {
public:
    // 根据规则和当前行情，更新指定标的的预警状态（保留已静默标记，回归正常区间自动重置）
    AlertState EvaluateOne(const WatchItem& item, const StockQuote& quote);

    // 批量评估并返回每个 secid 对应的最新 AlertState
    std::unordered_map<std::string, AlertState> EvaluateAll(
        const std::vector<WatchItem>& watchlist,
        const std::unordered_map<std::string, StockQuote>& quotes);

    // 静默当前所有已触发的预警（不再闪烁，直到回归正常区间后再次突破）
    void AcknowledgeAll();

    // 重置所有预警状态（例如修改配置后）
    void Reset();

private:
    std::unordered_map<std::string, AlertState> states_;
};

} // namespace tmstock

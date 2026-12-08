#include "AlertEngine.h"

#include <cmath>
#include <cstdio>

namespace tmstock {

AlertState AlertEngine::EvaluateOne(const WatchItem& item, const StockQuote& quote) {
    AlertState prev = states_[item.secid];
    AlertState cur;

    if (!quote.valid || !item.alert.HasAnyCondition()) {
        // 条件关闭或无有效数据时清除触发和静默状态
        states_[item.secid] = cur;
        return cur;
    }

    auto append_reason = [&](const std::string& text) {
        if (!cur.reason.empty()) cur.reason += " / ";
        cur.reason += text;
    };

    bool up_hit = false;
    bool down_hit = false;

    if (item.alert.price_high.has_value() && quote.price >= *item.alert.price_high) {
        up_hit = true;
        append_reason("现价≥" + FormatCompactPrice(*item.alert.price_high));
    }
    if (item.alert.price_low.has_value() && quote.price <= *item.alert.price_low) {
        down_hit = true;
        append_reason("现价≤" + FormatCompactPrice(*item.alert.price_low));
    }
    if (item.alert.change_pct_high.has_value() && quote.change_pct >= *item.alert.change_pct_high) {
        up_hit = true;
        append_reason("涨幅≥" + FormatCompactPct(*item.alert.change_pct_high));
    }
    if (item.alert.change_pct_low.has_value()) {
        // 防呆：如果用户填了正数（如 3.0）表示跌幅上限，也兼容标准负数 -3.0
        double low_th = *item.alert.change_pct_low;
        if (low_th > 0.0) low_th = -low_th;
        if (quote.change_pct <= low_th) {
            down_hit = true;
            append_reason("跌幅≤" + FormatCompactPct(low_th));
        }
    }

    if (up_hit || down_hit) {
        cur.triggered = true;
        cur.direction = up_hit ? AlertDirection::Up : AlertDirection::Down;
        // 仅当之前已经触发并静默时，保持静默；若新触发则取消静默
        cur.acknowledged = prev.triggered ? prev.acknowledged : false;
    } else {
        cur.triggered = false;
        cur.acknowledged = false;
        cur.direction = AlertDirection::None;
    }

    states_[item.secid] = cur;
    return cur;
}

std::unordered_map<std::string, AlertState> AlertEngine::EvaluateAll(
    const std::vector<WatchItem>& watchlist,
    const std::unordered_map<std::string, StockQuote>& quotes) {
    std::unordered_map<std::string, AlertState> result;
    for (const auto& item : watchlist) {
        auto it = quotes.find(item.secid);
        StockQuote q;
        if (it != quotes.end()) q = it->second;
        result[item.secid] = EvaluateOne(item, q);
    }
    return result;
}

void AlertEngine::AcknowledgeAll() {
    for (auto& kv : states_) {
        if (kv.second.triggered) {
            kv.second.acknowledged = true;
        }
    }
}

void AlertEngine::Reset() {
    states_.clear();
}

} // namespace tmstock

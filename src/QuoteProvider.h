#pragma once

#include "StockModels.h"
#include <unordered_map>
#include <vector>

namespace tmstock {

class QuoteProvider {
public:
    // 拉取全量自选列表的实时行情（东方财富主源 + 腾讯轻量降级备源）
    static std::unordered_map<std::string, StockQuote> FetchQuotes(
        const std::vector<WatchItem>& watchlist,
        int timeout_ms = 5000);

    // 在线搜索标的（支持中文名、拼音、代码，覆盖 A/港/美股及全球指数）
    static std::vector<SearchCandidate> SearchSymbols(
        const std::string& keyword,
        int max_count = 10,
        int timeout_ms = 5000);

    // 将用户手动输入的常用格式（如 sh600519, sz000001, hk00700, usAAPL, 100.N225）转为标准 secid
    static std::string NormalizeInputToSecid(const std::string& raw);

    // 解析纯函数（暴露以便单元测试覆盖）
    static bool ParseEastMoneyBatchJson(
        const std::string& json_body,
        int64_t now_ms,
        std::unordered_map<std::string, StockQuote>& out_quotes);

    static bool ParseEastMoneySearchJson(
        const std::string& json_body,
        std::vector<SearchCandidate>& out_results);

    static bool ParseTencentSimpleResponse(
        const std::string& body_gbk,
        const std::unordered_map<std::string, std::string>& tencent_to_secid,
        int64_t now_ms,
        std::unordered_map<std::string, StockQuote>& out_quotes);
};

} // namespace tmstock

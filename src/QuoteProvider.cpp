#include "QuoteProvider.h"
#include "HttpClient.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>

#include "nlohmann/json.hpp"

namespace tmstock {

using json = nlohmann::json;

namespace {

int64_t NowMillis() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool TryGetNumberAndText(const json& obj, const char* key, double& out_val, std::string& out_text) {
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return false;
    if (it->is_number()) {
        out_val = it->get<double>();
        out_text = it->dump();
        return true;
    }
    if (it->is_string()) {
        std::string s = it->get<std::string>();
        if (s.empty() || s == "-") return false;
        try {
            out_val = std::stod(s);
            out_text = s;
            return true;
        } catch (...) {
            return false;
        }
    }
    return false;
}

bool TryGetDouble(const json& obj, const char* key, double& out) {
    std::string unused;
    return TryGetNumberAndText(obj, key, out, unused);
}

std::string Trim(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string ToUpper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

// 东方财富 secid -> 腾讯简版代码映射（用于主源异常时的 A/港/美股降级备源）
std::string SecidToTencentCode(const std::string& secid) {
    auto dot = secid.find('.');
    if (dot == std::string::npos) return {};
    std::string mkt = secid.substr(0, dot);
    std::string code = secid.substr(dot + 1);
    if (mkt == "1") return "s_sh" + code;
    if (mkt == "0") return "s_sz" + code;
    if (mkt == "116") return "s_hk" + code;
    if (mkt == "105" || mkt == "106" || mkt == "107") return "s_us" + code;
    if (secid == "100.HSI") return "s_hkHSI";
    if (secid == "100.DJI") return "s_usDJI";
    if (secid == "100.NDX" || secid == "100.IXIC") return "s_usIXIC";
    return {};
}

std::vector<std::string> Split(const std::string& s, char delim) {
    std::vector<std::string> parts;
    std::string item;
    std::istringstream iss(s);
    while (std::getline(iss, item, delim)) {
        parts.push_back(item);
    }
    return parts;
}

} // namespace

std::string QuoteProvider::NormalizeInputToSecid(const std::string& raw) {
    std::string s = Trim(raw);
    if (s.empty()) return {};

    // 已经是标准 secid（形如 100.N225 / 1.000001 / 116.00700）
    auto dot = s.find('.');
    if (dot != std::string::npos && dot > 0 && dot + 1 < s.size()) {
        bool digits = true;
        for (size_t i = 0; i < dot; ++i) {
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
                digits = false;
                break;
            }
        }
        if (digits) return s.substr(0, dot + 1) + ToUpper(s.substr(dot + 1));
    }

    std::string low = ToLower(s);
    if (low.rfind("sh", 0) == 0 && s.size() > 2) return "1." + s.substr(2);
    if (low.rfind("sz", 0) == 0 && s.size() > 2) return "0." + s.substr(2);
    if (low.rfind("hk", 0) == 0 && s.size() > 2) return "116." + ToUpper(s.substr(2));
    if (low.rfind("us", 0) == 0 && s.size() > 2) return "105." + ToUpper(s.substr(2));

    // 纯 6 位数字：默认按 A 股沪深规则推断
    if (s.size() == 6 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); })) {
        if (s[0] == '6' || s[0] == '5') return "1." + s;
        return "0." + s;
    }
    // 纯 5 位数字：港股
    if (s.size() == 5 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); })) {
        return "116." + s;
    }
    return {};
}

bool QuoteProvider::ParseEastMoneyBatchJson(
    const std::string& json_body,
    int64_t now_ms,
    std::unordered_map<std::string, StockQuote>& out_quotes) {
    try {
        json j = json::parse(json_body);
        if (!j.contains("data") || !j["data"].is_object()) return false;
        const auto& data = j["data"];
        if (!data.contains("diff")) return false;

        auto parse_one = [&](const json& item) {
            if (!item.is_object()) return;
            if (!item.contains("f12") || !item.contains("f13")) return;
            std::string code = item["f12"].is_string()
                ? item["f12"].get<std::string>()
                : std::to_string(item["f12"].get<int64_t>());
            std::string mkt = item["f13"].is_string()
                ? item["f13"].get<std::string>()
                : std::to_string(item["f13"].get<int64_t>());

            StockQuote q;
            q.secid = mkt + "." + code;
            q.code = code;
            q.name = item.value("f14", code);
            q.source = "eastmoney";
            q.updated_ms = now_ms;

            double price = 0.0;
            std::string price_text;
            bool has_price = TryGetNumberAndText(item, "f2", price, price_text);
            if (!has_price) {
                // 休市或集合竞价前可能 f2 为 "-"，尝试使用昨收 f18 作为参考价
                has_price = TryGetNumberAndText(item, "f18", price, price_text);
            }
            q.price = price;
            q.price_text = std::move(price_text);
            q.valid = has_price;

            double pct = 0.0;
            if (TryGetDouble(item, "f3", pct)) q.change_pct = pct;
            double chg = 0.0;
            if (TryGetDouble(item, "f4", chg)) q.change = chg;

            out_quotes[q.secid] = std::move(q);
        };

        const auto& diff = data["diff"];
        if (diff.is_array()) {
            for (const auto& item : diff) parse_one(item);
            return true;
        }
        if (diff.is_object()) {
            for (auto it = diff.begin(); it != diff.end(); ++it) parse_one(it.value());
            return true;
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool QuoteProvider::ParseEastMoneySearchJson(
    const std::string& json_body,
    std::vector<SearchCandidate>& out_results) {
    out_results.clear();
    try {
        json j = json::parse(json_body);
        if (!j.contains("QuotationCodeTable") || !j["QuotationCodeTable"].is_object()) return false;
        const auto& table = j["QuotationCodeTable"];
        if (!table.contains("Data") || !table["Data"].is_array()) return false;

        for (const auto& item : table["Data"]) {
            if (!item.is_object()) continue;
            SearchCandidate c;
            c.secid = item.value("QuoteID", "");
            c.code = item.value("Code", "");
            c.name = item.value("Name", "");
            c.market_type = item.value("SecurityTypeName", "");
            if (c.secid.empty() || c.name.empty()) continue;
            out_results.push_back(std::move(c));
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool QuoteProvider::ParseTencentSimpleResponse(
    const std::string& body_gbk,
    const std::unordered_map<std::string, std::string>& tencent_to_secid,
    int64_t now_ms,
    std::unordered_map<std::string, StockQuote>& out_quotes) {
    std::string utf8 = GbkToUtf8(body_gbk);
    std::istringstream iss(utf8);
    std::string line;
    bool any = false;

    while (std::getline(iss, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string lhs = Trim(line.substr(0, eq));
        // 形如 v_s_sh000001
        if (lhs.rfind("v_", 0) == 0) lhs = lhs.substr(2);
        auto map_it = tencent_to_secid.find(lhs);
        if (map_it == tencent_to_secid.end()) continue;

        auto q1 = line.find('"', eq);
        auto q2 = line.rfind('"');
        if (q1 == std::string::npos || q2 == std::string::npos || q2 <= q1 + 1) continue;
        std::string payload = line.substr(q1 + 1, q2 - q1 - 1);
        auto fields = Split(payload, '~');
        // 简版格式: 0=市场 1=名称 2=代码 3=现价 4=涨跌 5=涨跌幅%
        if (fields.size() < 6) continue;

        try {
            StockQuote q;
            q.secid = map_it->second;
            q.name = fields[1];
            q.code = fields[2];
            q.price_text = Trim(fields[3]);
            q.price = std::stod(q.price_text);
            q.change = std::stod(fields[4]);
            q.change_pct = std::stod(fields[5]);
            q.valid = true;
            q.source = "tencent";
            q.updated_ms = now_ms;
            out_quotes[q.secid] = std::move(q);
            any = true;
        } catch (...) {
            continue;
        }
    }
    return any;
}

std::unordered_map<std::string, StockQuote> QuoteProvider::FetchQuotes(
    const std::vector<WatchItem>& watchlist,
    int timeout_ms) {
    std::unordered_map<std::string, StockQuote> result;
    if (watchlist.empty()) return result;

    // 1. 主源：东方财富单次批量接口
    std::string secids;
    for (size_t i = 0; i < watchlist.size(); ++i) {
        if (watchlist[i].secid.empty()) continue;
        if (!secids.empty()) secids += ",";
        secids += watchlist[i].secid;
    }
    if (secids.empty()) return result;

    const int64_t now_ms = NowMillis();
    std::string em_url =
        "https://push2.eastmoney.com/api/qt/ulist.np/get?fltt=2&invt=2&fields=f12,f13,f14,f2,f3,f4,f18&secids=" +
        HttpClient::UrlEncode(secids);

    auto em_resp = HttpClient::Get(
        em_url,
        {{"Referer", "https://quote.eastmoney.com/"}},
        timeout_ms);

    if (em_resp.ok) {
        ParseEastMoneyBatchJson(em_resp.body, now_ms, result);
    }

    // 2. 轻量降级备源：对主源缺失/失败的 A/港/美股尝试腾讯接口兜底
    std::unordered_map<std::string, std::string> fallback_map;
    std::string qq_codes;
    for (const auto& item : watchlist) {
        auto it = result.find(item.secid);
        if (it != result.end() && it->second.valid) continue;
        std::string tc = SecidToTencentCode(item.secid);
        if (tc.empty()) continue;
        fallback_map[tc] = item.secid;
        if (!qq_codes.empty()) qq_codes += ",";
        qq_codes += tc;
    }

    if (!qq_codes.empty()) {
        std::string qq_url = "https://qt.gtimg.cn/q=" + qq_codes;
        auto qq_resp = HttpClient::Get(
            qq_url,
            {{"Referer", "https://finance.qq.com/"}},
            timeout_ms);
        if (qq_resp.ok) {
            ParseTencentSimpleResponse(qq_resp.body, fallback_map, now_ms, result);
        }
    }

    return result;
}

std::vector<SearchCandidate> QuoteProvider::SearchSymbols(
    const std::string& keyword,
    int max_count,
    int timeout_ms) {
    std::vector<SearchCandidate> out;
    std::string kw = Trim(keyword);
    if (kw.empty()) return out;

    std::string url =
        "https://searchapi.eastmoney.com/api/suggest/get?input=" +
        HttpClient::UrlEncode(kw) +
        "&type=14&token=D43BF722C8E33BDC906FB84D85E326E8&count=" +
        std::to_string(std::clamp(max_count, 1, 20));

    auto resp = HttpClient::Get(url, {{"Referer", "https://quote.eastmoney.com/"}}, timeout_ms);
    if (resp.ok) {
        ParseEastMoneySearchJson(resp.body, out);
    }
    return out;
}

} // namespace tmstock

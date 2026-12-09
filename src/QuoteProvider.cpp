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
            double vol = 0.0;
            if (TryGetDouble(item, "f5", vol) && vol > 0.0) {
                q.volume = vol;
                q.has_volume = true;
            }
            double amt = 0.0;
            if (TryGetDouble(item, "f6", amt) && amt > 0.0) {
                q.amount = amt;
                q.has_amount = true;
            }
            double vr = 0.0;
            if (TryGetDouble(item, "f10", vr) && vr > 0.0) {
                q.volume_ratio = vr;
            }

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

bool QuoteProvider::ParseEastMoneyTrends2Json(
    const std::string& json_body,
    const std::string& secid,
    int64_t now_ms,
    IntradayVolumeBaseline& out_baseline) {
    out_baseline = IntradayVolumeBaseline{};
    try {
        json j = json::parse(json_body);
        if (!j.contains("data") || !j["data"].is_object()) return false;
        const auto& data = j["data"];
        if (!data.contains("trends") || !data["trends"].is_array() || data["trends"].empty()) return false;

        struct RawBar {
            std::string date;
            int hhmm = 0; // HH*60+MM
            double vol = 0.0;
            double amt = 0.0;
        };

        std::vector<RawBar> bars;
        bars.reserve(data["trends"].size());
        for (const auto& entry : data["trends"]) {
            if (!entry.is_string()) continue;
            auto parts = Split(entry.get<std::string>(), ',');
            if (parts.size() < 7) continue;
            auto dt = Split(parts[0], ' ');
            if (dt.size() != 2) continue;
            auto hm = Split(dt[1], ':');
            if (hm.size() != 2) continue;
            try {
                RawBar b;
                b.date = dt[0];
                b.hhmm = std::stoi(hm[0]) * 60 + std::stoi(hm[1]);
                b.vol = std::stod(parts[5]);
                b.amt = std::stod(parts[6]);
                bars.push_back(std::move(b));
            } catch (...) {
                continue;
            }
        }
        if (bars.empty()) return false;

        // 判断是否为跨午夜市场（美股：105./106./107. 或 100.NDX/DJI/SPX）
        bool is_us = (secid.rfind("105.", 0) == 0 || secid.rfind("106.", 0) == 0 || secid.rfind("107.", 0) == 0);
        out_baseline.is_overnight = is_us;

        // 按交易会话切分昨日与今日：
        // - 白盘市场：直接按日期字符串区分（第一天=昨日，最后一天=今日）
        // - 跨午夜美股：按 18:00 归属到对应开盘日（00:00~17:59 归属前一日的夜盘会话）
        auto session_key = [&](const RawBar& b) -> std::string {
            if (!is_us) return b.date;
            // 用 (日期, 是否>=18:00) 构造单调会话编号：在 bars 里只需检测时间大幅倒退即可切分会话
            return b.date;
        };
        (void)session_key;

        // 稳妥切分两个交易日会话：检测时间轴回绕（例如从 15:00 回到 09:30，或美股从 05:00 回到 22:30）
        auto to_session_min = [&](int hhmm) -> int {
            if (!is_us) return hhmm;
            return (hhmm >= 18 * 60) ? (hhmm - 18 * 60) : (hhmm + 6 * 60);
        };

        std::vector<std::vector<RawBar>> sessions;
        for (const auto& b : bars) {
            if (sessions.empty()) {
                sessions.push_back({b});
                continue;
            }
            int prev_m = to_session_min(sessions.back().back().hhmm);
            int cur_m = to_session_min(b.hhmm);
            bool new_day = (!is_us && b.date != sessions.back().back().date) || (cur_m < prev_m);
            if (new_day) {
                sessions.push_back({b});
            } else {
                sessions.back().push_back(b);
            }
        }

        if (sessions.empty()) return false;
        // 若有 2 个及以上会话，取倒数第 2 个作为“昨日完整交易日”；若仅返回 1 个会话（如盘前尚未开盘），取该唯一会话
        const auto& yest_session = (sessions.size() >= 2) ? sessions[sessions.size() - 2] : sessions.back();
        out_baseline.yest_date = yest_session.front().date;
        out_baseline.latest_date = sessions.back().back().date;
        out_baseline.fetched_ms = now_ms;

        double acc_vol = 0.0;
        double acc_amt = 0.0;
        for (const auto& b : yest_session) {
            acc_vol += b.vol;
            acc_amt += b.amt;
            int sm = to_session_min(b.hhmm);
            if (!out_baseline.session_mins.empty() && out_baseline.session_mins.back() == sm) {
                out_baseline.cum_vol.back() = acc_vol;
                out_baseline.cum_amt.back() = acc_amt;
            } else {
                out_baseline.session_mins.push_back(sm);
                out_baseline.cum_vol.push_back(acc_vol);
                out_baseline.cum_amt.push_back(acc_amt);
            }
        }
        return out_baseline.Valid() && (acc_vol > 0.0 || acc_amt > 0.0);
    } catch (...) {
        return false;
    }
}

bool QuoteProvider::FetchYesterdayBaseline(
    const std::string& secid,
    IntradayVolumeBaseline& out_baseline,
    int timeout_ms) {
    if (secid.empty() || secid == kSecidCnTotalTurnover) return false;
    std::string url =
        "https://push2his.eastmoney.com/api/qt/stock/trends2/get?secid=" +
        HttpClient::UrlEncode(secid) +
        "&ndays=2&iscr=0&fields1=f1,f2,f3,f4,f5,f6,f7,f8,f11,f12,f13&fields2=f51,f52,f53,f54,f55,f56,f57,f58";
    auto resp = HttpClient::Get(url, {{"Referer", "https://quote.eastmoney.com/"}}, timeout_ms);
    if (!resp.ok) {
        resp = HttpClient::Get(url, {{"Referer", "https://quote.eastmoney.com/"}}, timeout_ms);
    }
    if (!resp.ok) return false;
    return ParseEastMoneyTrends2Json(resp.body, secid, NowMillis(), out_baseline);
}

IntradayVolumeBaseline QuoteProvider::MergeBaselines(
    const IntradayVolumeBaseline& a,
    const IntradayVolumeBaseline& b) {
    if (!a.Valid()) return b;
    if (!b.Valid()) return a;

    IntradayVolumeBaseline out;
    out.yest_date = a.yest_date;
    out.latest_date = a.latest_date;
    out.is_overnight = a.is_overnight;
    out.fetched_ms = std::max(a.fetched_ms, b.fetched_ms);

    // 归并两个已按分钟升序排列的累计曲线
    size_t ia = 0, ib = 0;
    double last_va = 0.0, last_aa = 0.0;
    double last_vb = 0.0, last_ab = 0.0;
    while (ia < a.session_mins.size() || ib < b.session_mins.size()) {
        int m = 0;
        if (ib >= b.session_mins.size() || (ia < a.session_mins.size() && a.session_mins[ia] < b.session_mins[ib])) {
            m = a.session_mins[ia];
            last_va = a.cum_vol[ia];
            last_aa = a.cum_amt[ia];
            ++ia;
        } else if (ia >= a.session_mins.size() || b.session_mins[ib] < a.session_mins[ia]) {
            m = b.session_mins[ib];
            last_vb = b.cum_vol[ib];
            last_ab = b.cum_amt[ib];
            ++ib;
        } else {
            m = a.session_mins[ia];
            last_va = a.cum_vol[ia];
            last_aa = a.cum_amt[ia];
            last_vb = b.cum_vol[ib];
            last_ab = b.cum_amt[ib];
            ++ia;
            ++ib;
        }
        out.session_mins.push_back(m);
        out.cum_vol.push_back(last_va + last_vb);
        out.cum_amt.push_back(last_aa + last_ab);
    }
    return out;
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

    // 1. 主源：东方财富单次批量接口（含成交量 f5、成交额 f6、量比 f10）
    bool need_cn_total = false;
    std::vector<std::string> req_ids;
    auto push_unique = [&](const std::string& id) {
        if (id.empty()) return;
        if (std::find(req_ids.begin(), req_ids.end(), id) == req_ids.end()) {
            req_ids.push_back(id);
        }
    };

    for (const auto& w : watchlist) {
        if (w.secid == kSecidCnTotalTurnover) {
            need_cn_total = true;
            push_unique("1.000001"); // 沪市全市场
            push_unique("0.399001"); // 深市全市场
            push_unique("0.899050"); // 北交所全市场（经实测 f5/f6 等于全北交所全部个股合计）
        } else {
            push_unique(w.secid);
        }
    }
    if (req_ids.empty()) return result;

    std::string secids;
    for (size_t i = 0; i < req_ids.size(); ++i) {
        if (i > 0) secids += ",";
        secids += req_ids[i];
    }

    const int64_t now_ms = NowMillis();
    std::string em_url =
        "https://push2.eastmoney.com/api/qt/ulist.np/get?fltt=2&invt=2&fields=f12,f13,f14,f2,f3,f4,f5,f6,f10,f18&secids=" +
        HttpClient::UrlEncode(secids);

    auto em_resp = HttpClient::Get(
        em_url,
        {{"Referer", "https://quote.eastmoney.com/"}},
        timeout_ms);
    if (!em_resp.ok) {
        // 偶发 TLS/连接重置时轻量重试 1 次，减少误降级
        em_resp = HttpClient::Get(
            em_url,
            {{"Referer", "https://quote.eastmoney.com/"}},
            timeout_ms);
    }

    if (em_resp.ok) {
        ParseEastMoneyBatchJson(em_resp.body, now_ms, result);
    }

    // 合成内置「沪深北全市场总成交额/量」标的（上证 + 深证 + 北交所）
    if (need_cn_total) {
        auto it_sh = result.find("1.000001");
        auto it_sz = result.find("0.399001");
        auto it_bj = result.find("0.899050");
        if (it_sh != result.end() && it_sz != result.end() && it_sh->second.valid && it_sz->second.valid) {
            double bj_vol = (it_bj != result.end() && it_bj->second.valid) ? it_bj->second.volume : 0.0;
            double bj_amt = (it_bj != result.end() && it_bj->second.valid) ? it_bj->second.amount : 0.0;

            StockQuote tot;
            tot.secid = kSecidCnTotalTurnover;
            tot.code = "CN_AMT";
            tot.name = "沪深北总成交额";
            tot.volume = it_sh->second.volume + it_sz->second.volume + bj_vol;
            tot.amount = it_sh->second.amount + it_sz->second.amount + bj_amt;
            tot.has_volume = (tot.volume > 0.0);
            tot.has_amount = (tot.amount > 0.0);
            tot.price = tot.amount / 1e8; // 以“亿元”为数值基准，方便用户设成交额预警（如 ≥ 15000 亿）
            tot.price_text = FormatCompactTurnover(tot.amount);
            tot.valid = tot.has_amount || tot.has_volume;
            tot.source = "composite";
            tot.updated_ms = now_ms;
            result[kSecidCnTotalTurnover] = std::move(tot);
        }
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

    // 若关键词匹配“总成交 / 两市 / 三市 / 北交 / 成交额 / 成交量”，将内置特殊标的「沪深北总成交额」置顶
    if (kw.find("总成交") != std::string::npos || kw.find("两市") != std::string::npos ||
        kw.find("三市") != std::string::npos || kw.find("北交") != std::string::npos ||
        kw.find("成交") != std::string::npos || kw.find("量能") != std::string::npos ||
        ToUpper(kw) == "CN_AMT") {
        SearchCandidate cn;
        cn.secid = kSecidCnTotalTurnover;
        cn.code = "CN_AMT";
        cn.name = "沪深北总成交额";
        cn.market_type = "全市场量能";
        out.push_back(std::move(cn));
    }

    std::string url =
        "https://searchapi.eastmoney.com/api/suggest/get?input=" +
        HttpClient::UrlEncode(kw) +
        "&type=14&token=D43BF722C8E33BDC906FB84D85E326E8&count=" +
        std::to_string(std::clamp(max_count, 1, 20));

    auto resp = HttpClient::Get(url, {{"Referer", "https://quote.eastmoney.com/"}}, timeout_ms);
    if (resp.ok) {
        std::vector<SearchCandidate> remote;
        ParseEastMoneySearchJson(resp.body, remote);
        for (auto& c : remote) out.push_back(std::move(c));
    }
    return out;
}

} // namespace tmstock

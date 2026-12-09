#include "ConfigManager.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <windows.h>

#include "nlohmann/json.hpp"

namespace tmstock {

using json = nlohmann::json;

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::string GbkToUtf8(const std::string& gbk) {
    if (gbk.empty()) return {};
    int wlen = MultiByteToWideChar(936, 0, gbk.data(), static_cast<int>(gbk.size()), nullptr, 0);
    if (wlen <= 0) return gbk;
    std::wstring wide(wlen, L'\0');
    MultiByteToWideChar(936, 0, gbk.data(), static_cast<int>(gbk.size()), wide.data(), wlen);
    return WideToUtf8(wide);
}

std::string FormatNumberClean(double value) {
    // 尽量还原原始十进制数字文本（去掉无意义的浮点尾随零）
    std::string s = json(value).dump();
    return s;
}

std::string FormatPriceText(const StockQuote& q) {
    if (!q.price_text.empty()) return q.price_text;
    return FormatNumberClean(q.price);
}

std::string FormatCompactPrice(double price) {
    return FormatNumberClean(price);
}

std::string FormatCompactPct(double pct, bool omit_percent_sign) {
    char buf[64]{};
    const char* suffix = omit_percent_sign ? "" : "%";
    if (pct > 0.0001) {
        std::snprintf(buf, sizeof(buf), "+%.2f%s", pct, suffix);
    } else if (pct < -0.0001) {
        std::snprintf(buf, sizeof(buf), "%.2f%s", pct, suffix);
    } else {
        std::snprintf(buf, sizeof(buf), "0.00%s", suffix);
    }
    return buf;
}

std::string FormatCompactTurnover(double amount) {
    char buf[64]{};
    double a = std::fabs(amount);
    if (a >= 1e12) {
        std::snprintf(buf, sizeof(buf), "%.2f万亿", amount / 1e12);
    } else if (a >= 1e11) {
        std::snprintf(buf, sizeof(buf), "%.0f亿", amount / 1e8);
    } else if (a >= 1e10) {
        std::snprintf(buf, sizeof(buf), "%.1f亿", amount / 1e8);
    } else if (a >= 1e8) {
        std::snprintf(buf, sizeof(buf), "%.2f亿", amount / 1e8);
    } else if (a >= 1e7) {
        std::snprintf(buf, sizeof(buf), "%.0f万", amount / 1e4);
    } else if (a >= 1e4) {
        std::snprintf(buf, sizeof(buf), "%.1f万", amount / 1e4);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f", amount);
    }
    return buf;
}

std::string FormatCompactVolume(double volume) {
    char buf[64]{};
    double v = std::fabs(volume);
    if (v >= 1e8) {
        std::snprintf(buf, sizeof(buf), "%.2f亿", volume / 1e8);
    } else if (v >= 1e7) {
        std::snprintf(buf, sizeof(buf), "%.0f万", volume / 1e4);
    } else if (v >= 1e6) {
        std::snprintf(buf, sizeof(buf), "%.1f万", volume / 1e4);
    } else if (v >= 1e4) {
        std::snprintf(buf, sizeof(buf), "%.2f万", volume / 1e4);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f", volume);
    }
    return buf;
}

std::string MakeCompactName(const std::string& name, size_t max_chars) {
    std::wstring w = Utf8ToWide(name);
    if (w.size() <= max_chars) return name;
    return WideToUtf8(w.substr(0, max_chars));
}

void GetCurrentBeijingTime(int& year, int& month, int& day, int& weekday, int& hour, int& minute, int& second) {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    uli.QuadPart += 8ULL * 3600ULL * 10000000ULL;
    FILETIME bj_ft{};
    bj_ft.dwLowDateTime = uli.LowPart;
    bj_ft.dwHighDateTime = uli.HighPart;

    SYSTEMTIME st{};
    if (FileTimeToSystemTime(&bj_ft, &st)) {
        year = st.wYear;
        month = st.wMonth;
        day = st.wDay;
        weekday = st.wDayOfWeek;
        hour = st.wHour;
        minute = st.wMinute;
        second = st.wSecond;
    } else {
        year = 2026; month = 1; day = 1; weekday = 1; hour = 10; minute = 0; second = 0;
    }
}

bool InterpolateBaselineAtBeijingTime(
    const IntradayVolumeBaseline& baseline,
    int bj_hour, int bj_minute, int bj_second,
    double& out_yest_vol, double& out_yest_amt) {
    if (!baseline.Valid()) return false;
    const auto& mins = baseline.session_mins;
    int cur_m = bj_hour * 60 + bj_minute;
    if (baseline.is_overnight) {
        // 以 18:00 为起点折算单调分钟轴（22:30 -> 270, 00:00 -> 360, 05:00 -> 660）
        cur_m = (cur_m >= 18 * 60) ? (cur_m - 18 * 60) : (cur_m + 6 * 60);
    }

    // 盘前尚未开盘：保留全天对比（如早盘 09:00 看昨日全天成交对比）
    if (cur_m < mins.front()) {
        out_yest_vol = baseline.cum_vol.back();
        out_yest_amt = baseline.cum_amt.back();
        return true;
    }
    // 收盘后：直接取昨日全天累计总量
    if (cur_m >= mins.back()) {
        out_yest_vol = baseline.cum_vol.back();
        out_yest_amt = baseline.cum_amt.back();
        return true;
    }

    // 二分查找 <= cur_m 的最后一根分时柱
    auto it = std::upper_bound(mins.begin(), mins.end(), cur_m);
    size_t idx = (it == mins.begin()) ? 0 : static_cast<size_t>(it - mins.begin() - 1);

    out_yest_vol = baseline.cum_vol[idx];
    out_yest_amt = baseline.cum_amt[idx];

    // 仅在连续分钟内（非午休跳段）执行秒级线性插值，消除跨分钟跳变
    if (idx + 1 < mins.size() && mins[idx] == cur_m && mins[idx + 1] == cur_m + 1) {
        double frac = std::clamp(static_cast<double>(bj_second) / 60.0, 0.0, 1.0);
        out_yest_vol += frac * (baseline.cum_vol[idx + 1] - baseline.cum_vol[idx]);
        out_yest_amt += frac * (baseline.cum_amt[idx + 1] - baseline.cum_amt[idx]);
    }
    return true;
}

bool IsAShareTradingTimeBeijing(int weekday, int hour, int minute) {
    // 仅周一至周五
    if (weekday < 1 || weekday > 5) return false;
    int mins = hour * 60 + minute;
    // 上午盘含集合竞价与收盘缓冲：09:15 - 11:32；下午盘含开收盘缓冲：12:58 - 15:05
    return (mins >= 9 * 60 + 15 && mins <= 11 * 60 + 32) ||
           (mins >= 12 * 60 + 58 && mins <= 15 * 60 + 5);
}

bool IsNowAShareTradingTime() {
    int y, mo, d, wd, h, mi, s;
    GetCurrentBeijingTime(y, mo, d, wd, h, mi, s);
    return IsAShareTradingTimeBeijing(wd, h, mi);
}

bool ShouldDisplayAlerts(RefreshSchedule schedule, bool is_ashare_trading_time) {
    if (schedule == RefreshSchedule::AShareMarketOnly && !is_ashare_trading_time) {
        return false;
    }
    return true;
}

bool ParseHexColor(const std::string& hex, uint32_t& out_colorref) {
    if (hex.size() != 7 || hex[0] != '#') return false;
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    int v[6]{};
    for (int i = 0; i < 6; ++i) {
        v[i] = hex_val(hex[i + 1]);
        if (v[i] < 0) return false;
    }
    unsigned int r = static_cast<unsigned int>((v[0] << 4) | v[1]);
    unsigned int g = static_cast<unsigned int>((v[2] << 4) | v[3]);
    unsigned int b = static_cast<unsigned int>((v[4] << 4) | v[5]);
    out_colorref = RGB(r, g, b);
    return true;
}

std::string FormatHexColor(uint32_t colorref) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X",
                  static_cast<unsigned int>(GetRValue(colorref)),
                  static_cast<unsigned int>(GetGValue(colorref)),
                  static_cast<unsigned int>(GetBValue(colorref)));
    return buf;
}

PluginConfig ConfigManager::CreateDefaultConfig() {
    PluginConfig cfg;
    cfg.display_mode = DisplayMode::DoubleLineDual;
    cfg.color_scheme = ColorScheme::ChinaRedUp;
    cfg.refresh_interval_sec = 5;
    cfg.rotate_interval_sec = 4;
    cfg.alert_flash_enabled = true;
    cfg.pause_rotation = false;

    // 预置覆盖 A股、港股、美股及全球主流指数的精简清单
    cfg.watchlist = {
        {"1.000001",  "上证",  false, AlertRule{}},
        {"100.HSI",   "恒指",  false, AlertRule{}},
        {"100.NDX",   "纳指",  false, AlertRule{}},
        {"100.N225",  "日经",  false, AlertRule{}},
        {"100.KS11",  "韩国",  false, AlertRule{}},
        {"100.TWII",  "台指",  false, AlertRule{}},
        {"116.00700", "腾讯",  false, AlertRule{}},
        {"105.AAPL",  "苹果",  false, AlertRule{}},
    };
    return cfg;
}

void ConfigManager::ClampConfig(PluginConfig& config) {
    config.refresh_interval_sec = std::clamp(config.refresh_interval_sec, 3, 60);
    config.rotate_interval_sec = std::clamp(config.rotate_interval_sec, 2, 60);
    int dm = static_cast<int>(config.display_mode);
    if (dm < 0 || dm > 2) config.display_mode = DisplayMode::DoubleLineDual;
    int cs = static_cast<int>(config.color_scheme);
    if (cs < 0 || cs > 1) config.color_scheme = ColorScheme::ChinaRedUp;
    int rs = static_cast<int>(config.refresh_schedule);
    if (rs < 0 || rs > 1) config.refresh_schedule = RefreshSchedule::AllDay;
    int vm = static_cast<int>(config.volume_metric);
    if (vm < 0 || vm > 1) config.volume_metric = VolumeMetric::Amount;
    if (!config.scroll_bar_color.empty()) {
        uint32_t dummy = 0;
        if (!ParseHexColor(config.scroll_bar_color, dummy)) {
            config.scroll_bar_color.clear();
        }
    }
}

std::string ConfigManager::Serialize(const PluginConfig& config) {
    json j;
    j["version"] = 1;
    j["display_mode"] = static_cast<int>(config.display_mode);
    j["color_scheme"] = static_cast<int>(config.color_scheme);
    j["refresh_schedule"] = static_cast<int>(config.refresh_schedule);
    j["volume_metric"] = static_cast<int>(config.volume_metric);
    j["refresh_interval_sec"] = config.refresh_interval_sec;
    j["rotate_interval_sec"] = config.rotate_interval_sec;
    j["alert_flash_enabled"] = config.alert_flash_enabled;
    j["pause_rotation"] = config.pause_rotation;
    j["compact_percent"] = config.compact_percent;
    j["show_scroll_bar"] = config.show_scroll_bar;
    j["scroll_bar_color"] = config.scroll_bar_color;
    j["hide_preview"] = config.hide_preview;

    json arr = json::array();
    for (const auto& item : config.watchlist) {
        json ji;
        ji["secid"] = item.secid;
        ji["alias"] = item.alias;
        ji["show_volume_row"] = item.show_volume_row;

        json ja;
        ja["enabled"] = item.alert.enabled;
        if (item.alert.price_high.has_value()) ja["price_high"] = *item.alert.price_high;
        if (item.alert.price_low.has_value()) ja["price_low"] = *item.alert.price_low;
        if (item.alert.change_pct_high.has_value()) ja["change_pct_high"] = *item.alert.change_pct_high;
        if (item.alert.change_pct_low.has_value()) ja["change_pct_low"] = *item.alert.change_pct_low;
        ji["alert"] = ja;

        arr.push_back(std::move(ji));
    }
    j["watchlist"] = std::move(arr);
    return j.dump(2);
}

bool ConfigManager::Deserialize(const std::string& json_str, PluginConfig& out_config) {
    try {
        json j = json::parse(json_str);
        PluginConfig cfg;
        cfg.display_mode = static_cast<DisplayMode>(j.value("display_mode", 0));
        cfg.color_scheme = static_cast<ColorScheme>(j.value("color_scheme", 0));
        cfg.refresh_schedule = static_cast<RefreshSchedule>(j.value("refresh_schedule", 0));
        cfg.volume_metric = static_cast<VolumeMetric>(j.value("volume_metric", 0));
        cfg.refresh_interval_sec = j.value("refresh_interval_sec", 5);
        cfg.rotate_interval_sec = j.value("rotate_interval_sec", 4);
        cfg.alert_flash_enabled = j.value("alert_flash_enabled", true);
        cfg.pause_rotation = j.value("pause_rotation", false);
        cfg.compact_percent = j.value("compact_percent", false);
        cfg.show_scroll_bar = j.value("show_scroll_bar", true);
        cfg.scroll_bar_color = j.value("scroll_bar_color", "");
        cfg.hide_preview = j.value("hide_preview", false);

        if (j.contains("watchlist") && j["watchlist"].is_array()) {
            for (const auto& ji : j["watchlist"]) {
                WatchItem item;
                item.secid = ji.value("secid", "");
                if (item.secid.empty()) continue;
                item.alias = ji.value("alias", "");
                item.show_volume_row = ji.value("show_volume_row", false);
                if (ji.contains("alert") && ji["alert"].is_object()) {
                    const auto& ja = ji["alert"];
                    item.alert.enabled = ja.value("enabled", true);
                    if (ja.contains("price_high") && ja["price_high"].is_number())
                        item.alert.price_high = ja["price_high"].get<double>();
                    if (ja.contains("price_low") && ja["price_low"].is_number())
                        item.alert.price_low = ja["price_low"].get<double>();
                    if (ja.contains("change_pct_high") && ja["change_pct_high"].is_number())
                        item.alert.change_pct_high = ja["change_pct_high"].get<double>();
                    if (ja.contains("change_pct_low") && ja["change_pct_low"].is_number())
                        item.alert.change_pct_low = ja["change_pct_low"].get<double>();
                }
                cfg.watchlist.push_back(std::move(item));
            }
        }
        ClampConfig(cfg);
        out_config = std::move(cfg);
        return true;
    } catch (...) {
        return false;
    }
}

PluginConfig ConfigManager::Load(const std::wstring& config_path) {
    std::ifstream ifs(config_path.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
        return CreateDefaultConfig();
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    PluginConfig cfg;
    if (!Deserialize(oss.str(), cfg)) {
        return CreateDefaultConfig();
    }
    if (cfg.watchlist.empty()) {
        cfg.watchlist = CreateDefaultConfig().watchlist;
    }
    return cfg;
}

bool ConfigManager::Save(const std::wstring& config_path, const PluginConfig& config) {
    PluginConfig clean = config;
    ClampConfig(clean);
    std::string content = Serialize(clean);

    // 写入临时文件再原子替换，避免异常中断损坏配置
    std::wstring tmp_path = config_path + L".tmp";
    {
        std::ofstream ofs(tmp_path.c_str(), std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!ofs.good()) return false;
    }
    if (!MoveFileExW(tmp_path.c_str(), config_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        // 退化直接写入
        std::ofstream ofs(config_path.c_str(), std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        DeleteFileW(tmp_path.c_str());
        return ofs.good();
    }
    return true;
}

} // namespace tmstock

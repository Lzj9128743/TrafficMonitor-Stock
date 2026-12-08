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

std::string MakeCompactName(const std::string& name, size_t max_chars) {
    std::wstring w = Utf8ToWide(name);
    if (w.size() <= max_chars) return name;
    return WideToUtf8(w.substr(0, max_chars));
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
    // 始终基于 UTC + 8 小时换算北京时间，不受操作系统本地时区设置影响
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    // 8 小时 = 8 * 3600 * 10,000,000 (100ns ticks)
    uli.QuadPart += 8ULL * 3600ULL * 10000000ULL;
    FILETIME bj_ft{};
    bj_ft.dwLowDateTime = uli.LowPart;
    bj_ft.dwHighDateTime = uli.HighPart;

    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&bj_ft, &st)) return true;
    return IsAShareTradingTimeBeijing(st.wDayOfWeek, st.wHour, st.wMinute);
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
        {"1.000001",  "上证",  AlertRule{}},
        {"100.HSI",   "恒指",  AlertRule{}},
        {"100.NDX",   "纳指",  AlertRule{}},
        {"100.N225",  "日经",  AlertRule{}},
        {"100.KS11",  "韩国",  AlertRule{}},
        {"100.TWII",  "台指",  AlertRule{}},
        {"116.00700", "腾讯",  AlertRule{}},
        {"105.AAPL",  "苹果",  AlertRule{}},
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

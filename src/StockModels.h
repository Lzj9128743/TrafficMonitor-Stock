#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tmstock {

// 任务栏紧凑显示模式
enum class DisplayMode : int {
    DoubleLineDual = 0,   // 双行双股滚动：两行同时展示2只股票，空间利用率最高
    DoubleLineSingle = 1, // 双行单股滚动：上行名称、下行价格+涨跌幅，横向极窄
    SingleLine = 2        // 单行紧凑滚动：单行展示 名称 价格 涨跌幅
};

// 涨跌配色方案
enum class ColorScheme : int {
    ChinaRedUp = 0, // 中式：红涨绿跌（默认）
    IntlGreenUp = 1 // 国际：绿涨红跌
};

// 行情刷新时段策略
enum class RefreshSchedule : int {
    AllDay = 0,          // 全天更新（默认）
    AShareMarketOnly = 1 // 仅在 A 股开盘期间刷新（北京时间 周一至周五 09:15-11:32 / 12:58-15:05）
};

// 量能显示口径
enum class VolumeMetric : int {
    Amount = 0, // 成交额（默认，如 2983亿、8.42亿）
    Volume = 1  // 成交量（如 1.87亿、12.4万）
};

// 内置特殊标的：沪深北全市场总成交额/量（自动实时汇总上证 + 深证 + 北交所）
inline constexpr const char* kSecidCnTotalTurnover = "SPECIAL.CN_TOTAL_AMT";

// 预警规则（针对单只股票，所有条件均为可选，满足任一即触发预警）
struct AlertRule {
    bool enabled = true;
    std::optional<double> price_high;      // 现价 >= 上限时预警
    std::optional<double> price_low;       // 现价 <= 下限时预警
    std::optional<double> change_pct_high; // 涨幅(%) >= 上限时预警（如 +3.0）
    std::optional<double> change_pct_low;  // 跌幅(%) <= 下限时预警（如 -3.0）

    bool HasAnyCondition() const {
        return enabled && (price_high.has_value() || price_low.has_value() ||
                           change_pct_high.has_value() || change_pct_low.has_value());
    }
};

// 自选股/指数配置项
struct WatchItem {
    std::string secid;           // 东方财富标准 secid（或 SPECIAL.CN_TOTAL_AMT）
    std::string alias;           // 任务栏紧凑简称（为空时使用行情返回的名称）
    bool show_volume_row = false;// 任务栏是否在该标的旁附带滚动一条同款三列量能行
    AlertRule alert;             // 该标的的预警规则
};

// 全局插件配置
struct PluginConfig {
    std::vector<WatchItem> watchlist;
    DisplayMode display_mode = DisplayMode::DoubleLineDual;
    ColorScheme color_scheme = ColorScheme::ChinaRedUp;
    RefreshSchedule refresh_schedule = RefreshSchedule::AllDay;
    VolumeMetric volume_metric = VolumeMetric::Amount;
    int refresh_interval_sec = 5;    // 行情拉取间隔（秒，3~60）
    int rotate_interval_sec = 4;     // 多股滚动切换间隔（秒，2~60）
    bool alert_flash_enabled = true; // 预警闪烁总开关
    bool pause_rotation = false;     // 暂停自动滚动
    bool compact_percent = false;    // 极简涨跌（省略 % 符号以节省任务栏宽度）
    bool show_scroll_bar = true;     // 多股滚动时在最右侧显示进度条
    std::string scroll_bar_color;    // 滚动条滑块颜色（"" 表示跟随系统主题色，否则为 "#RRGGBB"）
    bool hide_preview = false;       // 设置窗口是否折叠任务栏预览区
};

// 单只标的实时行情快照
struct StockQuote {
    std::string secid;      // 标准标识
    std::string code;       // 股票/指数代码，如 "000001", "N225"
    std::string name;       // 官方全称（UTF-8）
    std::string alias;      // 用户简称（UTF-8，优先用于任务栏紧凑显示）
    double price = 0.0;     // 最新价（数值，用于预警比较）
    std::string price_text; // 接口原始价格文本（用于原样展示，不篡改小数位）
    double change = 0.0;    // 涨跌额
    double change_pct = 0.0;// 涨跌幅（%）
    double volume = 0.0;    // 当日累计成交量（f5）
    double amount = 0.0;    // 当日累计成交额（f6）
    double volume_ratio = 0.0; // 量比（f10）
    bool has_volume = false;
    bool has_amount = false;
    bool has_vol_delta = false;      // 是否成功计算出较昨日同时刻成交量增减%
    bool has_amt_delta = false;      // 是否成功计算出较昨日同时刻成交额增减%
    double vol_delta_pct = 0.0;      // 成交量较昨日同时刻增减%
    double amt_delta_pct = 0.0;      // 成交额较昨日同时刻增减%
    bool valid = false;     // 是否成功获取到有效数值
    std::string source;     // 数据源标识（"eastmoney" / "tencent" / "composite"）
    int64_t updated_ms = 0; // 本地更新时间戳（毫秒）
};

// 昨日分时累计成交基线（用于秒级线性插值计算“较昨日同时刻增减%”）
struct IntradayVolumeBaseline {
    std::string yest_date;           // 昨日交易日期 YYYY-MM-DD
    std::string latest_date;         // 最新交易日期 YYYY-MM-DD
    bool is_overnight = false;       // 是否跨午夜市场（如美股 22:30~05:00）
    std::vector<int> session_mins;   // 排序后的交易时段分钟轴（跨午夜市场按 18:00 起点折算）
    std::vector<double> cum_vol;     // 昨日截至该分钟累计成交量
    std::vector<double> cum_amt;     // 昨日截至该分钟累计成交额
    int64_t fetched_ms = 0;

    bool Valid() const { return !session_mins.empty() && session_mins.size() == cum_vol.size() && cum_vol.size() == cum_amt.size(); }
};

// 预警评估状态
enum class AlertDirection : int {
    None = 0,
    Up = 1,   // 触及上限（高价或大涨）
    Down = 2  // 触及下限（低价或大跌）
};

struct AlertState {
    bool triggered = false;
    bool acknowledged = false; // 用户手动静默当前轮预警（恢复正常区间后自动重置）
    AlertDirection direction = AlertDirection::None;
    std::string reason;        // 触发说明（UTF-8），用于 Tooltip 显示
};

// 组合展示项（行情 + 预警状态，可表示价格行或量能行）
struct DisplayQuote {
    StockQuote quote;
    AlertState alert;
    bool is_volume_row = false; // true 表示该条在任务栏上以“橙黄名称 + 成交额/量 + 较昨日同时刻%”呈现
};

// 在线搜索候选结果
struct SearchCandidate {
    std::string secid;       // QuoteID，如 "100.N225"
    std::string code;        // 代码，如 "N225"
    std::string name;        // 名称（UTF-8）
    std::string market_type; // 类型描述（UTF-8），如 "指数" / "港股" / "美股" / "沪A"
};

// UTF-8 与 UTF-16 转换及紧凑格式化工具
std::wstring Utf8ToWide(const std::string& utf8);
std::string WideToUtf8(const std::wstring& wide);
std::string GbkToUtf8(const std::string& gbk);
std::string FormatPriceText(const StockQuote& q);
std::string FormatNumberClean(double value);
std::string FormatCompactPrice(double price);
std::string FormatCompactPct(double pct, bool omit_percent_sign = false);
std::string FormatCompactTurnover(double amount);
std::string FormatCompactVolume(double volume);
std::string MakeCompactName(const std::string& name, size_t max_chars = 5);

// 基于昨日分时基线与当前北京时间(时/分/秒)执行秒级线性插值，返回昨日同时刻累计值
bool InterpolateBaselineAtBeijingTime(
    const IntradayVolumeBaseline& baseline,
    int bj_hour, int bj_minute, int bj_second,
    double& out_yest_vol, double& out_yest_amt);

// 获取当前北京时间（小时、分钟、秒、日期 YYYY-MM-DD）
void GetCurrentBeijingTime(int& year, int& month, int& day, int& weekday, int& hour, int& minute, int& second);

// 判断给定北京时间（weekday: 0=周日, 1=周一...6=周六）是否处于 A 股交易刷新窗口
bool IsAShareTradingTimeBeijing(int weekday, int hour, int minute);
// 判断当前系统时间对应的北京时间是否处于 A 股交易刷新窗口
bool IsNowAShareTradingTime();
// 判断当前是否允许显示预警（仅A股开盘刷新模式下，收盘/休市时段停止显示预警）
bool ShouldDisplayAlerts(RefreshSchedule schedule, bool is_ashare_trading_time);

// 解析 "#RRGGBB" 为 Win32 COLORREF (0x00BBGGRR)
bool ParseHexColor(const std::string& hex, uint32_t& out_colorref);
std::string FormatHexColor(uint32_t colorref);

} // namespace tmstock

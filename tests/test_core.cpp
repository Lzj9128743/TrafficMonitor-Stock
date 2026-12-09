#include "AlertEngine.h"
#include "ConfigManager.h"
#include "QuoteProvider.h"
#include "StockService.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace tmstock;

namespace {

int g_failed = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "[FAIL] " << __FUNCTION__ << ": " << (msg) << "\n";  \
            ++g_failed;                                                       \
        }                                                                     \
    } while (0)

void TestCompactFormatting() {
    CHECK(FormatCompactPrice(59320.34) == "59320.34", "Preserve raw price decimals >= 10000");
    CHECK(FormatCompactPrice(3610.65) == "3610.65", "Preserve raw price decimals >= 1000");
    CHECK(FormatCompactPrice(349.2) == "349.2", "Preserve raw price decimals");
    CHECK(FormatCompactPrice(4.079) == "4.079", "Preserve 3-decimal ETF price");
    CHECK(FormatCompactPct(2.95) == "+2.95%", "Positive pct should have + sign");
    CHECK(FormatCompactPct(2.95, true) == "+2.95", "Compact pct omits % sign");
    CHECK(FormatCompactPct(-0.51) == "-0.51%", "Negative pct should have - sign");
    CHECK(FormatCompactPct(0.0) == "0.00%", "Zero pct should be 0.00%");
    CHECK(MakeCompactName("韩国KOSPI", 4) == "韩国KO", "Compact name should truncate by Unicode chars");
}

void TestNormalizeInput() {
    CHECK(QuoteProvider::NormalizeInputToSecid("sh600519") == "1.600519", "sh prefix");
    CHECK(QuoteProvider::NormalizeInputToSecid("sz000001") == "0.000001", "sz prefix");
    CHECK(QuoteProvider::NormalizeInputToSecid("hk00700") == "116.00700", "hk prefix");
    CHECK(QuoteProvider::NormalizeInputToSecid("usAAPL") == "105.AAPL", "us prefix");
    CHECK(QuoteProvider::NormalizeInputToSecid("100.n225") == "100.N225", "secid normalization");
    CHECK(QuoteProvider::NormalizeInputToSecid("600036") == "1.600036", "6-digit sh stock");
    CHECK(QuoteProvider::NormalizeInputToSecid("00700") == "116.00700", "5-digit hk stock");
}

void TestEastMoneyParsing() {
    const std::string sample = R"({
        "rc":0,
        "data":{
            "total":3,
            "diff":[
                {"f2":3610.65,"f3":0.28,"f4":10.03,"f12":"000001","f13":1,"f14":"上证指数","f18":3600.62},
                {"f2":59320.34,"f3":-0.51,"f4":-303.02,"f12":"N225","f13":100,"f14":"日经225","f18":59623.36},
                {"f2":"-","f3":"-","f4":"-","f12":"AAPL","f13":105,"f14":"苹果","f18":345.87}
            ]
        }
    })";

    std::unordered_map<std::string, StockQuote> out;
    CHECK(QuoteProvider::ParseEastMoneyBatchJson(sample, 1000, out), "ParseEastMoneyBatchJson should succeed");
    CHECK(out.size() == 3, "Should parse 3 items");
    CHECK(out["1.000001"].valid && std::fabs(out["1.000001"].price - 3610.65) < 1e-4, "SH index price");
    CHECK(out["1.000001"].price_text == "3610.65", "SH raw price text preserved");
    CHECK(out["100.N225"].valid && std::fabs(out["100.N225"].change_pct - (-0.51)) < 1e-4, "Nikkei pct");
    CHECK(out["100.N225"].price_text == "59320.34", "Nikkei raw price text preserved");
    CHECK(out["105.AAPL"].valid && std::fabs(out["105.AAPL"].price - 345.87) < 1e-4, "Closed market fallback to f18");
    CHECK(out["105.AAPL"].price_text == "345.87", "Fallback raw price text preserved");
}

void TestAlertEngine() {
    AlertEngine engine;
    WatchItem item;
    item.secid = "116.00700";
    item.alias = "腾讯";
    item.alert.enabled = true;
    item.alert.price_high = 350.0;
    item.alert.price_low = 320.0;
    item.alert.change_pct_high = 3.0;
    item.alert.change_pct_low = -3.0;

    StockQuote q;
    q.secid = "116.00700";
    q.valid = true;
    q.price = 340.0;
    q.change_pct = 1.2;

    // 正常区间不触发
    auto st = engine.EvaluateOne(item, q);
    CHECK(!st.triggered, "Normal quote should not trigger alert");

    // 突破价格上限触发
    q.price = 352.5;
    st = engine.EvaluateOne(item, q);
    CHECK(st.triggered && !st.acknowledged && st.direction == AlertDirection::Up, "Price high should trigger Up alert");

    // 静默后保持静默
    engine.AcknowledgeAll();
    st = engine.EvaluateOne(item, q);
    CHECK(st.triggered && st.acknowledged, "Should stay acknowledged while still above threshold");

    // 回落到正常区间后，自动解除静默
    q.price = 345.0;
    st = engine.EvaluateOne(item, q);
    CHECK(!st.triggered && !st.acknowledged, "Should clear when back to normal range");

    // 触发跌幅下限（支持正数防呆 -3.5% <= -3.0%）
    q.change_pct = -3.5;
    st = engine.EvaluateOne(item, q);
    CHECK(st.triggered && !st.acknowledged && st.direction == AlertDirection::Down, "Change pct low should trigger Down alert");

    // 关闭该标的预警
    item.alert.enabled = false;
    st = engine.EvaluateOne(item, q);
    CHECK(!st.triggered, "Disabled item alert should not trigger");
}

void TestConfigRoundTrip() {
    PluginConfig cfg = ConfigManager::CreateDefaultConfig();
    cfg.display_mode = DisplayMode::SingleLine;
    cfg.color_scheme = ColorScheme::IntlGreenUp;
    cfg.refresh_schedule = RefreshSchedule::AShareMarketOnly;
    cfg.volume_metric = VolumeMetric::Volume;
    cfg.refresh_interval_sec = 8;
    cfg.rotate_interval_sec = 6;
    cfg.alert_flash_enabled = false;
    cfg.compact_percent = true;
    cfg.show_scroll_bar = false;
    cfg.scroll_bar_color = "#F59E0B";
    cfg.hide_preview = true;
    cfg.watchlist[0].show_volume_row = true;
    cfg.watchlist[0].alert.price_high = 4000.0;
    cfg.watchlist[0].alert.change_pct_low = -2.5;

    std::string serialized = ConfigManager::Serialize(cfg);
    PluginConfig loaded;
    CHECK(ConfigManager::Deserialize(serialized, loaded), "Deserialize should succeed");
    CHECK(loaded.display_mode == DisplayMode::SingleLine, "DisplayMode preserved");
    CHECK(loaded.color_scheme == ColorScheme::IntlGreenUp, "ColorScheme preserved");
    CHECK(loaded.refresh_schedule == RefreshSchedule::AShareMarketOnly, "RefreshSchedule preserved");
    CHECK(loaded.volume_metric == VolumeMetric::Volume, "VolumeMetric preserved");
    CHECK(loaded.watchlist[0].show_volume_row == true, "show_volume_row preserved");
    CHECK(loaded.refresh_interval_sec == 8, "Refresh interval preserved");
    CHECK(loaded.rotate_interval_sec == 6, "Rotate interval preserved");
    CHECK(loaded.alert_flash_enabled == false, "Alert flash toggle preserved");
    CHECK(loaded.compact_percent == true, "compact_percent preserved");
    CHECK(loaded.show_scroll_bar == false, "show_scroll_bar preserved");
    CHECK(loaded.scroll_bar_color == "#F59E0B", "scroll_bar_color preserved");
    CHECK(loaded.hide_preview == true, "hide_preview preserved");
    uint32_t col = 0;
    CHECK(ParseHexColor("#60B8FF", col) && FormatHexColor(col) == "#60B8FF", "Hex color roundtrip");
    CHECK(!ParseHexColor("invalid", col), "Invalid hex color rejected");
    CHECK(loaded.watchlist[0].alert.price_high.has_value() && *loaded.watchlist[0].alert.price_high == 4000.0, "price_high preserved");
    CHECK(loaded.watchlist[0].alert.change_pct_low.has_value() && *loaded.watchlist[0].alert.change_pct_low == -2.5, "pct_low preserved");
}

void TestRotationDoubleAndSingleLine() {
    StockService svc;
    PluginConfig cfg;
    cfg.display_mode = DisplayMode::DoubleLineDual;
    cfg.rotate_interval_sec = 4;
    // 3 支股票双行逐条滚动：(上证,通信) -> (通信,芯片) -> (芯片,上证) -> (上证,通信)
    cfg.watchlist = {
        {"1.000001", "上证", false, {}},
        {"0.159500", "通信", false, {}},
        {"0.159995", "芯片", false, {}},
    };
    svc.UpdateConfig(cfg, false);

    // 初始：(上证, 通信)
    auto snap = svc.GetRenderSnapshot();
    CHECK(snap.visible_items.size() == 2, "DoubleLineDual shows 2 items");
    CHECK(snap.visible_items[0].quote.secid == "1.000001" && snap.visible_items[1].quote.secid == "0.159500", "Step 0: 上证, 通信");

    // 第 1 次滚动：(通信, 芯片)
    svc.StepRotation(+1);
    snap = svc.GetRenderSnapshot();
    CHECK(snap.visible_items[0].quote.secid == "0.159500" && snap.visible_items[1].quote.secid == "0.159995", "Step 1: 通信, 芯片");

    // 第 2 次滚动：(芯片, 上证)
    svc.StepRotation(+1);
    snap = svc.GetRenderSnapshot();
    CHECK(snap.visible_items[0].quote.secid == "0.159995" && snap.visible_items[1].quote.secid == "1.000001", "Step 2: 芯片, 上证");

    // 第 3 次滚动：回到 (上证, 通信)
    svc.StepRotation(+1);
    snap = svc.GetRenderSnapshot();
    CHECK(snap.visible_items[0].quote.secid == "1.000001" && snap.visible_items[1].quote.secid == "0.159500", "Step 3 wraps to 上证, 通信");

    // 向上回滚 1 条：回到 (芯片, 上证)
    svc.StepRotation(-1);
    snap = svc.GetRenderSnapshot();
    CHECK(snap.visible_items[0].quote.secid == "0.159995" && snap.visible_items[1].quote.secid == "1.000001", "Step -1: 芯片, 上证");

    // 切换为单行模式：只展示 1 只且按 1 步进
    cfg.display_mode = DisplayMode::SingleLine;
    svc.UpdateConfig(cfg, false);
    snap = svc.GetRenderSnapshot();
    CHECK(snap.visible_items.size() == 1 && snap.visible_items[0].quote.secid == "1.000001", "SingleLine step 0");
    svc.StepRotation(+1);
    snap = svc.GetRenderSnapshot();
    CHECK(snap.visible_items.size() == 1 && snap.visible_items[0].quote.secid == "0.159500", "SingleLine step 1");
}

void TestAShareTradingSchedule() {
    CHECK(!IsAShareTradingTimeBeijing(1, 9, 14), "Monday 09:14 before open");
    CHECK(IsAShareTradingTimeBeijing(1, 9, 15), "Monday 09:15 call auction");
    CHECK(IsAShareTradingTimeBeijing(3, 10, 30), "Wednesday 10:30 morning session");
    CHECK(IsAShareTradingTimeBeijing(5, 11, 32), "Friday 11:32 morning close buffer");
    CHECK(!IsAShareTradingTimeBeijing(2, 12, 0), "Tuesday 12:00 lunch break");
    CHECK(IsAShareTradingTimeBeijing(4, 13, 0), "Thursday 13:00 afternoon open");
    CHECK(IsAShareTradingTimeBeijing(5, 15, 5), "Friday 15:05 afternoon close buffer");
    CHECK(!IsAShareTradingTimeBeijing(5, 15, 6), "Friday 15:06 after close");
    CHECK(!IsAShareTradingTimeBeijing(6, 10, 0), "Saturday closed");
    CHECK(!IsAShareTradingTimeBeijing(0, 14, 0), "Sunday closed");

    CHECK(ShouldDisplayAlerts(RefreshSchedule::AllDay, false), "AllDay displays alerts even when A-share closed");
    CHECK(ShouldDisplayAlerts(RefreshSchedule::AllDay, true), "AllDay displays alerts during trading");
    CHECK(ShouldDisplayAlerts(RefreshSchedule::AShareMarketOnly, true), "AShareMarketOnly displays alerts during trading");
    CHECK(!ShouldDisplayAlerts(RefreshSchedule::AShareMarketOnly, false), "AShareMarketOnly suppresses alerts after close");
}

void TestVolumeBaselineAndInterpolation() {
    CHECK(FormatCompactTurnover(1.42e12) == "1.42万亿", "Trillion turnover format");
    CHECK(FormatCompactTurnover(2983e8) == "2983亿", "1000+ yi turnover format");
    CHECK(FormatCompactTurnover(8.42e8) == "8.42亿", "Small yi turnover format");
    CHECK(FormatCompactVolume(1.87e8) == "1.87亿", "Yi volume format");
    CHECK(FormatCompactVolume(12.45e4) == "12.45万", "Wan volume format");

    const std::string trends_json = R"({
        "data":{
            "code":"000001","name":"上证指数",
            "trends":[
                "2026-12-08 09:30,0,3600,3600,3600,1000,100000000,3600",
                "2026-12-08 09:31,3600,3602,3603,3600,2000,200000000,3601",
                "2026-12-08 11:30,3610,3611,3612,3610,3000,300000000,3611",
                "2026-12-08 13:00,3611,3612,3612,3611,4000,400000000,3612",
                "2026-12-09 09:30,0,3620,3620,3620,1500,150000000,3620"
            ]
        }
    })";
    IntradayVolumeBaseline bl;
    CHECK(QuoteProvider::ParseEastMoneyTrends2Json(trends_json, "1.000001", 1000, bl), "Parse trends2 ok");
    CHECK(bl.yest_date == "2026-12-08" && bl.session_mins.size() == 4, "Yesterday 4 bars extracted");

    // 09:30:30 秒级线性插值：在 09:30(1000) 和 09:31(3000) 之间应为 2000
    double yv = 0, ya = 0;
    CHECK(InterpolateBaselineAtBeijingTime(bl, 9, 30, 30, yv, ya), "Interpolate at 09:30:30");
    CHECK(std::fabs(yv - 2000.0) < 1e-3 && std::fabs(ya - 200000000.0) < 1.0, "Mid-minute interpolation exact");

    // 午休 12:00 不跨段插值，应停在 11:30 累计值 (1000+2000+3000=6000)
    CHECK(InterpolateBaselineAtBeijingTime(bl, 12, 0, 0, yv, ya), "Lunch break baseline");
    CHECK(std::fabs(yv - 6000.0) < 1e-3, "Lunch break stays at morning close cumulative");

    // 盘后 15:30 应取昨日全天累计 (10000)
    CHECK(InterpolateBaselineAtBeijingTime(bl, 15, 30, 0, yv, ya), "After close baseline");
    CHECK(std::fabs(yv - 10000.0) < 1e-3, "After close uses full day total");

    // 两市合并基线测试
    auto merged = QuoteProvider::MergeBaselines(bl, bl);
    CHECK(merged.Valid() && std::fabs(merged.cum_vol.back() - 20000.0) < 1e-3, "MergeBaselines sums cumulative volumes");

    // 含单股量能行与两市额的展开滚动队列测试
    StockService svc;
    PluginConfig cfg;
    cfg.display_mode = DisplayMode::DoubleLineDual;
    WatchItem cn; cn.secid = kSecidCnTotalTurnover; cn.alias = "两市额";
    WatchItem sh; sh.secid = "1.000001"; sh.alias = "上证"; sh.show_volume_row = true;
    cfg.watchlist = {cn, sh};
    svc.UpdateConfig(cfg, false);
    auto snap = svc.GetRenderSnapshot();
    // 展开应为 3 条：两市额(量能) -> 上证(价格) -> 上证额(量能)
    CHECK(snap.total_count == 3, "Expanded scroll count should be 3");
    CHECK(snap.visible_items[0].is_volume_row && !snap.visible_items[1].is_volume_row, "Row 0 volume, Row 1 price");
    svc.StepRotation(+1);
    snap = svc.GetRenderSnapshot();
    CHECK(!snap.visible_items[0].is_volume_row && snap.visible_items[1].is_volume_row, "Step 1: 上证(价), 上证额(量)");
}

} // namespace

int main() {
    TestCompactFormatting();
    TestNormalizeInput();
    TestEastMoneyParsing();
    TestAlertEngine();
    TestConfigRoundTrip();
    TestRotationDoubleAndSingleLine();
    TestAShareTradingSchedule();
    TestVolumeBaselineAndInterpolation();

    if (g_failed == 0) {
        std::cout << "[PASS] All core unit tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failed << " assertion(s) failed.\n";
    return 1;
}

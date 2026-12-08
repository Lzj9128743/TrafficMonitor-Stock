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
    cfg.refresh_interval_sec = 8;
    cfg.rotate_interval_sec = 6;
    cfg.alert_flash_enabled = false;
    cfg.compact_percent = true;
    cfg.show_scroll_bar = false;
    cfg.scroll_bar_color = "#F59E0B";
    cfg.hide_preview = true;
    cfg.watchlist[0].alert.price_high = 4000.0;
    cfg.watchlist[0].alert.change_pct_low = -2.5;

    std::string serialized = ConfigManager::Serialize(cfg);
    PluginConfig loaded;
    CHECK(ConfigManager::Deserialize(serialized, loaded), "Deserialize should succeed");
    CHECK(loaded.display_mode == DisplayMode::SingleLine, "DisplayMode preserved");
    CHECK(loaded.color_scheme == ColorScheme::IntlGreenUp, "ColorScheme preserved");
    CHECK(loaded.refresh_schedule == RefreshSchedule::AShareMarketOnly, "RefreshSchedule preserved");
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
        {"1.000001", "上证", {}},
        {"0.159500", "通信", {}},
        {"0.159995", "芯片", {}},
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

} // namespace

int main() {
    TestCompactFormatting();
    TestNormalizeInput();
    TestEastMoneyParsing();
    TestAlertEngine();
    TestConfigRoundTrip();
    TestRotationDoubleAndSingleLine();
    TestAShareTradingSchedule();

    if (g_failed == 0) {
        std::cout << "[PASS] All core unit tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failed << " assertion(s) failed.\n";
    return 1;
}

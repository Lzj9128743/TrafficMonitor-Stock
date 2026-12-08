#include "StockService.h"
#include "ConfigManager.h"
#include "QuoteProvider.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <windows.h>

namespace tmstock {

StockService::StockService() {
    config_ = ConfigManager::CreateDefaultConfig();
}

StockService::~StockService() {
    Stop();
}

void StockService::Start(const std::wstring& config_path) {
    Stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_path_ = config_path;
        if (!config_path_.empty()) {
            config_ = ConfigManager::Load(config_path_);
            // 如果文件不存在，顺手落盘一份默认配置方便用户参考
            if (GetFileAttributesW(config_path_.c_str()) == INVALID_FILE_ATTRIBUTES) {
                ConfigManager::Save(config_path_, config_);
            }
        }
        rotation_index_ = 0;
        last_rotate_tick_ms_ = GetTickCount64();
        alert_engine_.Reset();
    }

    {
        std::lock_guard<std::mutex> lock(cv_mutex_);
        stop_requested_ = false;
        refresh_requested_ = true;
    }
    worker_ = std::thread(&StockService::WorkerLoop, this);
}

void StockService::Stop() {
    {
        std::lock_guard<std::mutex> lock(cv_mutex_);
        stop_requested_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

int StockService::GetPageStepLocked() const {
    return (config_.display_mode == DisplayMode::DoubleLineDual) ? 2 : 1;
}

void StockService::AdvanceRotationLocked(int delta) {
    const size_t n = config_.watchlist.size();
    const int step = GetPageStepLocked();
    if (n <= static_cast<size_t>(step)) {
        rotation_index_ = 0;
        return;
    }
    if (delta > 0) {
        size_t next = rotation_index_ + static_cast<size_t>(step);
        rotation_index_ = (next >= n) ? 0 : next;
    } else if (delta < 0) {
        if (rotation_index_ == 0) {
            size_t last_page = ((n - 1) / static_cast<size_t>(step)) * static_cast<size_t>(step);
            rotation_index_ = last_page;
        } else if (rotation_index_ <= static_cast<size_t>(step)) {
            rotation_index_ = 0;
        } else {
            rotation_index_ -= static_cast<size_t>(step);
        }
    }
}

bool StockService::HasActiveAlertLocked() const {
    if (!config_.alert_flash_enabled) return false;
    if (!ShouldDisplayAlerts(config_.refresh_schedule, IsNowAShareTradingTime())) return false;
    for (const auto& item : config_.watchlist) {
        auto it = alerts_.find(item.secid);
        if (it != alerts_.end() && it->second.triggered && !it->second.acknowledged) {
            return true;
        }
    }
    return false;
}

void StockService::OnTick(uint64_t now_tick_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (config_.pause_rotation) return;
    const int step = GetPageStepLocked();
    if (config_.watchlist.size() <= static_cast<size_t>(step)) return;

    const uint64_t interval_ms = static_cast<uint64_t>(config_.rotate_interval_sec) * 1000ULL;
    if (last_rotate_tick_ms_ == 0) {
        last_rotate_tick_ms_ = now_tick_ms;
        return;
    }
    if (now_tick_ms >= last_rotate_tick_ms_ && (now_tick_ms - last_rotate_tick_ms_) >= interval_ms) {
        AdvanceRotationLocked(+1);
        last_rotate_tick_ms_ = now_tick_ms;
    }
}

RenderSnapshot StockService::GetRenderSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    RenderSnapshot snap;
    const bool alerts_visible = ShouldDisplayAlerts(config_.refresh_schedule, IsNowAShareTradingTime());
    snap.display_mode = config_.display_mode;
    snap.color_scheme = config_.color_scheme;
    snap.alert_flash_enabled = config_.alert_flash_enabled && alerts_visible;
    snap.pause_rotation = config_.pause_rotation;
    snap.compact_percent = config_.compact_percent;
    snap.show_scroll_bar = config_.show_scroll_bar;
    snap.scroll_bar_color = config_.scroll_bar_color;
    snap.has_theme_color = has_theme_color_;
    snap.theme_color = theme_color_;
    snap.config_version = config_version_;
    snap.total_count = config_.watchlist.size();
    snap.loading = !first_fetch_done_ && quotes_.empty();
    snap.any_active_alert = alerts_visible && HasActiveAlertLocked();

    if (config_.watchlist.empty()) return snap;

    snap.all_quotes.reserve(config_.watchlist.size());
    for (const auto& watch : config_.watchlist) {
        StockQuote sq;
        auto qit = quotes_.find(watch.secid);
        if (qit != quotes_.end()) {
            sq = qit->second;
        } else {
            sq.secid = watch.secid;
            sq.name = watch.alias.empty() ? watch.secid : watch.alias;
            sq.valid = false;
        }
        sq.alias = watch.alias;
        snap.all_quotes.push_back(std::move(sq));
    }

    const size_t n = config_.watchlist.size();
    const size_t start = (rotation_index_ < n) ? rotation_index_ : 0;
    snap.page_index = start;

    const size_t slots = (config_.display_mode == DisplayMode::DoubleLineDual) ? 2 : 1;
    const size_t count = std::min(slots, n);

    for (size_t i = 0; i < count; ++i) {
        size_t idx = (start + i) % n;
        // 避免最后奇数页重复显示同一只股票：如总数3只，第二页(start=2)可循环补第0只，让双行始终饱满
        const auto& watch = config_.watchlist[idx];
        DisplayQuote dq;
        auto qit = quotes_.find(watch.secid);
        if (qit != quotes_.end()) {
            dq.quote = qit->second;
        } else {
            dq.quote.secid = watch.secid;
            dq.quote.name = watch.alias.empty() ? watch.secid : watch.alias;
            dq.quote.valid = false;
        }
        dq.quote.alias = watch.alias;

        auto ait = alerts_.find(watch.secid);
        if (alerts_visible && ait != alerts_.end()) {
            dq.alert = ait->second;
        }
        snap.visible_items.push_back(std::move(dq));
    }
    return snap;
}

std::vector<DisplayQuote> StockService::GetAllDisplayQuotes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DisplayQuote> list;
    list.reserve(config_.watchlist.size());
    for (const auto& watch : config_.watchlist) {
        DisplayQuote dq;
        auto qit = quotes_.find(watch.secid);
        if (qit != quotes_.end()) {
            dq.quote = qit->second;
        } else {
            dq.quote.secid = watch.secid;
            dq.quote.name = watch.alias.empty() ? watch.secid : watch.alias;
            dq.quote.valid = false;
        }
        dq.quote.alias = watch.alias;
        auto ait = alerts_.find(watch.secid);
        if (ait != alerts_.end()) {
            dq.alert = ait->second;
        }
        list.push_back(std::move(dq));
    }
    return list;
}

std::wstring StockService::BuildTooltipText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (config_.watchlist.empty()) {
        return L"全球实时行情（未配置自选股，双击或右键设置添加）";
    }

    const bool in_ashare_trading = IsNowAShareTradingTime();
    const bool alerts_visible = ShouldDisplayAlerts(config_.refresh_schedule, in_ashare_trading);

    std::ostringstream oss;
    oss << "全球实时行情";
    if (config_.pause_rotation) oss << " [已暂停滚动]";
    if (config_.refresh_schedule == RefreshSchedule::AShareMarketOnly && !in_ashare_trading) {
        oss << " [A股休市·暂停刷新与预警]";
    }
    if (!config_.alert_flash_enabled) oss << " [预警闪烁已关]";
    oss << "\n";

    for (size_t i = 0; i < config_.watchlist.size(); ++i) {
        const auto& watch = config_.watchlist[i];
        auto qit = quotes_.find(watch.secid);
        auto ait = alerts_.find(watch.secid);

        std::string label = !watch.alias.empty() ? watch.alias : watch.secid;
        if (qit != quotes_.end() && !qit->second.name.empty()) {
            label = qit->second.name;
        }

        if (alerts_visible && ait != alerts_.end() && ait->second.triggered) {
            oss << "[!] ";
        }
        oss << label << ": ";

        if (qit != quotes_.end() && qit->second.valid) {
            oss << FormatPriceText(qit->second)
                << "  " << FormatCompactPct(qit->second.change_pct);
        } else {
            oss << "--";
        }

        if (alerts_visible && ait != alerts_.end() && ait->second.triggered && !ait->second.reason.empty()) {
            oss << "  (" << ait->second.reason << ")";
        }
        if (i + 1 < config_.watchlist.size()) oss << "\n";
    }
    oss << "\n提示: 滚轮切股 | 左键暂停 | 双击设置";
    return Utf8ToWide(oss.str());
}

PluginConfig StockService::GetConfig() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

void StockService::UpdateConfig(const PluginConfig& new_config, bool save_to_disk) {
    PluginConfig clean = new_config;
    ConfigManager::ClampConfig(clean);
    std::wstring path_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool mode_changed = (config_.display_mode != clean.display_mode);
        config_ = clean;
        ++config_version_;
        if (mode_changed || rotation_index_ >= config_.watchlist.size()) {
            rotation_index_ = 0;
        }
        alert_engine_.Reset();
        alerts_ = alert_engine_.EvaluateAll(config_.watchlist, quotes_);
        path_copy = config_path_;
    }
    if (save_to_disk && !path_copy.empty()) {
        ConfigManager::Save(path_copy, clean);
    }
    RequestImmediateRefresh();
}

void StockService::StepRotation(int delta) {
    std::lock_guard<std::mutex> lock(mutex_);
    AdvanceRotationLocked(delta);
    last_rotate_tick_ms_ = GetTickCount64();
}

void StockService::TogglePauseRotation() {
    PluginConfig cfg = GetConfig();
    cfg.pause_rotation = !cfg.pause_rotation;
    UpdateConfig(cfg, true);
}

void StockService::ToggleAlertFlash() {
    PluginConfig cfg = GetConfig();
    cfg.alert_flash_enabled = !cfg.alert_flash_enabled;
    UpdateConfig(cfg, true);
}

void StockService::ToggleRefreshSchedule() {
    PluginConfig cfg = GetConfig();
    cfg.refresh_schedule = (cfg.refresh_schedule == RefreshSchedule::AllDay)
        ? RefreshSchedule::AShareMarketOnly
        : RefreshSchedule::AllDay;
    UpdateConfig(cfg, true);
}

void StockService::CycleDisplayMode() {
    PluginConfig cfg = GetConfig();
    int next = (static_cast<int>(cfg.display_mode) + 1) % 3;
    cfg.display_mode = static_cast<DisplayMode>(next);
    UpdateConfig(cfg, true);
}

void StockService::AcknowledgeAlerts() {
    std::lock_guard<std::mutex> lock(mutex_);
    alert_engine_.AcknowledgeAll();
    alerts_ = alert_engine_.EvaluateAll(config_.watchlist, quotes_);
}

void StockService::RequestImmediateRefresh() {
    {
        std::lock_guard<std::mutex> lock(cv_mutex_);
        refresh_requested_ = true;
    }
    cv_.notify_one();
}

void StockService::SetHostThemeColor(uint32_t colorref) {
    std::lock_guard<std::mutex> lock(mutex_);
    has_theme_color_ = true;
    theme_color_ = colorref;
}

void StockService::ApplyFetchedQuotesForTest(const std::unordered_map<std::string, StockQuote>& quotes) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& kv : quotes) {
        quotes_[kv.first] = kv.second;
    }
    first_fetch_done_ = true;
    alerts_ = alert_engine_.EvaluateAll(config_.watchlist, quotes_);
}

void StockService::WorkerLoop() {
    int consecutive_failures = 0;
    bool force_fetch_once = true; // 首次启动、修改配置或点击“立即刷新”时，即使休市也拉取一次收盘数据

    while (true) {
        std::vector<WatchItem> watchlist_copy;
        int refresh_sec = 5;
        RefreshSchedule schedule = RefreshSchedule::AllDay;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            watchlist_copy = config_.watchlist;
            refresh_sec = config_.refresh_interval_sec;
            schedule = config_.refresh_schedule;
        }

        const bool in_trading_window =
            (schedule == RefreshSchedule::AllDay) || IsNowAShareTradingTime();
        const bool should_fetch = !watchlist_copy.empty() && (in_trading_window || force_fetch_once);
        force_fetch_once = false;

        if (should_fetch) {
            auto fetched = QuoteProvider::FetchQuotes(watchlist_copy, 5000);
            if (!fetched.empty()) {
                consecutive_failures = 0;
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& kv : fetched) {
                    quotes_[kv.first] = kv.second;
                }
                first_fetch_done_ = true;
                alerts_ = alert_engine_.EvaluateAll(config_.watchlist, quotes_);
            } else {
                ++consecutive_failures;
                std::lock_guard<std::mutex> lock(mutex_);
                first_fetch_done_ = true;
            }
        }

        // 休市静默期按 30 秒轻量检查是否开盘；正常时段按用户设定刷新间隔（失败时指数退避）
        int wait_sec = refresh_sec;
        if (!in_trading_window) {
            wait_sec = 30;
        } else if (consecutive_failures > 0) {
            int backoff = std::min(30, refresh_sec * (1 << std::min(consecutive_failures, 3)));
            wait_sec = std::max(refresh_sec, backoff);
        }

        std::unique_lock<std::mutex> lk(cv_mutex_);
        refresh_requested_ = false;
        cv_.wait_for(lk, std::chrono::seconds(wait_sec), [&]() {
            return stop_requested_ || refresh_requested_;
        });
        if (stop_requested_) break;
        if (refresh_requested_) {
            force_fetch_once = true;
        }
    }
}

} // namespace tmstock

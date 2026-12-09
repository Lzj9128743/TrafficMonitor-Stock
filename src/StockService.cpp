#include "StockService.h"
#include "ConfigManager.h"
#include "QuoteProvider.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <sstream>
#include <windows.h>

namespace tmstock {

namespace {

std::string TodayBeijingKey() {
    int y, mo, d, wd, h, mi, s;
    GetCurrentBeijingTime(y, mo, d, wd, h, mi, s);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, mo, d);
    return buf;
}

} // namespace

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

std::vector<DisplayQuote> StockService::BuildScrollEntriesLocked(bool alerts_visible) const {
    std::vector<DisplayQuote> entries;
    entries.reserve(config_.watchlist.size() * 2);

    for (const auto& watch : config_.watchlist) {
        StockQuote q;
        auto qit = quotes_.find(watch.secid);
        if (qit != quotes_.end()) {
            q = qit->second;
        } else {
            q.secid = watch.secid;
            q.name = watch.alias.empty() ? watch.secid : watch.alias;
            q.valid = false;
        }
        q.alias = watch.alias;

        AlertState st;
        auto ait = alerts_.find(watch.secid);
        if (alerts_visible && ait != alerts_.end()) {
            st = ait->second;
        }

        // 内置「沪深两市成交额」本身就是量能行
        if (watch.secid == kSecidCnTotalTurnover) {
            DisplayQuote dq;
            dq.quote = std::move(q);
            dq.alert = std::move(st);
            dq.is_volume_row = true;
            entries.push_back(std::move(dq));
            continue;
        }

        // 普通标的：先放价格行
        DisplayQuote price_row;
        price_row.quote = q;
        price_row.alert = st;
        price_row.is_volume_row = false;
        entries.push_back(std::move(price_row));

        // 若单股开启“附带量能行”，紧跟一条同款三列的量能行参与逐条滚动
        if (watch.show_volume_row) {
            DisplayQuote vol_row;
            vol_row.quote = std::move(q);
            vol_row.is_volume_row = true;
            entries.push_back(std::move(vol_row));
        }
    }
    return entries;
}

void StockService::AdvanceRotationLocked(int delta) {
    const size_t n = BuildScrollEntriesLocked(false).size();
    const size_t visible_slots = static_cast<size_t>(GetPageStepLocked());
    if (n <= visible_slots) {
        rotation_index_ = 0;
        return;
    }
    if (delta > 0) {
        rotation_index_ = (rotation_index_ + 1) % n;
    } else if (delta < 0) {
        rotation_index_ = (rotation_index_ + n - 1) % n;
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

void StockService::RecomputeVolumeDeltasLocked() {
    int y, mo, d, wd, h, mi, s;
    GetCurrentBeijingTime(y, mo, d, wd, h, mi, s);

    for (auto& kv : quotes_) {
        StockQuote& q = kv.second;
        if (!q.valid) continue;
        auto bit = baselines_.find(q.secid);
        if (bit == baselines_.end() || !bit->second.Valid()) continue;

        double yest_vol = 0.0, yest_amt = 0.0;
        if (!InterpolateBaselineAtBeijingTime(bit->second, h, mi, s, yest_vol, yest_amt)) continue;

        if (q.has_volume && yest_vol > 0.0) {
            q.vol_delta_pct = ((q.volume - yest_vol) / yest_vol) * 100.0;
            q.has_vol_delta = true;
        }
        if (q.has_amount && yest_amt > 0.0) {
            q.amt_delta_pct = ((q.amount - yest_amt) / yest_amt) * 100.0;
            q.has_amt_delta = true;
        }

        // 对内置「两市额」，同步将 change_pct 映射为当前量能口径的较昨日同时刻增减%，支持直接设放缩量预警
        if (q.secid == kSecidCnTotalTurnover) {
            if (config_.volume_metric == VolumeMetric::Volume && q.has_vol_delta) {
                q.change_pct = q.vol_delta_pct;
            } else if (q.has_amt_delta) {
                q.change_pct = q.amt_delta_pct;
            }
        }
    }
}

void StockService::OnTick(uint64_t now_tick_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (config_.pause_rotation) return;
    const size_t total = BuildScrollEntriesLocked(false).size();
    const int step = GetPageStepLocked();
    if (total <= static_cast<size_t>(step)) return;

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
    const bool alerts_visible = ShouldDisplayAlerts(config_.refresh_schedule, IsNowAShareTradingTime());

    RenderSnapshot snap;
    snap.display_mode = config_.display_mode;
    snap.color_scheme = config_.color_scheme;
    snap.volume_metric = config_.volume_metric;
    snap.alert_flash_enabled = config_.alert_flash_enabled && alerts_visible;
    snap.pause_rotation = config_.pause_rotation;
    snap.compact_percent = config_.compact_percent;
    snap.show_scroll_bar = config_.show_scroll_bar;
    snap.scroll_bar_color = config_.scroll_bar_color;
    snap.has_theme_color = has_theme_color_;
    snap.theme_color = theme_color_;
    snap.config_version = config_version_;
    snap.loading = !first_fetch_done_ && quotes_.empty();
    snap.any_active_alert = alerts_visible && HasActiveAlertLocked();

    auto entries = BuildScrollEntriesLocked(alerts_visible);
    snap.total_count = entries.size();
    if (entries.empty()) return snap;

    const size_t n = entries.size();
    const size_t start = (rotation_index_ < n) ? rotation_index_ : 0;
    snap.page_index = start;

    const size_t slots = (config_.display_mode == DisplayMode::DoubleLineDual) ? 2 : 1;
    const size_t count = std::min(slots, n);
    for (size_t i = 0; i < count; ++i) {
        snap.visible_items.push_back(entries[(start + i) % n]);
    }
    snap.all_entries = std::move(entries);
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
        dq.is_volume_row = (watch.secid == kSecidCnTotalTurnover);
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
    const bool use_vol = (config_.volume_metric == VolumeMetric::Volume);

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
            const auto& q = qit->second;
            if (watch.secid == kSecidCnTotalTurnover) {
                std::string val = use_vol
                    ? (q.has_volume ? FormatCompactVolume(q.volume) : "--")
                    : (q.has_amount ? FormatCompactTurnover(q.amount) : "--");
                oss << val;
                if (use_vol && q.has_vol_delta) oss << "  (较昨同时 " << FormatCompactPct(q.vol_delta_pct) << ")";
                else if (!use_vol && q.has_amt_delta) oss << "  (较昨同时 " << FormatCompactPct(q.amt_delta_pct) << ")";
            } else {
                oss << FormatPriceText(q) << "  " << FormatCompactPct(q.change_pct);
                if (use_vol && q.has_volume) {
                    oss << "  | 量 " << FormatCompactVolume(q.volume);
                    if (q.has_vol_delta) oss << " (" << FormatCompactPct(q.vol_delta_pct) << ")";
                } else if (!use_vol && q.has_amount) {
                    oss << "  | 额 " << FormatCompactTurnover(q.amount);
                    if (q.has_amt_delta) oss << " (" << FormatCompactPct(q.amt_delta_pct) << ")";
                }
            }
        } else {
            oss << "--";
        }

        if (alerts_visible && ait != alerts_.end() && ait->second.triggered && !ait->second.reason.empty()) {
            oss << "  [" << ait->second.reason << "]";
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
        const size_t entry_count = BuildScrollEntriesLocked(false).size();
        if (mode_changed || rotation_index_ >= entry_count) {
            rotation_index_ = 0;
        }
        RecomputeVolumeDeltasLocked();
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
    RecomputeVolumeDeltasLocked();
    alerts_ = alert_engine_.EvaluateAll(config_.watchlist, quotes_);
}

void StockService::RefreshMissingBaselines(const std::vector<WatchItem>& watchlist) {
    const std::string today_key = TodayBeijingKey();
    std::vector<std::string> pending;
    bool need_cn_merge = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (baseline_day_key_ != today_key) {
            baselines_.clear();
            baseline_fail_counts_.clear();
            baseline_day_key_ = today_key;
        }

        auto enqueue_if_needed = [&](const std::string& id) {
            if (id.empty()) return;
            if (baselines_.count(id)) return;
            // 连续失败达 3 次（如本身无成交量的海外指数）当日不再重试，偶发网络抖动可自动恢复
            auto fit = baseline_fail_counts_.find(id);
            if (fit != baseline_fail_counts_.end() && fit->second >= 3) return;
            if (std::find(pending.begin(), pending.end(), id) == pending.end()) {
                pending.push_back(id);
            }
        };

        // 第一优先级：内置「沪深北总成交额」和用户显式开启了量能行的标的
        for (const auto& w : watchlist) {
            if (w.secid == kSecidCnTotalTurnover) {
                need_cn_merge = !baselines_.count(kSecidCnTotalTurnover);
                enqueue_if_needed("1.000001");
                enqueue_if_needed("0.399001");
                enqueue_if_needed("0.899050");
            } else if (w.show_volume_row) {
                enqueue_if_needed(w.secid);
            }
        }
        // 第二优先级：其余标的（用于 Tooltip 展示较昨日同时刻增减%）
        for (const auto& w : watchlist) {
            if (w.secid != kSecidCnTotalTurnover && !w.show_volume_row) {
                enqueue_if_needed(w.secid);
            }
        }
    }

    size_t limit = std::min<size_t>(pending.size(), 4);
    bool updated_any = false;
    for (size_t i = 0; i < limit; ++i) {
        const std::string& sid = pending[i];
        IntradayVolumeBaseline bl;
        bool ok = QuoteProvider::FetchYesterdayBaseline(sid, bl, 5000);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (ok) {
                baselines_[sid] = std::move(bl);
                baseline_fail_counts_.erase(sid);
                updated_any = true;
            } else {
                baseline_fail_counts_[sid] += 1;
            }
        }
        if (i + 1 < limit) {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
        }
    }

    if (need_cn_merge) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it_sh = baselines_.find("1.000001");
        auto it_sz = baselines_.find("0.399001");
        auto it_bj = baselines_.find("0.899050");
        if (it_sh != baselines_.end() && it_sz != baselines_.end() && it_sh->second.Valid() && it_sz->second.Valid()) {
            auto merged = QuoteProvider::MergeBaselines(it_sh->second, it_sz->second);
            if (it_bj != baselines_.end() && it_bj->second.Valid()) {
                merged = QuoteProvider::MergeBaselines(merged, it_bj->second);
            }
            baselines_[kSecidCnTotalTurnover] = std::move(merged);
            updated_any = true;
        }
    }

    if (updated_any) {
        std::lock_guard<std::mutex> lock(mutex_);
        RecomputeVolumeDeltasLocked();
        alerts_ = alert_engine_.EvaluateAll(config_.watchlist, quotes_);
    }
}

void StockService::WorkerLoop() {
    int consecutive_failures = 0;
    bool force_fetch_once = true;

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
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    for (const auto& kv : fetched) {
                        quotes_[kv.first] = kv.second;
                    }
                    first_fetch_done_ = true;
                    RecomputeVolumeDeltasLocked();
                    alerts_ = alert_engine_.EvaluateAll(config_.watchlist, quotes_);
                }
                // 异步补全当日缺失的昨日分时基线（每天仅需 1 次）
                RefreshMissingBaselines(watchlist_copy);
            } else {
                ++consecutive_failures;
                std::lock_guard<std::mutex> lock(mutex_);
                first_fetch_done_ = true;
            }
        }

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

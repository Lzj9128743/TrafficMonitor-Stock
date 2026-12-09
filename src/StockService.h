#pragma once

#include "AlertEngine.h"
#include "StockModels.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tmstock {

struct RenderSnapshot {
    std::vector<DisplayQuote> visible_items; // 当前帧展示的 1 条或 2 条（含价格行或量能行）
    std::vector<DisplayQuote> all_entries;   // 全部展开后的滚动条目（用于稳定动态测宽，防截断且零抖动）
    size_t page_index = 0;                   // 当前起始索引
    size_t total_count = 0;                  // 滚动条目总数
    DisplayMode display_mode = DisplayMode::DoubleLineDual;
    ColorScheme color_scheme = ColorScheme::ChinaRedUp;
    VolumeMetric volume_metric = VolumeMetric::Amount;
    bool alert_flash_enabled = true;
    bool pause_rotation = false;
    bool compact_percent = false;
    bool show_scroll_bar = true;
    std::string scroll_bar_color;            // "" 跟随系统主题色，否则 "#RRGGBB"
    bool has_theme_color = false;
    uint32_t theme_color = 0;                // 宿主传递的系统主题色 (COLORREF)
    uint64_t config_version = 0;             // 配置变更版本号（用于锁定任务栏宽度，杜绝实时跳价抖动）
    bool any_active_alert = false;           // 全局是否存在任意未静默预警
    bool loading = true;                     // 是否尚未完成首次有效加载
};

class StockService {
public:
    StockService();
    ~StockService();

    StockService(const StockService&) = delete;
    StockService& operator=(const StockService&) = delete;

    void Start(const std::wstring& config_path);
    void Stop();

    // 由 ITMPlugin::DataRequired() 定期驱动（轻量非阻塞，仅更新轮播计时）
    void OnTick(uint64_t now_tick_ms);

    // 获取当前用于绘制的线程安全快照
    RenderSnapshot GetRenderSnapshot() const;

    // 获取全量自选股的实时行情与预警状态（供 WebView2 设置页面实时展示）
    std::vector<DisplayQuote> GetAllDisplayQuotes() const;

    // 获取完整 Tooltip 文本（鼠标悬停查看全部自选股与全球指数）
    std::wstring BuildTooltipText() const;

    // 供设置对话框和右键菜单调用
    PluginConfig GetConfig() const;
    void UpdateConfig(const PluginConfig& new_config, bool save_to_disk = true);

    void StepRotation(int delta); // +1 下一页 / -1 上一页
    void TogglePauseRotation();
    void ToggleAlertFlash();
    void ToggleRefreshSchedule();
    void CycleDisplayMode();
    void AcknowledgeAlerts();
    void RequestImmediateRefresh();

    // 设置宿主系统主题色（供滚动条“跟随系统主题色”使用）
    void SetHostThemeColor(uint32_t colorref);

    // 单元测试注入行情接口
    void ApplyFetchedQuotesForTest(const std::unordered_map<std::string, StockQuote>& quotes);

private:
    void WorkerLoop();
    void RefreshMissingBaselines(const std::vector<WatchItem>& watchlist);
    void RecomputeVolumeDeltasLocked();
    std::vector<DisplayQuote> BuildScrollEntriesLocked(bool alerts_visible) const;
    int GetPageStepLocked() const;
    void AdvanceRotationLocked(int delta);
    bool HasActiveAlertLocked() const;

    std::wstring config_path_;
    mutable std::mutex mutex_;
    PluginConfig config_;
    std::unordered_map<std::string, StockQuote> quotes_;
    std::unordered_map<std::string, AlertState> alerts_;
    std::unordered_map<std::string, IntradayVolumeBaseline> baselines_;
    std::unordered_map<std::string, int> baseline_fail_counts_;
    std::string baseline_day_key_;
    AlertEngine alert_engine_;

    size_t rotation_index_ = 0;
    uint64_t last_rotate_tick_ms_ = 0;
    uint64_t config_version_ = 1;
    bool has_theme_color_ = false;
    uint32_t theme_color_ = 0;
    bool first_fetch_done_ = false;

    std::mutex cv_mutex_;
    std::condition_variable cv_;
    bool stop_requested_ = false;
    bool refresh_requested_ = false;
    std::thread worker_;
};

} // namespace tmstock

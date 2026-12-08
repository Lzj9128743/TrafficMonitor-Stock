#include "StockPluginItem.h"
#include "StockRenderer.h"

namespace tmstock {

StockPluginItem::StockPluginItem(StockService& service, std::function<void(void*)> open_options_cb)
    : service_(service), open_options_cb_(std::move(open_options_cb)) {}

const wchar_t* StockPluginItem::GetItemName() const {
    return L"全球股票行情";
}

const wchar_t* StockPluginItem::GetItemId() const {
    return L"TMStockGlobalTickerV1";
}

const wchar_t* StockPluginItem::GetItemLableText() const {
    return L"行情";
}

const wchar_t* StockPluginItem::GetItemValueText() const {
    return L"";
}

const wchar_t* StockPluginItem::GetItemValueSampleText() const {
    return L"日经 59320 -0.51%";
}

bool StockPluginItem::IsCustomDraw() const {
    return true;
}

int StockPluginItem::GetItemWidth() const {
    return StockRenderer::GetBaseWidth(service_.GetConfig().display_mode);
}

int StockPluginItem::GetItemWidthEx(void* hDC) const {
    auto snap = service_.GetRenderSnapshot();
    int measured = StockRenderer::MeasureWidth(hDC, snap);
    // 单调水位锁存：配置未变更时宽度只允许在极端超宽时扩容一次，绝不因跳价来回收缩抖动
    if (cached_width_ver_ != snap.config_version) {
        cached_width_ver_ = snap.config_version;
        cached_width_px_ = measured;
    } else if (measured > cached_width_px_) {
        cached_width_px_ = measured;
    }
    return cached_width_px_;
}

void StockPluginItem::DrawItem(void* hDC, int x, int y, int w, int h, bool dark_mode) {
    auto snap = service_.GetRenderSnapshot();
    StockRenderer::DrawGdi(hDC, x, y, w, h, dark_mode, snap, flash_highlight_.load());
}

bool StockPluginItem::DrawItemEx(IPluginDrawer* pDrawer, int x, int y, int w, int h, bool dark_mode) {
    auto snap = service_.GetRenderSnapshot();
    StockRenderer::DrawEx(pDrawer, x, y, w, h, dark_mode, snap, flash_highlight_.load());
    return true;
}

int StockPluginItem::IsDoubleLineExclusive() const {
    auto mode = service_.GetConfig().display_mode;
    return (mode == DisplayMode::SingleLine) ? 0 : 1;
}

int StockPluginItem::OnMouseEvent(MouseEventType type, int /*x*/, int /*y*/, void* hWnd, int /*flag*/) {
    switch (type) {
    case MT_WHEEL_UP:
        service_.StepRotation(-1);
        return 1;
    case MT_WHEEL_DOWN:
        service_.StepRotation(+1);
        return 1;
    case MT_LCLICKED:
        service_.TogglePauseRotation();
        return 1;
    case MT_DBCLICKED:
        if (open_options_cb_) open_options_cb_(hWnd);
        return 1;
    default:
        return 0;
    }
}

void StockPluginItem::AdvanceFlashPhase() {
    flash_highlight_.store(!flash_highlight_.load());
}

} // namespace tmstock

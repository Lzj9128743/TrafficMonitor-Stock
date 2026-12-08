#pragma once

#include "PluginInterface.h"
#include "StockService.h"

#include <atomic>
#include <functional>

namespace tmstock {

class StockPluginItem : public IPluginItem {
public:
    StockPluginItem(StockService& service, std::function<void(void*)> open_options_cb);

    const wchar_t* GetItemName() const override;
    const wchar_t* GetItemId() const override;
    const wchar_t* GetItemLableText() const override;
    const wchar_t* GetItemValueText() const override;
    const wchar_t* GetItemValueSampleText() const override;

    bool IsCustomDraw() const override;
    int GetItemWidth() const override;
    int GetItemWidthEx(void* hDC) const override;
    void DrawItem(void* hDC, int x, int y, int w, int h, bool dark_mode) override;
    bool DrawItemEx(IPluginDrawer* pDrawer, int x, int y, int w, int h, bool dark_mode) override;
    int IsDoubleLineExclusive() const override;
    int OnMouseEvent(MouseEventType type, int x, int y, void* hWnd, int flag) override;

    // 随 DataRequired 翻转闪烁帧，确保与主程序刷新节拍完美同步
    void AdvanceFlashPhase();

private:
    StockService& service_;
    std::function<void(void*)> open_options_cb_;
    std::atomic<bool> flash_highlight_{false};
    mutable uint64_t cached_width_ver_ = 0;
    mutable int cached_width_px_ = 0;
};

} // namespace tmstock

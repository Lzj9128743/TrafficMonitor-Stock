#pragma once

#include "StockModels.h"
#include <vector>
#include <windows.h>

namespace tmstock {

class OptionsDialog {
public:
    // 优先弹出 WebView2 现代设置窗口；若系统缺少 WebView2 Runtime 则无缝自动回退到原生 Win32 设置弹窗
    static bool Show(
        HINSTANCE hInst,
        HWND hParent,
        const PluginConfig& current,
        const std::vector<DisplayQuote>& live_quotes,
        PluginConfig& out_config);
};

} // namespace tmstock

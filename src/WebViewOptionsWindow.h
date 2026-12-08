#pragma once

#include "StockModels.h"
#include <vector>
#include <windows.h>

namespace tmstock {

class WebViewOptionsWindow {
public:
    // 打开现代 WebView2 设置窗口；
    // 若系统未安装 WebView2 Runtime 或初始化失败，会将 out_fallback_needed 置为 true，便于调用方回退 Win32 对话框
    static bool Show(
        HINSTANCE hInst,
        HWND hParent,
        const PluginConfig& current,
        const std::vector<DisplayQuote>& live_quotes,
        PluginConfig& out_config,
        bool& out_fallback_needed);

    // 检测当前系统是否具备 WebView2 Runtime
    static bool IsRuntimeAvailable();
};

} // namespace tmstock

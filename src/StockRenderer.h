#pragma once

#include "PluginInterface.h"
#include "StockService.h"

namespace tmstock {

class StockRenderer {
public:
    // 根据显示模式与内容计算紧凑所需宽度（96 DPI 基准）
    static int GetBaseWidth(DisplayMode mode);

    // 动态精确测量宽度（像素，已含当前 DC 字体与 DPI）
    static int MeasureWidth(void* hDC, const RenderSnapshot& snap);

    // API v8 推荐自绘（支持任务栏半透明 Alpha 合成）
    static void DrawEx(
        IPluginDrawer* drawer,
        int x, int y, int w, int h,
        bool dark_mode,
        const RenderSnapshot& snap,
        bool flash_highlight);

    // 旧版 GDI 兜底自绘（兼容 API v1~v7 宿主）
    static void DrawGdi(
        void* hDC,
        int x, int y, int w, int h,
        bool dark_mode,
        const RenderSnapshot& snap,
        bool flash_highlight);
};

} // namespace tmstock

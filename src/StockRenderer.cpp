#include "StockRenderer.h"

#include <algorithm>
#include <cmath>
#include <windows.h>

namespace tmstock {

namespace {

constexpr int kScrollBarWidth = 3;
constexpr int kScrollBarRightMargin = 2;
constexpr int kScrollBarReserved = 7; // 2px 左间距 + 3px 条宽 + 2px 右边距

enum class TextAlign { Left, Right, Center };

// 统一绘图适配层：一套布局与闪烁代码同时兼容 API v8 (IPluginDrawer) 与旧版 GDI (HDC)
class CanvasAdapter {
public:
    virtual ~CanvasAdapter() = default;
    virtual int MeasureText(const std::wstring& s) const = 0;
    virtual int LineHeight() const = 0;
    virtual void FillRect(int x, int y, int w, int h, COLORREF color, unsigned char alpha) = 0;
    virtual void DrawText(int x, int y, int w, int h, const std::wstring& s, COLORREF color, TextAlign align, unsigned char alpha = 255) = 0;
};

class PluginDrawerCanvas final : public CanvasAdapter {
public:
    explicit PluginDrawerCanvas(IPluginDrawer* d) : d_(d) {}
    int MeasureText(const std::wstring& s) const override {
        if (s.empty()) return 0;
        int tw = 0, th = 0;
        d_->GetTextExtent(s.c_str(), tw, th);
        return tw;
    }
    int LineHeight() const override {
        int tw = 0, th = 0;
        d_->GetTextExtent(L"测", tw, th);
        return th;
    }
    void FillRect(int x, int y, int w, int h, COLORREF color, unsigned char alpha) override {
        d_->FillRect(x, y, w, h, color, alpha);
    }
    void DrawText(int x, int y, int w, int h, const std::wstring& s, COLORREF color, TextAlign align, unsigned char alpha) override {
        auto a = IPluginDrawer::LEFT;
        if (align == TextAlign::Right) a = IPluginDrawer::RIGHT;
        else if (align == TextAlign::Center) a = IPluginDrawer::CENTER;
        d_->DrawWindowText(x, y, w, h, s.c_str(), color, a, false, alpha);
    }
private:
    IPluginDrawer* d_;
};

class GdiCanvas final : public CanvasAdapter {
public:
    explicit GdiCanvas(HDC hdc) : hdc_(hdc) {}
    int MeasureText(const std::wstring& s) const override {
        if (s.empty()) return 0;
        SIZE sz{};
        return GetTextExtentPoint32W(hdc_, s.c_str(), static_cast<int>(s.size()), &sz) ? static_cast<int>(sz.cx) : 0;
    }
    int LineHeight() const override {
        TEXTMETRICW tm{};
        return GetTextMetricsW(hdc_, &tm) ? static_cast<int>(tm.tmHeight) : 0;
    }
    void FillRect(int x, int y, int w, int h, COLORREF color, unsigned char /*alpha*/) override {
        RECT rc{x, y, x + w, y + h};
        HBRUSH br = CreateSolidBrush(color);
        ::FillRect(hdc_, &rc, br);
        DeleteObject(br);
    }
    void DrawText(int x, int y, int w, int h, const std::wstring& s, COLORREF color, TextAlign align, unsigned char /*alpha*/) override {
        RECT rc{x, y, x + w, y + h};
        UINT fmt = DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
        if (align == TextAlign::Right) fmt |= DT_RIGHT;
        else if (align == TextAlign::Center) fmt |= DT_CENTER;
        else fmt |= DT_LEFT | DT_END_ELLIPSIS;
        SetBkMode(hdc_, TRANSPARENT);
        SetTextColor(hdc_, color);
        ::DrawTextW(hdc_, s.c_str(), -1, &rc, fmt);
    }
private:
    HDC hdc_;
};

struct Palette {
    COLORREF name_color;
    COLORREF price_color;
    COLORREF flat_color;
    COLORREF muted_color;
    COLORREF up_color;
    COLORREF down_color;
    COLORREF alert_up_bg;
    COLORREF alert_down_bg;
    COLORREF alert_fg;
    COLORREF track_color;
    COLORREF thumb_color;
};

Palette MakePalette(bool dark_mode, const RenderSnapshot& snap) {
    Palette p{};
    COLORREF red = dark_mode ? RGB(255, 96, 96) : RGB(214, 38, 38);
    COLORREF green = dark_mode ? RGB(72, 224, 132) : RGB(18, 148, 68);
    COLORREF red_bg = RGB(205, 42, 42);
    COLORREF green_bg = RGB(22, 138, 72);

    p.name_color = dark_mode ? RGB(214, 218, 226) : RGB(56, 62, 72);
    p.price_color = dark_mode ? RGB(246, 248, 252) : RGB(20, 22, 26);
    p.flat_color = dark_mode ? RGB(196, 200, 208) : RGB(90, 96, 106);
    p.muted_color = dark_mode ? RGB(145, 150, 160) : RGB(122, 128, 138);
    p.alert_fg = RGB(255, 255, 255);
    p.track_color = dark_mode ? RGB(118, 126, 142) : RGB(182, 190, 204);

    // 滚动条滑块颜色优先级：用户自定义 HEX -> 宿主系统主题色 -> 默认柔和灰白
    uint32_t custom_col = 0;
    if (!snap.scroll_bar_color.empty() && ParseHexColor(snap.scroll_bar_color, custom_col)) {
        p.thumb_color = static_cast<COLORREF>(custom_col);
    } else if (snap.has_theme_color) {
        p.thumb_color = static_cast<COLORREF>(snap.theme_color);
    } else {
        p.thumb_color = dark_mode ? RGB(205, 212, 224) : RGB(92, 102, 118);
    }

    const bool red_up = (snap.color_scheme == ColorScheme::ChinaRedUp);
    p.up_color = red_up ? red : green;
    p.down_color = red_up ? green : red;
    p.alert_up_bg = red_up ? red_bg : green_bg;
    p.alert_down_bg = red_up ? green_bg : red_bg;
    return p;
}

COLORREF PickQuoteColor(const StockQuote& q, const Palette& pal) {
    if (!q.valid) return pal.muted_color;
    if (q.change_pct > 0.0001) return pal.up_color;
    if (q.change_pct < -0.0001) return pal.down_color;
    return pal.flat_color;
}

std::wstring GetShortLabel(const StockQuote& q, size_t max_chars = 5) {
    std::string raw = !q.alias.empty() ? q.alias : (!q.name.empty() ? q.name : q.secid);
    return Utf8ToWide(MakeCompactName(raw, max_chars));
}

std::wstring GetPricePart(const StockQuote& q) {
    return q.valid ? Utf8ToWide(FormatPriceText(q)) : L"--";
}

std::wstring GetPctPart(const StockQuote& q, bool omit_percent) {
    return q.valid ? Utf8ToWide(FormatCompactPct(q.change_pct, omit_percent)) : L"";
}

// 按价格量级构造稳定等宽模板用于测宽，杜绝比例字体 1/8 差异及末尾 0 省略引起的任务栏宽度抖动
std::wstring BuildStablePriceTemplate(const StockQuote& q) {
    if (!q.valid) return L"8888.88";
    double ap = std::fabs(q.price);
    std::wstring tmpl = (ap >= 100000.0) ? L"888888.88"
                      : (ap >= 10000.0)  ? L"88888.88"
                      : (ap >= 1000.0)   ? L"8888.88"
                      : (ap >= 100.0)    ? L"888.88"
                      : (ap >= 10.0)     ? L"88.88"
                                         : L"8.888";

    std::wstring raw = GetPricePart(q);
    if (raw.size() > tmpl.size()) {
        std::wstring wider;
        wider.reserve(raw.size());
        for (wchar_t ch : raw) wider.push_back((ch >= L'0' && ch <= L'9') ? L'8' : ch);
        return wider;
    }
    return tmpl;
}

bool ShouldFlashItem(const DisplayQuote& dq, const RenderSnapshot& snap, bool flash_highlight) {
    return snap.alert_flash_enabled && flash_highlight && dq.alert.triggered && !dq.alert.acknowledged;
}

bool ShouldShowScrollBar(const RenderSnapshot& snap) {
    if (!snap.show_scroll_bar) return false;
    const size_t page_size = (snap.display_mode == DisplayMode::DoubleLineDual) ? 2 : 1;
    return snap.total_count > page_size;
}

struct ColumnMetrics {
    int name_w = 0;
    int price_w = 0;
    int pct_w = 0;
};

template <typename MeasureFn>
ColumnMetrics ComputeColumns(const RenderSnapshot& snap, MeasureFn measure) {
    ColumnMetrics m{};
    auto inspect_quote = [&](const StockQuote& q) {
        m.name_w = std::max(m.name_w, measure(GetShortLabel(q, 5)));
        m.price_w = std::max(m.price_w, measure(BuildStablePriceTemplate(q)));
        if (q.valid && std::fabs(q.change_pct) >= 10.0) {
            m.pct_w = std::max(m.pct_w, measure(snap.compact_percent ? L"-88.88" : L"-88.88%"));
        }
    };

    if (!snap.all_quotes.empty()) {
        for (const auto& q : snap.all_quotes) inspect_quote(q);
    } else {
        for (const auto& dq : snap.visible_items) inspect_quote(dq.quote);
    }

    if (m.price_w == 0) m.price_w = measure(L"8888.88");
    m.pct_w = std::max(m.pct_w, measure(snap.compact_percent ? L"-8.88" : L"-8.88%"));
    return m;
}

void DrawCompactLine(
    CanvasAdapter& cv,
    int x, int y, int w, int h,
    const DisplayQuote& dq,
    const Palette& pal,
    const RenderSnapshot& snap,
    const ColumnMetrics& cols,
    bool flash_highlight) {
    const bool flashing = ShouldFlashItem(dq, snap, flash_highlight);
    if (flashing) {
        COLORREF bg = (dq.alert.direction == AlertDirection::Down) ? pal.alert_down_bg : pal.alert_up_bg;
        cv.FillRect(x, y, w, h, bg, 225);
    }

    std::wstring label = GetShortLabel(dq.quote, 5);
    std::wstring price = GetPricePart(dq.quote);
    std::wstring pct = GetPctPart(dq.quote, snap.compact_percent);

    const int pad = 2;
    const int gap_mid = 4;
    const int gap_left = 3;
    int inner_x = x + pad;
    int inner_w = std::max(1, w - pad * 2);

    int pct_w = pct.empty() ? 0 : std::min(inner_w, cols.pct_w + 1);
    int rem_after_pct = std::max(0, inner_w - pct_w - (pct_w > 0 ? gap_mid : 0));
    int price_w = std::min(rem_after_pct, cols.price_w + 1);
    int name_w = std::max(0, rem_after_pct - price_w - gap_left);

    COLORREF name_col = flashing ? pal.alert_fg : pal.name_color;
    COLORREF price_col = flashing ? pal.alert_fg : (dq.quote.valid ? pal.price_color : pal.muted_color);
    COLORREF pct_col = flashing ? pal.alert_fg : PickQuoteColor(dq.quote, pal);

    if (name_w >= 12) cv.DrawText(inner_x, y, name_w, h, label, name_col, TextAlign::Left);
    int price_x = inner_x + inner_w - pct_w - (pct_w > 0 ? gap_mid : 0) - price_w;
    if (price_w > 0) cv.DrawText(price_x, y, price_w, h, price, price_col, TextAlign::Right);
    if (pct_w > 0) cv.DrawText(inner_x + inner_w - pct_w, y, pct_w, h, pct, pct_col, TextAlign::Right);
}

void DrawScrollBar(CanvasAdapter& cv, int x, int y, int w, int h, const RenderSnapshot& snap, const Palette& pal) {
    if (!ShouldShowScrollBar(snap) || h < 10) return;
    const size_t step = (snap.display_mode == DisplayMode::DoubleLineDual) ? 2 : 1;
    const size_t pages = std::max<size_t>(1, (snap.total_count + step - 1) / step);
    const size_t cur_page = std::min(pages - 1, snap.page_index / step);

    int bar_x = x + w - kScrollBarWidth - kScrollBarRightMargin;
    int bar_y = y + 3;
    int bar_h = std::max(6, h - 6);
    int thumb_h = std::min(bar_h, std::max(6, static_cast<int>(bar_h / pages)));
    int travel = std::max(0, bar_h - thumb_h);
    int thumb_y = bar_y + (pages > 1 ? static_cast<int>((travel * cur_page) / (pages - 1)) : 0);

    cv.FillRect(bar_x, bar_y, kScrollBarWidth, bar_h, pal.track_color, 160);
    cv.FillRect(bar_x, thumb_y, kScrollBarWidth, thumb_h, pal.thumb_color, 255);
}

void DrawUnified(
    CanvasAdapter& cv,
    int x, int y, int w, int h,
    bool dark_mode,
    const RenderSnapshot& snap,
    bool flash_highlight) {
    Palette pal = MakePalette(dark_mode, snap);

    if (snap.visible_items.empty()) {
        cv.DrawText(x + 2, y, w - 4, h, snap.loading ? L"行情加载中..." : L"双击添加自选股", pal.muted_color, TextAlign::Center);
        return;
    }

    const int line_h = cv.LineHeight();
    const bool can_double_line = (line_h > 0) ? (h >= line_h * 2 - 2) : (h >= 24);
    const bool has_bar = ShouldShowScrollBar(snap);
    const int content_w = std::max(1, w - (has_bar ? kScrollBarReserved : 0));
    ColumnMetrics cols = ComputeColumns(snap, [&](const std::wstring& s) { return cv.MeasureText(s); });

    bool visible_alert_flashing = false;
    for (const auto& dq : snap.visible_items) {
        if (ShouldFlashItem(dq, snap, flash_highlight)) {
            visible_alert_flashing = true;
            break;
        }
    }

    if (snap.display_mode == DisplayMode::DoubleLineDual && can_double_line) {
        int half = h / 2;
        DrawCompactLine(cv, x, y, content_w, half, snap.visible_items[0], pal, snap, cols, flash_highlight);
        if (snap.visible_items.size() >= 2) {
            DrawCompactLine(cv, x, y + half, content_w, h - half, snap.visible_items[1], pal, snap, cols, flash_highlight);
        }
    } else if (snap.display_mode == DisplayMode::DoubleLineSingle && can_double_line) {
        const auto& dq = snap.visible_items[0];
        const bool flashing = ShouldFlashItem(dq, snap, flash_highlight);
        if (flashing) {
            COLORREF bg = (dq.alert.direction == AlertDirection::Down) ? pal.alert_down_bg : pal.alert_up_bg;
            cv.FillRect(x, y, content_w, h, bg, 225);
        }
        int half = h / 2;
        int pad = 2;
        std::wstring name = GetShortLabel(dq.quote, 5);
        std::wstring price = GetPricePart(dq.quote);
        std::wstring pct = GetPctPart(dq.quote, snap.compact_percent);

        COLORREF name_col = flashing ? pal.alert_fg : pal.name_color;
        COLORREF price_col = flashing ? pal.alert_fg : (dq.quote.valid ? pal.price_color : pal.muted_color);
        COLORREF pct_col = flashing ? pal.alert_fg : PickQuoteColor(dq.quote, pal);
        COLORREF idx_col = flashing ? pal.alert_fg : pal.muted_color;

        if (snap.total_count > 1) {
            std::wstring idx_str = std::to_wstring(snap.page_index + 1) + L"/" + std::to_wstring(snap.total_count);
            int right_w = std::min(content_w / 2, cv.MeasureText(idx_str) + 2);
            int left_w = std::max(0, content_w - pad * 2 - right_w - 2);
            cv.DrawText(x + pad, y, left_w, half, name, name_col, TextAlign::Left);
            cv.DrawText(x + content_w - pad - right_w, y, right_w, half, idx_str, idx_col, TextAlign::Right, 230);
        } else {
            cv.DrawText(x + pad, y, content_w - pad * 2, half, name, name_col, TextAlign::Left);
        }

        int inner_w = std::max(1, content_w - pad * 2);
        int pct_w = pct.empty() ? 0 : std::min(inner_w, cv.MeasureText(pct) + 1);
        int price_w = std::max(0, inner_w - pct_w - (pct_w > 0 ? 4 : 0));
        if (price_w > 0) cv.DrawText(x + pad, y + half, price_w, h - half, price, price_col, TextAlign::Left);
        if (pct_w > 0) cv.DrawText(x + pad + inner_w - pct_w, y + half, pct_w, h - half, pct, pct_col, TextAlign::Right);
    } else {
        DrawCompactLine(cv, x, y, content_w, h, snap.visible_items[0], pal, snap, cols, flash_highlight);
    }

    if (has_bar) DrawScrollBar(cv, x, y, w, h, snap, pal);
    if (snap.any_active_alert && !visible_alert_flashing && flash_highlight) {
        cv.FillRect(x + content_w - 4, y + 1, 3, 3, pal.alert_up_bg, 255);
    }
}

} // namespace

int StockRenderer::GetBaseWidth(DisplayMode mode) {
    return (mode == DisplayMode::DoubleLineSingle) ? 112 : 168;
}

int StockRenderer::MeasureWidth(void* hDC, const RenderSnapshot& snap) {
    HDC hdc = static_cast<HDC>(hDC);
    if (!hdc) return GetBaseWidth(snap.display_mode);

    GdiCanvas cv(hdc);
    const int bar_space = ShouldShowScrollBar(snap) ? kScrollBarReserved : 0;
    ColumnMetrics cols = ComputeColumns(snap, [&](const std::wstring& s) { return cv.MeasureText(s); });

    if (snap.display_mode == DisplayMode::DoubleLineSingle) {
        int line1 = cols.name_w + 4 + cv.MeasureText(L"88/88");
        int line2 = cols.price_w + 5 + cols.pct_w;
        return std::max(94, std::max(line1, line2) + 8 + bar_space);
    }

    return std::max(124, 4 + cols.name_w + 4 + cols.price_w + 5 + cols.pct_w + 4 + bar_space);
}

void StockRenderer::DrawEx(
    IPluginDrawer* drawer,
    int x, int y, int w, int h,
    bool dark_mode,
    const RenderSnapshot& snap,
    bool flash_highlight) {
    if (!drawer || w <= 0 || h <= 0) return;
    drawer->SetDrawRect(x, y, w, h);
    PluginDrawerCanvas cv(drawer);
    DrawUnified(cv, x, y, w, h, dark_mode, snap, flash_highlight);
}

void StockRenderer::DrawGdi(
    void* hDC,
    int x, int y, int w, int h,
    bool dark_mode,
    const RenderSnapshot& snap,
    bool flash_highlight) {
    HDC hdc = static_cast<HDC>(hDC);
    if (!hdc || w <= 0 || h <= 0) return;
    int saved = SaveDC(hdc);
    IntersectClipRect(hdc, x, y, x + w, y + h);
    GdiCanvas cv(hdc);
    DrawUnified(cv, x, y, w, h, dark_mode, snap, flash_highlight);
    RestoreDC(hdc, saved);
}

} // namespace tmstock

#include "OptionsDialog.h"
#include "ConfigManager.h"
#include "QuoteProvider.h"
#include "WebViewOptionsWindow.h"
#include "resource.h"

#include <algorithm>
#include <cctype>
#include <commctrl.h>
#include <commdlg.h>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace tmstock {

namespace {

struct ScrollColorPreset {
    const wchar_t* label;
    const char* hex;
};

constexpr ScrollColorPreset kScrollPresets[] = {
    {L"跟随系统主题色", ""},
    {L"极简灰白 (#C8D0DC)", "#C8D0DC"},
    {L"科技蓝 (#60B8FF)", "#60B8FF"},
    {L"翡翠绿 (#34D399)", "#34D399"},
    {L"琥珀橙 (#F59E0B)", "#F59E0B"},
    {L"珊瑚红 (#F43F5E)", "#F43F5E"},
};
constexpr int kScrollPresetCount = static_cast<int>(sizeof(kScrollPresets) / sizeof(kScrollPresets[0]));

struct DialogContext {
    PluginConfig draft;
    std::vector<SearchCandidate> search_results;
    int selected_index = -1;
    bool accepted = false;
    COLORREF custom_palette[16]{};
};

void SyncScrollColorControls(HWND hDlg, const std::string& hex) {
    HWND sc = GetDlgItem(hDlg, IDC_COMBO_SCROLL_COLOR);
    SendMessageW(sc, CB_RESETCONTENT, 0, 0);
    int matched = -1;
    std::string up = hex;
    std::transform(up.begin(), up.end(), up.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    for (int i = 0; i < kScrollPresetCount; ++i) {
        SendMessageW(sc, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(kScrollPresets[i].label));
        if (up == kScrollPresets[i].hex) matched = i;
    }
    if (matched >= 0) {
        SendMessageW(sc, CB_SETCURSEL, matched, 0);
    } else {
        std::wstring custom_label = L"自定义 (" + Utf8ToWide(up) + L")";
        SendMessageW(sc, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(custom_label.c_str()));
        SendMessageW(sc, CB_SETCURSEL, kScrollPresetCount, 0);
    }
    BOOL bar_on = (IsDlgButtonChecked(hDlg, IDC_CHECK_SCROLL_BAR) == BST_CHECKED);
    EnableWindow(sc, bar_on);
    EnableWindow(GetDlgItem(hDlg, IDC_BTN_PICK_SCROLL_COLOR), bar_on);
}

std::wstring GetDlgItemString(HWND hDlg, int id) {
    HWND ctrl = GetDlgItem(hDlg, id);
    if (!ctrl) return {};
    int len = GetWindowTextLengthW(ctrl);
    if (len <= 0) return {};
    std::wstring buf(len + 1, L'\0');
    GetWindowTextW(ctrl, buf.data(), len + 1);
    buf.resize(len);
    return buf;
}

std::optional<double> ParseOptionalDouble(const std::wstring& w) {
    std::string s = WideToUtf8(w);
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::nullopt;
    size_t e = s.find_last_not_of(" \t\r\n");
    s = s.substr(b, e - b + 1);
    try {
        size_t pos = 0;
        double v = std::stod(s, &pos);
        if (pos == 0) return std::nullopt;
        return v;
    } catch (...) {
        return std::nullopt;
    }
}

std::wstring FormatOptionalDouble(const std::optional<double>& v) {
    if (!v.has_value()) return {};
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.4g", *v);
    return Utf8ToWide(buf);
}

std::wstring BuildPriceAlertSummary(const AlertRule& r) {
    if (!r.enabled) return L"已关";
    std::string s;
    if (r.price_high.has_value()) s += "≥" + FormatCompactPrice(*r.price_high);
    if (r.price_low.has_value()) {
        if (!s.empty()) s += " / ";
        s += "≤" + FormatCompactPrice(*r.price_low);
    }
    return s.empty() ? L"-" : Utf8ToWide(s);
}

std::wstring BuildPctAlertSummary(const AlertRule& r) {
    if (!r.enabled) return L"已关";
    std::string s;
    if (r.change_pct_high.has_value()) s += "≥" + FormatCompactPct(*r.change_pct_high);
    if (r.change_pct_low.has_value()) {
        double low = *r.change_pct_low > 0 ? -*r.change_pct_low : *r.change_pct_low;
        if (!s.empty()) s += " / ";
        s += "≤" + FormatCompactPct(low);
    }
    return s.empty() ? L"-" : Utf8ToWide(s);
}

void PopulateItemEditor(HWND hDlg, DialogContext* ctx, int index) {
    ctx->selected_index = index;
    const bool valid = (index >= 0 && index < static_cast<int>(ctx->draft.watchlist.size()));
    int controls[] = {
        IDC_EDIT_ALIAS, IDC_CHECK_ITEM_VOL_ROW, IDC_CHECK_ITEM_ALERT, IDC_EDIT_PRICE_HIGH,
        IDC_EDIT_PRICE_LOW, IDC_EDIT_PCT_HIGH, IDC_EDIT_PCT_LOW, IDC_BTN_APPLY_ITEM
    };
    for (int id : controls) {
        EnableWindow(GetDlgItem(hDlg, id), valid ? TRUE : FALSE);
    }
    if (!valid) {
        SetDlgItemTextW(hDlg, IDC_EDIT_ALIAS, L"");
        SetDlgItemTextW(hDlg, IDC_EDIT_PRICE_HIGH, L"");
        SetDlgItemTextW(hDlg, IDC_EDIT_PRICE_LOW, L"");
        SetDlgItemTextW(hDlg, IDC_EDIT_PCT_HIGH, L"");
        SetDlgItemTextW(hDlg, IDC_EDIT_PCT_LOW, L"");
        CheckDlgButton(hDlg, IDC_CHECK_ITEM_VOL_ROW, BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_CHECK_ITEM_ALERT, BST_UNCHECKED);
        return;
    }

    const auto& item = ctx->draft.watchlist[index];
    const bool is_cn_total = (item.secid == kSecidCnTotalTurnover);
    SetDlgItemTextW(hDlg, IDC_EDIT_ALIAS, Utf8ToWide(item.alias).c_str());
    CheckDlgButton(hDlg, IDC_CHECK_ITEM_VOL_ROW, (is_cn_total || item.show_volume_row) ? BST_CHECKED : BST_UNCHECKED);
    EnableWindow(GetDlgItem(hDlg, IDC_CHECK_ITEM_VOL_ROW), is_cn_total ? FALSE : TRUE);
    CheckDlgButton(hDlg, IDC_CHECK_ITEM_ALERT, item.alert.enabled ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(hDlg, IDC_EDIT_PRICE_HIGH, FormatOptionalDouble(item.alert.price_high).c_str());
    SetDlgItemTextW(hDlg, IDC_EDIT_PRICE_LOW, FormatOptionalDouble(item.alert.price_low).c_str());
    SetDlgItemTextW(hDlg, IDC_EDIT_PCT_HIGH, FormatOptionalDouble(item.alert.change_pct_high).c_str());
    SetDlgItemTextW(hDlg, IDC_EDIT_PCT_LOW, FormatOptionalDouble(item.alert.change_pct_low).c_str());
}

void RefreshWatchListView(HWND hDlg, DialogContext* ctx, int select_idx = -1) {
    HWND lv = GetDlgItem(hDlg, IDC_LIST_WATCH);
    ListView_DeleteAllItems(lv);

    for (int i = 0; i < static_cast<int>(ctx->draft.watchlist.size()); ++i) {
        const auto& item = ctx->draft.watchlist[i];
        std::wstring alias_w = Utf8ToWide(item.alias.empty() ? item.secid : item.alias);
        std::wstring secid_w = Utf8ToWide(item.secid);
        std::wstring pa_w = BuildPriceAlertSummary(item.alert);
        std::wstring pcta_w = BuildPctAlertSummary(item.alert);

        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT;
        lvi.iItem = i;
        lvi.iSubItem = 0;
        lvi.pszText = alias_w.data();
        ListView_InsertItem(lv, &lvi);

        ListView_SetItemText(lv, i, 1, secid_w.data());
        ListView_SetItemText(lv, i, 2, pa_w.data());
        ListView_SetItemText(lv, i, 3, pcta_w.data());
    }

    if (select_idx >= static_cast<int>(ctx->draft.watchlist.size())) {
        select_idx = static_cast<int>(ctx->draft.watchlist.size()) - 1;
    }
    if (select_idx >= 0) {
        ListView_SetItemState(lv, select_idx, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(lv, select_idx, FALSE);
        PopulateItemEditor(hDlg, ctx, select_idx);
    } else {
        PopulateItemEditor(hDlg, ctx, -1);
    }
}

void ApplySelectedEditorToDraft(HWND hDlg, DialogContext* ctx) {
    if (ctx->selected_index < 0 || ctx->selected_index >= static_cast<int>(ctx->draft.watchlist.size())) return;
    auto& item = ctx->draft.watchlist[ctx->selected_index];
    item.alias = WideToUtf8(GetDlgItemString(hDlg, IDC_EDIT_ALIAS));
    if (item.secid != kSecidCnTotalTurnover) {
        item.show_volume_row = (IsDlgButtonChecked(hDlg, IDC_CHECK_ITEM_VOL_ROW) == BST_CHECKED);
    }
    item.alert.enabled = (IsDlgButtonChecked(hDlg, IDC_CHECK_ITEM_ALERT) == BST_CHECKED);
    item.alert.price_high = ParseOptionalDouble(GetDlgItemString(hDlg, IDC_EDIT_PRICE_HIGH));
    item.alert.price_low = ParseOptionalDouble(GetDlgItemString(hDlg, IDC_EDIT_PRICE_LOW));
    item.alert.change_pct_high = ParseOptionalDouble(GetDlgItemString(hDlg, IDC_EDIT_PCT_HIGH));
    item.alert.change_pct_low = ParseOptionalDouble(GetDlgItemString(hDlg, IDC_EDIT_PCT_LOW));
    if (item.alert.change_pct_low.has_value() && *item.alert.change_pct_low > 0.0) {
        item.alert.change_pct_low = -*item.alert.change_pct_low;
    }
    RefreshWatchListView(hDlg, ctx, ctx->selected_index);
}

void DoOnlineSearch(HWND hDlg, DialogContext* ctx) {
    std::string kw = WideToUtf8(GetDlgItemString(hDlg, IDC_EDIT_SEARCH));
    HWND combo = GetDlgItem(hDlg, IDC_COMBO_SEARCH_RESULT);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    ctx->search_results.clear();

    if (kw.empty()) return;

    HCURSOR old_cur = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    ctx->search_results = QuoteProvider::SearchSymbols(kw, 12, 5000);
    SetCursor(old_cur);

    if (ctx->search_results.empty()) {
        std::string direct = QuoteProvider::NormalizeInputToSecid(kw);
        if (!direct.empty()) {
            SearchCandidate sc;
            sc.secid = direct;
            sc.code = direct;
            sc.name = kw;
            sc.market_type = "直连代码";
            ctx->search_results.push_back(sc);
        }
    }

    for (const auto& c : ctx->search_results) {
        std::string label = c.name + " [" + c.secid + "]";
        if (!c.market_type.empty()) label += " " + c.market_type;
        std::wstring wl = Utf8ToWide(label);
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wl.c_str()));
    }

    if (!ctx->search_results.empty()) {
        SendMessageW(combo, CB_SETCURSEL, 0, 0);
        SendMessageW(combo, CB_SHOWDROPDOWN, TRUE, 0);
    } else {
        MessageBoxW(hDlg, L"未找到匹配标的，请检查关键词或网络状态。", L"提示", MB_OK | MB_ICONINFORMATION);
    }
}

void DoAddStock(HWND hDlg, DialogContext* ctx) {
    HWND combo = GetDlgItem(hDlg, IDC_COMBO_SEARCH_RESULT);
    LRESULT sel = SendMessageW(combo, CB_GETCURSEL, 0, 0);

    WatchItem item;
    if (sel >= 0 && static_cast<size_t>(sel) < ctx->search_results.size()) {
        const auto& c = ctx->search_results[static_cast<size_t>(sel)];
        item.secid = c.secid;
        item.alias = MakeCompactName(c.name, 4);
    } else {
        std::string raw = WideToUtf8(GetDlgItemString(hDlg, IDC_EDIT_SEARCH));
        item.secid = QuoteProvider::NormalizeInputToSecid(raw);
        if (item.secid.empty()) {
            MessageBoxW(hDlg, L"请先点击“在线搜索”选择标的，或输入标准代码（如 sh600519 / 100.N225）。", L"提示", MB_OK | MB_ICONINFORMATION);
            return;
        }
        item.alias = raw;
    }

    for (const auto& existing : ctx->draft.watchlist) {
        if (existing.secid == item.secid) {
            MessageBoxW(hDlg, L"该标的已在自选列表中。", L"提示", MB_OK | MB_ICONINFORMATION);
            return;
        }
    }

    ctx->draft.watchlist.push_back(std::move(item));
    RefreshWatchListView(hDlg, ctx, static_cast<int>(ctx->draft.watchlist.size()) - 1);
}

INT_PTR CALLBACK OptionsDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* ctx = reinterpret_cast<DialogContext*>(GetWindowLongPtrW(hDlg, GWLP_USERDATA));

    switch (msg) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<DialogContext*>(lParam);
        SetWindowLongPtrW(hDlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ctx));

        // 初始化 ListView 列（按实际 DPI 后的 ListView 客户区宽度自适应比例，避免高分屏挤压）
        HWND lv = GetDlgItem(hDlg, IDC_LIST_WATCH);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

        RECT lv_rc{};
        GetClientRect(lv, &lv_rc);
        int total_w = std::max(360, static_cast<int>(lv_rc.right - lv_rc.left) - 24);
        struct ColDef { const wchar_t* title; int width; };
        ColDef cols[] = {
            {L"简称",         total_w * 20 / 100},
            {L"代码 (secid)", total_w * 24 / 100},
            {L"价格预警",     total_w * 28 / 100},
            {L"涨跌预警",     total_w * 28 / 100}
        };
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW lvc{};
            lvc.mask = LVCF_TEXT | LVCF_WIDTH;
            lvc.pszText = const_cast<LPWSTR>(cols[i].title);
            lvc.cx = cols[i].width;
            ListView_InsertColumn(lv, i, &lvc);
        }

        // 显示模式下拉框
        HWND dm = GetDlgItem(hDlg, IDC_COMBO_DISPLAY_MODE);
        SendMessageW(dm, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"双行双股滚动（高密度推荐）"));
        SendMessageW(dm, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"双行单股滚动（横向极窄）"));
        SendMessageW(dm, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"单行紧凑滚动"));
        SendMessageW(dm, CB_SETCURSEL, static_cast<int>(ctx->draft.display_mode), 0);

        // 配色下拉框
        HWND cs = GetDlgItem(hDlg, IDC_COMBO_COLOR_SCHEME);
        SendMessageW(cs, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"中式（红涨绿跌）"));
        SendMessageW(cs, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"国际（绿涨红跌）"));
        SendMessageW(cs, CB_SETCURSEL, static_cast<int>(ctx->draft.color_scheme), 0);

        // 刷新时段下拉框
        HWND rs = GetDlgItem(hDlg, IDC_COMBO_REFRESH_SCHEDULE);
        SendMessageW(rs, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"全天更新"));
        SendMessageW(rs, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"仅A股开盘期间刷新"));
        SendMessageW(rs, CB_SETCURSEL, static_cast<int>(ctx->draft.refresh_schedule), 0);

        // 量能口径下拉框
        HWND vm = GetDlgItem(hDlg, IDC_COMBO_VOLUME_METRIC);
        SendMessageW(vm, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"成交额（亿/万）"));
        SendMessageW(vm, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"成交量（手/股）"));
        SendMessageW(vm, CB_SETCURSEL, static_cast<int>(ctx->draft.volume_metric), 0);

        SetDlgItemInt(hDlg, IDC_EDIT_REFRESH_SEC, ctx->draft.refresh_interval_sec, FALSE);
        SetDlgItemInt(hDlg, IDC_EDIT_ROTATE_SEC, ctx->draft.rotate_interval_sec, FALSE);
        CheckDlgButton(hDlg, IDC_CHECK_ALERT_FLASH, ctx->draft.alert_flash_enabled ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_CHECK_COMPACT_PCT, ctx->draft.compact_percent ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_CHECK_SCROLL_BAR, ctx->draft.show_scroll_bar ? BST_CHECKED : BST_UNCHECKED);
        SyncScrollColorControls(hDlg, ctx->draft.scroll_bar_color);

        RefreshWatchListView(hDlg, ctx, ctx->draft.watchlist.empty() ? -1 : 0);
        return TRUE;
    }

    case WM_NOTIFY: {
        if (!ctx) break;
        auto* nm = reinterpret_cast<NMHDR*>(lParam);
        if (nm->idFrom == IDC_LIST_WATCH && nm->code == LVN_ITEMCHANGED) {
            auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lParam);
            if ((nmlv->uNewState & LVIS_SELECTED) && !(nmlv->uOldState & LVIS_SELECTED)) {
                PopulateItemEditor(hDlg, ctx, nmlv->iItem);
            }
        }
        return TRUE;
    }

    case WM_COMMAND: {
        if (!ctx) break;
        switch (LOWORD(wParam)) {
        case IDC_BTN_SEARCH:
            DoOnlineSearch(hDlg, ctx);
            return TRUE;

        case IDC_BTN_ADD_STOCK:
            DoAddStock(hDlg, ctx);
            return TRUE;

        case IDC_BTN_ADD_CN_TOTAL: {
            bool exists = false;
            for (const auto& w : ctx->draft.watchlist) {
                if (w.secid == kSecidCnTotalTurnover) { exists = true; break; }
            }
            if (!exists) {
                WatchItem cn;
                cn.secid = kSecidCnTotalTurnover;
                cn.alias = "总成交额";
                ctx->draft.watchlist.insert(ctx->draft.watchlist.begin(), std::move(cn));
                RefreshWatchListView(hDlg, ctx, 0);
            } else {
                MessageBoxW(hDlg, L"“总成交额”已在自选列表中。", L"提示", MB_OK | MB_ICONINFORMATION);
            }
            return TRUE;
        }

        case IDC_BTN_MOVE_UP:
            if (ctx->selected_index > 0 && ctx->selected_index < static_cast<int>(ctx->draft.watchlist.size())) {
                std::swap(ctx->draft.watchlist[ctx->selected_index], ctx->draft.watchlist[ctx->selected_index - 1]);
                RefreshWatchListView(hDlg, ctx, ctx->selected_index - 1);
            }
            return TRUE;

        case IDC_BTN_MOVE_DOWN:
            if (ctx->selected_index >= 0 && ctx->selected_index + 1 < static_cast<int>(ctx->draft.watchlist.size())) {
                std::swap(ctx->draft.watchlist[ctx->selected_index], ctx->draft.watchlist[ctx->selected_index + 1]);
                RefreshWatchListView(hDlg, ctx, ctx->selected_index + 1);
            }
            return TRUE;

        case IDC_BTN_DELETE_STOCK:
            if (ctx->selected_index >= 0 && ctx->selected_index < static_cast<int>(ctx->draft.watchlist.size())) {
                int next_sel = ctx->selected_index;
                ctx->draft.watchlist.erase(ctx->draft.watchlist.begin() + ctx->selected_index);
                RefreshWatchListView(hDlg, ctx, next_sel);
            }
            return TRUE;

        case IDC_BTN_RESET_DEFAULT:
            ctx->draft.watchlist = ConfigManager::CreateDefaultConfig().watchlist;
            RefreshWatchListView(hDlg, ctx, 0);
            return TRUE;

        case IDC_BTN_APPLY_ITEM:
            ApplySelectedEditorToDraft(hDlg, ctx);
            return TRUE;

        case IDC_CHECK_SCROLL_BAR: {
            BOOL bar_on = (IsDlgButtonChecked(hDlg, IDC_CHECK_SCROLL_BAR) == BST_CHECKED);
            EnableWindow(GetDlgItem(hDlg, IDC_COMBO_SCROLL_COLOR), bar_on);
            EnableWindow(GetDlgItem(hDlg, IDC_BTN_PICK_SCROLL_COLOR), bar_on);
            return TRUE;
        }

        case IDC_COMBO_SCROLL_COLOR:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                LRESULT idx = SendMessageW(GetDlgItem(hDlg, IDC_COMBO_SCROLL_COLOR), CB_GETCURSEL, 0, 0);
                if (idx >= 0 && idx < kScrollPresetCount) {
                    ctx->draft.scroll_bar_color = kScrollPresets[idx].hex;
                }
            }
            return TRUE;

        case IDC_BTN_PICK_SCROLL_COLOR: {
            uint32_t init_col = RGB(96, 184, 255);
            ParseHexColor(ctx->draft.scroll_bar_color, init_col);
            CHOOSECOLORW cc{};
            cc.lStructSize = sizeof(cc);
            cc.hwndOwner = hDlg;
            cc.lpCustColors = ctx->custom_palette;
            cc.rgbResult = static_cast<COLORREF>(init_col);
            cc.Flags = CC_FULLOPEN | CC_RGBINIT;
            if (ChooseColorW(&cc)) {
                ctx->draft.scroll_bar_color = FormatHexColor(static_cast<uint32_t>(cc.rgbResult));
                SyncScrollColorControls(hDlg, ctx->draft.scroll_bar_color);
            }
            return TRUE;
        }

        case IDOK: {
            // 如果用户修改了当前选中项但忘记点“保存此项设置”，确定时自动帮其保存
            if (ctx->selected_index >= 0 && ctx->selected_index < static_cast<int>(ctx->draft.watchlist.size())) {
                ApplySelectedEditorToDraft(hDlg, ctx);
            }
            LRESULT dm_sel = SendMessageW(GetDlgItem(hDlg, IDC_COMBO_DISPLAY_MODE), CB_GETCURSEL, 0, 0);
            LRESULT cs_sel = SendMessageW(GetDlgItem(hDlg, IDC_COMBO_COLOR_SCHEME), CB_GETCURSEL, 0, 0);
            LRESULT rs_sel = SendMessageW(GetDlgItem(hDlg, IDC_COMBO_REFRESH_SCHEDULE), CB_GETCURSEL, 0, 0);
            LRESULT vm_sel = SendMessageW(GetDlgItem(hDlg, IDC_COMBO_VOLUME_METRIC), CB_GETCURSEL, 0, 0);
            if (dm_sel >= 0 && dm_sel <= 2) ctx->draft.display_mode = static_cast<DisplayMode>(dm_sel);
            if (cs_sel >= 0 && cs_sel <= 1) ctx->draft.color_scheme = static_cast<ColorScheme>(cs_sel);
            if (rs_sel >= 0 && rs_sel <= 1) ctx->draft.refresh_schedule = static_cast<RefreshSchedule>(rs_sel);
            if (vm_sel >= 0 && vm_sel <= 1) ctx->draft.volume_metric = static_cast<VolumeMetric>(vm_sel);

            BOOL ok1 = FALSE, ok2 = FALSE;
            int ref_sec = static_cast<int>(GetDlgItemInt(hDlg, IDC_EDIT_REFRESH_SEC, &ok1, FALSE));
            int rot_sec = static_cast<int>(GetDlgItemInt(hDlg, IDC_EDIT_ROTATE_SEC, &ok2, FALSE));
            if (ok1) ctx->draft.refresh_interval_sec = ref_sec;
            if (ok2) ctx->draft.rotate_interval_sec = rot_sec;
            ctx->draft.alert_flash_enabled = (IsDlgButtonChecked(hDlg, IDC_CHECK_ALERT_FLASH) == BST_CHECKED);
            ctx->draft.compact_percent = (IsDlgButtonChecked(hDlg, IDC_CHECK_COMPACT_PCT) == BST_CHECKED);
            ctx->draft.show_scroll_bar = (IsDlgButtonChecked(hDlg, IDC_CHECK_SCROLL_BAR) == BST_CHECKED);
            LRESULT sc_sel = SendMessageW(GetDlgItem(hDlg, IDC_COMBO_SCROLL_COLOR), CB_GETCURSEL, 0, 0);
            if (sc_sel >= 0 && sc_sel < kScrollPresetCount) {
                ctx->draft.scroll_bar_color = kScrollPresets[sc_sel].hex;
            }

            ConfigManager::ClampConfig(ctx->draft);
            ctx->accepted = true;
            EndDialog(hDlg, IDOK);
            return TRUE;
        }

        case IDCANCEL:
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    }
    return FALSE;
}

} // namespace

bool OptionsDialog::Show(
    HINSTANCE hInst,
    HWND hParent,
    const PluginConfig& current,
    const std::vector<DisplayQuote>& live_quotes,
    PluginConfig& out_config) {
    // 1. 优先尝试现代 Fluent 风格 WebView2 设置窗口
    bool fallback_needed = false;
    if (WebViewOptionsWindow::Show(hInst, hParent, current, live_quotes, out_config, fallback_needed)) {
        return true;
    }
    if (!fallback_needed) {
        return false; // 用户在 WebView2 窗口中主动取消
    }

    // 2. 兜底：若目标系统未安装 WebView2 Runtime 或初始化异常，无缝回退原生 Win32 对话框
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);

    DialogContext ctx;
    ctx.draft = current;
    INT_PTR ret = DialogBoxParamW(
        hInst,
        MAKEINTRESOURCEW(IDD_OPTIONS_DIALOG),
        hParent,
        OptionsDlgProc,
        reinterpret_cast<LPARAM>(&ctx));

    if (ret == IDOK && ctx.accepted) {
        out_config = std::move(ctx.draft);
        return true;
    }
    return false;
}

} // namespace tmstock

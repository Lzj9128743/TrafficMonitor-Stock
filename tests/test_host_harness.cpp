#include "PluginInterface.h"

#include <chrono>
#include <iostream>
#include <objbase.h>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

namespace {

// 模拟 TrafficMonitor 主程序接口（API v8）
class MockTrafficMonitor : public ITrafficMonitor {
public:
    explicit MockTrafficMonitor(std::wstring cfg_dir) : cfg_dir_(std::move(cfg_dir)) {}
    int GetAPIVersion() override { return 1; }
    const wchar_t* GetVersion() override { return L"1.86"; }
    double GetMonitorValue(MonitorItem) override { return 0.0; }
    const wchar_t* GetMonitorValueString(MonitorItem, int) override { return L"0"; }
    void ShowNotifyMessage(const wchar_t* msg) override {
        std::wcout << L"[Notify] " << (msg ? msg : L"") << L"\n";
    }
    unsigned short GetLanguageId() const override { return 2052; }
    const wchar_t* GetPluginConfigDir() const override { return cfg_dir_.c_str(); }
    int GetDPI(DPIType) const override { return 96; }
    unsigned int GetThemeColor() const override { return RGB(0, 120, 215); }
    const wchar_t* GetStringRes(const wchar_t*, const wchar_t*) override { return L""; }
    void* GetMainWindowHwnd() override { return nullptr; }
    void* GetTaskbarWindowHwnd() override { return nullptr; }

private:
    std::wstring cfg_dir_;
};

// 模拟 IPluginDrawer，记录插件绘制的所有文字和警示填充矩形
class MockDrawer : public IPluginDrawer {
public:
    std::vector<std::wstring> drawn_texts;
    int fill_rect_count = 0;

    int GetAPIVersion() override { return 1; }
    void DrawWindowText(int, int, int, int, const wchar_t* str, unsigned long, Alignment, bool, unsigned char) override {
        if (str) drawn_texts.emplace_back(str);
    }
    void SetDrawRect(int, int, int, int) override {}
    void FillRect(int, int, int, int, unsigned long, unsigned char) override { ++fill_rect_count; }
    void DrawRectOutLine(int, int, int, int, unsigned long, int, bool, unsigned char, int) override {}
    void DrawBitmap(void*, int, int, int, int, StretchMode, unsigned char) override {}
    void DrawIcon(void*, int, int, int, int) override {}
    void GetTextExtent(const wchar_t* str, int& w, int& h) override {
        w = str ? static_cast<int>(wcslen(str)) * 7 : 0;
        h = 14;
    }
    void DrawLine(int, int, int, int, unsigned long, int, bool, unsigned char) override {}
    void* GetHDC() override { return nullptr; }
};

std::string WideToUtf8Simple(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::wstring dll_path = L"TrafficMonitorStock.dll";
    if (argc >= 2) {
        int n = MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, nullptr, 0);
        dll_path.resize(n > 0 ? n - 1 : 0);
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, dll_path.data(), n);
    }

    HMODULE hMod = LoadLibraryW(dll_path.c_str());
    if (!hMod) {
        std::cerr << "[FAIL] LoadLibrary failed, err=" << GetLastError() << "\n";
        return 1;
    }

    using GetInstanceFn = ITMPlugin* (*)();
    auto fn = reinterpret_cast<GetInstanceFn>(GetProcAddress(hMod, "TMPluginGetInstance"));
    if (!fn) {
        std::cerr << "[FAIL] Export TMPluginGetInstance not found\n";
        FreeLibrary(hMod);
        return 2;
    }

    ITMPlugin* plugin = fn();
    if (!plugin) {
        std::cerr << "[FAIL] TMPluginGetInstance returned nullptr\n";
        FreeLibrary(hMod);
        return 3;
    }

    std::cout << "[OK] Loaded Plugin: " << WideToUtf8Simple(plugin->GetInfo(ITMPlugin::TMI_NAME))
              << " v" << WideToUtf8Simple(plugin->GetInfo(ITMPlugin::TMI_VERSION))
              << " (API v" << plugin->GetAPIVersion() << ")\n";

    // 使用临时配置目录并写入带必触发预警的测试配置，验证实网拉取 + 闪烁 + 双行滚动
    wchar_t temp_dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp_dir);
    std::wstring cfg_dir = std::wstring(temp_dir) + L"tmstock_harness_test\\";
    CreateDirectoryW(cfg_dir.c_str(), nullptr);

    // 写入带有必触发预警（上证价格 >= 1.0）的测试配置，验证实网拉取 + 闪烁 + 双行滚动
    std::wstring cfg_file = cfg_dir + L"TrafficMonitorStock.json";
    {
        const char* test_cfg = R"({
            "display_mode": 0,
            "color_scheme": 0,
            "refresh_interval_sec": 5,
            "rotate_interval_sec": 4,
            "alert_flash_enabled": true,
            "watchlist": [
                {"secid": "1.000001", "alias": "上证", "show_volume_row": true, "alert": {"enabled": true, "price_high": 1.0}},
                {"secid": "SPECIAL.CN_TOTAL_AMT", "alias": "总成交额", "alert": {"enabled": false}},
                {"secid": "100.HSI",  "alias": "恒指", "alert": {"enabled": false}},
                {"secid": "100.N225", "alias": "日经", "alert": {"enabled": false}}
            ]
        })";
        HANDLE hf = CreateFileW(cfg_file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(hf, test_cfg, static_cast<DWORD>(strlen(test_cfg)), &written, nullptr);
            CloseHandle(hf);
        }
    }

    MockTrafficMonitor mock_host(cfg_dir);
    plugin->OnInitialize(&mock_host);

    IPluginItem* item = plugin->GetItem(0);
    if (!item || plugin->GetItem(1) != nullptr) {
        std::cerr << "[FAIL] GetItem contract violated\n";
        FreeLibrary(hMod);
        return 4;
    }

    // 等待后台线程完成首次实网行情与昨日分时基线拉取（最多 8 秒）
    std::wstring tooltip;
    for (int i = 0; i < 16; ++i) {
        plugin->DataRequired();
        tooltip = plugin->GetTooltipInfo();
        if (tooltip.find(L"上证") != std::wstring::npos &&
            tooltip.find(L"较昨同时") != std::wstring::npos) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    std::cout << "=== Live Tooltip ===\n" << WideToUtf8Simple(tooltip) << "\n";
    if (tooltip.find(L"%") == std::wstring::npos) {
        std::cerr << "[FAIL] Live quote fetch did not populate percentage data\n";
        FreeLibrary(hMod);
        return 5;
    }

    // 模拟双行自绘 + 预警闪烁相位验证（考虑右侧2px滚动条固定消耗2次FillRect，两帧差值必为1）
    MockDrawer flash_a, flash_b;
    plugin->DataRequired();
    item->DrawItemEx(&flash_a, 0, 0, 176, 36, true);
    plugin->DataRequired();
    item->DrawItemEx(&flash_b, 0, 0, 176, 36, true);
    std::cout << "=== Alert Flash Check ===\n"
              << "  FrameA FillRect=" << flash_a.fill_rect_count
              << ", FrameB FillRect=" << flash_b.fill_rect_count << "\n";
    if (std::abs(flash_a.fill_rect_count - flash_b.fill_rect_count) != 1) {
        std::cerr << "[FAIL] Alert flashing did not alternate between frames\n";
        FreeLibrary(hMod);
        return 9;
    }

    // 关闭预警闪烁总开关（CMD_TOGGLE_ALERT_FLASH = 4），两帧 FillRect 次数相等（不再闪烁）
    plugin->OnPluginCommand(4, nullptr, nullptr);
    MockDrawer no_flash_a, no_flash_b;
    plugin->DataRequired();
    item->DrawItemEx(&no_flash_a, 0, 0, 176, 36, true);
    plugin->DataRequired();
    item->DrawItemEx(&no_flash_b, 0, 0, 176, 36, true);
    if (no_flash_a.fill_rect_count != no_flash_b.fill_rect_count) {
        std::cerr << "[FAIL] Alert flash did not stop after disabling toggle\n";
        FreeLibrary(hMod);
        return 10;
    }

    MockDrawer drawer1;
    item->DrawItemEx(&drawer1, 0, 0, 148, 36, true);
    std::cout << "=== Frame 1 (DoubleLineDual) ===\n";
    for (const auto& t : drawer1.drawn_texts) std::cout << "  " << WideToUtf8Simple(t) << "\n";

    // 模拟鼠标滚轮向下切换下一组股票
    int handled = item->OnMouseEvent(IPluginItem::MT_WHEEL_DOWN, 10, 10, nullptr, IPluginItem::MF_TASKBAR_WND);
    MockDrawer drawer2;
    item->DrawItemEx(&drawer2, 0, 0, 148, 36, true);
    std::cout << "=== Frame 2 (After Wheel Down, handled=" << handled << ") ===\n";
    for (const auto& t : drawer2.drawn_texts) std::cout << "  " << WideToUtf8Simple(t) << "\n";

    if (drawer1.drawn_texts.size() < 4 || drawer2.drawn_texts.size() < 4 || drawer1.drawn_texts == drawer2.drawn_texts) {
        std::cerr << "[FAIL] Double-line rendering or wheel rotation did not advance\n";
        FreeLibrary(hMod);
        return 6;
    }

    // 测试切换显示模式命令：DoubleLineDual -> DoubleLineSingle -> SingleLine
    plugin->OnPluginCommand(2, nullptr, nullptr); // -> DoubleLineSingle
    if (item->IsDoubleLineExclusive() != 1) {
        std::cerr << "[FAIL] DoubleLineSingle should request double line\n";
        FreeLibrary(hMod);
        return 7;
    }
    plugin->OnPluginCommand(2, nullptr, nullptr); // -> SingleLine
    if (item->IsDoubleLineExclusive() != 0) {
        std::cerr << "[FAIL] SingleLine should NOT request double line\n";
        FreeLibrary(hMod);
        return 8;
    }

    // 测试 GDI 兼容绘制路径（旧宿主 API v1~v7）
    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP bmp = CreateCompatibleBitmap(screen_dc, 160, 40);
    HGDIOBJ old = SelectObject(mem_dc, bmp);
    int w_ex = item->GetItemWidthEx(mem_dc);
    item->DrawItem(mem_dc, 0, 0, w_ex, 20, true);
    SelectObject(mem_dc, old);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);

    std::cout << "[OK] Measured widthEx=" << w_ex << ", all host harness checks passed!\n";

    // 可选 WebView2 真实弹窗冒烟测试：拉起设置窗，验证 WebView2 宿主窗口和子视图创建成功，随后自动关闭
    if (argc >= 3 && (std::string(argv[2]) == "--ui-smoke" || std::string(argv[2]) == "--ui-smoke-wait")) {
        const int hold_ms = (std::string(argv[2]) == "--ui-smoke-wait") ? 2600 : 800;
        bool found_wnd = false;
        bool found_wv2_child = false;
        bool js_ready_ok = false;
        std::thread closer([&]() {
            for (int i = 0; i < 50; ++i) {
                HWND h = FindWindowW(L"TMStockWebViewOptionsWnd", nullptr);
                if (h) {
                    found_wnd = true;
                    HWND child = FindWindowExW(h, nullptr, L"Chrome_WidgetWin_0", nullptr);
                    if (!child) child = FindWindowExW(h, nullptr, L"Chrome_WidgetWin_1", nullptr);
                    if (child) found_wv2_child = true;
                    // 关键断言：前端 JS 必须无报错执行完毕并完成 ready 握手！
                    if (GetPropW(h, L"TMStockJsReady") != nullptr) {
                        js_ready_ok = true;
                        std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
                        PostMessageW(h, WM_CLOSE, 0, 0);
                        return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }
            HWND h = FindWindowW(L"TMStockWebViewOptionsWnd", nullptr);
            if (h) PostMessageW(h, WM_CLOSE, 0, 0);
        });
        // 故意将当前宿主线程初始化为 MTA，验证独立 STA 线程架构能彻底免疫宿主 COM 冲突
        HRESULT hr_mta = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        plugin->ShowOptionsDialog(nullptr);
        if (SUCCEEDED(hr_mta)) CoUninitialize();
        closer.join();
        std::cout << "=== WebView2 UI Smoke Check ===\n"
                  << "  HostWindowCreated=" << found_wnd
                  << ", WebView2ChildCreated=" << found_wv2_child
                  << ", JsReadyHandshake=" << js_ready_ok << "\n";
        if (!found_wnd || !found_wv2_child || !js_ready_ok) {
            std::cerr << "[FAIL] WebView2 settings window or JS ready handshake failed\n";
            FreeLibrary(hMod);
            return 11;
        }
    }

    FreeLibrary(hMod);
    return 0;
}

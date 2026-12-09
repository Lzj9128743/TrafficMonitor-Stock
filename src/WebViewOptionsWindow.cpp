#include "WebViewOptionsWindow.h"
#include "ConfigManager.h"
#include "QuoteProvider.h"
#include "resource.h"

#include <objbase.h>
#include <unknwn.h>
#include <oaidl.h>
#include <ocidl.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <WebView2.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "nlohmann/json.hpp"

namespace tmstock {

using json = nlohmann::json;

namespace {

constexpr UINT WM_APP_SEARCH_DONE = WM_APP + 101;
constexpr UINT WM_APP_WV2_FAILED  = WM_APP + 102;
constexpr UINT_PTR TIMER_WV2_INIT_TIMEOUT = 1;

std::string FormatHr(HRESULT hr) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(hr));
    return buf;
}

// 极简统一 COM 回调模板：收敛 3 个 WebView2 回调类的重复 AddRef/Release/QueryInterface 样板
template <typename Interface, typename Arg1, typename Arg2>
class ComInvokeHandler final : public Interface {
public:
    using Fn = std::function<HRESULT(Arg1, Arg2)>;
    explicit ComInvokeHandler(Fn fn) : fn_(std::move(fn)) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --ref_; if (r == 0) delete this; return r; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(Interface)) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(Arg1 a1, Arg2 a2) override { return fn_(a1, a2); }
private:
    std::atomic<ULONG> ref_{1};
    Fn fn_;
};

using EnvCompletedHandler = ComInvokeHandler<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*>;
using ControllerCompletedHandler = ComInvokeHandler<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*>;
using WebMessageHandler = ComInvokeHandler<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs*>;

bool IsTaskbarShellWindow(HWND hwnd) {
    if (!hwnd) return false;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) root = hwnd;
    wchar_t cls[64]{};
    GetClassNameW(root, cls, _countof(cls));
    return _wcsicmp(cls, L"Shell_TrayWnd") == 0 || _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

bool IsSystemDarkMode() {
    HKEY hKey = nullptr;
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        RegQueryValueExW(hKey, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<LPBYTE>(&value), &size);
        RegCloseKey(hKey);
    }
    return value == 0;
}

std::wstring GetBaseAppDataDir() {
    wchar_t path[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, path))) {
        std::wstring dir = std::wstring(path) + L"\\TrafficMonitorStock";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"TrafficMonitorStock";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring GetWebView2UserDataDir() {
    std::wstring dir = GetBaseAppDataDir() + L"\\WebView2";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

void WriteDiagnosticLog(const std::string& msg) {
    std::wstring path = GetBaseAppDataDir() + L"\\webview2_diag.log";
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(hf, msg.data(), static_cast<DWORD>(msg.size()), &w, nullptr);
        CloseHandle(hf);
    }
}

std::wstring LoadEmbeddedSettingsHtml(HINSTANCE hInst) {
    HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(IDR_SETTINGS_HTML), RT_RCDATA);
    if (!hRes) return {};
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem) return {};
    DWORD sz = SizeofResource(hInst, hRes);
    const char* data = static_cast<const char*>(LockResource(hMem));
    if (!data || sz == 0) return {};
    std::string utf8(data, sz);
    if (utf8.size() >= 3 &&
        static_cast<unsigned char>(utf8[0]) == 0xEF &&
        static_cast<unsigned char>(utf8[1]) == 0xBB &&
        static_cast<unsigned char>(utf8[2]) == 0xBF) {
        utf8.erase(0, 3);
    }
    return Utf8ToWide(utf8);
}

struct SearchReplyPayload {
    int req_id = 0;
    std::vector<SearchCandidate> items;
};

struct WebViewHostState {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    PluginConfig current_cfg;
    PluginConfig result_cfg;
    std::vector<DisplayQuote> live_quotes;
    bool accepted = false;
    bool fallback_needed = false;
    bool webview_ready = false;
    bool modal_done = false;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);

    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* webview = nullptr;

    ~WebViewHostState() {
        if (webview) { webview->Release(); webview = nullptr; }
        if (controller) { controller->Close(); controller->Release(); controller = nullptr; }
    }

    void PostJson(const json& j) {
        if (!webview) return;
        std::wstring w = Utf8ToWide(j.dump());
        webview->PostWebMessageAsJson(w.c_str());
    }

    void SendInitPayload() {
        json cfg_json = json::parse(ConfigManager::Serialize(current_cfg));
        json quotes_map = json::object();
        for (const auto& dq : live_quotes) {
            json jq;
            jq["name"] = dq.quote.name;
            jq["price"] = dq.quote.price;
            jq["price_text"] = FormatPriceText(dq.quote);
            jq["change_pct"] = dq.quote.change_pct;
            jq["has_amount"] = dq.quote.has_amount;
            jq["has_volume"] = dq.quote.has_volume;
            jq["amount_text"] = dq.quote.has_amount ? FormatCompactTurnover(dq.quote.amount) : "";
            jq["volume_text"] = dq.quote.has_volume ? FormatCompactVolume(dq.quote.volume) : "";
            jq["has_amt_delta"] = dq.quote.has_amt_delta;
            jq["has_vol_delta"] = dq.quote.has_vol_delta;
            jq["amt_delta_pct"] = dq.quote.amt_delta_pct;
            jq["vol_delta_pct"] = dq.quote.vol_delta_pct;
            jq["valid"] = dq.quote.valid;
            jq["alert_triggered"] = dq.alert.triggered;
            jq["alert_reason"] = dq.alert.reason;
            quotes_map[dq.quote.secid] = std::move(jq);
        }
        PostJson({{"type", "init"}, {"config", cfg_json}, {"quotes", quotes_map}});
    }

    void HandleJsMessage(const std::string& raw_json) {
        try {
            json msg = json::parse(raw_json);
            std::string type = msg.value("type", "");
            if (type == "ready") {
                webview_ready = true;
                KillTimer(hwnd, TIMER_WV2_INIT_TIMEOUT);
                SetPropW(hwnd, L"TMStockJsReady", reinterpret_cast<HANDLE>(1));
                SendInitPayload();
            } else if (type == "cancel") {
                DestroyWindow(hwnd);
            } else if (type == "resetDefault") {
                json def = json::parse(ConfigManager::Serialize(ConfigManager::CreateDefaultConfig()));
                PostJson({{"type", "defaultConfig"}, {"watchlist", def["watchlist"]}});
            } else if (type == "save" && msg.contains("config")) {
                PluginConfig parsed;
                if (ConfigManager::Deserialize(msg["config"].dump(), parsed)) {
                    result_cfg = std::move(parsed);
                    accepted = true;
                }
                DestroyWindow(hwnd);
            } else if (type == "search") {
                int req_id = msg.value("reqId", 0);
                std::string kw = msg.value("keyword", "");
                HWND target = hwnd;
                auto alive_flag = alive;
                std::thread([target, alive_flag, req_id, kw]() {
                    auto results = QuoteProvider::SearchSymbols(kw, 12, 5000);
                    if (results.empty()) {
                        std::string direct = QuoteProvider::NormalizeInputToSecid(kw);
                        if (!direct.empty()) {
                            SearchCandidate sc;
                            sc.secid = direct;
                            sc.code = direct;
                            sc.name = kw;
                            sc.market_type = "代码直连";
                            results.push_back(std::move(sc));
                        }
                    }
                    if (!alive_flag->load()) return;
                    auto* payload = new SearchReplyPayload{req_id, std::move(results)};
                    if (!PostMessageW(target, WM_APP_SEARCH_DONE, 0, reinterpret_cast<LPARAM>(payload))) {
                        delete payload;
                    }
                }).detach();
            }
        } catch (...) {
        }
    }
};

LRESULT CALLBACK WebViewWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<WebViewHostState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<WebViewHostState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;

        BOOL dark = IsSystemDarkMode() ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

        // 放宽至 10 秒以兼容首次冷启动 WebView2 Runtime
        SetTimer(hwnd, TIMER_WV2_INIT_TIMEOUT, 10000, nullptr);

        std::wstring udf = GetWebView2UserDataDir();
        auto alive_flag = st->alive;
        auto* env_handler = new EnvCompletedHandler([st, alive_flag](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            if (!alive_flag->load()) return S_OK;
            if (FAILED(hr) || !env) {
                WriteDiagnosticLog("EnvCompleted failed hr=" + FormatHr(hr));
                PostMessageW(st->hwnd, WM_APP_WV2_FAILED, 0, 0);
                return S_OK;
            }
            auto* ctrl_handler = new ControllerCompletedHandler([st, alive_flag](HRESULT hr2, ICoreWebView2Controller* ctrl) -> HRESULT {
                if (!alive_flag->load()) {
                    if (ctrl) ctrl->Close();
                    return S_OK;
                }
                if (FAILED(hr2) || !ctrl) {
                    WriteDiagnosticLog("ControllerCompleted failed hr=" + FormatHr(hr2));
                    PostMessageW(st->hwnd, WM_APP_WV2_FAILED, 0, 0);
                    return S_OK;
                }
                st->controller = ctrl;
                st->controller->AddRef();

                ICoreWebView2Controller2* ctrl2 = nullptr;
                if (SUCCEEDED(ctrl->QueryInterface(IID_PPV_ARGS(&ctrl2))) && ctrl2) {
                    COREWEBVIEW2_COLOR bg = IsSystemDarkMode()
                        ? COREWEBVIEW2_COLOR{255, 20, 22, 27}
                        : COREWEBVIEW2_COLOR{255, 243, 245, 249};
                    ctrl2->put_DefaultBackgroundColor(bg);
                    ctrl2->Release();
                }

                RECT bounds{};
                GetClientRect(st->hwnd, &bounds);
                st->controller->put_Bounds(bounds);

                ICoreWebView2* wv = nullptr;
                if (FAILED(ctrl->get_CoreWebView2(&wv)) || !wv) {
                    WriteDiagnosticLog("get_CoreWebView2 failed");
                    PostMessageW(st->hwnd, WM_APP_WV2_FAILED, 0, 0);
                    return S_OK;
                }
                st->webview = wv;

                ICoreWebView2Settings* settings = nullptr;
                if (SUCCEEDED(wv->get_Settings(&settings)) && settings) {
                    settings->put_AreDefaultContextMenusEnabled(FALSE);
                    settings->put_AreDevToolsEnabled(FALSE);
                    settings->put_IsStatusBarEnabled(FALSE);
                    settings->put_IsZoomControlEnabled(FALSE);
                    settings->Release();
                }

                EventRegistrationToken token{};
                auto* msg_handler = new WebMessageHandler([st, alive_flag](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    if (!alive_flag->load() || !args) return S_OK;
                    LPWSTR raw = nullptr;
                    if (SUCCEEDED(args->get_WebMessageAsJson(&raw)) && raw) {
                        std::string utf8 = WideToUtf8(raw);
                        CoTaskMemFree(raw);
                        st->HandleJsMessage(utf8);
                    }
                    return S_OK;
                });
                wv->add_WebMessageReceived(msg_handler, &token);
                msg_handler->Release();

                std::wstring html = LoadEmbeddedSettingsHtml(st->hInst);
                if (html.empty()) {
                    WriteDiagnosticLog("LoadEmbeddedSettingsHtml returned empty");
                    PostMessageW(st->hwnd, WM_APP_WV2_FAILED, 0, 0);
                    return S_OK;
                }
                HRESULT hr_nav = wv->NavigateToString(html.c_str());
                if (FAILED(hr_nav)) {
                    WriteDiagnosticLog("NavigateToString failed hr=" + FormatHr(hr_nav));
                    PostMessageW(st->hwnd, WM_APP_WV2_FAILED, 0, 0);
                }
                return S_OK;
            });
            HRESULT hr_ctrl = env->CreateCoreWebView2Controller(st->hwnd, ctrl_handler);
            ctrl_handler->Release();
            if (FAILED(hr_ctrl)) {
                WriteDiagnosticLog("CreateCoreWebView2Controller sync failed hr=" + FormatHr(hr_ctrl));
                PostMessageW(st->hwnd, WM_APP_WV2_FAILED, 0, 0);
            }
            return S_OK;
        });

        HRESULT hr_env = CreateCoreWebView2EnvironmentWithOptions(nullptr, udf.c_str(), nullptr, env_handler);
        env_handler->Release();
        if (FAILED(hr_env)) {
            WriteDiagnosticLog("CreateCoreWebView2EnvironmentWithOptions sync failed hr=" + FormatHr(hr_env));
            PostMessageW(hwnd, WM_APP_WV2_FAILED, 0, 0);
        }
        return 0;
    }

    case WM_ERASEBKGND: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(IsSystemDarkMode() ? RGB(20, 22, 27) : RGB(243, 245, 249));
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        return 1;
    }

    case WM_SIZE:
        if (st && st->controller) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            st->controller->put_Bounds(rc);
        }
        return 0;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = 760;
        mmi->ptMinTrackSize.y = 540;
        return 0;
    }

    case WM_TIMER:
        if (wParam == TIMER_WV2_INIT_TIMEOUT && st && !st->webview_ready) {
            KillTimer(hwnd, TIMER_WV2_INIT_TIMEOUT);
            WriteDiagnosticLog("WebView2 init timeout after 10s (JS ready not received)");
            st->fallback_needed = true;
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_APP_WV2_FAILED:
        if (st) {
            st->fallback_needed = true;
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_APP_SEARCH_DONE: {
        std::unique_ptr<SearchReplyPayload> payload(reinterpret_cast<SearchReplyPayload*>(lParam));
        if (st && payload) {
            json arr = json::array();
            for (const auto& c : payload->items) {
                arr.push_back({
                    {"secid", c.secid},
                    {"code", c.code},
                    {"name", c.name},
                    {"market_type", c.market_type}
                });
            }
            st->PostJson({{"type", "searchResult"}, {"reqId", payload->req_id}, {"items", arr}});
        }
        return 0;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (st) {
            st->alive->store(false);
            st->modal_done = true;
            KillTimer(hwnd, TIMER_WV2_INIT_TIMEOUT);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool WebViewOptionsWindow::IsRuntimeAvailable() {
    LPWSTR ver = nullptr;
    HRESULT hr = GetAvailableCoreWebView2BrowserVersionString(nullptr, &ver);
    if (SUCCEEDED(hr) && ver && *ver) {
        CoTaskMemFree(ver);
        return true;
    }
    if (ver) CoTaskMemFree(ver);
    WriteDiagnosticLog("IsRuntimeAvailable=false hr=" + FormatHr(hr));
    return false;
}

bool WebViewOptionsWindow::Show(
    HINSTANCE hInst,
    HWND hParent,
    const PluginConfig& current,
    const std::vector<DisplayQuote>& live_quotes,
    PluginConfig& out_config,
    bool& out_fallback_needed) {
    out_fallback_needed = false;

    if (!IsRuntimeAvailable()) {
        out_fallback_needed = true;
        return false;
    }

    // 防止在宿主主线程上发生 COM MTA/STA 冲突（如 RPC_E_CHANGED_MODE）或消息循环冲突：
    // 在独立纯净的 STA 线程中创建并运行 WebView2 设置窗口，原宿主线程保持响应重绘并等待关闭。
    HWND parent_root = nullptr;
    if (hParent && !IsTaskbarShellWindow(hParent)) {
        HWND root = GetAncestor(hParent, GA_ROOT);
        parent_root = root ? root : hParent;
    }

    UINT dpi = 96;
    HWND dpi_ref = parent_root ? parent_root : hParent;
    if (dpi_ref) {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        if (auto fn = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(u32, "GetDpiForWindow"))) {
            UINT d = fn(dpi_ref);
            if (d >= 96) dpi = d;
        }
    }

    HANDLE done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!done_event) {
        WriteDiagnosticLog("CreateEventW failed");
        out_fallback_needed = true;
        return false;
    }

    bool accepted = false;
    bool fallback = false;
    PluginConfig result_cfg;

    std::thread ui_thread([&]() {
        HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const bool need_uninit = SUCCEEDED(hr_com);
        if (FAILED(hr_com)) {
            WriteDiagnosticLog("STA thread CoInitializeEx failed hr=" + FormatHr(hr_com));
            fallback = true;
            SetEvent(done_event);
            return;
        }

        static const wchar_t* kClassName = L"TMStockWebViewOptionsWnd";
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WebViewWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);

        int win_w = MulDiv(900, static_cast<int>(dpi), 96);
        int win_h = MulDiv(680, static_cast<int>(dpi), 96);
        int scr_w = GetSystemMetrics(SM_CXSCREEN);
        int scr_h = GetSystemMetrics(SM_CYSCREEN);
        win_w = std::min(win_w, std::max(760, scr_w - 60));
        win_h = std::min(win_h, std::max(540, scr_h - 80));
        int x = std::max(0, (scr_w - win_w) / 2);
        int y = std::max(0, (scr_h - win_h) / 2);

        WebViewHostState state;
        state.hInst = hInst;
        state.current_cfg = current;
        state.live_quotes = live_quotes;

        HWND hwnd = CreateWindowExW(
            WS_EX_APPWINDOW,
            kClassName,
            L"全球实时行情插件设置",
            WS_OVERLAPPEDWINDOW & ~WS_MINIMIZEBOX,
            x, y, win_w, win_h,
            nullptr,
            nullptr,
            hInst,
            &state);

        if (!hwnd) {
            WriteDiagnosticLog("CreateWindowExW failed err=" + std::to_string(GetLastError()));
            fallback = true;
            if (need_uninit) CoUninitialize();
            SetEvent(done_event);
            return;
        }

        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        UpdateWindow(hwnd);

        MSG msg{};
        while (!state.modal_done) {
            BOOL r = GetMessageW(&msg, nullptr, 0, 0);
            if (r <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        accepted = state.accepted;
        fallback = state.fallback_needed;
        if (accepted) result_cfg = std::move(state.result_cfg);

        // 确保 COM 对象先于 CoUninitialize 释放
        if (state.webview) { state.webview->Release(); state.webview = nullptr; }
        if (state.controller) { state.controller->Close(); state.controller->Release(); state.controller = nullptr; }

        if (need_uninit) CoUninitialize();
        SetEvent(done_event);
    });

    const bool parent_was_enabled = (parent_root && IsWindowEnabled(parent_root));
    if (parent_was_enabled) EnableWindow(parent_root, FALSE);

    // 宿主线程等待期间仅泵送绘制与非输入消息，既防止界面假死又不阻塞独立 STA 线程
    while (true) {
        DWORD wait = MsgWaitForMultipleObjects(1, &done_event, FALSE, INFINITE, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_OBJECT_0 + 1) {
            MSG m{};
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                if (m.message == WM_QUIT) {
                    PostQuitMessage(static_cast<int>(m.wParam));
                    break;
                }
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        } else {
            break;
        }
    }

    if (ui_thread.joinable()) ui_thread.join();
    CloseHandle(done_event);

    if (parent_was_enabled) {
        EnableWindow(parent_root, TRUE);
        SetForegroundWindow(parent_root);
    }

    out_fallback_needed = fallback;
    if (accepted) {
        out_config = std::move(result_cfg);
        return true;
    }
    return false;
}

} // namespace tmstock

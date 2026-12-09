#include "StockPlugin.h"
#include "OptionsDialog.h"

#include <windows.h>

namespace {
HMODULE g_hModule = nullptr;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

namespace tmstock {

enum PluginCommandId : int {
    CMD_OPEN_SETTINGS = 0,
    CMD_REFRESH_NOW = 1,
    CMD_CYCLE_DISPLAY_MODE = 2,
    CMD_TOGGLE_PAUSE = 3,
    CMD_TOGGLE_ALERT_FLASH = 4,
    CMD_ACK_ALERTS = 5,
    CMD_TOGGLE_ASHARE_ONLY = 6,
    CMD_COUNT = 7
};

StockPlugin::StockPlugin()
    : item_(service_, [this](void* hWnd) { ShowOptionsDialog(hWnd); }) {}

StockPlugin::~StockPlugin() {
    service_.Stop();
}

StockPlugin& StockPlugin::Instance() {
    static StockPlugin inst;
    return inst;
}

std::wstring StockPlugin::ResolveConfigPath() const {
    std::wstring dir = config_dir_;
    if (dir.empty() && app_ != nullptr) {
        const wchar_t* p = app_->GetPluginConfigDir();
        if (p && *p) dir = p;
    }
    if (dir.empty() && g_hModule != nullptr) {
        wchar_t path[MAX_PATH]{};
        if (GetModuleFileNameW(g_hModule, path, MAX_PATH) > 0) {
            std::wstring full(path);
            auto slash = full.find_last_of(L"\\/");
            if (slash != std::wstring::npos) dir = full.substr(0, slash);
        }
    }
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') {
        dir += L'\\';
    }
    return dir + L"TrafficMonitorStock.json";
}

void StockPlugin::EnsureStarted() {
    if (started_) return;
    started_ = true;
    service_.Start(ResolveConfigPath());
}

void StockPlugin::OnInitialize(ITrafficMonitor* pApp) {
    app_ = pApp;
    if (app_ != nullptr) {
        const wchar_t* dir = app_->GetPluginConfigDir();
        if (dir && *dir) config_dir_ = dir;
        service_.SetHostThemeColor(app_->GetThemeColor());
    }
    EnsureStarted();
}

void StockPlugin::OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data) {
    if (index == EI_CONFIG_DIR && data && *data) {
        config_dir_ = data;
        if (!started_) EnsureStarted();
    }
}

IPluginItem* StockPlugin::GetItem(int index) {
    if (index == 0) return &item_;
    return nullptr;
}

void StockPlugin::DataRequired() {
    EnsureStarted();
    if (app_ != nullptr) {
        service_.SetHostThemeColor(app_->GetThemeColor());
    }
    service_.OnTick(GetTickCount64());
    item_.AdvanceFlashPhase();
}

ITMPlugin::OptionReturn StockPlugin::ShowOptionsDialog(void* hParent) {
    EnsureStarted();
    PluginConfig current = service_.GetConfig();
    auto live_quotes = service_.GetAllDisplayQuotes();
    PluginConfig updated;
    if (OptionsDialog::Show(g_hModule, static_cast<HWND>(hParent), current, live_quotes, updated)) {
        service_.UpdateConfig(updated, true);
        return OR_OPTION_CHANGED;
    }
    return OR_OPTION_UNCHANGED;
}

const wchar_t* StockPlugin::GetInfo(PluginInfoIndex index) {
    switch (index) {
    case TMI_NAME:        return L"全球实时股票行情";
    case TMI_DESCRIPTION: return L"轻量紧凑的实时股票与全球指数任务栏插件（支持A/港/美/日/韩/台指数、单双行滚动与价格/涨跌幅预警闪烁）";
    case TMI_AUTHOR:      return L"TrafficMonitor-Stock";
    case TMI_COPYRIGHT:   return L"Copyright (C) 2026";
    case TMI_VERSION:     return L"1.1.0";
    case TMI_URL:         return L"https://github.com/zhongyang219/TrafficMonitor";
    default:              return L"";
    }
}

const wchar_t* StockPlugin::GetTooltipInfo() {
    EnsureStarted();
    tooltip_cache_ = service_.BuildTooltipText();
    return tooltip_cache_.c_str();
}

int StockPlugin::GetCommandCount() {
    return CMD_COUNT;
}

const wchar_t* StockPlugin::GetCommandName(int command_index) {
    switch (command_index) {
    case CMD_OPEN_SETTINGS:      return L"自选股与预警设置...";
    case CMD_REFRESH_NOW:        return L"立即刷新行情";
    case CMD_CYCLE_DISPLAY_MODE: return L"切换紧凑模式 (双行双股/双行单股/单行)";
    case CMD_TOGGLE_PAUSE:       return L"暂停自动滚动";
    case CMD_TOGGLE_ALERT_FLASH: return L"开启预警闪烁";
    case CMD_ACK_ALERTS:         return L"静默当前预警闪烁";
    case CMD_TOGGLE_ASHARE_ONLY: return L"仅A股开盘期间刷新";
    default:                     return nullptr;
    }
}

void StockPlugin::OnPluginCommand(int command_index, void* hWnd, void* /*para*/) {
    EnsureStarted();
    switch (command_index) {
    case CMD_OPEN_SETTINGS:
        ShowOptionsDialog(hWnd);
        break;
    case CMD_REFRESH_NOW:
        service_.RequestImmediateRefresh();
        break;
    case CMD_CYCLE_DISPLAY_MODE:
        service_.CycleDisplayMode();
        break;
    case CMD_TOGGLE_PAUSE:
        service_.TogglePauseRotation();
        break;
    case CMD_TOGGLE_ALERT_FLASH:
        service_.ToggleAlertFlash();
        break;
    case CMD_ACK_ALERTS:
        service_.AcknowledgeAlerts();
        break;
    case CMD_TOGGLE_ASHARE_ONLY:
        service_.ToggleRefreshSchedule();
        break;
    default:
        break;
    }
}

int StockPlugin::IsCommandChecked(int command_index) {
    auto cfg = service_.GetConfig();
    switch (command_index) {
    case CMD_TOGGLE_PAUSE:       return cfg.pause_rotation ? 1 : 0;
    case CMD_TOGGLE_ALERT_FLASH: return cfg.alert_flash_enabled ? 1 : 0;
    case CMD_TOGGLE_ASHARE_ONLY: return (cfg.refresh_schedule == RefreshSchedule::AShareMarketOnly) ? 1 : 0;
    default:                     return 0;
    }
}

} // namespace tmstock

extern "C" __declspec(dllexport) ITMPlugin* TMPluginGetInstance() {
    return &tmstock::StockPlugin::Instance();
}

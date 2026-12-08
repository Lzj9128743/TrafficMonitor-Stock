#pragma once

#include "PluginInterface.h"
#include "StockPluginItem.h"
#include "StockService.h"

#include <string>

namespace tmstock {

class StockPlugin : public ITMPlugin {
public:
    static StockPlugin& Instance();

    IPluginItem* GetItem(int index) override;
    void DataRequired() override;
    OptionReturn ShowOptionsDialog(void* hParent) override;
    const wchar_t* GetInfo(PluginInfoIndex index) override;
    const wchar_t* GetTooltipInfo() override;
    void OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data) override;
    int GetCommandCount() override;
    const wchar_t* GetCommandName(int command_index) override;
    void OnPluginCommand(int command_index, void* hWnd, void* para) override;
    int IsCommandChecked(int command_index) override;
    void OnInitialize(ITrafficMonitor* pApp) override;

private:
    StockPlugin();
    ~StockPlugin();

    void EnsureStarted();
    std::wstring ResolveConfigPath() const;

    ITrafficMonitor* app_ = nullptr;
    std::wstring config_dir_;
    bool started_ = false;
    StockService service_;
    StockPluginItem item_;
    std::wstring tooltip_cache_;
};

} // namespace tmstock

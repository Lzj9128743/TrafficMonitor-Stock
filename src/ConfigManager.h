#pragma once

#include "StockModels.h"
#include <string>

namespace tmstock {

class ConfigManager {
public:
    static PluginConfig CreateDefaultConfig();
    static PluginConfig Load(const std::wstring& config_path);
    static bool Save(const std::wstring& config_path, const PluginConfig& config);

    // 序列化/反序列化（便于单元测试）
    static std::string Serialize(const PluginConfig& config);
    static bool Deserialize(const std::string& json_str, PluginConfig& out_config);

    static void ClampConfig(PluginConfig& config);
};

} // namespace tmstock

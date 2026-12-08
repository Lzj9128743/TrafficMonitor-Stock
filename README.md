# TrafficMonitor 全球实时股票行情插件 (`TrafficMonitorStock`)

一款专为 **TrafficMonitor** 任务栏打造的**极简、紧凑、轻量**实时股票与全球指数监测插件（纯 C++17 原生 DLL，零外部运行时依赖）。

## 核心特性

- **全市场覆盖**：支持 **A股、港股、美股** 及 **全球主流指数**（上证、恒生、纳斯达克、日经225、韩国KOSPI、台湾加权、德国DAX、富时100等）。
- **最小空间、最高信息密度（全列表动态防截断）**：
  - **原样保留接口价格精度**，按全自选列表真实三列最大宽度动态计算槽位宽度（不截断、滚动翻页零抖动），三列（名称 / 原始价 / 涨跌幅）垂直对齐。
  - 提供 **双行双股滚动（默认）** / **双行单股极窄滚动** / **单行紧凑滚动** 3 种模式随时切换，支持右侧 **2px 极细滚动进度条** 与 **极简涨跌（可选省略 `%`）**。
- **灵活的刷新时段与预警闪烁**：
  - 支持 **全天更新** 与 **仅 A 股开盘期间刷新**（工作日北京时间 `09:15–11:32` / `12:58–15:05`，收盘后保留收盘价并自动停止预警显示）。
  - 可为每只自选股单独配置 **价格上限 / 价格下限 / 涨幅上限(%) / 跌幅下限(%)**（涨跌幅步进 `0.5%`），达到阈值在任务栏高亮闪烁提醒，支持总开关一键开关与静默当前预警。
- **双套一致的设置界面（WebView2 现代界面 + Win32 兜底）**：
  - 内置系统 Edge WebView2 现代 Fluent 设置页（静态链接、独立 STA 线程、零外部 DLL），自动跟随系统深/浅色主题；缺少 WebView2 Runtime 时自动回退选项 100% 一致的原生 Win32 弹窗。
  - 顶部带 **可折叠的实时任务栏预览条**（深/浅色切换 + 模拟预警闪烁），支持 **回车在线搜股、卡片拖拽排序、实时现价与涨跌幅预览、自定义右侧进度条颜色（跟随系统主题色 / 预设色 / 任意取色）**。

---

## 安装与使用

1. 根据你的 TrafficMonitor 主程序位数，获取对应架构的 `TrafficMonitorStock.dll`（`x64` 对应 64 位主程序，`Win32/x86` 对应 32 位主程序）。
2. 将 `TrafficMonitorStock.dll` 复制到 TrafficMonitor 安装目录下的 `plugins` 文件夹内。
3. 重启 TrafficMonitor，右键任务栏窗口 → **显示设置** → 勾选 **全球股票行情**。
4. 双击任务栏股票区域（或右键插件菜单 → **自选股与预警设置...**）即可搜索添加股票、调整显示模式与设置预警阈值。

---

## 本地构建方法（Windows / MSVC）

需安装 Visual Studio 2022（或 Build Tools，勾选「使用 C++ 的桌面开发」）及 CMake：

```powershell
# 1. 拉取 WebView2 静态 SDK（首次构建执行一次）
.\scripts\fetch_webview2.ps1

# 2. 构建 64 位 Release DLL
cmake -S . -B build-x64 -G "Visual Studio 17 2022" -A x64
cmake --build build-x64 --config Release

# 3. 运行单元测试
ctest --test-dir build-x64 -C Release --output-on-failure

# 4. 运行模拟宿主实网与 WebView2 联调
.\build-x64\Release\test_host_harness.exe .\build-x64\Release\TrafficMonitorStock.dll --ui-smoke
```

产物位于 `build-x64\Release\TrafficMonitorStock.dll`（如需 32 位版本，将 `-A x64` 改为 `-A Win32`）。

---

## 配置文件说明

插件会在 TrafficMonitor 插件配置目录下自动生成 `TrafficMonitorStock.json`，支持通过设置界面管理或手动编辑。

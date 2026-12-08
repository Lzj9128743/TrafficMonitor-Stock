cmake_minimum_required(VERSION 3.20)
project(TrafficMonitorStock VERSION 1.0.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # 启用 UTF-8 源码与执行字符集，静态链接 CRT，并在 Release 启用体积优先 + LTCG 链接瘦身
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
        $<$<COMPILE_LANGUAGE:CXX>:/W3>
        $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/Os>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/Gy>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/GL>
    )
    add_link_options(
        $<$<CONFIG:Release>:/LTCG>
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
    set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} /c65001")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_definitions(-DUNICODE -D_UNICODE -DNOMINMAX -DWIN32_LEAN_AND_MEAN)

set(CORE_SOURCES
    src/ConfigManager.cpp
    src/HttpClient.cpp
    src/QuoteProvider.cpp
    src/AlertEngine.cpp
    src/StockService.cpp
)

# 静态核心库（供插件 DLL 和单元测试共用）
add_library(stock_core STATIC ${CORE_SOURCES})
target_include_directories(stock_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/trafficmonitor
)
target_link_libraries(stock_core PUBLIC winhttp)

# 根据架构自动选择 WebView2 静态加载库（零外部 DLL 依赖）
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(WEBVIEW2_STATIC_LIB "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/x64/WebView2LoaderStatic.lib")
else()
    set(WEBVIEW2_STATIC_LIB "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/x86/WebView2LoaderStatic.lib")
endif()

# TrafficMonitor 插件 DLL
add_library(TrafficMonitorStock SHARED
    src/StockRenderer.cpp
    src/WebViewOptionsWindow.cpp
    src/OptionsDialog.cpp
    src/StockPluginItem.cpp
    src/StockPlugin.cpp
    src/StockPlugin.rc
)
target_include_directories(TrafficMonitorStock PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/trafficmonitor
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/include
)
target_link_libraries(TrafficMonitorStock PRIVATE
    stock_core
    ${WEBVIEW2_STATIC_LIB}
    user32
    gdi32
    comctl32
    comdlg32
    shell32
    ole32
    dwmapi
    advapi32
    version
)

# 明确输出文件名，便于用户直接放入 TrafficMonitor/plugins 目录
set_target_properties(TrafficMonitorStock PROPERTIES
    OUTPUT_NAME "TrafficMonitorStock"
)

# 单元测试与模拟宿主联调工具
option(BUILD_TESTS "Build unit tests and host harness" ON)
if(BUILD_TESTS)
    enable_testing()

    add_executable(test_core tests/test_core.cpp)
    target_link_libraries(test_core PRIVATE stock_core)
    add_test(NAME core_unit_tests COMMAND test_core)

    add_executable(test_host_harness tests/test_host_harness.cpp)
    target_include_directories(test_host_harness PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/trafficmonitor
    )
    target_link_libraries(test_host_harness PRIVATE user32 gdi32 ole32)
    add_dependencies(test_host_harness TrafficMonitorStock)
endif()

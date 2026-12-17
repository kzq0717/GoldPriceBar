cmake_minimum_required(VERSION 3.21)
project(GoldPriceBarLite VERSION 1.0.0 LANGUAGES CXX)

# ============================================================
# Qt6 路径预留
# ============================================================
set(QT6_ROOT_DIR "D:/InstallDir/Qt6.7/6.7.3/msvc2022_64" CACHE PATH "Path to Qt 6.7 installation")
if(QT6_ROOT_DIR)
    list(PREPEND CMAKE_PREFIX_PATH "${QT6_ROOT_DIR}")
    message(STATUS "Using Qt6 from QT6_ROOT_DIR: ${QT6_ROOT_DIR}")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 强制导出 compile_commands.json 供 clangd / VS Code IntelliSense 使用
set(CMAKE_EXPORT_COMPILE_COMMANDS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# ---------- SDK（无 Qt）----------
add_subdirectory(sdk)

find_package(Qt6 REQUIRED COMPONENTS
    Core Gui Widgets Network Charts Sql Qml Quick QuickControls2 QuickWidgets
)
qt_standard_project_setup()

set(PROJECT_SOURCES
    src/main.cpp
    src/PriceBarWindow.h src/PriceBarWindow.cpp
    src/PriceService.h src/PriceService.cpp
    src/QmlBridge.h src/QmlBridge.cpp
    src/SettingsDialog.h src/SettingsDialog.cpp
    src/ChartWindow.h src/ChartWindow.cpp
    src/HistoryCache.h src/HistoryCache.cpp
    src/AppSettings.h src/AppSettings.cpp
    src/ExtremeDatabase.h src/ExtremeDatabase.cpp
    src/Logger.h src/Logger.cpp
    src/CrashHandler.h src/CrashHandler.cpp
    src/ForecastTracker.h src/ForecastTracker.cpp
    src/SingleInstance.h src/SingleInstance.cpp
    src/UpdateChecker.h src/UpdateChecker.cpp
    src/GlobalHotkey.h src/GlobalHotkey.cpp
    src/EventCalendar.h src/EventCalendar.cpp
    src/TradingSession.h src/TradingSession.cpp
    src/SentimentService.h src/SentimentService.cpp
    src/SentimentDialog.h src/SentimentDialog.cpp
    src/ForecastService.h src/ForecastService.cpp
    src/AgentService.h src/AgentService.cpp
    src/AgentAiService.h src/AgentAiService.cpp
    src/PublishService.h src/PublishService.cpp
)

qt_add_executable(${PROJECT_NAME}
    ${PROJECT_SOURCES}
    resources/resources.qrc
)

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    goldsdk
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Charts Qt6::Sql
    Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::QuickWidgets
)

if(WIN32)
    set_target_properties(${PROJECT_NAME} PROPERTIES WIN32_EXECUTABLE TRUE)
    target_link_libraries(${PROJECT_NAME} PRIVATE dbghelp)
endif()

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE /utf-8 /FS)
    # /FS: 并行编译时串行写 PDB，避免 C1090
endif()


include(GNUInstallDirs)
install(TARGETS ${PROJECT_NAME}
    BUNDLE  DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# 自动同步 compile_commands.json 到 build 目录和项目根目录，确保各类编辑器和 LSP 工具无缝发现
if(CMAKE_EXPORT_COMPILE_COMMANDS)
    add_custom_target(sync_compile_commands ALL
        ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_BINARY_DIR}/compile_commands.json"
            "${CMAKE_SOURCE_DIR}/build/compile_commands.json"
        COMMENT "Syncing compile_commands.json to build/"
    )
endif()

if(GOLDSDK_BUILD_TESTS)
    enable_testing()
    add_executable(goldbar_test_agent
        tests/test_agent_service.cpp
        src/AgentService.h src/AgentService.cpp
        src/AgentAiService.h src/AgentAiService.cpp
        src/AppSettings.h src/AppSettings.cpp
        src/Logger.h src/Logger.cpp
    )
    target_include_directories(goldbar_test_agent PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(goldbar_test_agent PRIVATE
        GOLDBAR_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_link_libraries(goldbar_test_agent PRIVATE
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Sql Qt6::Qml Qt6::Quick Qt6::QuickControls2
    )
    target_compile_features(goldbar_test_agent PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(goldbar_test_agent PRIVATE /utf-8 /FS)
    endif()
    add_test(NAME goldbar_test_agent COMMAND goldbar_test_agent)

    add_executable(goldbar_test_publish
        tests/test_publish_service.cpp
        src/PublishService.h src/PublishService.cpp
        src/AgentService.h src/AgentService.cpp
        src/AgentAiService.h src/AgentAiService.cpp
        src/AppSettings.h src/AppSettings.cpp
        src/Logger.h src/Logger.cpp
    )
    target_include_directories(goldbar_test_publish PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(goldbar_test_publish PRIVATE
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Sql
    )
    target_compile_features(goldbar_test_publish PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(goldbar_test_publish PRIVATE /utf-8 /FS)
    endif()
    add_test(NAME goldbar_test_publish COMMAND goldbar_test_publish)

    add_executable(goldbar_test_pnl
        tests/test_position_pnl.cpp
        src/AppSettings.h src/AppSettings.cpp
    )
    target_include_directories(goldbar_test_pnl PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(goldbar_test_pnl PRIVATE
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
    )
    target_compile_features(goldbar_test_pnl PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(goldbar_test_pnl PRIVATE /utf-8 /FS)
    endif()
    add_test(NAME goldbar_test_pnl COMMAND goldbar_test_pnl)

    add_executable(goldbar_test_price_service
        tests/test_price_service.cpp
        src/PriceService.h src/PriceService.cpp
        src/AppSettings.h src/AppSettings.cpp
        src/HistoryCache.h src/HistoryCache.cpp
        src/ExtremeDatabase.h src/ExtremeDatabase.cpp
        src/Logger.h src/Logger.cpp
    )
    target_include_directories(goldbar_test_price_service PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include
    )
    target_compile_definitions(goldbar_test_price_service PRIVATE
        GOLDBAR_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_link_libraries(goldbar_test_price_service PRIVATE
        goldsdk
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Sql Qt6::Qml Qt6::Quick Qt6::QuickControls2
    )
    target_compile_features(goldbar_test_price_service PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(goldbar_test_price_service PRIVATE /utf-8 /FS)
    endif()
    add_test(NAME goldbar_test_price_service COMMAND goldbar_test_price_service)
endif()

message(STATUS "Project: ${PROJECT_NAME} v${PROJECT_VERSION} (UI+GoldSdk)")
message(STATUS "Qt6 version: ${Qt6_VERSION}")

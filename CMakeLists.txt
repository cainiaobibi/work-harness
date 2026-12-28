cmake_minimum_required(VERSION 3.21)
project(AgentFlowHarness VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network Sql Svg)

set(CORE_SOURCES
    src/core/Models.h
    src/core/Models.cpp
    src/core/SecurityUtils.h
    src/core/SecurityUtils.cpp
    src/core/PromptCompiler.h
    src/core/PromptCompiler.cpp
    src/core/Storage.h
    src/core/Storage.cpp
    src/core/Templates.h
    src/core/Templates.cpp
    src/core/LlmClient.h
    src/core/LlmClient.cpp
    src/core/CodexPatch.h
    src/core/CodexPatch.cpp
    src/core/CodexTools.h
    src/core/CodexTools.cpp
    src/core/ToolLibrary.h
    src/core/ToolLibrary.cpp
    src/core/McpClient.h
    src/core/McpClient.cpp
    src/core/PluginManager.h
    src/core/PluginManager.cpp
    src/core/ExtensionInstaller.h
    src/core/ExtensionInstaller.cpp
    src/core/CloudSync.h
    src/core/CloudSync.cpp
    src/core/ComputerUse.h
    src/core/ComputerUse.cpp
    src/core/ContextEngine.h
    src/core/ContextEngine.cpp
    src/core/DefaultAgentEngine.h
    src/core/DefaultAgentEngine.cpp
    src/core/ExecutionEngine.h
    src/core/ExecutionEngine.cpp
    src/core/PluginExporter.h
    src/core/PluginExporter.cpp
    src/core/AiArchitect.h
    src/core/AiArchitect.cpp
    src/core/LocalBridge.h
    src/core/LocalBridge.cpp
)

set(UI_SOURCES
    src/ui/Theme.h
    src/ui/VectorIcons.h
    src/ui/VectorIcons.cpp
    src/ui/CleanMenu.h
    src/ui/CleanMenu.cpp
    src/ui/MarkdownView.h
    src/ui/MarkdownView.cpp
    src/ui/CanvasItems.h
    src/ui/CanvasItems.cpp
    src/ui/InfiniteCanvasView.h
    src/ui/InfiniteCanvasView.cpp
    src/ui/InspectorPanel.h
    src/ui/InspectorPanel.cpp
    src/ui/SidebarPanel.h
    src/ui/SidebarPanel.cpp
    src/ui/AiCopilotPane.h
    src/ui/AiCopilotPane.cpp
    src/ui/AgentStorePage.h
    src/ui/AgentStorePage.cpp
    src/ui/ToolLibraryPage.h
    src/ui/ToolLibraryPage.cpp
    src/ui/PluginsPage.h
    src/ui/PluginsPage.cpp
    src/ui/FileViewerPane.h
    src/ui/FileViewerPane.cpp
    src/ui/WorkbenchPane.h
    src/ui/WorkbenchPane.cpp
    src/ui/Dialogs.h
    src/ui/Dialogs.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
)

set(APP_RESOURCES)
if (WIN32)
    list(APPEND APP_RESOURCES src/app.rc)
endif()

qt_add_executable(AgentFlowHarness
    WIN32
    src/main.cpp
    ${CORE_SOURCES}
    ${UI_SOURCES}
    ${APP_RESOURCES}
)

target_include_directories(AgentFlowHarness PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/assets
)

target_link_libraries(AgentFlowHarness PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    Qt6::Sql
    Qt6::Svg
)

if (WIN32)
    target_link_libraries(AgentFlowHarness PRIVATE psapi crypt32 advapi32)
endif()

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(AgentFlowHarness PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

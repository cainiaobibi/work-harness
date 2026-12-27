# Work Harness · AgentFlowHarness

原生 **C++20 + Qt 6.8.1（Widgets / QGraphicsView / Network / SQLite）** 打造的桌面端自主 Agent Harness 与可视化多智能体工作流平台——**零 Electron、零 Node/Python 运行时依赖**，秒启低内存，开箱即用。

> 📦 **直接下载 Windows 预编译版本**：前往本仓库 [Releases](https://github.com/cainiaobibi/work-harness/releases) 页面下载单文件安装版 `AgentFlowHarness-v1.0.0-Win64-Setup.exe` 或绿色免安装便携版 `AgentFlowHarness-v1.0.0-Win64-Portable.zip`。

---

## 核心特性

1. **Codex 级桌面交互 + 按需展开可视化画布**
   - 默认干净两栏工作台（项目与会话侧栏 + 居中对话与流式执行日志），随时一键展开右侧**工作区文件查看器（`Ctrl+E`）**或**60fps 无限智能体画布（`Ctrl+\`）**。
   - 内置 7 节点「默认智能体 · 核心循环」实时可视化，支持节点高亮、连线流转与逐节点运行日志回放；完整支持深色 / 浅色双主题切换。

2. **零历史大模型「旁侧监工」长任务续航（不设死板轮次墙）**
   - 正常多步推进默认不限轮数（`maxToolRounds = 0`）；
   - 当探针检测到连续超时、连续失败或同类命令骨架反复打转（以及每 15 轮巡检）时，唤起独立零历史旁侧监工裁决 `continue` / `steer`（注入纠偏）/ `ask_user` / `abort_spin`（拦截空转）。

3. **独立零预载「工具库」（按需自查供给）**
   - 15 项内置能力工具（文件读写、四级模糊多文件 `apply_patch`、PowerShell 终端、多源 `web_search` / `web_fetch`、常驻热 CDP AI 浏览器 `browser_inspect`、桌面视控 `computer_use`、隔离子智能体 `spawn_subagent`、无损展开 `unfold_turn` 等）与 SQLite 自定义 CLI/HTTP 工具完全独立解耦、启动零预载。
   - 运行时仅暴露协议原语 `search_tools` 与 `ask_user`，智能体按需查询并动态激活；若滥用 `shell_command` 读写文件或抓网页，Harness 会自动发出解耦引导提示。
   - 支持在工具库内配置 Tavily / Serper / Brave / SearXNG 联网搜索后端及可选代理地址。

4. **三合一通用上下文自管理引擎（Self-Context + REMORY 残差压缩）**
   - 可编辑工作图 `<graph>` + 整轮可逆折叠与 `unfold_turn` 无损展开；
   - 两阶段残差压缩（阶段 1 骨架摘要含失败路径与前提复核 + 阶段 2 `Full − Summary` 残差补漏，`8192` token 预算防截断），自动同步工作图检查点并沉淀已验证环境事实至跨会话 `project_memories`。

5. **企业级安全护栏与本地桥接**
   - **命令级 L0 / L1 / L2 安全分级**：L0 只读安全放行，L1 工作区读写按策略放行，L2 系统高危操作（UAC `-Verb RunAs`、`HKLM:` 注册表、`pnputil`/强刷驱动、`schtasks`、`fastboot flash/oem unlock`、`irm | iex` 等）强制每次人工审批且不可绕过。
   - **Windows DPAPI 静态加密**：`providers.api_key` 及搜索密钥通过 `CryptProtectData` 加密落盘，告别明文存储。
   - **全功能 Local Bridge / MCP 控制面（`127.0.0.1:47890` · 31 项 MCP 工具）**：通过 [bridge/agentflow_bridge.py](bridge/agentflow_bridge.py) 强制 UTF-8（免疫 Windows GBK 崩溃）且强制绕过系统代理，完整暴露健康检查、UI 控制、全局设置、项目/线程管理、发送任务、响应 `ask_user`/L2 审批/监工卡点、紧急急停、无损轮次与残差压缩、项目记忆、画布 CRUD / Patch / 自动排版 / 导出插件、0-Token 审计与一键修复、工具库策略与工具直测、MCP 连接及模型 Provider 全能力。

---

## 目录结构

```text
├── CMakeLists.txt             # CMake 3.21+ / C++20 / Qt 6.8 构建配置
├── build.ps1                  # 一键编译并收集 Qt 运行时到 dist/
├── release.ps1                # 一键打包纯净 Setup.exe、Portable.zip 与 SHA256SUMS.txt
├── assets/                    # 应用图标与内置封面资源
├── bridge/agentflow_bridge.py # 零依赖本地桥接 CLI 与 stdio MCP Server
└── src/
    ├── main.cpp               # 应用入口、--self-test-tools 自检与视觉 QA 钩子
    ├── installer_stub.cpp     # 原生 Win32 零依赖单文件自解压安装器
    ├── core/                  # 引擎、上下文管理、工具库、安全分级、SQLite/DPAPI、本地桥接
    └── ui/                    # 主窗口、对话流、无限画布、文件查看器、智能体库与工具库界面
```

---

## 本地构建与自检（Windows / MinGW64 + Qt 6.8）

```powershell
# 1. 编译至 dist\AgentFlowHarness.exe
powershell -ExecutionPolicy Bypass -File build.ps1

# 2. 运行全套确定性自动化自检（49 项覆盖安全分级、监工、DPAPI、上下文压缩与热 CDP 浏览器）
.\dist\AgentFlowHarness.exe --self-test-tools selftest_report.txt

# 3. 构建洁净单文件安装版 EXE 与绿色便携版 ZIP（输出至 release\，自动排除本地 data\）
powershell -ExecutionPolicy Bypass -File release.ps1 -Version v1.0.0
```

#include "core/Templates.h"

namespace af {

std::vector<WorkflowRecord> starterTemplates() {
    std::vector<WorkflowRecord> list;

    // ==================== Template 1: Exact 4-Node Monochrome Triangular Decision Loop ====================
    {
        WorkflowRecord wf;
        wf.id = "tpl_triangular_critic";
        wf.name = "三角裁决闭环";
        wf.description = "总控裁决发起调度 → 思考型 Agent 产出并剥离思考单送审 → 零历史伴生红队对抗 → 结果回主控裁决（重派或通过）。";

        NodeSpec nMaster = createDefaultNode(NodeType::Orchestrator, QPointF(340, 120));
        nMaster.id = "n_master";
        nMaster.agentSlug = "master-orchestrator";
        nMaster.label = "总控裁决";
        nMaster.description = "调度与裁决";
        nMaster.defaultInput = "设计一份逻辑严密、经得起挑刺的高质量行动方案（明确因果、成本与边界）。";

        NodeSpec nOut = createDefaultNode(NodeType::Output, QPointF(730, 120));
        nOut.id = "n_output";
        nOut.label = "终稿输出";
        nOut.description = "交付";

        NodeSpec nProd = createDefaultNode(NodeType::Agent, QPointF(170, 340));
        nProd.id = "n_producer";
        nProd.agentSlug = "thinking-producer";
        nProd.label = "思考型 Agent";
        nProd.description = "内容产出";

        NodeSpec nCritic = createDefaultNode(NodeType::Critic, QPointF(530, 340));
        nCritic.id = "n_critic";
        nCritic.agentSlug = "companion-red-team";
        nCritic.label = "伴生红队";
        nCritic.description = "零历史审校";
        nCritic.sandboxRejectRounds = 1;

        wf.graph.nodes = {nMaster, nProd, nCritic, nOut};
        wf.graph.wires = {
            {"w_m_p", "n_master", "dispatch", "n_producer", "in", {"调度", "", false, "===交付===", false, "", "", "请按要求完成思考并交付纯净成果："}},
            {"w_p_c", "n_producer", "out", "n_critic", "in", {"送审", "", true, "===交付===", true, "", "", ""}},
            {"w_c_m", "n_critic", "verdict", "n_master", "in", {"结果回主控", "", false, "===交付===", false, "", "rewrite_example", ""}},
            {"w_m_o", "n_master", "pass", "n_output", "in", {"通过", "", false, "===交付===", false, "", "", ""}},
        };
        list.push_back(std::move(wf));
    }

    // ==================== Template 2: Loop + Check + Human Approval ====================
    {
        WorkflowRecord wf;
        wf.id = "tpl_loop_pipeline";
        wf.name = "循环迭代与审批流";
        wf.description = "循环遍历 1..N → 分段执行 → 确定性规则校验 → 人工审批 → 终稿输出。";

        NodeSpec nLoop = createDefaultNode(NodeType::Loop, QPointF(120, 220));
        nLoop.id = "l_loop";
        nLoop.label = "循环迭代";
        nLoop.description = "逐项推进";
        nLoop.loopCount = 2;

        NodeSpec nWorker = createDefaultNode(NodeType::Agent, QPointF(450, 95));
        nWorker.id = "l_worker";
        nWorker.agentSlug = "step-executor";
        nWorker.label = "分段执行";
        nWorker.description = "单项产出";

        NodeSpec nTool = createDefaultNode(NodeType::Tool, QPointF(450, 340));
        nTool.id = "l_tool";
        nTool.label = "规则校验";
        nTool.description = "0-Token 安检";
        nTool.minChars = 10;
        nTool.maxChars = 6000;

        NodeSpec nHuman = createDefaultNode(NodeType::HumanGate, QPointF(780, 340));
        nHuman.id = "l_human";
        nHuman.label = "人工审批";
        nHuman.description = "确认放行";
        nHuman.sandboxAutoApprove = false;

        NodeSpec nOut = createDefaultNode(NodeType::Output, QPointF(1090, 340));
        nOut.id = "l_out";
        nOut.label = "终稿输出";
        nOut.description = "汇总交付";

        wf.graph.nodes = {nLoop, nWorker, nTool, nHuman, nOut};
        wf.graph.wires = {
            {"lw1", "l_loop", "body", "l_worker", "in", {"当前项", "", false, "===交付===", false, "", "", ""}},
            {"lw2", "l_worker", "out", "l_loop", "in", {"回填继续", "", true, "===交付===", false, "", "", ""}},
            {"lw3", "l_loop", "done", "l_tool", "in", {"完成汇总", "", false, "===交付===", false, "", "", ""}},
            {"lw4", "l_tool", "pass", "l_human", "in", {"校验通过", "", false, "===交付===", false, "", "", ""}},
            {"lw5", "l_human", "approve", "l_out", "in", {"放行", "", false, "===交付===", false, "", "", ""}},
        };
        list.push_back(std::move(wf));
    }

    // ==================== Template 3: Blank Canvas ====================
    {
        WorkflowRecord wf;
        wf.id = "tpl_blank";
        wf.name = "空白画布";
        wf.description = "点击左上角 + 自由添加节点与连线。";

        NodeSpec nStart = createDefaultNode(NodeType::Start, QPointF(220, 220));
        nStart.id = "b_start";
        nStart.label = "开始";
        nStart.description = "任务入口";
        NodeSpec nOut = createDefaultNode(NodeType::Output, QPointF(620, 220));
        nOut.id = "b_out";
        nOut.label = "终稿输出";
        nOut.description = "交付";

        wf.graph.nodes = {nStart, nOut};
        list.push_back(std::move(wf));
    }

    return list;
}

WorkflowRecord defaultAgentLoopBlueprint() {
    WorkflowRecord wf;
    wf.id = "builtin_default_agent";
    wf.name = "默认智能体 · 核心循环";
    wf.description = "内置 Codex 默认智能体的真实实时运行回路：上下文自管理（Self-Context + 残差压缩）⇄ 主模型流式推理 ⇄ 独立工具库按需自查 ⇄ 零历史旁侧监工（拦截空转不限正常推进）+ 安全审批与协同 → 终稿交付。";

    NodeSpec nCtx = createDefaultNode(NodeType::Start, QPointF(110, 260));
    nCtx.id = "da_ctx";
    nCtx.label = "上下文装配";
    nCtx.description = "Self-Context · 记忆";
    nCtx.promptMode = "raw";
    nCtx.blocks.clear();
    nCtx.defaultInput = "加载工作图 <graph>、SQLite 无损轮次、跨会话项目记忆与 AGENTS.md；≥55% 自动软折叠旧轮次。";

    NodeSpec nBrain = createDefaultNode(NodeType::Orchestrator, QPointF(460, 260));
    nBrain.id = "da_brain";
    nBrain.agentSlug = "codex-default-agent";
    nBrain.label = "主模型推理";
    nBrain.description = "流式思考与决策";
    nBrain.maxRetries = 0; // Unlimited for genuine progress; governed dynamically by da_supervisor
    nBrain.promptMode = "raw";
    nBrain.blocks.clear();
    nBrain.rawPrompt = "实时执行 SSE 流式推理，解析 <graph> 工作图与 fold/unfold 指令，自主决策按需查询工具库、向用户提问（ask_user）还是交付最终成果。";

    NodeSpec nOut = createDefaultNode(NodeType::Output, QPointF(810, 260));
    nOut.id = "da_out";
    nOut.label = "终稿交付";
    nOut.description = "Markdown · 实况图";
    nOut.blocks.clear();

    NodeSpec nCompact = createDefaultNode(NodeType::Loop, QPointF(285, 65));
    nCompact.id = "da_compact";
    nCompact.label = "两阶段残差压缩";
    nCompact.description = "摘要 + Full−Summary";
    nCompact.promptMode = "raw";
    nCompact.blocks.clear();
    nCompact.rawPrompt = "上下文达 80% 安全水位或收到 /compact 时触发：阶段 1 生成骨架摘要、失败尝试清单与前提复核，阶段 2 对照原始历史抽取精确残差与已验证环境事实并同步工作图及项目记忆。";

    NodeSpec nTools = createDefaultNode(NodeType::Tool, QPointF(460, 455));
    nTools.id = "da_tools";
    nTools.label = "工具执行沙盒";
    nTools.description = "独立工具库按需自查";
    nTools.toolMode = "native_tools";
    nTools.promptMode = "raw";
    nTools.blocks.clear();
    nTools.rawPrompt = "通过零预载独立工具库按需自查（search_tools）与命令级 L0/L1/L2 安全策略执行：文件读写、精准补丁、终端、联网搜索/抓取、热 CDP AI 浏览器、桌面视控、隔离子智能体、无损展开及自定义工具。";

    NodeSpec nSup = createDefaultNode(NodeType::Critic, QPointF(285, 645));
    nSup.id = "da_supervisor";
    nSup.agentSlug = "sidecar-loop-supervisor";
    nSup.label = "旁侧监工";
    nSup.description = "零历史空转拦截";
    nSup.zeroHistory = true;
    nSup.promptMode = "raw";
    nSup.blocks.clear();
    nSup.rawPrompt = "独立零历史旁侧监工：正常推进零干扰、不设死板轮数上限；仅当检测到连续超时/失败、命令骨架反复打转或每 15 轮进展巡检时介入，裁决放行（continue）、注入纠偏（steer）、转人工协同（ask_user）或终止空转（abort_spin）。";

    NodeSpec nGate = createDefaultNode(NodeType::HumanGate, QPointF(810, 455));
    nGate.id = "da_gate";
    nGate.label = "安全审批与协同";
    nGate.description = "L2 高危拦截 · ask_user";
    nGate.blocks.clear();
    nGate.gatePrompt = "拦截 L2 系统级高危操作（UAC 提权/注册表/强刷驱动/刷机命令）、响应智能体主动 ask_user 提问或旁侧监工空转介入，等待用户在对话流内联确认。";

    wf.graph.nodes = {nCtx, nBrain, nOut, nCompact, nTools, nSup, nGate};
    wf.graph.wires = {
        {"w_da_ctx_brain",   "da_ctx",        "out",      "da_brain",      "in", {"组装上下文",     "", false, "", false, "", "", ""}},
        {"w_da_ctx_cmp",     "da_ctx",        "out",      "da_compact",    "in", {"≥80% 触发压缩",  "", false, "", false, "", "", ""}},
        {"w_da_cmp_brain",   "da_compact",    "done",     "da_brain",      "in", {"残差检查点",     "", false, "", false, "", "", ""}},
        {"w_da_brain_tools", "da_brain",      "dispatch", "da_tools",      "in", {"调用工具",       "", false, "", false, "", "", ""}},
        {"w_da_tools_gate",  "da_tools",      "fail",     "da_gate",       "in", {"L2 审批/提问",   "", false, "", false, "", "", ""}},
        {"w_da_gate_tools",  "da_gate",       "approve",  "da_tools",      "in", {"授权/回复继续",  "", false, "", false, "", "", ""}},
        {"w_da_tools_sup",   "da_tools",      "pass",     "da_supervisor", "in", {"停滞/巡检信号",  "", false, "", true,  "", "", ""}},
        {"w_da_sup_brain",   "da_supervisor", "verdict",  "da_brain",      "in", {"监工纠偏",       "", false, "", false, "", "rewrite_example", ""}},
        {"w_da_sup_gate",    "da_supervisor", "verdict",  "da_gate",       "in", {"空转拦截/求助",  "", false, "", false, "", "rewrite_example", ""}},
        {"w_da_tools_ctx",   "da_tools",      "pass",     "da_ctx",        "in", {"结果入库·下轮",  "", false, "", false, "", "", ""}},
        {"w_da_brain_out",   "da_brain",      "pass",     "da_out",        "in", {"任务完成",       "", false, "", false, "", "", ""}},
    };
    return wf;
}

std::vector<MarketplaceExpert> marketplaceExperts() {
    std::vector<MarketplaceExpert> list;

    // Only the real built-in official agent belongs in the default store catalog.
    // Additional commercial/store agents come exclusively from real store packages
    // (data/store/*.json) or a user-configured real remote store registry URL.
    MarketplaceExpert defEx;
    defEx.sourceType = "官方内置";
    defEx.category = "官方内置";
    defEx.roleType = "内置旗舰";
    defEx.coverAsset = "cover_core.png";
    defEx.shortPitch = "内置 Codex 实时闭环：上下文自管理、残差压缩与 15 项原生工具";
    defEx.priceCents = 0;
    defEx.isOfficial = true;
    defEx.isBuiltIn = true;
    defEx.pastelTintHex = "#E4F1FD";
    defEx.tags = {"上下文自管理", "15 项原生工具", "联网与浏览器"};
    defEx.workflow = defaultAgentLoopBlueprint();
    list.push_back(std::move(defEx));

    return list;
}

} // namespace af

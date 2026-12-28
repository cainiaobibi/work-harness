#!/usr/bin/env python3
"""
AgentFlow Harness Local Bridge CLI & Zero-Dependency Full-Surface MCP Server (v2.2.0).

Exposes 100% of AgentFlowHarness desktop capabilities over stdio MCP (JSON-RPC 2.0)
and CLI against the local loopback HTTP bridge (default http://127.0.0.1:47890):
  - System Health, Live UI Control (theme/canvas/files/open-file/views), Settings
  - Projects & Workspaces CRUD
  - Threads, Conversation Messages, Send Tasks, Pending Gate/ask_user/Supervisor Reply, Emergency Stop
  - Self-Context Working Graph, Lossless Turns, 2-Stage Residual Compaction, Project Memories
  - Visual Multi-Agent Workflows/Canvas CRUD, GraphPatch, Auto-Layout, Undo/Redo, Plugin Export,
    0-Token Static Audit & Auto-Fix, Workflow Runs & Trace Inspection
  - Standalone Zero-Preload Tool Library (built-ins, custom CLI/HTTP tools, direct tool test,
    MCP server connections, local Skills) & LLM Providers (DPAPI-protected, redacted reads, live test)

Hardening built-in for Windows MCP clients:
  - Forces UTF-8 on stdin/stdout/stderr regardless of Windows GBK/cp936 console codepage
  - Strictly bypasses system/global HTTP proxies for 127.0.0.1 loopback requests
  - Implements MCP `ping` heartbeat, `notifications/*`, per-request exception isolation (-32603),
    `isError: true` on backend errors, and generous async timeouts
"""

from __future__ import annotations

import argparse
import io
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
from typing import Any

DEFAULT_PORT = int(os.environ.get("AGENTFLOW_PORT", "47890"))
BRIDGE_VERSION = "2.2.0"


def _force_utf8_stdio() -> None:
    """Guarantee strict UTF-8 stdio even on Windows GBK/cp936 without PYTHONUTF8=1."""
    for name in ("stdin", "stdout", "stderr"):
        stream = getattr(sys, name, None)
        if stream is None:
            continue
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            try:
                buf = getattr(stream, "buffer", None)
                if buf is not None:
                    setattr(sys, name, io.TextIOWrapper(buf, encoding="utf-8", errors="replace"))
            except Exception:
                pass


_force_utf8_stdio()

# Dedicated proxy-free opener so global Windows HTTP/SOCKS proxies NEVER hijack 127.0.0.1 loopback calls
_NO_PROXY_OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def _enc_seg(value: str, default: str = "active") -> str:
    s = (value or "").strip() or default
    return urllib.parse.quote(s, safe="")


def _token_file_path(port: int) -> str:
    if os.name == "nt":
        base = os.environ.get("LOCALAPPDATA", "").strip()
        if not base:
            base = os.path.join(os.path.expanduser("~"), "AppData", "Local")
        return os.path.join(base, "AgentFlowHarness", f"bridge_token_{port}")
    return os.path.join(os.path.expanduser("~"), ".agentflow", f"bridge_token_{port}")


_TOKEN_CACHE: dict[int, str] = {}


def _load_bridge_token(port: int, force_reload: bool = False) -> str:
    env_tok = os.environ.get("AGENTFLOW_BRIDGE_TOKEN", "").strip()
    if env_tok:
        return env_tok
    if not force_reload and port in _TOKEN_CACHE and _TOKEN_CACHE[port]:
        return _TOKEN_CACHE[port]
    path = _token_file_path(port)
    try:
        with open(path, "r", encoding="utf-8") as f:
            tok = f.read().strip()
            if tok:
                _TOKEN_CACHE[port] = tok
                return tok
    except Exception:
        pass
    return _TOKEN_CACHE.get(port, "")


def call_bridge(
    method: str,
    path: str,
    payload: dict[str, Any] | None = None,
    port: int = DEFAULT_PORT,
    timeout: float = 30.0,
) -> dict[str, Any]:
    url = f"http://127.0.0.1:{port}{path}"
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8") if payload is not None else None

    for attempt in range(2):
        tok = _load_bridge_token(port, force_reload=(attempt > 0))
        headers: dict[str, str] = {}
        if data is not None:
            headers["Content-Type"] = "application/json; charset=utf-8"
        if tok:
            headers["X-AgentFlow-Token"] = tok
        req = urllib.request.Request(url, data=data, headers=headers, method=method.upper())
        try:
            with _NO_PROXY_OPENER.open(req, timeout=timeout) as resp:
                raw = resp.read().decode("utf-8", errors="replace")
                return json.loads(raw) if raw.strip() else {"ok": True}
        except urllib.error.HTTPError as e:
            if e.code == 401 and attempt == 0 and not os.environ.get("AGENTFLOW_BRIDGE_TOKEN", "").strip():
                # Harness may have restarted and rotated its local session token; reload once seamlessly
                _TOKEN_CACHE.pop(port, None)
                continue
            raw = e.read().decode("utf-8", errors="replace")
            try:
                parsed = json.loads(raw)
                if isinstance(parsed, dict):
                    parsed.setdefault("ok", False)
                    parsed.setdefault("httpStatus", e.code)
                    return parsed
            except Exception:
                pass
            return {"ok": False, "httpStatus": e.code, "error": f"HTTP {e.code}: {raw}"}
        except Exception as e:
            return {"ok": False, "error": f"无法连接 AgentFlowHarness 本地桥接 ({url}): {e}"}
    return {"ok": False, "error": "本地桥接鉴权失败（HTTP 401），请确认 AgentFlowHarness 正在运行且 Token 文件可读。"}


# ==================== Full-Surface MCP Tool Catalog (31 Tools) ====================

MCP_TOOLS: list[dict[str, Any]] = [
    # --- 1. System, UI & Settings ---
    {
        "name": "agentflow_health",
        "description": "Check AgentFlowHarness connection status, version, active project/thread/workflow, open panels (canvas/files/view), running engine state, pending approval flag, and memory usage.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_ui_control",
        "description": "Control the live desktop UI: toggle dark/light theme, open/close the visual workflow canvas or right-side file viewer, open a specific workspace file (at line number), switch main page (chat | agent_store | tool_library | plugins), or select a canvas node.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "darkMode": {"type": "boolean", "description": "Set dark mode (true) or light mode (false)."},
                "view": {"type": "string", "enum": ["chat", "agent_store", "tool_library", "plugins"], "description": "Switch main workspace page."},
                "pluginId": {"type": "string", "description": "Optional plugin ID to focus in the detail sheet when view='plugins'."},
                "canvasOpen": {"type": "boolean", "description": "Open or close the right-side visual workflow canvas."},
                "filesOpen": {"type": "boolean", "description": "Open or close the right-side file viewer."},
                "openFile": {"type": "string", "description": "Workspace-relative or absolute path of a file to open in the right-side viewer."},
                "line": {"type": "integer", "description": "Optional 1-indexed line number to jump to when opening a file."},
                "selectNode": {"type": "string", "description": "Node ID to focus and inspect on the canvas."},
            },
        },
    },
    {
        "name": "agentflow_get_settings",
        "description": "Read global Harness settings (approval policy, context window budget, max tool rounds, Sidecar Supervisor flag, AI driver/model, bridge port, web proxy, and whether Tavily/Serper/Brave keys are configured without exposing secrets).",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_update_settings",
        "description": "Update global Harness settings: approvalPolicy (auto|ask|readonly), contextWindowTokens, maxToolRounds (0=unlimited), enableSupervisor, darkMode, aiDriver (api|cli), providerId, modelOverride, cliCommand, webProxyUrl, webSearchSearxngUrl, or DPAPI-encrypted search keys.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "approvalPolicy": {"type": "string", "enum": ["auto", "ask", "readonly"]},
                "contextWindowTokens": {"type": "integer"},
                "maxToolRounds": {"type": "integer", "description": "0 = unlimited for genuine progress (governed by Sidecar Supervisor)."},
                "enableSupervisor": {"type": "boolean"},
                "supervisorProviderId": {"type": "string", "description": "Optional independent stronger Provider ID for Sidecar Supervisor ('' = follow main provider)."},
                "supervisorModelOverride": {"type": "string", "description": "Optional model override for Sidecar Supervisor."},
                "darkMode": {"type": "boolean"},
                "aiDriver": {"type": "string", "enum": ["api", "cli"]},
                "providerId": {"type": "string"},
                "modelOverride": {"type": "string"},
                "cliCommand": {"type": "string"},
                "webProxyUrl": {"type": "string", "description": "External proxy for web_search/web_fetch: '' or 'system' (auto-follow Windows proxy), 'direct' (no proxy), or 'http://host:port' / 'socks5://host:port'."},
                "webSearchSearxngUrl": {"type": "string"},
                "webSearchTavilyKey": {"type": "string"},
                "webSearchSerperKey": {"type": "string"},
                "webSearchBraveKey": {"type": "string"},
            },
        },
    },

    # --- 2. Projects & Workspaces ---
    {
        "name": "agentflow_list_projects",
        "description": "List all projects, their bound workspace directories, and which project is currently active.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_manage_project",
        "description": "Create, rename, bind workspace directory, or delete a project.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["create", "rename", "set_workspace", "delete"]},
                "id": {"type": "string", "description": "Target project ID (defaults to active project for rename/set_workspace)."},
                "name": {"type": "string", "description": "Project name (for create/rename)."},
                "workspacePath": {"type": "string", "description": "Existing local directory path (for create/set_workspace)."},
                "switchTo": {"type": "boolean", "description": "When creating a project, also open a fresh thread inside it."},
            },
            "required": ["action"],
        },
    },

    # --- 3. Threads, Conversation, Execution & Interactive Gates ---
    {
        "name": "agentflow_list_threads",
        "description": "List conversation threads (optionally filtered by projectId) and show which thread is active.",
        "inputSchema": {
            "type": "object",
            "properties": {"projectId": {"type": "string", "description": "Optional project ID filter."}},
        },
    },
    {
        "name": "agentflow_manage_thread",
        "description": "Create, switch to, rename, change bound agent/workflow, change run mode (sandbox|local|dry_run), clear messages, or delete a thread.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["create", "switch", "rename", "set_agent", "set_run_mode", "clear_messages", "delete"]},
                "id": {"type": "string", "description": "Thread ID or 'active'."},
                "projectId": {"type": "string", "description": "Target project ID when creating a thread."},
                "title": {"type": "string", "description": "Thread title (create/rename)."},
                "workflowId": {"type": "string", "description": "Custom workflow ID, or '' / 'builtin_default_agent' for Default Codex Agent."},
                "runMode": {"type": "string", "enum": ["sandbox", "local", "dry_run"]},
                "switchTo": {"type": "boolean", "default": True},
            },
            "required": ["action"],
        },
    },
    {
        "name": "agentflow_get_active_thread",
        "description": "Inspect the active thread's live runtime state: running engine, waitingApproval flag, full pendingGate payload (approval/ask_user/supervisor question & options), round count, elapsed seconds, context telemetry, and recent tool steps.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_get_thread_messages",
        "description": "Read conversation messages (user prompts, assistant replies, tool run cards, system milestones) from a thread.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "thread_id": {"type": "string", "default": "active"},
                "limit": {"type": "integer", "default": 50},
            },
        },
    },
    {
        "name": "agentflow_send_message",
        "description": "Send a user prompt/task to the active or target thread (executes Default Codex Agent or the thread's bound custom workflow asynchronously). Use agentflow_get_active_thread to monitor progress.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "thread_id": {"type": "string", "default": "active"},
                "text": {"type": "string", "description": "User prompt or task instruction."},
                "runMode": {"type": "string", "enum": ["sandbox", "local", "dry_run"], "description": "Optional execution environment override."},
                "attachedFiles": {"type": "array", "items": {"type": "string"}, "description": "Optional list of file/image paths to attach."},
                "contextItems": {
                    "type": "array",
                    "description": "Optional typed context chips ({kind: file|folder|skill|url|browser|node, value, label}).",
                    "items": {"type": "object"},
                },
            },
            "required": ["text"],
        },
    },
    {
        "name": "agentflow_respond_gate",
        "description": "Respond to a pending inline desktop gate: L2 high-risk tool approval, agent ask_user question, Sidecar Supervisor pause, round-limit prompt, or workflow HumanGate.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "thread_id": {"type": "string", "default": "active"},
                "approved": {"type": "boolean", "default": True, "description": "true to approve/reply & continue; false to reject/stop cleanly."},
                "feedback": {"type": "string", "description": "User reply text, chosen option, steering guidance, or rejection reason."},
                "editedText": {"type": "string", "description": "Optional edited deliverable for workflow HumanGate."},
            },
        },
    },
    {
        "name": "agentflow_stop_thread",
        "description": "Emergency-stop the running Default Agent, custom Workflow loop, external CLI, or AI Architect cleanly while preserving all completed turns in SQLite.",
        "inputSchema": {
            "type": "object",
            "properties": {"thread_id": {"type": "string", "default": "active"}},
        },
    },

    # --- 4. Self-Context, Compaction & Project Memories ---
    {
        "name": "agentflow_get_thread_turns",
        "description": "Read persisted lossless tool-execution turns (context_turns) of a thread with optional pagination/trimming (`tail`, `limit`, `offset`, `summaryOnly`) or inspect one specific `turnNo` in full.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "thread_id": {"type": "string", "default": "active"},
                "turnNo": {"type": "integer", "description": "Optional 1-indexed turn number to inspect individually."},
                "tail": {"type": "integer", "description": "Return only the latest N turns (recommended for long threads)."},
                "limit": {"type": "integer", "description": "Maximum number of turns to return (paired with offset)."},
                "offset": {"type": "integer", "description": "0-indexed starting offset (paired with limit)."},
                "summaryOnly": {"type": "boolean", "default": False, "description": "If true, truncates assistantText/rawArguments/toolResults to 300 chars per item to keep output compact."},
            },
        },
    },
    {
        "name": "agentflow_get_thread_context",
        "description": "Read a thread's Self-Context working graph (<graph>), Stage-1 compaction summary, Stage-2 residual diff, formatted /context report, and project memories.",
        "inputSchema": {
            "type": "object",
            "properties": {"thread_id": {"type": "string", "default": "active"}},
        },
    },
    {
        "name": "agentflow_compact_context",
        "description": "Trigger manual 2-stage REMORY-style Residual Compaction on a thread (async LLM call; returns before/after token counts, summary, and residual diff).",
        "inputSchema": {
            "type": "object",
            "properties": {"thread_id": {"type": "string", "default": "active"}},
        },
    },
    {
        "name": "agentflow_manage_memory",
        "description": "List, save, delete, or clear cross-session project experience memories (project_memories table).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["list", "save", "delete", "clear_project"]},
                "projectId": {"type": "string", "description": "Target project ID (defaults to active project)."},
                "id": {"type": "string", "description": "Memory ID (for update or delete)."},
                "category": {"type": "string", "enum": ["pitfall", "convention", "command", "architecture"], "default": "pitfall"},
                "content": {"type": "string", "description": "Verified fact or pitfall to remember."},
                "pinned": {"type": "boolean", "default": False},
                "limit": {"type": "integer", "default": 50},
            },
            "required": ["action"],
        },
    },

    # --- 5. Workflows / Multi-Agent Canvas Studio & Runs ---
    {
        "name": "agentflow_list_workflows",
        "description": "List all saved custom agent workflows, the built-in Default Agent blueprint, starter templates, and saved reusable node blueprints.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_get_workflow",
        "description": "Read the full workflow graph (nodes, thinking blocks, wires, firewalls, selectedNodeId) of the live canvas or any specific workflow ID.",
        "inputSchema": {
            "type": "object",
            "properties": {"id": {"type": "string", "description": "Optional workflow ID (defaults to currently loaded canvas workflow)."}},
        },
    },
    {
        "name": "agentflow_manage_workflow",
        "description": "Load, create (blank/template/JSON), save, rename, duplicate, delete, auto-layout, undo/redo canvas changes, or export a workflow as a standalone plugin package.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {
                    "type": "string",
                    "enum": ["load", "create", "save", "rename", "duplicate", "delete", "auto_layout", "undo", "redo", "export_plugin"],
                },
                "id": {"type": "string", "description": "Target workflow ID."},
                "name": {"type": "string", "description": "Workflow name (create/rename/duplicate)."},
                "description": {"type": "string"},
                "templateId": {"type": "string", "description": "Starter template ID (e.g. tpl_blank, tpl_triangular_critic, tpl_loop_pipeline)."},
                "graph": {"type": "object", "description": "Optional full WorkflowGraph JSON when creating."},
                "bindToActiveThread": {"type": "boolean", "default": False},
                "openCanvas": {"type": "boolean", "default": False},
                "targetDir": {"type": "string", "description": "Output directory for export_plugin."},
            },
            "required": ["action"],
        },
    },
    {
        "name": "agentflow_apply_patch",
        "description": "Apply a Macro full-graph replacement or Micro/Quality incremental GraphPatch live onto the AgentFlowHarness canvas (pushes Ctrl+Z undo snapshot). Accepts either {patch: {...}} or top-level patch fields directly.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "patch": {
                    "type": "object",
                    "description": "GraphPatch object (optional wrapper; fields may also be passed at top level).",
                    "properties": {
                        "mode": {"type": "string", "enum": ["replace", "patch"]},
                        "workflowName": {"type": "string"},
                        "summary": {"type": "string"},
                        "autoLayout": {"type": "boolean"},
                        "graph": {"type": "object", "description": "Full {nodes: [...], wires: [...]} for replace mode."},
                        "upsertNodes": {"type": "array", "items": {"type": "object"}},
                        "upsertWires": {"type": "array", "items": {"type": "object"}},
                        "removeNodeIds": {"type": "array", "items": {"type": "string"}},
                        "removeWireIds": {"type": "array", "items": {"type": "string"}},
                    },
                },
                "mode": {"type": "string", "enum": ["replace", "patch"]},
                "workflowName": {"type": "string"},
                "summary": {"type": "string"},
                "autoLayout": {"type": "boolean"},
                "graph": {"type": "object"},
                "upsertNodes": {"type": "array", "items": {"type": "object"}},
                "upsertWires": {"type": "array", "items": {"type": "object"}},
                "removeNodeIds": {"type": "array", "items": {"type": "string"}},
                "removeWireIds": {"type": "array", "items": {"type": "string"}},
            },
        },
    },
    {
        "name": "agentflow_audit",
        "description": "Run 0-Token static structural, firewall, delimiter-contract, and prompt-smell audit on the active canvas workflow.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_audit_autofix",
        "description": "Automatically apply the deterministic 0-Token firewall/contract auto-fix patch to the active canvas workflow and return before/after audit scores.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_list_runs",
        "description": "List recent workflow execution runs (optionally filtered by workflowId) or fetch one specific run by id.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "id": {"type": "string", "description": "Optional specific run ID to fetch with full step traces."},
                "workflowId": {"type": "string"},
                "limit": {"type": "integer", "default": 20},
            },
        },
    },
    {
        "name": "agentflow_get_latest_run",
        "description": "Read the latest workflow execution trace (steps, firewall audit logs, outputs, errors).",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_trigger_run",
        "description": "Trigger execution of the active agent/workflow in sandbox, local, or dry_run mode. When the active workflow is builtin_default_agent, routes directly to the real DefaultAgentEngine (with live tool logs); for normal chat prompts, agentflow_send_message is also available.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "workflowId": {"type": "string", "description": "Optional workflow ID (use 'builtin_default_agent' for Default Codex Agent)."},
                "mode": {"type": "string", "enum": ["sandbox", "local", "dry_run"], "default": "sandbox"},
                "input": {"type": "string", "description": "Task input text."},
            },
        },
    },

    # --- 6. Standalone Zero-Preload Tool Library & MCP Connections ---
    {
        "name": "agentflow_list_tools",
        "description": "List the full Standalone Tool Library inventory: all 15 built-in tools (with enabled/alwaysLoaded/approvalOverride/usage stats/JSON schemas), custom SQLite CLI/HTTP tools, external MCP servers, and discovered local Skills.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_manage_tool",
        "description": "Manage the Standalone Tool Library: update per-tool policy (enable/disable/alwaysLoaded/approvalOverride), save or delete custom CLI/HTTP tools, directly execute/test a safe tool (read_file, list_dir, grep_files, web_search, browser_inspect, search_tools, custom tools, etc.), or export/import custom tools JSON.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {
                    "type": "string",
                    "enum": ["set_policy", "save_custom", "delete_custom", "test_tool", "export_custom", "import_custom"],
                },
                "id": {"type": "string"},
                "name": {"type": "string", "description": "Tool name (e.g. read_file, web_search, or custom snake_case name)."},
                "enabled": {"type": "boolean"},
                "alwaysLoaded": {"type": "boolean"},
                "approvalOverride": {"type": "string", "enum": ["inherit", "auto", "ask", "deny"]},
                "titleZh": {"type": "string"},
                "description": {"type": "string"},
                "category": {"type": "string"},
                "tags": {"type": "array", "items": {"type": "string"}},
                "kind": {"type": "string", "enum": ["shell", "http"]},
                "commandTemplate": {"type": "string"},
                "httpMethod": {"type": "string"},
                "httpUrlTemplate": {"type": "string"},
                "httpHeadersJson": {"type": "string"},
                "httpBodyTemplate": {"type": "string"},
                "paramsSchema": {"type": "object"},
                "safetyLevel": {"type": "string", "enum": ["readonly", "workspace_write", "high_risk"]},
                "timeoutMs": {"type": "integer"},
                "args": {"type": "object", "description": "Arguments JSON object when action='test_tool'."},
                "executionEnv": {"type": "string", "enum": ["sandbox", "local"]},
                "json": {"description": "Custom tools JSON payload (object or string) when action='import_custom'."},
            },
            "required": ["action"],
        },
    },
    {
        "name": "agentflow_manage_mcp_servers",
        "description": "Manage MCP servers & Skills inside AgentFlowHarness: list/save/toggle/delete MCP servers, install from GitHub repos (e.g. https://github.com/morluto/rea), paste standard mcp.json/server.json, import local plugin directories or SKILL.md, live-sync tools/list, list cached MCP tools, or uninstall a Skill.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {
                    "type": "string",
                    "enum": ["list", "save", "toggle", "delete", "install_github", "install_json", "install_local", "sync_tools", "list_tools", "uninstall_skill"],
                },
                "id": {"type": "string"},
                "name": {"type": "string"},
                "transport": {"type": "string", "enum": ["stdio", "http"]},
                "commandOrUrl": {"type": "string"},
                "args": {"type": "string"},
                "cwd": {"type": "string"},
                "envJson": {"type": "string"},
                "headersJson": {"type": "string"},
                "approvalOverride": {"type": "string", "enum": ["inherit", "auto", "ask", "deny"]},
                "enabled": {"type": "boolean"},
                "repo": {"type": "string", "description": "GitHub URL or owner/repo for action='install_github' (e.g. https://github.com/morluto/rea)."},
                "json": {"description": "Standard mcpServers / server.json payload (string or object) for action='install_json'."},
                "path": {"type": "string", "description": "Local plugin directory or SKILL.md path for action='install_local' or 'uninstall_skill'."},
                "query": {"type": "string", "description": "Optional keyword filter for action='list_tools'."},
                "syncTools": {"type": "boolean", "description": "Whether to connect & sync tools/list immediately after installing (default true)."},
            },
            "required": ["action"],
        },
    },

    # --- 7. LLM Providers ---
    {
        "name": "agentflow_list_providers",
        "description": "List all configured LLM providers (baseUrl, defaultModel, providerType, isDefault, hasApiKey — secrets are never returned in plaintext).",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_manage_provider",
        "description": "Save (DPAPI-encrypted at rest), delete, set default, or run a live connectivity test against an LLM provider.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["save", "delete", "set_default", "test"]},
                "id": {"type": "string"},
                "name": {"type": "string"},
                "providerType": {"type": "string", "enum": ["openai_compat", "anthropic", "gemini"]},
                "baseUrl": {"type": "string"},
                "apiKey": {"type": "string"},
                "defaultModel": {"type": "string"},
                "isDefault": {"type": "boolean"},
            },
            "required": ["action"],
        },
    },

    # --- 8. First-Class Plugins & Cloud Sync ---
    {
        "name": "agentflow_manage_plugins",
        "description": "Manage first-class AgentFlowHarness Plugins (Bundles of MCP servers, Skills, Workflow templates, and DPAPI-protected plugin configs): list, inspect, install_local (linked or managed), toggle, trust, configure, reload, or uninstall.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["list", "inspect", "install_local", "toggle", "trust", "configure", "reload", "uninstall"]},
                "id": {"type": "string", "description": "Target plugin ID (e.g. plg_moshu-novel-studio)."},
                "path": {"type": "string", "description": "Local plugin directory path (for inspect / install_local)."},
                "installMode": {"type": "string", "enum": ["linked", "managed"], "default": "linked"},
                "trustTier": {"type": "string", "enum": ["untrusted", "trusted_local"], "default": "untrusted"},
                "enabled": {"type": "boolean"},
                "syncTools": {"type": "boolean", "default": True},
                "approveNewFingerprint": {"type": "boolean", "default": False},
                "configJson": {"type": "string"},
                "secretConfigJson": {"type": "string"},
                "runtimeScopeKey": {"type": "string"},
                "runtimeOverrideCommand": {"type": "string"},
                "removePluginData": {"type": "boolean", "default": False},
            },
            "required": ["action"],
        },
    },

    # --- 9. Cloud Account & Zero-Secret Sync ---
    {
        "name": "agentflow_cloud_sync",
        "description": "Manage AgentFlowHarness cloud account authentication and zero-secret user data sync (personal agents/workflows, custom tools & library policies, MCP/Skill manifests, software settings/provider metadata, and cross-session memories; API keys & MCP secrets NEVER leave the local machine).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {"type": "string", "enum": ["status", "health", "register", "login", "logout", "sync"]},
                "serverUrl": {"type": "string", "description": "Optional custom self-hosted cloud sync server URL."},
                "username": {"type": "string"},
                "account": {"type": "string", "description": "Username or email for login."},
                "email": {"type": "string"},
                "displayName": {"type": "string"},
                "password": {"type": "string"},
                "mode": {"type": "string", "enum": ["smart", "pull", "push"], "description": "Sync direction for action='sync' (default 'smart')."},
                "force": {"type": "boolean", "description": "Force overwrite cloud snapshot when mode='push'."},
            },
            "required": ["action"],
        },
    },
]


def dispatch_mcp_tool(name: str, args: dict[str, Any], port: int) -> dict[str, Any]:
    if not isinstance(args, dict):
        args = {}

    if name == "agentflow_health":
        return call_bridge("GET", "/api/health", port=port)
    if name == "agentflow_ui_control":
        return call_bridge("POST", "/api/ui", args, port=port)
    if name == "agentflow_get_settings":
        return call_bridge("GET", "/api/settings", port=port)
    if name == "agentflow_update_settings":
        return call_bridge("POST", "/api/settings", args, port=port)

    if name == "agentflow_list_projects":
        return call_bridge("GET", "/api/projects", port=port)
    if name == "agentflow_manage_project":
        return call_bridge("POST", "/api/projects", args, port=port)

    if name == "agentflow_list_threads":
        pid = (args.get("projectId") or "").strip()
        qs = f"?projectId={urllib.parse.quote(pid)}" if pid else ""
        return call_bridge("GET", f"/api/threads{qs}", port=port)
    if name == "agentflow_manage_thread":
        return call_bridge("POST", "/api/threads", args, port=port)
    if name == "agentflow_get_active_thread":
        return call_bridge("GET", "/api/threads/active", port=port)
    if name == "agentflow_get_thread_messages":
        tid = _enc_seg(args.get("thread_id", "active"))
        limit = args.get("limit")
        qs = f"?limit={int(limit)}" if limit is not None else ""
        return call_bridge("GET", f"/api/threads/{tid}/messages{qs}", port=port)
    if name == "agentflow_send_message":
        tid = _enc_seg(args.get("thread_id", "active"))
        body = {k: v for k, v in args.items() if k != "thread_id"}
        return call_bridge("POST", f"/api/threads/{tid}/send", body, port=port)
    if name == "agentflow_respond_gate":
        tid = _enc_seg(args.get("thread_id", "active"))
        body = {k: v for k, v in args.items() if k != "thread_id"}
        return call_bridge("POST", f"/api/threads/{tid}/gate", body, port=port)
    if name == "agentflow_stop_thread":
        tid = _enc_seg(args.get("thread_id", "active"))
        return call_bridge("POST", f"/api/threads/{tid}/stop", {}, port=port)

    if name == "agentflow_get_thread_turns":
        tid = _enc_seg(args.get("thread_id", "active"))
        params: dict[str, str] = {}
        if args.get("turnNo") is not None:
            params["turnNo"] = str(int(args["turnNo"]))
        if args.get("tail") is not None:
            params["tail"] = str(int(args["tail"]))
        if args.get("limit") is not None:
            params["limit"] = str(int(args["limit"]))
        if args.get("offset") is not None:
            params["offset"] = str(int(args["offset"]))
        if args.get("summaryOnly") is True:
            params["summaryOnly"] = "1"
        qs = ("?" + urllib.parse.urlencode(params)) if params else ""
        return call_bridge("GET", f"/api/threads/{tid}/turns{qs}", port=port)
    if name == "agentflow_get_thread_context":
        tid = _enc_seg(args.get("thread_id", "active"))
        return call_bridge("GET", f"/api/threads/{tid}/context-state", port=port)
    if name == "agentflow_compact_context":
        tid = _enc_seg(args.get("thread_id", "active"))
        return call_bridge("POST", f"/api/threads/{tid}/compact", {}, port=port, timeout=125.0)
    if name == "agentflow_manage_memory":
        return call_bridge("POST", "/api/memories", args, port=port)

    if name == "agentflow_list_workflows":
        return call_bridge("GET", "/api/workflows", port=port)
    if name == "agentflow_get_workflow":
        wid = (args.get("id") or "").strip()
        qs = f"?id={urllib.parse.quote(wid)}" if wid else ""
        return call_bridge("GET", f"/api/workflow{qs}", port=port)
    if name == "agentflow_manage_workflow":
        return call_bridge("POST", "/api/workflows", args, port=port)
    if name == "agentflow_apply_patch":
        patch_obj = args.get("patch") if isinstance(args.get("patch"), dict) else args
        return call_bridge("POST", "/api/workflow/apply", patch_obj, port=port)
    if name == "agentflow_audit":
        return call_bridge("GET", "/api/audit", port=port)
    if name == "agentflow_audit_autofix":
        return call_bridge("POST", "/api/audit/autofix", {}, port=port)
    if name == "agentflow_list_runs":
        params = {}
        if args.get("id"):
            params["id"] = str(args["id"])
        if args.get("workflowId"):
            params["workflowId"] = str(args["workflowId"])
        if args.get("limit") is not None:
            params["limit"] = str(int(args["limit"]))
        qs = ("?" + urllib.parse.urlencode(params)) if params else ""
        return call_bridge("GET", f"/api/runs{qs}", port=port)
    if name == "agentflow_get_latest_run":
        return call_bridge("GET", "/api/runs/latest", port=port)
    if name == "agentflow_trigger_run":
        return call_bridge("POST", "/api/workflow/run", args, port=port)

    if name == "agentflow_list_tools":
        return call_bridge("GET", "/api/tools", port=port)
    if name == "agentflow_manage_tool":
        t = 125.0 if args.get("action") == "test_tool" else 30.0
        return call_bridge("POST", "/api/tools", args, port=port, timeout=t)
    if name == "agentflow_manage_mcp_servers":
        act = str(args.get("action", "")).lower()
        t = 120.0 if act in ("install_github", "sync_tools", "install_json", "install_local") else 30.0
        return call_bridge("POST", "/api/mcp-servers", args, port=port, timeout=t)
    if name == "agentflow_manage_plugins":
        act = str(args.get("action", "")).lower()
        t = 120.0 if act in ("install_local", "reload") else 30.0
        return call_bridge("POST", "/api/plugins", args, port=port, timeout=t)

    if name == "agentflow_list_providers":
        return call_bridge("GET", "/api/providers", port=port)
    if name == "agentflow_manage_provider":
        t = 125.0 if args.get("action") == "test" else 30.0
        return call_bridge("POST", "/api/providers", args, port=port, timeout=t)
    if name == "agentflow_cloud_sync":
        return call_bridge("POST", "/api/cloud", args, port=port, timeout=35.0)

    return {"ok": False, "error": f"Unknown tool: {name}"}


def run_mcp_stdio(port: int) -> None:
    def send(msg: dict[str, Any]) -> None:
        line_str = json.dumps(msg, ensure_ascii=False) + "\n"
        sys.stdout.write(line_str)
        sys.stdout.flush()

    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue

        req_id: Any = None
        try:
            req = json.loads(line)
            if not isinstance(req, dict):
                send({"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "Invalid Request: expected JSON object"}})
                continue

            req_id = req.get("id")
            method = req.get("method", "")
            params = req.get("params") if isinstance(req.get("params"), dict) else {}

            if method == "initialize":
                send({
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {
                        "protocolVersion": "2024-11-05",
                        "capabilities": {"tools": {}},
                        "serverInfo": {"name": "agentflow-harness-bridge", "version": BRIDGE_VERSION},
                    },
                })
            elif method == "ping":
                if req_id is not None:
                    send({"jsonrpc": "2.0", "id": req_id, "result": {}})
            elif isinstance(method, str) and method.startswith("notifications/"):
                continue
            elif method == "tools/list":
                send({"jsonrpc": "2.0", "id": req_id, "result": {"tools": MCP_TOOLS}})
            elif method == "tools/call":
                name = str(params.get("name", ""))
                args = params.get("arguments") if isinstance(params.get("arguments"), dict) else {}
                out = dispatch_mcp_tool(name, args, port)
                is_err = (not isinstance(out, dict)) or (out.get("ok") is False)
                send({
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {
                        "content": [{"type": "text", "text": json.dumps(out, ensure_ascii=False, indent=2)}],
                        "isError": is_err,
                    },
                })
            elif req_id is not None:
                send({"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": f"Method not found: {method}"}})
        except json.JSONDecodeError as je:
            send({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": f"Parse error: {je}"}})
        except Exception as exc:
            if req_id is not None:
                send({"jsonrpc": "2.0", "id": req_id, "error": {"code": -32603, "message": f"Internal error: {exc}"}})


def main() -> None:
    parser = argparse.ArgumentParser(description="AgentFlow Harness Full-Surface Local Bridge & MCP Server")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--mcp", action="store_true", help="Run as stdio MCP server (31 tools)")
    sub = parser.add_subparsers(dest="cmd")

    sub.add_parser("health")
    sub.add_parser("settings")
    sub.add_parser("projects")
    sub.add_parser("threads")
    sub.add_parser("active-thread")
    p_msgs = sub.add_parser("thread-messages")
    p_msgs.add_argument("--id", default="active")
    p_msgs.add_argument("--limit", type=int, default=50)
    p_send = sub.add_parser("send")
    p_send.add_argument("text")
    p_send.add_argument("--id", default="active")
    p_gate = sub.add_parser("gate")
    p_gate.add_argument("--id", default="active")
    p_gate.add_argument("--reject", action="store_true")
    p_gate.add_argument("--feedback", default="")
    p_turns = sub.add_parser("thread-turns")
    p_turns.add_argument("--id", default="active")
    p_turns.add_argument("--tail", type=int, default=None)
    p_turns.add_argument("--limit", type=int, default=None)
    p_turns.add_argument("--offset", type=int, default=None)
    p_turns.add_argument("--summary-only", action="store_true")
    p_ctx = sub.add_parser("thread-context")
    p_ctx.add_argument("--id", default="active")
    p_cmp = sub.add_parser("compact")
    p_cmp.add_argument("--id", default="active")
    p_stop = sub.add_parser("stop-thread")
    p_stop.add_argument("--id", default="active")
    sub.add_parser("workflows")
    sub.add_parser("get")
    sub.add_parser("audit")
    sub.add_parser("autofix")
    sub.add_parser("runs")
    sub.add_parser("latest-run")
    sub.add_parser("tools")
    sub.add_parser("providers")
    p_apply = sub.add_parser("apply")
    p_apply.add_argument("file", help="Path to GraphPatch JSON file or '-' for stdin")
    p_run = sub.add_parser("run")
    p_run.add_argument("--mode", default="sandbox", choices=["sandbox", "local", "live", "dry_run"])
    p_run.add_argument("--input", default="")
    p_call = sub.add_parser("call", help="Direct bridge HTTP call: call GET|POST /api/... [json]")
    p_call.add_argument("method")
    p_call.add_argument("path")
    p_call.add_argument("json_body", nargs="?", default=None)

    args = parser.parse_args()
    if args.mcp:
        run_mcp_stdio(args.port)
        return

    if args.cmd == "health":
        res = call_bridge("GET", "/api/health", port=args.port)
    elif args.cmd == "settings":
        res = call_bridge("GET", "/api/settings", port=args.port)
    elif args.cmd == "projects":
        res = call_bridge("GET", "/api/projects", port=args.port)
    elif args.cmd == "threads":
        res = call_bridge("GET", "/api/threads", port=args.port)
    elif args.cmd == "active-thread":
        res = call_bridge("GET", "/api/threads/active", port=args.port)
    elif args.cmd == "thread-messages":
        res = call_bridge("GET", f"/api/threads/{_enc_seg(args.id)}/messages?limit={args.limit}", port=args.port)
    elif args.cmd == "send":
        res = call_bridge("POST", f"/api/threads/{_enc_seg(args.id)}/send", {"text": args.text}, port=args.port)
    elif args.cmd == "gate":
        res = call_bridge("POST", f"/api/threads/{_enc_seg(args.id)}/gate", {"approved": not args.reject, "feedback": args.feedback}, port=args.port)
    elif args.cmd == "thread-turns":
        params = {}
        if args.tail is not None:
            params["tail"] = str(args.tail)
        if args.limit is not None:
            params["limit"] = str(args.limit)
        if args.offset is not None:
            params["offset"] = str(args.offset)
        if args.summary_only:
            params["summaryOnly"] = "1"
        qs = ("?" + urllib.parse.urlencode(params)) if params else ""
        res = call_bridge("GET", f"/api/threads/{_enc_seg(args.id)}/turns{qs}", port=args.port)
    elif args.cmd == "thread-context":
        res = call_bridge("GET", f"/api/threads/{_enc_seg(args.id)}/context-state", port=args.port)
    elif args.cmd == "compact":
        res = call_bridge("POST", f"/api/threads/{_enc_seg(args.id)}/compact", {}, port=args.port, timeout=125.0)
    elif args.cmd == "stop-thread":
        res = call_bridge("POST", f"/api/threads/{_enc_seg(args.id)}/stop", {}, port=args.port)
    elif args.cmd == "workflows":
        res = call_bridge("GET", "/api/workflows", port=args.port)
    elif args.cmd == "get":
        res = call_bridge("GET", "/api/workflow", port=args.port)
    elif args.cmd == "audit":
        res = call_bridge("GET", "/api/audit", port=args.port)
    elif args.cmd == "autofix":
        res = call_bridge("POST", "/api/audit/autofix", {}, port=args.port)
    elif args.cmd == "runs":
        res = call_bridge("GET", "/api/runs", port=args.port)
    elif args.cmd == "latest-run":
        res = call_bridge("GET", "/api/runs/latest", port=args.port)
    elif args.cmd == "tools":
        res = call_bridge("GET", "/api/tools", port=args.port)
    elif args.cmd == "providers":
        res = call_bridge("GET", "/api/providers", port=args.port)
    elif args.cmd == "apply":
        raw = sys.stdin.read() if args.file == "-" else open(args.file, "r", encoding="utf-8").read()
        res = call_bridge("POST", "/api/workflow/apply", json.loads(raw), port=args.port)
    elif args.cmd == "run":
        res = call_bridge("POST", "/api/workflow/run", {"mode": args.mode, "input": args.input}, port=args.port)
    elif args.cmd == "call":
        body = json.loads(args.json_body) if args.json_body else None
        res = call_bridge(args.method, args.path, body, port=args.port, timeout=125.0)
    else:
        parser.print_help()
        return

    print(json.dumps(res, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()

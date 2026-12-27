#!/usr/bin/env python3
"""
AgentFlow Harness Local Bridge CLI & Zero-Dependency MCP Server.
Allows Antigravity, Claude Code, Codex CLI, or any script to read, patch,
audit, and run workflows directly inside the live AgentFlowHarness.exe canvas.

Usage (CLI):
  python agentflow_bridge.py health
  python agentflow_bridge.py get
  python agentflow_bridge.py audit
  python agentflow_bridge.py latest-run
  python agentflow_bridge.py apply patch.json
  python agentflow_bridge.py run --mode sandbox --input "设计一份方案"

Usage (MCP stdio server):
  python agentflow_bridge.py --mcp
"""

import argparse
import json
import os
import sys
import urllib.error
import urllib.request

DEFAULT_PORT = int(os.environ.get("AGENTFLOW_PORT", "47890"))


def call_bridge(method: str, path: str, payload: dict | None = None, port: int = DEFAULT_PORT) -> dict:
    url = f"http://127.0.0.1:{port}{path}"
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8") if payload is not None else None
    headers = {"Content-Type": "application/json; charset=utf-8"} if data is not None else {}
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            return json.loads(raw)
        except Exception:
            return {"ok": False, "error": f"HTTP {e.code}: {raw}"}
    except Exception as e:
        return {"ok": False, "error": f"无法连接 AgentFlowHarness 本地桥接 ({url}): {e}"}


MCP_TOOLS = [
    {
        "name": "agentflow_get_workflow",
        "description": "Read the live workflow graph (all nodes, thinking blocks, wires, firewalls, and currently selected node) from AgentFlowHarness.exe.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_apply_patch",
        "description": "Apply a Macro replacement graph or Micro/Quality incremental GraphPatch live onto the AgentFlowHarness.exe canvas (with automatic Ctrl+Z undo push).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "patch": {
                    "type": "object",
                    "description": "GraphPatch JSON object (mode: replace|patch, graph|upsertNodes|upsertWires|removeNodeIds|removeWireIds, autoLayout, summary).",
                }
            },
            "required": ["patch"],
        },
    },
    {
        "name": "agentflow_audit",
        "description": "Run 0-Token structural/firewall/prompt static audit on the live AgentFlowHarness workflow.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_get_latest_run",
        "description": "Read the latest execution trace (step inputs, firewall audit logs, thinking outputs, verdicts) for Quality-layer prompt optimization.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_trigger_run",
        "description": "Trigger a sandbox or live workflow execution inside AgentFlowHarness.exe.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "mode": {"type": "string", "enum": ["sandbox", "live"], "default": "sandbox"},
                "input": {"type": "string", "description": "Optional task input text."},
            },
        },
    },
    {
        "name": "agentflow_get_active_thread",
        "description": "Inspect the currently active AgentFlowHarness conversation thread, live running engine state, round count, elapsed seconds, context telemetry, and recent tool steps.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "agentflow_get_thread_turns",
        "description": "Read the persisted lossless tool execution turns (context_turns) of a thread (defaults to 'active').",
        "inputSchema": {
            "type": "object",
            "properties": {"thread_id": {"type": "string", "default": "active"}},
        },
    },
    {
        "name": "agentflow_get_thread_context",
        "description": "Read the Self-Context working graph, compaction summary, residual diff, and project memories of a thread (defaults to 'active').",
        "inputSchema": {
            "type": "object",
            "properties": {"thread_id": {"type": "string", "default": "active"}},
        },
    },
    {
        "name": "agentflow_stop_thread",
        "description": "Emergency-stop the active running Default Agent or workflow loop cleanly while preserving all completed turns in SQLite.",
        "inputSchema": {
            "type": "object",
            "properties": {"thread_id": {"type": "string", "default": "active"}},
        },
    },
]


def run_mcp_stdio(port: int) -> None:
    def send(msg: dict) -> None:
        sys.stdout.write(json.dumps(msg, ensure_ascii=False) + "\n")
        sys.stdout.flush()

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except Exception:
            continue
        req_id = req.get("id")
        method = req.get("method", "")
        params = req.get("params") or {}

        if method == "initialize":
            send({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "protocolVersion": "2024-11-05",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "agentflow-harness-bridge", "version": "1.0.0"},
                },
            })
        elif method == "notifications/initialized":
            continue
        elif method == "tools/list":
            send({"jsonrpc": "2.0", "id": req_id, "result": {"tools": MCP_TOOLS}})
        elif method == "tools/call":
            name = params.get("name", "")
            args = params.get("arguments") or {}
            if name == "agentflow_get_workflow":
                out = call_bridge("GET", "/api/workflow", port=port)
            elif name == "agentflow_apply_patch":
                out = call_bridge("POST", "/api/workflow/apply", args.get("patch", {}), port=port)
            elif name == "agentflow_audit":
                out = call_bridge("GET", "/api/audit", port=port)
            elif name == "agentflow_get_latest_run":
                out = call_bridge("GET", "/api/runs/latest", port=port)
            elif name == "agentflow_trigger_run":
                out = call_bridge("POST", "/api/workflow/run", args, port=port)
            elif name == "agentflow_get_active_thread":
                out = call_bridge("GET", "/api/threads/active", port=port)
            elif name == "agentflow_get_thread_turns":
                tid = args.get("thread_id", "active") or "active"
                out = call_bridge("GET", f"/api/threads/{tid}/turns", port=port)
            elif name == "agentflow_get_thread_context":
                tid = args.get("thread_id", "active") or "active"
                out = call_bridge("GET", f"/api/threads/{tid}/context-state", port=port)
            elif name == "agentflow_stop_thread":
                tid = args.get("thread_id", "active") or "active"
                out = call_bridge("POST", f"/api/threads/{tid}/stop", {}, port=port)
            else:
                out = {"ok": False, "error": f"Unknown tool: {name}"}
            send({
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {"content": [{"type": "text", "text": json.dumps(out, ensure_ascii=False, indent=2)}]},
            })
        elif req_id is not None:
            send({"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": f"Method not found: {method}"}})


def main() -> None:
    parser = argparse.ArgumentParser(description="AgentFlow Harness Local Bridge")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--mcp", action="store_true", help="Run as stdio MCP server")
    sub = parser.add_subparsers(dest="cmd")
    sub.add_parser("health")
    sub.add_parser("get")
    sub.add_parser("audit")
    sub.add_parser("latest-run")
    p_apply = sub.add_parser("apply")
    p_apply.add_argument("file", help="Path to GraphPatch JSON file or '-' for stdin")
    p_run = sub.add_parser("run")
    p_run.add_argument("--mode", default="sandbox", choices=["sandbox", "live"])
    p_run.add_argument("--input", default="")
    sub.add_parser("active-thread")
    p_turns = sub.add_parser("thread-turns")
    p_turns.add_argument("--id", default="active")
    p_ctx = sub.add_parser("thread-context")
    p_ctx.add_argument("--id", default="active")
    p_stop = sub.add_parser("stop-thread")
    p_stop.add_argument("--id", default="active")

    args = parser.parse_args()
    if args.mcp:
        run_mcp_stdio(args.port)
        return

    if args.cmd == "health":
        res = call_bridge("GET", "/api/health", port=args.port)
    elif args.cmd == "get":
        res = call_bridge("GET", "/api/workflow", port=args.port)
    elif args.cmd == "audit":
        res = call_bridge("GET", "/api/audit", port=args.port)
    elif args.cmd == "latest-run":
        res = call_bridge("GET", "/api/runs/latest", port=args.port)
    elif args.cmd == "apply":
        raw = sys.stdin.read() if args.file == "-" else open(args.file, "r", encoding="utf-8").read()
        res = call_bridge("POST", "/api/workflow/apply", json.loads(raw), port=args.port)
    elif args.cmd == "run":
        res = call_bridge("POST", "/api/workflow/run", {"mode": args.mode, "input": args.input}, port=args.port)
    elif args.cmd == "active-thread":
        res = call_bridge("GET", "/api/threads/active", port=args.port)
    elif args.cmd == "thread-turns":
        res = call_bridge("GET", f"/api/threads/{args.id}/turns", port=args.port)
    elif args.cmd == "thread-context":
        res = call_bridge("GET", f"/api/threads/{args.id}/context-state", port=args.port)
    elif args.cmd == "stop-thread":
        res = call_bridge("POST", f"/api/threads/{args.id}/stop", {}, port=args.port)
    else:
        parser.print_help()
        return

    print(json.dumps(res, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()

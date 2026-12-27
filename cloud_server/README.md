# AgentFlowHarness Self-Hosted Cloud Sync Server

Zero-dependency Python 3.10+ backend providing account authentication and zero-secret user data sync (personal agents/canvases, custom tools & library policies, MCP/Skill manifests, app preferences/providers metadata, and cross-session project memories).

## Security Guarantees
- **Salted `scrypt` password hashing** (`n=16384, r=8, p=1`, random 16-byte salt per user)
- **Signed HS256 JWT access tokens** (24h) + **revocable SHA-256-hashed refresh tokens** (30d)
- **Zero-Secret Policy (defense-in-depth)**: client strips all `apiKey`, `envJson`, `headersJson`, `web_search_*_key`, `Authorization` headers, and DPAPI blobs prior to upload, AND the server independently strips/blocks any secret keys before writing to SQLite WAL.
- **Optimistic revision concurrency** (`baseRevision` + `409 Conflict` auto-merge + rolling 10-version history).

## Quick Self-Hosting
```bash
AF_CLOUD_HOST=127.0.0.1 \
AF_CLOUD_PORT=18910 \
AF_CLOUD_DATA_DIR=/var/lib/agentflow-cloud \
python3 agentflow_cloud_server.py
```
Put behind Nginx/Caddy at `/cloud/v1/` and enter your endpoint URL in AgentFlowHarness → **登录与云同步**.

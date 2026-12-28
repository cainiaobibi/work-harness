#!/usr/bin/env python3
"""
AgentFlowHarness Self-Hosted Cloud Sync Server (Zero External Dependencies · Python 3.10+)

Features:
- Username/Email + Password authentication with per-user salted scrypt hashes
- Signed HS256 JWT access tokens (24h) + revocable opaque refresh tokens (30d)
- Per-IP sliding-window brute-force rate limiting on auth endpoints
- Per-user versioned cloud snapshots (optimistic revision concurrency + rolling history)
- Defense-in-depth server-side secret firewall (NEVER persists apiKey, envJson, headersJson, dpapi: blobs, or search keys)
- SQLite WAL storage with strict 0600 file permissions

Default bind: 127.0.0.1:18910 (intended behind Nginx /cloud/v1/ reverse proxy)
"""

from __future__ import annotations

import base64
import hashlib
import hmac
import json
import os
import re
import secrets
import sqlite3
import sys
import threading
import time
import uuid
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any
from urllib.parse import urlparse

VERSION = "1.0.0"
ACCESS_TOKEN_TTL_SEC = 24 * 3600
REFRESH_TOKEN_TTL_SEC = 30 * 24 * 3600
MAX_BODY_BYTES = 8 * 1024 * 1024  # 8 MB max snapshot
MAX_HISTORY_PER_USER = 10

USERNAME_RE = re.compile(r"^[A-Za-z0-9_.-]{3,32}$")
EMAIL_RE = re.compile(r"^[^@\s]+@[^@\s]+\.[^@\s]+$")

# Keys strictly forbidden from ever being stored in cloud snapshots (defense-in-depth)
FORBIDDEN_SECRET_KEYS = {
    "apikey", "api_key", "envjson", "env_json", "headersjson", "headers_json",
    "secretconfigjson", "secret_config_json", "trusttier", "trust_tier",
    "approvedfingerprint", "approved_fingerprint",
    "web_search_tavily_key", "web_search_serper_key", "web_search_brave_key",
    "cloud_access_token", "cloud_refresh_token", "password", "password_hash",
    "authorization", "x-api-key", "x_api_key", "proxy-authorization", "credentials", "credential", "cookie",
}
SAFE_KEY_WHITELIST = {
    "maxtokens", "max_tokens", "contextwindowtokens", "context_window_tokens",
    "tokensin", "tokens_in", "tokensout", "tokens_out", "zerosecretpolicy",
    "pluginworkflowkey", "plugin_workflow_key", "pluginserverkey", "plugin_server_key",
    "serverkey", "server_key", "skillkey", "skill_key", "scopekey", "scope_key",
    "entitykey", "entity_key", "key",
}


def utc_now_iso() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def b64url_encode(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def b64url_decode(s: str) -> bytes:
    pad = "=" * ((4 - len(s) % 4) % 4)
    return base64.urlsafe_b64decode((s + pad).encode("ascii"))


def hash_password(password: str) -> str:
    salt = secrets.token_bytes(16)
    dk = hashlib.scrypt(password.encode("utf-8"), salt=salt, n=16384, r=8, p=1, dklen=32)
    return f"scrypt$16384$8$1${b64url_encode(salt)}${b64url_encode(dk)}"


def verify_password(password: str, stored: str) -> bool:
    try:
        parts = stored.split("$")
        if len(parts) != 6 or parts[0] != "scrypt":
            return False
        n, r, p = int(parts[1]), int(parts[2]), int(parts[3])
        salt = b64url_decode(parts[4])
        expected = b64url_decode(parts[5])
        actual = hashlib.scrypt(password.encode("utf-8"), salt=salt, n=n, r=r, p=p, dklen=len(expected))
        return hmac.compare_digest(actual, expected)
    except Exception:
        return False


def sanitize_payload_recursive(obj: Any, stripped_counter: list[int]) -> Any:
    """Defense-in-depth secret stripper: removes any forbidden secret field or dpapi: blob."""
    if isinstance(obj, dict):
        clean: dict[str, Any] = {}
        for k, v in obj.items():
            kl = str(k).strip().lower()
            if (
                kl in FORBIDDEN_SECRET_KEYS
                or kl.endswith("_api_key")
                or kl.endswith("_secret")
                or kl.endswith("_token")
                or kl.endswith("_password")
                or "private_key" in kl
                or (
                    kl not in SAFE_KEY_WHITELIST
                    and any(tok in kl for tok in ("secret", "password", "passwd", "bearer", "passphrase", "apikey"))
                )
            ):
                if v not in (None, "", {}):
                    stripped_counter[0] += 1
                continue
            if kl == "httpheadersjson" and isinstance(v, str) and v.strip():
                try:
                    ho = json.loads(v)
                    if isinstance(ho, dict):
                        safe_h = {}
                        for hk, hv in ho.items():
                            hkl = str(hk).strip().lower()
                            if hkl in FORBIDDEN_SECRET_KEYS or "auth" in hkl or "token" in hkl or "secret" in hkl or "key" in hkl:
                                stripped_counter[0] += 1
                            else:
                                safe_h[hk] = hv
                        clean[k] = json.dumps(safe_h, ensure_ascii=False)
                        continue
                except Exception:
                    stripped_counter[0] += 1
                    clean[k] = "{}"
                    continue
            clean[k] = sanitize_payload_recursive(v, stripped_counter)
        return clean
    if isinstance(obj, list):
        return [sanitize_payload_recursive(x, stripped_counter) for x in obj]
    if isinstance(obj, str) and "dpapi:" in obj:
        stripped_counter[0] += 1
        return ""
    return obj


def compute_snapshot_counts(payload: dict[str, Any]) -> dict[str, int]:
    return {
        "plugins": len(payload.get("plugins", [])) if isinstance(payload.get("plugins"), list) else 0,
        "workflows": len(payload.get("workflows", [])) if isinstance(payload.get("workflows"), list) else 0,
        "blueprints": len(payload.get("blueprints", [])) if isinstance(payload.get("blueprints"), list) else 0,
        "customTools": len(payload.get("customTools", [])) if isinstance(payload.get("customTools"), list) else 0,
        "mcpServers": len(payload.get("mcpServers", [])) if isinstance(payload.get("mcpServers"), list) else 0,
        "skills": len(payload.get("skills", [])) if isinstance(payload.get("skills"), list) else 0,
        "providers": len(payload.get("providers", [])) if isinstance(payload.get("providers"), list) else 0,
        "settings": len(payload.get("settings", {})) if isinstance(payload.get("settings"), dict) else 0,
        "projectMemories": len(payload.get("projectMemories", [])) if isinstance(payload.get("projectMemories"), list) else 0,
    }


class RateLimiter:
    def __init__(self, max_hits: int = 20, window_sec: int = 300) -> None:
        self.max_hits = max_hits
        self.window_sec = window_sec
        self._lock = threading.Lock()
        self._buckets: dict[str, list[float]] = {}

    def allow(self, key: str) -> bool:
        now = time.monotonic()
        cutoff = now - self.window_sec
        with self._lock:
            arr = [t for t in self._buckets.get(key, []) if t > cutoff]
            if len(arr) >= self.max_hits:
                self._buckets[key] = arr
                return False
            arr.append(now)
            self._buckets[key] = arr
            return True


class CloudDatabase:
    def __init__(self, db_path: str, secret_path: str) -> None:
        self.db_path = db_path
        self.secret_path = secret_path
        self._lock = threading.RLock()
        os.makedirs(os.path.dirname(os.path.abspath(db_path)), exist_ok=True)
        self.jwt_secret = self._load_or_create_secret(secret_path)
        self._init_schema()

    @staticmethod
    def _load_or_create_secret(path: str) -> bytes:
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        if os.path.exists(path):
            with open(path, "rb") as f:
                raw = f.read().strip()
                if len(raw) >= 32:
                    return raw
        secret = secrets.token_hex(32).encode("ascii")
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "wb") as f:
            f.write(secret)
        return secret

    def _connect(self) -> sqlite3.Connection:
        conn = sqlite3.connect(self.db_path, timeout=20.0)
        conn.row_factory = sqlite3.Row
        conn.execute("PRAGMA journal_mode=WAL;")
        conn.execute("PRAGMA foreign_keys=ON;")
        return conn

    def _init_schema(self) -> None:
        with self._lock:
            conn = self._connect()
            try:
                conn.executescript(
                    """
                    CREATE TABLE IF NOT EXISTS users (
                        id TEXT PRIMARY KEY,
                        username TEXT NOT NULL UNIQUE,
                        username_lower TEXT NOT NULL UNIQUE,
                        email TEXT DEFAULT '',
                        email_lower TEXT DEFAULT '',
                        display_name TEXT NOT NULL DEFAULT '',
                        password_hash TEXT NOT NULL,
                        created_at TEXT NOT NULL,
                        updated_at TEXT NOT NULL
                    );
                    CREATE UNIQUE INDEX IF NOT EXISTS idx_users_email_nonempty
                        ON users(email_lower) WHERE email_lower != '';

                    CREATE TABLE IF NOT EXISTS refresh_tokens (
                        token_hash TEXT PRIMARY KEY,
                        user_id TEXT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
                        device_name TEXT NOT NULL DEFAULT '',
                        created_at TEXT NOT NULL,
                        expires_at INTEGER NOT NULL,
                        revoked INTEGER NOT NULL DEFAULT 0
                    );
                    CREATE INDEX IF NOT EXISTS idx_rt_user ON refresh_tokens(user_id);

                    CREATE TABLE IF NOT EXISTS user_snapshots (
                        user_id TEXT PRIMARY KEY REFERENCES users(id) ON DELETE CASCADE,
                        revision INTEGER NOT NULL DEFAULT 0,
                        payload_json TEXT NOT NULL,
                        payload_sha256 TEXT NOT NULL,
                        counts_json TEXT NOT NULL DEFAULT '{}',
                        updated_at TEXT NOT NULL,
                        updated_by_device TEXT NOT NULL DEFAULT ''
                    );

                    CREATE TABLE IF NOT EXISTS snapshot_history (
                        id INTEGER PRIMARY KEY AUTOINCREMENT,
                        user_id TEXT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
                        revision INTEGER NOT NULL,
                        payload_json TEXT NOT NULL,
                        counts_json TEXT NOT NULL DEFAULT '{}',
                        updated_at TEXT NOT NULL,
                        updated_by_device TEXT NOT NULL DEFAULT ''
                    );
                    CREATE INDEX IF NOT EXISTS idx_hist_user_rev ON snapshot_history(user_id, revision DESC);
                    """
                )
                conn.commit()
            finally:
                conn.close()
        try:
            os.chmod(self.db_path, 0o600)
        except Exception:
            pass

    def make_access_token(self, user_id: str, username: str) -> str:
        now = int(time.time())
        header = b64url_encode(json.dumps({"alg": "HS256", "typ": "JWT"}, separators=(",", ":")).encode("utf-8"))
        payload = b64url_encode(
            json.dumps(
                {"sub": user_id, "usr": username, "iat": now, "exp": now + ACCESS_TOKEN_TTL_SEC},
                separators=(",", ":"),
            ).encode("utf-8")
        )
        signing_input = f"{header}.{payload}".encode("ascii")
        sig = b64url_encode(hmac.new(self.jwt_secret, signing_input, hashlib.sha256).digest())
        return f"{header}.{payload}.{sig}"

    def verify_access_token(self, token: str) -> dict[str, Any] | None:
        try:
            parts = token.strip().split(".")
            if len(parts) != 3:
                return None
            signing_input = f"{parts[0]}.{parts[1]}".encode("ascii")
            expected_sig = b64url_encode(hmac.new(self.jwt_secret, signing_input, hashlib.sha256).digest())
            if not hmac.compare_digest(expected_sig, parts[2]):
                return None
            payload = json.loads(b64url_decode(parts[1]).decode("utf-8"))
            if int(payload.get("exp", 0)) < int(time.time()):
                return None
            return payload
        except Exception:
            return None

    def issue_session(self, user_id: str, username: str, device_name: str) -> tuple[str, str]:
        access_tok = self.make_access_token(user_id, username)
        raw_rt = "af_rt_" + secrets.token_hex(32)
        rt_hash = hashlib.sha256(raw_rt.encode("ascii")).hexdigest()
        now_iso = utc_now_iso()
        exp_ts = int(time.time()) + REFRESH_TOKEN_TTL_SEC
        with self._lock:
            conn = self._connect()
            try:
                conn.execute(
                    "INSERT INTO refresh_tokens(token_hash, user_id, device_name, created_at, expires_at, revoked) VALUES(?,?,?,?,?,0)",
                    (rt_hash, user_id, device_name[:80], now_iso, exp_ts),
                )
                # Keep at most 12 active refresh tokens per user
                conn.execute(
                    """
                    DELETE FROM refresh_tokens WHERE user_id = ? AND token_hash NOT IN (
                        SELECT token_hash FROM refresh_tokens WHERE user_id = ? AND revoked = 0 ORDER BY expires_at DESC LIMIT 12
                    )
                    """,
                    (user_id, user_id),
                )
                conn.commit()
            finally:
                conn.close()
        return access_tok, raw_rt

    def get_user_public(self, user_id: str) -> dict[str, Any] | None:
        with self._lock:
            conn = self._connect()
            try:
                row = conn.execute(
                    "SELECT id, username, email, display_name, created_at FROM users WHERE id = ?",
                    (user_id,),
                ).fetchone()
                if not row:
                    return None
                return {
                    "id": row["id"],
                    "username": row["username"],
                    "email": row["email"],
                    "displayName": row["display_name"] or row["username"],
                    "createdAt": row["created_at"],
                }
            finally:
                conn.close()

    def register_user(
        self, username: str, email: str, password: str, display_name: str, device_name: str
    ) -> tuple[int, dict[str, Any]]:
        username = username.strip()
        email = email.strip()
        display_name = display_name.strip() or username
        if not USERNAME_RE.match(username):
            return 400, {"ok": False, "error": "用户名需为 3~32 位字母、数字、下划线、点或短横线"}
        if email and not EMAIL_RE.match(email):
            return 400, {"ok": False, "error": "邮箱格式不正确"}
        if len(password) < 8 or len(password) > 128:
            return 400, {"ok": False, "error": "密码长度需为 8~128 位"}

        uid = "usr_" + uuid.uuid4().hex[:14]
        pw_hash = hash_password(password)
        now_iso = utc_now_iso()
        with self._lock:
            conn = self._connect()
            try:
                conn.execute(
                    """
                    INSERT INTO users(id, username, username_lower, email, email_lower, display_name, password_hash, created_at, updated_at)
                    VALUES(?,?,?,?,?,?,?,?,?)
                    """,
                    (uid, username, username.lower(), email, email.lower(), display_name[:48], pw_hash, now_iso, now_iso),
                )
                conn.commit()
            except sqlite3.IntegrityError:
                return 409, {"ok": False, "error": "该用户名或邮箱已被注册"}
            finally:
                conn.close()

        access_tok, refresh_tok = self.issue_session(uid, username, device_name)
        return 201, {
            "ok": True,
            "user": {
                "id": uid,
                "username": username,
                "email": email,
                "displayName": display_name[:48],
                "createdAt": now_iso,
            },
            "accessToken": access_tok,
            "refreshToken": refresh_tok,
            "expiresIn": ACCESS_TOKEN_TTL_SEC,
        }

    def login_user(self, account: str, password: str, device_name: str) -> tuple[int, dict[str, Any]]:
        acct = account.strip().lower()
        if not acct or not password:
            return 400, {"ok": False, "error": "请输入账号（用户名或邮箱）和密码"}
        with self._lock:
            conn = self._connect()
            try:
                row = conn.execute(
                    "SELECT id, username, email, display_name, password_hash, created_at FROM users WHERE username_lower = ? OR (email_lower != '' AND email_lower = ?)",
                    (acct, acct),
                ).fetchone()
            finally:
                conn.close()
        if not row or not verify_password(password, row["password_hash"]):
            return 401, {"ok": False, "error": "账号或密码错误"}

        access_tok, refresh_tok = self.issue_session(row["id"], row["username"], device_name)
        meta = self.get_sync_meta(row["id"])
        return 200, {
            "ok": True,
            "user": {
                "id": row["id"],
                "username": row["username"],
                "email": row["email"],
                "displayName": row["display_name"] or row["username"],
                "createdAt": row["created_at"],
            },
            "syncMeta": meta,
            "accessToken": access_tok,
            "refreshToken": refresh_tok,
            "expiresIn": ACCESS_TOKEN_TTL_SEC,
        }

    def refresh_session(self, refresh_tok: str, device_name: str) -> tuple[int, dict[str, Any]]:
        if not refresh_tok.strip():
            return 400, {"ok": False, "error": "缺少 refreshToken"}
        rt_hash = hashlib.sha256(refresh_tok.strip().encode("ascii")).hexdigest()
        now_ts = int(time.time())
        with self._lock:
            conn = self._connect()
            try:
                row = conn.execute(
                    """
                    SELECT rt.user_id, rt.expires_at, rt.revoked, u.username, u.email, u.display_name, u.created_at
                    FROM refresh_tokens rt JOIN users u ON u.id = rt.user_id
                    WHERE rt.token_hash = ?
                    """,
                    (rt_hash,),
                ).fetchone()
                if not row or row["revoked"] or int(row["expires_at"]) < now_ts:
                    return 401, {"ok": False, "error": "登录会话已过期，请重新登录"}
                conn.execute("UPDATE refresh_tokens SET revoked = 1 WHERE token_hash = ?", (rt_hash,))
                conn.commit()
            finally:
                conn.close()

        new_at, new_rt = self.issue_session(row["user_id"], row["username"], device_name)
        return 200, {
            "ok": True,
            "user": {
                "id": row["user_id"],
                "username": row["username"],
                "email": row["email"],
                "displayName": row["display_name"] or row["username"],
                "createdAt": row["created_at"],
            },
            "accessToken": new_at,
            "refreshToken": new_rt,
            "expiresIn": ACCESS_TOKEN_TTL_SEC,
        }

    def logout_user(self, user_id: str, refresh_tok: str = "") -> None:
        with self._lock:
            conn = self._connect()
            try:
                if refresh_tok.strip():
                    rt_hash = hashlib.sha256(refresh_tok.strip().encode("ascii")).hexdigest()
                    conn.execute("UPDATE refresh_tokens SET revoked = 1 WHERE user_id = ? AND token_hash = ?", (user_id, rt_hash))
                else:
                    conn.execute("UPDATE refresh_tokens SET revoked = 1 WHERE user_id = ?", (user_id,))
                conn.commit()
            finally:
                conn.close()

    def change_password(self, user_id: str, old_pw: str, new_pw: str) -> tuple[int, dict[str, Any]]:
        if len(new_pw) < 8 or len(new_pw) > 128:
            return 400, {"ok": False, "error": "新密码长度需为 8~128 位"}
        with self._lock:
            conn = self._connect()
            try:
                row = conn.execute("SELECT password_hash FROM users WHERE id = ?", (user_id,)).fetchone()
                if not row or not verify_password(old_pw, row["password_hash"]):
                    return 401, {"ok": False, "error": "原密码不正确"}
                conn.execute(
                    "UPDATE users SET password_hash = ?, updated_at = ? WHERE id = ?",
                    (hash_password(new_pw), utc_now_iso(), user_id),
                )
                conn.execute("UPDATE refresh_tokens SET revoked = 1 WHERE user_id = ?", (user_id,))
                conn.commit()
            finally:
                conn.close()
        return 200, {"ok": True}

    def get_sync_meta(self, user_id: str) -> dict[str, Any]:
        with self._lock:
            conn = self._connect()
            try:
                row = conn.execute(
                    "SELECT revision, counts_json, updated_at, updated_by_device FROM user_snapshots WHERE user_id = ?",
                    (user_id,),
                ).fetchone()
                if not row:
                    return {"hasData": False, "revision": 0, "updatedAt": "", "updatedByDevice": "", "counts": {}}
                try:
                    counts = json.loads(row["counts_json"])
                except Exception:
                    counts = {}
                return {
                    "hasData": True,
                    "revision": int(row["revision"]),
                    "updatedAt": row["updated_at"],
                    "updatedByDevice": row["updated_by_device"],
                    "counts": counts,
                }
            finally:
                conn.close()

    def get_snapshot(self, user_id: str) -> dict[str, Any]:
        with self._lock:
            conn = self._connect()
            try:
                row = conn.execute(
                    "SELECT revision, payload_json, payload_sha256, counts_json, updated_at, updated_by_device FROM user_snapshots WHERE user_id = ?",
                    (user_id,),
                ).fetchone()
                if not row:
                    return {
                        "ok": True,
                        "hasData": False,
                        "revision": 0,
                        "updatedAt": "",
                        "updatedByDevice": "",
                        "counts": {},
                        "payload": {},
                    }
                return {
                    "ok": True,
                    "hasData": True,
                    "revision": int(row["revision"]),
                    "payloadSha256": row["payload_sha256"],
                    "updatedAt": row["updated_at"],
                    "updatedByDevice": row["updated_by_device"],
                    "counts": json.loads(row["counts_json"] or "{}"),
                    "payload": json.loads(row["payload_json"] or "{}"),
                }
            finally:
                conn.close()

    def put_snapshot(
        self, user_id: str, payload: dict[str, Any], base_revision: int | None, device_name: str, force: bool = False
    ) -> tuple[int, dict[str, Any]]:
        if not isinstance(payload, dict):
            return 400, {"ok": False, "error": "payload 必须是 JSON 对象"}
        stripped = [0]
        clean_payload = sanitize_payload_recursive(payload, stripped)
        counts = compute_snapshot_counts(clean_payload)
        payload_str = json.dumps(clean_payload, ensure_ascii=False, separators=(",", ":"))
        payload_sha = hashlib.sha256(payload_str.encode("utf-8")).hexdigest()
        counts_str = json.dumps(counts, ensure_ascii=False)
        now_iso = utc_now_iso()

        with self._lock:
            conn = self._connect()
            try:
                cur = conn.execute(
                    "SELECT revision, payload_json, updated_at, updated_by_device FROM user_snapshots WHERE user_id = ?",
                    (user_id,),
                ).fetchone()
                cur_rev = int(cur["revision"]) if cur else 0
                if (not force) and base_revision is not None and base_revision >= 0 and cur_rev > base_revision:
                    return 409, {
                        "ok": False,
                        "conflict": True,
                        "error": f"云端已有更新版本（云端 v{cur_rev} > 本地基准 v{base_revision}），请先拉取合并后再上传",
                        "serverRevision": cur_rev,
                        "serverUpdatedAt": cur["updated_at"] if cur else "",
                        "serverPayload": json.loads(cur["payload_json"]) if cur else {},
                    }
                new_rev = cur_rev + 1
                conn.execute(
                    """
                    INSERT INTO user_snapshots(user_id, revision, payload_json, payload_sha256, counts_json, updated_at, updated_by_device)
                    VALUES(?,?,?,?,?,?,?)
                    ON CONFLICT(user_id) DO UPDATE SET
                        revision=excluded.revision,
                        payload_json=excluded.payload_json,
                        payload_sha256=excluded.payload_sha256,
                        counts_json=excluded.counts_json,
                        updated_at=excluded.updated_at,
                        updated_by_device=excluded.updated_by_device
                    """,
                    (user_id, new_rev, payload_str, payload_sha, counts_str, now_iso, device_name[:80]),
                )
                conn.execute(
                    "INSERT INTO snapshot_history(user_id, revision, payload_json, counts_json, updated_at, updated_by_device) VALUES(?,?,?,?,?,?)",
                    (user_id, new_rev, payload_str, counts_str, now_iso, device_name[:80]),
                )
                conn.execute(
                    """
                    DELETE FROM snapshot_history WHERE user_id = ? AND id NOT IN (
                        SELECT id FROM snapshot_history WHERE user_id = ? ORDER BY revision DESC LIMIT ?
                    )
                    """,
                    (user_id, user_id, MAX_HISTORY_PER_USER),
                )
                conn.commit()
            finally:
                conn.close()

        return 200, {
            "ok": True,
            "revision": new_rev,
            "payloadSha256": payload_sha,
            "updatedAt": now_iso,
            "updatedByDevice": device_name[:80],
            "counts": counts,
            "strippedSecretCount": stripped[0],
        }

    def list_history(self, user_id: str) -> list[dict[str, Any]]:
        with self._lock:
            conn = self._connect()
            try:
                rows = conn.execute(
                    "SELECT revision, counts_json, updated_at, updated_by_device FROM snapshot_history WHERE user_id = ? ORDER BY revision DESC LIMIT ?",
                    (user_id, MAX_HISTORY_PER_USER),
                ).fetchall()
                return [
                    {
                        "revision": int(r["revision"]),
                        "counts": json.loads(r["counts_json"] or "{}"),
                        "updatedAt": r["updated_at"],
                        "updatedByDevice": r["updated_by_device"],
                    }
                    for r in rows
                ]
            finally:
                conn.close()


class CloudRequestHandler(BaseHTTPRequestHandler):
    server_version = f"AgentFlowCloud/{VERSION}"
    db: CloudDatabase
    auth_limiter: RateLimiter

    def log_message(self, fmt: str, *args: Any) -> None:
        # Structured access log — NEVER logs Authorization tokens or passwords
        ts = utc_now_iso()
        sys.stdout.write(f"[{ts}] {self._client_ip()} {self.command} {urlparse(self.path).path}\n")
        sys.stdout.flush()

    def _client_ip(self) -> str:
        xff = self.headers.get("X-Forwarded-For", "").split(",")[0].strip()
        return xff or self.client_address[0]

    def _send_json(self, status: int, body: dict[str, Any]) -> None:
        raw = json.dumps(body, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(raw)

    def _read_json_body(self) -> tuple[dict[str, Any] | None, str]:
        try:
            cl = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            return None, "无效的 Content-Length"
        if cl < 0 or cl > MAX_BODY_BYTES:
            return None, f"请求体过大（上限 {MAX_BODY_BYTES // (1024 * 1024)} MB）"
        if cl == 0:
            return {}, ""
        raw = self.rfile.read(cl)
        try:
            obj = json.loads(raw.decode("utf-8"))
            if not isinstance(obj, dict):
                return None, "请求体必须是 JSON 对象"
            return obj, ""
        except Exception as exc:
            return None, f"JSON 解析失败：{exc}"

    def _require_auth(self) -> dict[str, Any] | None:
        auth = self.headers.get("Authorization", "").strip()
        if not auth.lower().startswith("bearer "):
            self._send_json(401, {"ok": False, "error": "未提供登录凭证（Bearer Token）"})
            return None
        claims = self.db.verify_access_token(auth[7:].strip())
        if not claims or not claims.get("sub"):
            self._send_json(401, {"ok": False, "error": "登录令牌无效或已过期，请刷新或重新登录"})
            return None
        return claims

    def _normalize_path(self) -> str:
        p = urlparse(self.path).path.rstrip("/") or "/"
        for prefix in ("/cloud/v1", "/v1"):
            if p == prefix:
                return "/"
            if p.startswith(prefix + "/"):
                return p[len(prefix):]
        return p

    def do_GET(self) -> None:
        p = self._normalize_path()
        if p in ("/", "/health"):
            self._send_json(200, {"ok": True, "service": "agentflow-cloud", "version": VERSION, "zeroSecretPolicy": True})
            return
        if p == "/auth/me":
            claims = self._require_auth()
            if not claims:
                return
            user = self.db.get_user_public(claims["sub"])
            if not user:
                self._send_json(401, {"ok": False, "error": "用户不存在"})
                return
            self._send_json(200, {"ok": True, "user": user, "syncMeta": self.db.get_sync_meta(claims["sub"])})
            return
        if p == "/sync/snapshot":
            claims = self._require_auth()
            if not claims:
                return
            self._send_json(200, self.db.get_snapshot(claims["sub"]))
            return
        if p == "/sync/history":
            claims = self._require_auth()
            if not claims:
                return
            self._send_json(200, {"ok": True, "history": self.db.list_history(claims["sub"])})
            return
        self._send_json(404, {"ok": False, "error": f"Unknown route: GET {p}"})

    def do_POST(self) -> None:
        p = self._normalize_path()
        body, err = self._read_json_body()
        if body is None:
            self._send_json(400, {"ok": False, "error": err})
            return

        if p == "/auth/register":
            if not self.auth_limiter.allow("reg:" + self._client_ip()):
                self._send_json(429, {"ok": False, "error": "请求过于频繁，请 5 分钟后再试"})
                return
            code, res = self.db.register_user(
                str(body.get("username", "")),
                str(body.get("email", "")),
                str(body.get("password", "")),
                str(body.get("displayName", "")),
                str(body.get("deviceName", "")),
            )
            self._send_json(code, res)
            return

        if p == "/auth/login":
            if not self.auth_limiter.allow("login:" + self._client_ip()):
                self._send_json(429, {"ok": False, "error": "登录尝试过于频繁，请稍后再试"})
                return
            account = str(body.get("account", "") or body.get("username", "") or body.get("email", ""))
            code, res = self.db.login_user(account, str(body.get("password", "")), str(body.get("deviceName", "")))
            self._send_json(code, res)
            return

        if p == "/auth/refresh":
            code, res = self.db.refresh_session(str(body.get("refreshToken", "")), str(body.get("deviceName", "")))
            self._send_json(code, res)
            return

        if p == "/auth/logout":
            claims = self._require_auth()
            if not claims:
                return
            self.db.logout_user(claims["sub"], str(body.get("refreshToken", "")))
            self._send_json(200, {"ok": True})
            return

        if p == "/auth/change-password":
            claims = self._require_auth()
            if not claims:
                return
            code, res = self.db.change_password(
                claims["sub"], str(body.get("oldPassword", "")), str(body.get("newPassword", ""))
            )
            self._send_json(code, res)
            return

        if p == "/sync/snapshot":
            # Also accept POST in addition to PUT for clients behind strict proxies
            self._handle_put_snapshot(body)
            return

        self._send_json(404, {"ok": False, "error": f"Unknown route: POST {p}"})

    def do_PUT(self) -> None:
        p = self._normalize_path()
        body, err = self._read_json_body()
        if body is None:
            self._send_json(400, {"ok": False, "error": err})
            return
        if p == "/sync/snapshot":
            self._handle_put_snapshot(body)
            return
        self._send_json(404, {"ok": False, "error": f"Unknown route: PUT {p}"})

    def _handle_put_snapshot(self, body: dict[str, Any]) -> None:
        claims = self._require_auth()
        if not claims:
            return
        payload = body.get("payload")
        if not isinstance(payload, dict):
            self._send_json(400, {"ok": False, "error": "缺少有效的 payload 对象"})
            return
        base_rev_raw = body.get("baseRevision")
        base_rev = int(base_rev_raw) if isinstance(base_rev_raw, int) else None
        force = bool(body.get("force", False))
        device_name = str(body.get("deviceName", ""))
        code, res = self.db.put_snapshot(claims["sub"], payload, base_rev, device_name, force=force)
        self._send_json(code, res)


def main() -> None:
    host = os.environ.get("AF_CLOUD_HOST", "127.0.0.1")
    port = int(os.environ.get("AF_CLOUD_PORT", "18910"))
    data_dir = os.environ.get("AF_CLOUD_DATA_DIR", "/var/lib/agentflow-cloud")
    db_path = os.path.join(data_dir, "cloud.db")
    secret_path = os.path.join(data_dir, "jwt_secret.key")

    CloudRequestHandler.db = CloudDatabase(db_path, secret_path)
    CloudRequestHandler.auth_limiter = RateLimiter(max_hits=20, window_sec=300)

    httpd = ThreadingHTTPServer((host, port), CloudRequestHandler)
    sys.stdout.write(f"AgentFlowCloud v{VERSION} listening on http://{host}:{port} (data={data_dir})\n")
    sys.stdout.flush()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()


if __name__ == "__main__":
    main()

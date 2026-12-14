"""MCP client used by the desktop tuner.

The phone speaks one JSON-RPC object per HTTP POST (no SSE), so a simple
request/response loop is enough. Stdlib only, mirroring tools/mcp.
"""
from __future__ import annotations

import json
import urllib.request


class McpError(RuntimeError):
    pass


class Client:
    def __init__(self, host: str, port: int = 8765, token: str = "",
                 timeout: float = 20.0):
        self.url = f"http://{host}:{port}/mcp"
        self.token = token
        self.timeout = timeout
        self.session = ""
        self._next = 1

    def _post(self, payload: dict) -> dict | None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        req = urllib.request.Request(self.url, data=body, method="POST")
        req.add_header("Content-Type", "application/json; charset=utf-8")
        req.add_header("Accept", "application/json, text/event-stream")
        if self.token:
            req.add_header("Authorization", f"Bearer {self.token}")
        if self.session:
            req.add_header("Mcp-Session-Id", self.session)
        with urllib.request.urlopen(req, timeout=self.timeout) as resp:
            self.session = resp.headers.get("Mcp-Session-Id", self.session)
            if resp.status == 202:
                return None
            data = resp.read().decode("utf-8")
        return json.loads(data) if data else None

    def request(self, method: str, params: dict | None = None) -> dict:
        self._next += 1
        payload = {"jsonrpc": "2.0", "id": self._next, "method": method}
        if params is not None:
            payload["params"] = params
        reply = self._post(payload)
        if reply is None:
            raise McpError("empty reply")
        if "error" in reply:
            err = reply["error"]
            raise McpError(f"{err.get('code')}: {err.get('message')}")
        return reply["result"]

    def initialize(self) -> dict:
        result = self.request("initialize", {
            "protocolVersion": "2025-06-18",
            "capabilities": {},
            "clientInfo": {"name": "ether-stream-tuner", "version": "1.0.0"},
        })
        self._post({"jsonrpc": "2.0", "method": "notifications/initialized"})
        return result

    def call(self, name: str, arguments: dict | None = None) -> dict:
        return self.request("tools/call", {"name": name, "arguments": arguments or {}})

    def call_json(self, name: str, arguments: dict | None = None):
        result = self.call(name, arguments)
        texts = [item.get("text", "") for item in result.get("content", [])
                 if item.get("type") == "text"]
        text = "\n".join(item for item in texts if item)
        if result.get("isError"):
            raise McpError(text or f"{name} failed")
        if not text:
            return None
        try:
            return json.loads(text)
        except json.JSONDecodeError:
            return text

    def config(self) -> dict:
        rows = self.call_json("config_list")["settings"]
        return {row["key"]: row["value"] for row in rows}

    def set_config(self, values: dict) -> dict:
        updated = {}
        for key, value in values.items():
            updated[key] = self.call_json("config_set", {"key": key, "value": value})
        return updated

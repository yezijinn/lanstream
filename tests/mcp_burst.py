"""Check an isolated desktop MCP server. No movement or configuration writes."""
import http.client
import json
import sys
import time


def post(conn, i, **extra):
    data = json.dumps({"jsonrpc": "2.0", "method": "tools/list", "id": i})
    conn.request("POST", "/mcp", data, {"Connection": "keep-alive",
                                       "X-Aim-Burst": "1", **extra})
    with conn.getresponse() as reply:
        body = json.loads(reply.read())
        if reply.status == 200:
            assert body["id"] == i and len(body["result"]["tools"]) == 24
        return reply.status


def verify(port):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    try:
        for i in range(256):
            assert post(conn, i) == 200
            if not i:
                first = conn.sock
                assert first is not None
            if i < 255:
                assert conn.sock is first
        assert conn.sock is None
        assert post(conn, 256) == 200
        assert post(conn, 257, Origin="https://example.invalid") == 401
        assert conn.sock is None
        assert post(conn, 258) == 200
        time.sleep(.35)
        assert conn.sock.recv(1) == b""
        print("PASS 256 exchanges, second request origin rejected, idle close")
    finally:
        conn.close()


if __name__ == "__main__":
    verify(int(sys.argv[1]))

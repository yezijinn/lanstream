"""Exercise the full GUI's local MCP validation, without starting a capture.

Usage: python tests/check_capture_mcp.py 8791
Run against an idle local LanStream GUI. No phone connection is needed.
"""
import json
import os
import sys
import urllib.request


def rpc(method, **params):
    url = "http://127.0.0.1:%d/mcp" % int(sys.argv[1])
    req = urllib.request.Request(url, json.dumps(dict(
        jsonrpc="2.0", id=85, method=method, params=params
    )).encode(), {"Content-Type": "application/json"})
    if os.getenv("LANSTREAM_MCP_TOKEN"):
        req.add_header("Authorization", "Bearer " + os.environ["LANSTREAM_MCP_TOKEN"])
    with urllib.request.urlopen(req, timeout=5) as reply:
        return json.load(reply)["result"]


def check_idle():
    value = rpc("tools/call", name="pc_sender_status", arguments={})
    if value.get("isError") or json.loads(value["content"][0]["text"])["running"]:
        raise RuntimeError("Stop the sender before running the capture validation test")
    if len(sys.argv) == 3:
        if sys.argv[2] not in ("--expect-single", "--expect-default"):
            raise ValueError("expected --expect-single or --expect-default")
        status = json.loads(value["content"][0]["text"])
        if status.get("jpegSingleThreadRequested") is not (sys.argv[2] == "--expect-single"):
            raise RuntimeError("Unexpected JPEG thread preference from pc_sender_status")


if __name__ == "__main__":
    tools = rpc("tools/list")["tools"]
    sender = next(tool for tool in tools if tool["name"] == "pc_sender_start")
    props = sender["inputSchema"]["properties"]
    assert props["captureMode"]["enum"] == [0, 1, 3, 4]
    assert props["captureMode"]["type"] == "integer"
    cases = [("captureMode", value, "ndi") for value in (-1, 2, 3, 4, 5, .5, True, "1")]
    for field in ("captureWindow", "capturePid"):
        assert props[field]["minimum"] == 1
        cases.extend((field, v, "udp") for v in [0, 1, 0.5, True, "1", 2147483648])
    assert props["wgcCropPool"]["type"] == "boolean"
    assert "WGC modes 1/3" in sender["description"]
    cases.extend(("wgcCropPool", v, "udp") for v in [True, 0, 1, "no"])
    cases.append(("wgcCropPool", True, "ndi"))
    for field in ("dxgiEarlyRelease", "dxgiFence", "dxgiPerfCores", "dxgiSpareCore", "dxgiInlineSubmit", "dxgiGpuYield", "dxgiFineTimer", "dxjpBatch", "dxjpGpuEvent", "dxjpMappedReadback", "dxjpCopyOverlap", "dxjpCadence", "dxgiMergeGuard", "dxgiPointerPredict"):
        assert props[field]["type"] == "boolean"
        cases.extend([(field, True, "ndi"), (field, 1, "udp"), (field, "no", "udp")])
    check_idle()
    for field, value, protocol in cases:
        # Invalid port is an independent backstop, checked after the options.
        args = {"protocol": protocol, "crop": 320, "port": -1, field: value}
        result = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert result["isError"] and field in result["content"][0]["text"], field
        check_idle()
    for extra in ({}, {"dxjpCadence":True, "captureMode":1}):
        args = dict(protocol="udp", port=0, dxgiMergeGuard=True, **extra)
        err = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert err["isError"] and "dxgiMergeGuard" in err["content"][0]["text"]
        check_idle()
    for extra in ({}, {"dxjpCadence":True, "captureMode":1}, {"dxjpCadence":True, "dxgiMergeGuard":True}):
        args = dict(protocol="udp", port=0, dxgiPointerPredict=True, **extra)
        err = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert err["isError"] and "dxgiPointerPredict" in err["content"][0]["text"]
        check_idle()
    for extra in ({"dxjpCopyOverlap":True}, {"captureMode":1}):
        args = dict(protocol="udp", port=-1, dxjpMappedReadback=True, **extra)
        err = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert err["isError"] and "dxjpMappedReadback" in err["content"][0]["text"]
        check_idle()
    for extra in ({"dxjpCopyOverlap":True}, {"gpuFlush":False}):
        args = dict(protocol="udp", crop=320, port=-1, dxjpGpuEvent=True, **extra)
        err = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert err["isError"] and "dxjpGpuEvent" in err["content"][0]["text"]
        check_idle()
    for mode, value, field in ((4,True,"wgcCropPool"), (1,1,"wgcCropPool"), (1,True,"port")):
        args = dict(protocol="udp", crop=320, port=-1, captureMode=mode, wgcCropPool=value)
        err = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert err["isError"] and field in err["content"][0]["text"], err
        check_idle()
    for field, conflict in (("dxgiPerfCores","fastWake"), ("dxgiGpuYield","gpuBoost")):
        for extra in ({"captureMode":1},{"dxjpCopyOverlap":True},{conflict:True}):
            args = dict(protocol="udp", crop=320, port=-1, gpuBoost=False, fastWake=False)
            args.update(extra)
            args[field] = True
            err = rpc("tools/call", name="pc_sender_start", arguments=args)
            assert err["isError"] and field in err["content"][0]["text"], err
            check_idle()
    for field in ("dxgiFence", "dxgiEarlyRelease"):
        for extra in ({"dxjpGpuEvent": False}, {"captureMode": 1}, {"dxjpMappedReadback": True}):
            args = dict(protocol="udp", port=-1, dxjpGpuEvent=True)
            args.update(extra)
            args[field] = True
            err = rpc("tools/call", name="pc_sender_start", arguments=args)
            assert err["isError"] and field in err["content"][0]["text"], err
            check_idle()
    for extra in ({"captureMode":1}, {"dxjpCadence":False}, {"dxjpGpuEvent":False}):
        args = dict(protocol="udp", port=-1, dxgiFineTimer=True, dxjpCadence=True, dxjpGpuEvent=True)
        args.update(extra)
        err = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert err["isError"] and "dxgiFineTimer" in err["content"][0]["text"], err
        check_idle()
    for extra in ({"fps":200}, {"dxgiFineTimer":False}, {"fastWake":True}, {"dxgiPerfCores":True}):
        args = dict(protocol="udp", port=-1, fps=240, fastWake=False, dxgiSpareCore=True,
                    dxgiFineTimer=True, dxjpCadence=True, dxjpGpuEvent=True)
        args.update(extra)
        err = rpc("tools/call", name="pc_sender_start", arguments=args)
        assert err["isError"] and "dxgiSpareCore" in err["content"][0]["text"], err
        check_idle()
    err = rpc("tools/call", name="pc_sender_start",
              arguments=dict(protocol="udp", port=-1, dxgiInlineSubmit=True))
    assert err["isError"] and "dxgiInlineSubmit" in err["content"][0]["text"], err
    check_idle()
    print(len(cases)+32, "invalid capture requests rejected")

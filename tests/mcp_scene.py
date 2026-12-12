"""Run with python tests/mcp_scene.py after building McpTestHost in Debug."""

import base64
import itertools
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time


def verify(host):
    ids = itertools.count(1)

    def rpc(method, **params):
        request = dict(jsonrpc="2.0", id=next(ids), method=method, params=params)
        host.stdin.write(json.dumps(request) + "\n")
        host.stdin.flush()
        line = host.stdout.readline()
        assert line, f"Host exited during {method} {params}"
        reply = json.loads(line)
        assert reply["id"] == request["id"], reply
        return reply

    def call(name, **args):
        reply = rpc("tools/call", name=name, arguments=args)
        assert "error" not in reply, reply
        result = reply["result"]
        assert not result.get("isError"), result
        return result.get("structuredContent", result["content"][0])

    rpc("initialize", protocolVersion="2025-11-25")
    tools = rpc("tools/list")["result"]["tools"]
    assert len({tool["name"] for tool in tools}) == len(tools) == 17
    call("wait_frames", count=3)
    stats = call("get_stats")
    assert stats["render"]["totalObjects"] == 2 and "vehicle" not in stats
    assert len(call("list_lights")["lights"]) == 1
    page = call("list_objects", limit=1)
    assert page["total"] == 2 and len(page["objects"]) == 1
    first = page["objects"][0]["id"]
    second = call("list_objects", offset=1)["objects"][0]["id"]
    assert first != second
    for query in ("BLOCK", "models/", "stone"):
        assert call("find_object", query=query)["total"] == 2
    assert not call("find_object", query="absent")["objects"]
    x, y = (stats["render"][key] // 2 for key in ("windowWidth", "windowHeight"))
    assert call("pick_object", x=x, y=y)["id"] == first

    def crop(**args):
        region = dict(x=x-32, y=y-32, width=64, height=64)
        png = base64.b64decode(call("capture_frame", region=region, scale=2, **args)["data"])
        assert png[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", png[16:24]) == (128, 128)
        return png

    baseline = crop()
    assert call("highlight_object", id=first, enabled=True)["highlighted"]
    assert crop() != baseline
    call("highlight_object", id=first, enabled=False)
    call("set_visibility", id=first, visible=False)
    assert call("pick_object", x=x, y=y)["id"] is None
    assert call("list_objects", visible=False)["total"] == 1
    assert crop() != baseline
    call("set_visibility", id=first, visible=True)
    obj = call("get_object", id=first)
    changed = call("set_transform", id=first, position=[-2, 0, 0], rotation=[0, 1, 0], scale=[2, 2, 2])
    assert changed["bounds"]["radius"] == 2 * obj["bounds"]["radius"]
    assert call("get_object", id=first)["position"] == [-2, 0, 0]
    assert call("get_object", id=second)["position"] == [2, 0, 0]
    assert call("set_transform", id=first, reset=True)["position"] == [0, 0, 0]
    call("set_camera", position=[0, 1, 5], lookAt=[0, 0, 0])
    assert call("get_stats")["camera"]["position"] == [0, 1, 5]
    call("set_camera", mode="player")
    assert not call("get_stats")["camera"]["freeCamera"]
    call("set_sun", angle=1, orbitEnabled=False)
    assert abs(call("get_stats")["sun"]["angleRadians"] - 1) < 1e-5
    call("set_settings", wireframe=True, ssao=False)
    crop(debug_view="depth")
    settings = call("get_stats")["settings"]
    assert settings["wireframe"] and not settings["ssao"] and settings["debugView"] == "final"
    for tool, args in [("find_object", {}), ("list_objects", {"limit": 129}),
                       ("get_object", {"id": -1}), ("pick_object", {"x": 1}),
                       ("set_transform", {"id": first, "position": [1, 2]}),
                       ("set_transform", {"id": first, "scale": [1, 2, 3], "reset": True}),
                       ("set_visibility", {"id": first, "visible": 1})]:
        assert rpc("tools/call", name=tool, arguments=args)["error"]["code"] == -32602
    for tool, args in [("get_object", {"id": 999999}), ("set_camera", {"mode": "vehicle"}),
                       ("set_settings", {"saveToDisk": True, "wireframe": False})]:
        assert rpc("tools/call", name=tool, arguments=args)["result"]["isError"]
    assert call("get_stats")["settings"]["wireframe"]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "test.mp4"
        call("record_video", action="start", output_path=str(path), scale=2, fps=15)
        for _ in range(8):
            crop()
            call("wait_frames", count=3)
        info = json.loads(call("record_video", action="stop")["text"])
        assert info["frames"] and path.stat().st_size > 0, info
    call("highlight_object", id=first, enabled=True)
    call("press_key", key="R")
    call("wait_frames", count=2)
    assert rpc("tools/call", name="get_object", arguments={"id": first})["result"]["isError"]
    assert not call("get_object", id=second)["highlighted"]
    call("press_key", key="T", action="down")
    call("wait_frames", count=2)
    start = time.monotonic()
    assert call("get_stats")["render"]["totalObjects"] == 1
    assert time.monotonic() - start >= 5
    call("press_key", key="T", action="up")
    print("MCP scene, renderer controls, validation, concurrent capture and task lifetime passed")


if __name__ == "__main__":
    exe = Path(sys.argv[1] if len(sys.argv) > 1 else "build/Debug/McpTestHost.exe").resolve()
    with subprocess.Popen([exe], cwd=exe.parent, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, encoding="utf-8", env=dict(os.environ, GCK_HEADLESS="1",
                                                               GCK_MUTE_AUDIO="1")) as process:
        watchdog = threading.Timer(90, process.kill)
        watchdog.start()
        try:
            verify(process)
        finally:
            process.stdin.close()
            process.wait()
            watchdog.cancel()
        assert process.returncode == 0

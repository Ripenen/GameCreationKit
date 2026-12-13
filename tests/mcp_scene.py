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

    def call_raw(name, **args):
        reply = rpc("tools/call", name=name, arguments=args)
        assert "error" not in reply, reply
        result = reply["result"]
        assert not result.get("isError"), result
        return result

    def call(name, **args):
        result = call_raw(name, **args)
        return result.get("structuredContent", result["content"][0])

    rpc("initialize", protocolVersion="2025-11-25")
    tools = rpc("tools/list")["result"]["tools"]
    tool_names = {tool["name"] for tool in tools}
    assert len(tool_names) == len(tools) == 30, (len(tools), sorted(tool_names))
    for expected in (
        "capture_frame", "capture_debug_set", "press_key", "hold_key", "mouse_input",
        "pause", "resume", "step_frames", "wait_frames",
        "set_time_scale", "set_random_seed", "wait_until", "run_sequence",
        "get_stats", "profile_frames", "set_camera", "set_settings", "set_sun", "record_video",
        "list_objects", "find_object", "get_object", "set_transform",
        "set_visibility", "highlight_object", "pick_object", "list_lights",
        "load_level", "get_game_state", "fail_tool",
    ):
        assert expected in tool_names, f"Missing tool {expected}"

    call("wait_frames", count=3)
    stats = call("get_stats")
    assert stats["render"]["totalObjects"] == 2 and "vehicle" not in stats
    assert "simulation" in stats and not stats["simulation"]["paused"]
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

    # --- Full graphics debug modes & capture_debug_set ---
    call("set_settings", wireframe=False, debugView="final")
    all_views = [
        "final", "albedo", "roughness", "lighting_only", "shadow_cascades",
        "overdraw", "lod", "object_id", "collision", "bounding_boxes",
        "skeleton", "wireframe", "normals", "depth", "ssao", "shadow_mask",
    ]
    debug_region = dict(x=x - 48, y=y - 48, width=96, height=96)
    u_pre_dbg = call("get_game_state")["updateCount"]
    dbg_raw = call_raw("capture_debug_set", views=all_views, region=debug_region, scale=1, layout="separate")
    u_post_dbg = call("get_game_state")["updateCount"]
    dbg_summary = dbg_raw["structuredContent"]
    assert dbg_summary["frozen"] and dbg_summary["layout"] == "separate"
    assert dbg_summary["views"] == all_views and dbg_summary["imageCount"] == len(all_views)
    assert len(dbg_raw["content"]) == 1 + len(all_views)
    # Simulation must remain frozen while capturing all 16 views, then restore unpaused state.
    assert u_post_dbg - u_pre_dbg <= 2, (u_pre_dbg, u_post_dbg)
    assert not call("get_stats")["simulation"]["paused"]

    view_pngs = {}
    for idx, vname in enumerate(all_views):
        png_bytes = base64.b64decode(dbg_raw["content"][1 + idx]["data"])
        assert png_bytes[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", png_bytes[16:24]) == (96, 96)
        view_pngs[vname] = png_bytes

    # Core shader and overlay views must produce visually distinct captures.
    assert view_pngs["albedo"] != view_pngs["lighting_only"]
    assert view_pngs["albedo"] != view_pngs["normals"]
    assert view_pngs["roughness"] != view_pngs["depth"]
    assert view_pngs["overdraw"] != view_pngs["final"]
    assert view_pngs["object_id"] != view_pngs["final"]
    assert view_pngs["lod"] != view_pngs["final"]
    assert view_pngs["bounding_boxes"] != view_pngs["final"]
    assert view_pngs["collision"] != view_pngs["final"]
    assert view_pngs["wireframe"] != view_pngs["final"]

    # Grid contact sheet + disk save verification
    with tempfile.TemporaryDirectory() as tmp:
        grid_views = ["final", "albedo", "normals", "roughness", "lod", "collision"]
        grid_raw = call_raw(
            "capture_debug_set",
            views=grid_views,
            region=debug_region,
            scale=1,
            layout="grid",
            columns=3,
            output_dir=tmp,
        )
        grid_summary = grid_raw["structuredContent"]
        assert grid_summary["layout"] == "grid" and grid_summary["imageCount"] == 1
        assert len(grid_raw["content"]) == 2
        grid_png = base64.b64decode(grid_raw["content"][1]["data"])
        # 3 cols x 2 rows of 96x96 with 2px gaps -> (292, 194)
        assert grid_png[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", grid_png[16:24]) == (292, 194)
        saved_grid = Path(grid_summary["savedFiles"][0])
        assert saved_grid.exists() and saved_grid.read_bytes() == grid_png

        sep_raw = call_raw(
            "capture_debug_set",
            views=["final", "object_id"],
            region=debug_region,
            layout="separate",
            output_dir=tmp,
        )
        assert len(sep_raw["structuredContent"]["savedFiles"]) == 2
        for fp in sep_raw["structuredContent"]["savedFiles"]:
            assert Path(fp).exists() and Path(fp).stat().st_size > 0

    # capture_debug_set inside run_sequence forwards images cleanly
    seq_dbg = call_raw(
        "run_sequence",
        steps=[
            {"capture_debug_set": {"views": ["albedo", "overdraw"], "region": debug_region, "layout": "separate"}},
        ],
    )
    assert len(seq_dbg["content"]) == 3
    assert seq_dbg["structuredContent"]["steps"][0]["imageIndices"] == [0, 1]

    # Restore wireframe=True for downstream assertions
    call("set_settings", wireframe=True)

    # --- Custom game tools & validation ---
    assert call("load_level", level="Hallway")["level"] == "Hallway"
    assert call("get_game_state")["level"] == "Hallway"
    assert rpc("tools/call", name="load_level", arguments={})["error"]["code"] == -32602

    # --- Pause, step_frames, time_scale, fixed_dt ---
    paused = call("pause")
    assert paused["paused"]
    gs0 = call("get_game_state")
    time.sleep(0.15)
    # Rendering and scene inspection still work while simulation is paused.
    assert len(call("list_objects")["objects"]) == 2
    assert crop() is not None
    gs1 = call("get_game_state")
    assert gs1["updateCount"] == gs0["updateCount"], (gs0, gs1)

    stepped = call("step_frames", count=5, fixed_dt=0.02)
    assert stepped["paused"] and stepped["stepped"] == 5
    gs2 = call("get_game_state")
    assert gs2["updateCount"] == gs1["updateCount"] + 5
    assert abs((gs2["simTime"] - gs1["simTime"]) - 0.10) < 1e-5

    ts = call("set_time_scale", scale=2.0)
    assert abs(ts["timeScale"] - 2.0) < 1e-6
    call("step_frames", count=5, fixed_dt=0.02)
    gs3 = call("get_game_state")
    assert gs3["updateCount"] == gs2["updateCount"] + 5
    assert abs((gs3["simTime"] - gs2["simTime"]) - 0.20) < 1e-5
    call("set_time_scale", scale=1.0, fixed_dt=None)

    # --- Deterministic run_sequence + set_random_seed + hold_key + press_key + capture_frame ---
    def run_reproducible_scenario():
        raw = call_raw(
            "run_sequence",
            fixed_dt=0.02,
            steps=[
                {"set_random_seed": 1337},
                {"load_level": "Tavern"},
                {"wait_frames": 4},
                {"hold_key": "W", "frames": 15},
                {"press_key": "E"},
                {"wait_frames": 3},
                {"capture_frame": {"region": {"x": x - 16, "y": y - 16, "width": 32, "height": 32}, "scale": 1}},
                {"get_game_state": True},
                {"get_stats": True},
            ],
        )
        summary = raw["structuredContent"]
        assert summary["completedSteps"] == summary["totalSteps"] == 9, summary
        assert len(raw["content"]) == 2 and raw["content"][1]["type"] == "image"
        png = base64.b64decode(raw["content"][1]["data"])
        assert png[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", png[16:24]) == (32, 32)
        game_state = summary["steps"][7]["result"]
        stats_step = summary["steps"][8]["result"]
        assert stats_step["render"]["totalObjects"] == 2
        return game_state, png

    run1, png1 = run_reproducible_scenario()
    run2, png2 = run_reproducible_scenario()
    assert run1["level"] == "Tavern"
    assert run1["wHeldFrames"] == 15 and run1["wPressedCount"] == 1 and run1["wReleasedCount"] == 1, run1
    assert run1["ePressedCount"] == 1, run1
    assert run1["lastSeed"] == 1337
    assert run1["rolledValue"] == run2["rolledValue"]
    assert run1["moverX"] == run2["moverX"], (run1, run2)
    assert png1 == png2

    # --- wait_until against custom game state and default get_stats ---
    call("set_random_seed", seed=777)
    call("load_level", level="Arena")
    call("press_key", key="W", action="down")
    wu = call("wait_until", tool="get_game_state", path="moverX", gte=0.5, timeout_frames=60, fixed_dt=0.02)
    call("press_key", key="W", action="up")
    assert wu["matched"] and wu["value"] >= 0.5 and 10 <= wu["waitedFrames"] <= 20, wu

    cur_frame = call("get_stats")["simulation"]["simFrame"]
    wu2 = call("wait_until", path="simulation.simFrame", gte=cur_frame + 3, timeout_frames=20, fixed_dt=0.02)
    assert wu2["matched"] and wu2["value"] >= cur_frame + 3

    # wait_until timeout returns isError
    wu_timeout = rpc("tools/call", name="wait_until",
                     arguments={"tool": "get_game_state", "path": "level", "eq": "NeverExists",
                                "timeout_frames": 3, "fixed_dt": 0.02})
    assert wu_timeout["result"]["isError"]

    # run_sequence error stopping & validation
    seq_err = rpc("tools/call", name="run_sequence",
                  arguments={"steps": [{"load_level": "A"}, {"fail_tool": True}, {"load_level": "B"}]})
    assert seq_err["result"]["isError"]
    assert seq_err["result"]["structuredContent"]["completedSteps"] == 1
    assert call("get_game_state")["level"] == "A"

    # Resume live simulation
    resumed = call("resume")
    assert not resumed["paused"]
    u_before = call("get_game_state")["updateCount"]
    call("wait_frames", count=3)
    assert call("get_game_state")["updateCount"] >= u_before + 3

    # Deterministic run_sequence while unpaused must restore unpaused state on completion
    live_seq = call(
        "run_sequence",
        fixed_dt=0.02,
        steps=[
            {"set_random_seed": 1337},
            {"load_level": "Tavern"},
            {"wait_frames": 4},
            {"hold_key": "W", "frames": 15},
            {"press_key": "E"},
            {"wait_frames": 3},
            {"get_game_state": True},
        ],
    )
    assert live_seq["steps"][6]["result"]["moverX"] == run1["moverX"]
    assert not call("get_stats")["simulation"]["paused"]

    # --- Automated interval profiler (profile_frames) ---
    def check_dist(d, label):
        for k in ("avg", "min", "max", "p50", "p95", "p99"):
            assert k in d and d[k] >= 0.0, (label, d)
        assert d["min"] <= d["p50"] + 1e-9 <= d["p95"] + 1e-9 <= d["p99"] + 1e-9 <= d["max"] + 1e-9, (label, d)
        assert d["min"] <= d["avg"] + 1e-9 <= d["max"] + 1e-9, (label, d)

    call("set_settings", shadows="low", ssao=True, wireframe=False)
    prof = call("profile_frames", frames=20, warmup_frames=5, gpu_passes=True)
    assert prof["frames"] == 20 and prof["warmupFrames"] == 5 and prof["gpuPassesEnabled"]
    assert prof["gpuTimestampsAvailable"] and prof["durationSeconds"] > 0.0, prof
    assert prof["adapter"]["name"] and prof["adapter"]["dedicatedVideoMemoryMB"] > 0.0, prof["adapter"]
    assert prof["fps"]["avg"] > 0.0 and prof["fps"]["min"] <= prof["fps"]["max"] + 1e-6, prof["fps"]
    assert prof["fps"]["low1Percent"] <= prof["fps"]["low5Percent"] + 1e-6 <= prof["fps"]["median"] + 1e-6, prof["fps"]
    for key in ("frameTimeMs", "cpuWorkMs", "gpuFrameMs", "presentWaitMs"):
        check_dist(prof[key], key)
    assert prof["frameTimeMs"]["avg"] > 0.0 and prof["cpuWorkMs"]["avg"] > 0.0 and prof["gpuFrameMs"]["avg"] > 0.0

    cpu_bd = prof["cpuBreakdownMs"]
    for key in ("gameUpdate", "physics", "gameLogic", "renderCpu", "renderOffscreen", "drawOverlay"):
        check_dist(cpu_bd[key], f"cpuBreakdownMs.{key}")
    custom_scopes = {s["name"]: s for s in cpu_bd["customScopes"]}
    assert "TestAI" in custom_scopes and custom_scopes["TestAI"]["activeFrames"] == 20, custom_scopes

    gpu_passes = prof["gpuPasses"]
    assert len(gpu_passes) >= 6, gpu_passes
    for i in range(1, len(gpu_passes)):
        assert gpu_passes[i - 1]["avgMs"] >= gpu_passes[i]["avgMs"] - 1e-9, gpu_passes
    pass_map = {p["name"]: p for p in gpu_passes}
    for pname in ("Shadow Maps", "Depth Pre-pass", "SSAO", "Temporal Shadows",
                  "Geometry", "Volumetric lighting", "Post-processing", "UI"):
        assert pname in pass_map, (pname, list(pass_map.keys()))
        p = pass_map[pname]
        assert p["activeFrames"] == 20, p
        assert 0.0 <= p["minMs"] <= p["p50Ms"] + 1e-9 <= p["p95Ms"] + 1e-9 <= p["p99Ms"] + 1e-9 <= p["maxMs"] + 1e-9, p

    mem = prof["memory"]
    assert mem["ramWorkingSetMB"] > 0.0 and mem["ramPrivateMB"] > 0.0, mem
    assert mem["ramPeakWorkingSetMB"] >= mem["ramWorkingSetMB"] - 1.0, mem
    assert mem["vramAvailable"] and mem["vramUsageMB"] > 0.0 and mem["vramBudgetMB"] > 0.0 and mem["vramTotalMB"] > 0.0, mem

    rnd = prof["render"]
    assert rnd["totalObjects"]["avg"] == 2.0
    assert rnd["culledObjects"]["avg"] == rnd["totalObjects"]["avg"] - rnd["visibleObjects"]["avg"]
    assert rnd["totalDrawCalls"]["avg"] == rnd["instancedDrawCalls"]["avg"] + rnd["shadowDrawCalls"]["avg"]
    assert rnd["renderedTriangles"]["avg"] > 0.0 and rnd["shadowDrawCalls"]["avg"] > 0.0 and rnd["shadowTriangles"]["avg"] > 0.0
    assert rnd["skinnedVertices"]["avg"] == 0.0
    print(
        f"Profiler sample ({prof['adapter']['name']}): "
        f"fps={prof['fps']['avg']:.1f} frame={prof['frameTimeMs']['avg']:.2f}ms "
        f"cpuWork={prof['cpuWorkMs']['avg']:.3f}ms gpu={prof['gpuFrameMs']['avg']:.3f}ms "
        f"ram={mem['ramWorkingSetMB']:.1f}MB vram={mem['vramUsageMB']:.1f}MB "
        f"passes={[(p['name'], round(p['avgMs'], 4)) for p in gpu_passes]}"
    )

    # profile_frames with gpu_passes=False and warmup_frames=0 (verifies zero-warmup GPU flush)
    prof_nogpu = call("profile_frames", frames=5, warmup_frames=0, gpu_passes=False)
    assert prof_nogpu["frames"] == 5 and prof_nogpu["warmupFrames"] == 0 and not prof_nogpu["gpuPassesEnabled"]
    assert prof_nogpu["gpuPasses"] == [] and prof_nogpu["gpuTimestampsAvailable"] and prof_nogpu["gpuFrameMs"]["avg"] > 0.0

    # profile_frames while paused steps exact warmup + frames and preserves paused state
    call("pause")
    sim_before = call("get_stats")["simulation"]["simFrame"]
    prof_paused = call("profile_frames", frames=6, warmup_frames=2, gpu_passes=True, fixed_dt=0.02)
    assert prof_paused["simulation"]["paused"]
    assert prof_paused["simulation"]["simFrame"] == sim_before + 8, (sim_before, prof_paused["simulation"])
    assert any(p["name"] == "Volumetric lighting" and p["activeFrames"] == 6 for p in prof_paused["gpuPasses"])
    call("resume")

    # profile_frames inside run_sequence
    seq_prof = call("run_sequence", steps=[{"profile_frames": {"frames": 4, "warmup_frames": 1, "gpu_passes": True}}])
    assert seq_prof["steps"][0]["result"]["frames"] == 4 and len(seq_prof["steps"][0]["result"]["gpuPasses"]) > 0

    call("set_settings", shadows="off", ssao=False, wireframe=True)

    # --- Parameter validation ---
    for tool, args in [("find_object", {}), ("list_objects", {"limit": 129}),
                       ("get_object", {"id": -1}), ("pick_object", {"x": 1}),
                       ("set_transform", {"id": first, "position": [1, 2]}),
                       ("set_transform", {"id": first, "scale": [1, 2, 3], "reset": True}),
                       ("set_visibility", {"id": first, "visible": 1}),
                       ("step_frames", {"count": 0}),
                       ("set_time_scale", {}),
                       ("set_time_scale", {"scale": -1}),
                       ("set_random_seed", {"seed": -5}),
                       ("hold_key", {"key": "W", "frames": 0}),
                       ("wait_until", {"path": "render.totalObjects"}),
                       ("run_sequence", {"steps": []}),
                       ("run_sequence", {"steps": [{"run_sequence": {"steps": [{"pause": True}]}}]}),
                       ("capture_debug_set", {"views": []}),
                       ("capture_debug_set", {"views": ["nonexistent_mode"]}),
                       ("capture_debug_set", {"layout": "invalid"}),
                       ("capture_debug_set", {"columns": 0}),
                       ("profile_frames", {"frames": 0}),
                       ("profile_frames", {"frames": 3601}),
                       ("profile_frames", {"warmup_frames": -1}),
                       ("profile_frames", {"gpu_passes": "yes"}),
                       ("profile_frames", {"fixed_dt": 0}),
                       ("profile_frames", {"unknown": 1})]:
        assert rpc("tools/call", name=tool, arguments=args)["error"]["code"] == -32602, (tool, args)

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
    print("MCP architecture, custom tools, simulation control, determinism, and scene tests passed")


if __name__ == "__main__":
    exe = Path(sys.argv[1] if len(sys.argv) > 1 else "build/Debug/McpTestHost.exe").resolve()
    with subprocess.Popen([exe], cwd=exe.parent, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, encoding="utf-8", env=dict(os.environ, GCK_HEADLESS="1",
                                                               GCK_MUTE_AUDIO="1")) as process:
        watchdog = threading.Timer(180, process.kill)
        watchdog.start()
        try:
            verify(process)
        finally:
            process.stdin.close()
            process.wait()
            watchdog.cancel()
        assert process.returncode == 0

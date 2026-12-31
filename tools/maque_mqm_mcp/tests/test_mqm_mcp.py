#!/usr/bin/env python3
r"""Unit / integration tests for maque_mqm_mcp.

Run from repo root:
    C:\Python314\python.exe -m unittest discover -s tools/maque_mqm_mcp/tests -v

GPU/player-dependent tests skip automatically when no maque_player is available.
Set MQM_MCP_SKIP_RENDER=1 to force-skip render tests.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve()
TOOL_DIR = HERE.parents[1]
REPO_ROOT = HERE.parents[3]
if str(TOOL_DIR) not in sys.path:
    sys.path.insert(0, str(TOOL_DIR))

from mqm_mcp.analyzer import inspect_model, validate_model  # noqa: E402
from mqm_mcp.common import ToolError, find_cli, find_player  # noqa: E402
from mqm_mcp.compare import compare_images  # noqa: E402
from mqm_mcp.doctor import doctor  # noqa: E402
from mqm_mcp.preview import preview_model  # noqa: E402

J20 = str(REPO_ROOT / "scenes" / "j20" / "models" / "j20.mqm")
TURRET = str(REPO_ROOT / "scenes" / "runtime_model" / "models" / "turret.mqm")

try:
    find_cli()
    HAS_CLI = True
except ToolError:
    HAS_CLI = False

try:
    find_player()
    HAS_PLAYER = True
except ToolError:
    HAS_PLAYER = False

CAN_RENDER = HAS_PLAYER and os.environ.get("MQM_MCP_SKIP_RENDER") != "1"


class AnalyzerTests(unittest.TestCase):
    @unittest.skipUnless(HAS_CLI, "maque_mqm_cli not built")
    def test_validate_j20(self):
        v = validate_model(J20)
        self.assertTrue(v["ok"], v.get("error"))
        self.assertEqual(v["stats"], {"materials": 25, "groups": 12, "parts": 48,
                                      "vertices": 21146, "triangles": 24874})
        self.assertEqual(v["warnings"], [])
        self.assertEqual(v["offground"], [])
        self.assertEqual([c["id"] for c in v["checks"]], ["ground", "textures", "lint", "budget"])
        self.assertTrue(all(c["status"] == "ok" for c in v["checks"]))
        self.assertAlmostEqual(v["bounds"]["size"][0], 13.087, places=2)
        self.assertAlmostEqual(v["bounds"]["size"][2], 20.7313, places=2)
        self.assertEqual(v["source"]["statements"], 197)
        self.assertTrue(v["lint"] == [])

    @unittest.skipUnless(HAS_CLI, "maque_mqm_cli not built")
    def test_inspect_group_and_world_bounds(self):
        # Turret's barrel bucket is authored relative to group pivot (0,1.06,0.28);
        # world-space bounds must lift it back above the ground.
        ins = inspect_model(TURRET, group="yaw/barrel")
        self.assertTrue(ins["ok"])
        names = {p["name"] for p in ins["parts"]}
        self.assertEqual(names, {"yaw/barrel/gunmetal", "yaw/barrel/accent"})
        for p in ins["parts"]:
            self.assertGreaterEqual(p["bounds"]["min"][1], 0.85)
            self.assertLess(p["bounds"]["min"][1], 0.9)
            self.assertIn("local_bounds", p)
        v = validate_model(TURRET)
        self.assertTrue(v["ok"])
        self.assertEqual(v["offground"], [])

        fins = inspect_model(J20, group="fins")
        self.assertEqual(len(fins["parts"]), 4)
        self.assertTrue(all(p["group"].startswith("fins") for p in fins["parts"]))
        q = inspect_model(J20, query="canopy")
        self.assertGreaterEqual(q["parts_matched"], 1)
        self.assertTrue(any("canopy" in p["name"] for p in q["parts"]))
        pg = inspect_model(J20, limit=3, offset=2)
        self.assertEqual(len(pg["parts"]), 3)
        self.assertEqual(pg["parts"][0]["index"], 2)

    @unittest.skipUnless(HAS_CLI, "maque_mqm_cli not built")
    def test_compile_error_and_preview_error(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "broken.mqm"
            p.write_text("version 1\nfoo = box(1, 2,\n", encoding="utf-8")
            v = validate_model(str(p))
            self.assertFalse(v["ok"])
            self.assertEqual(v["diagnostics"][0]["code"], "compile")
            self.assertGreaterEqual(v["diagnostics"][0]["line"], 1)
            self.assertIn("broken.mqm", v["error"]["formatted"])
            with self.assertRaises(ToolError) as cm:
                preview_model(str(p), views=["hero"], width=320, height=240, inline="none",
                              out_dir=str(Path(td) / "out"))
            self.assertEqual(cm.exception.code, "compile_error")

    @unittest.skipUnless(HAS_CLI, "maque_mqm_cli not built")
    def test_ground_and_lint_warnings(self):
        src = (
            'version 1\n'
            'mat("m", color="#808080", roughness=0.6)\n'
            'sunk = box(1, 1, 1, y0=-1) | mat("m")\n'
            'spin = box(0.2, 0.2, 0.2, y0=0.2) | move(0, 0.5, 0) | rot(0, 20, 0) | mat("m")\n'
        )
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "warn.mqm"
            p.write_text(src, encoding="utf-8")
            v = validate_model(str(p), ground=0.0)
            self.assertTrue(v["ok"])
            codes = {w["code"] for w in v["warnings"]}
            self.assertIn("below_ground", codes)
            self.assertIn("transform_order", codes)
            self.assertEqual(len(v["offground"]), 1)
            self.assertEqual(v["offground"][0]["part"], "m")
            self.assertEqual(v["lint"][0]["line"], 4)
            # ground=null disables the ground check
            v2 = validate_model(str(p), ground=None)
            self.assertNotIn("below_ground", {w["code"] for w in v2["warnings"]})
            self.assertTrue(any(w["code"] == "transform_order" for w in v2["warnings"]))


class CompareTests(unittest.TestCase):
    def _make(self, path: Path, bg, rect, size=(200, 200)):
        im = Image.new("RGB", size, bg)
        ImageDraw.Draw(im).rectangle(rect, fill=(205, 212, 220))
        im.save(path)

    def test_overlay_and_diff(self):
        with tempfile.TemporaryDirectory() as td:
            td = Path(td)
            a = td / "a.png"
            b = td / "b.png"
            self._make(a, (10, 13, 18), (40, 60, 160, 140))
            self._make(b, (245, 245, 245), (50, 80, 250, 180), size=(300, 300))
            r = compare_images(str(a), str(b), mode="overlay", out_dir=str(td / "cmp"))
            self.assertTrue(r["ok"])
            self.assertEqual(r["align"], "x")
            self.assertAlmostEqual(r["scale_b_to_a"], 121 / 201, places=3)
            self.assertGreater(r["mask_iou"], 0.74)
            self.assertTrue(Path(r["output"]).is_file())
            self.assertEqual(r["bbox_a"], [40, 60, 161, 141])
            self.assertEqual(r["bbox_b"], [50, 80, 251, 181])
            self.assertIn("mask_iou", r)

            d = compare_images(str(a), str(a), mode="diff", out_dir=str(td / "diff"))
            self.assertEqual(d["mean_abs_diff"], 0.0)
            self.assertEqual(d["changed_fraction"], 0.0)
            self.assertEqual(d["changed_pixels"], 0)
            self.assertTrue(Path(d["output"]).is_file())

            # rotate_b=90 turns the wide bbox into a tall one
            r2 = compare_images(str(a), str(b), mode="overlay", rotate_b=90, out_dir=str(td / "cmp2"))
            self.assertEqual(r2["align"], "x")
            self.assertAlmostEqual(r2["b_extent"][0], 100, delta=2)

            # largest-component mode ignores a neighbouring drawing in the crop
            b2 = td / "b2.png"
            self._make(b2, (245, 245, 245), (50, 80, 250, 180), size=(300, 300))
            im2 = Image.open(b2)
            ImageDraw.Draw(im2).rectangle((5, 5, 25, 25), fill=(205, 212, 220))
            im2.save(b2)
            r3 = compare_images(str(a), str(b2), mode="overlay", component="largest",
                                out_dir=str(td / "cmp3"))
            self.assertEqual(r3["component"], "largest")
            self.assertEqual(r3["bbox_b"], [50, 80, 251, 181])
            self.assertGreater(r3["mask_iou"], 0.74)

    def test_bad_inputs(self):
        with tempfile.TemporaryDirectory() as td:
            a = Path(td) / "a.png"
            Image.new("RGB", (20, 20), (0, 0, 0)).save(a)
            with self.assertRaises(ToolError) as cm:
                compare_images(str(a), str(Path(td) / "missing.png"))
            self.assertEqual(cm.exception.code, "missing_image")
            with self.assertRaises(ToolError) as cm2:
                compare_images(str(a), str(a), mode="bad")
            self.assertEqual(cm2.exception.code, "bad_mode")
            with self.assertRaises(ToolError) as cm3:
                compare_images(str(a), str(a), component="bad")
            self.assertEqual(cm3.exception.code, "bad_component")


class RenderTests(unittest.TestCase):
    @unittest.skipUnless(HAS_CLI and CAN_RENDER, "renderer unavailable")
    def test_preview_batch_and_focus(self):
        with tempfile.TemporaryDirectory() as td:
            p = preview_model(J20, views=["hero", "wire:top"], width=480, height=320,
                              contact_sheet=True, inline="sheet", out_dir=str(Path(td) / "p1"))
            self.assertTrue(p["ok"])
            self.assertEqual([v["name"] for v in p["views"]], ["hero", "wire_top"])
            for v in p["views"]:
                self.assertTrue(Path(v["path"]).is_file(), v["path"])
                self.assertEqual(v["mode"], "wire" if "wire" in v["name"] else "shaded")
            self.assertTrue(Path(p["contact_sheet"]).is_file())
            self.assertIn("render_seconds", p)
            # hero (shaded) and wire_top (wireframe) must be visibly different
            with Image.open(p["views"][0]["path"]) as im1, Image.open(p["views"][1]["path"]) as im2:
                self.assertEqual(im1.size, (480, 320))
                self.assertNotEqual(im1.tobytes(), im2.tobytes())

            f = preview_model(J20, views=["hero", "top"], focus="cockpit", width=480, height=320,
                              contact_sheet=False, inline="none", out_dir=str(Path(td) / "p2"))
            self.assertEqual(f["focus"], "group:cockpit")
            self.assertIn("cockpit/", ",".join(f["focus_parts"]) + "/")
            self.assertTrue(all(Path(v["path"]).is_file() for v in f["views"]))
            self.assertLess(f["focus_bounds"]["size"][0], 2.0)
            self.assertGreater(f["bounds"]["size"][0], 10.0)

    @unittest.skipUnless(HAS_CLI and CAN_RENDER, "renderer unavailable")
    def test_ground_and_bad_focus(self):
        with tempfile.TemporaryDirectory() as td:
            p = preview_model(TURRET, views=["hero"], width=400, height=300, ground=True,
                              contact_sheet=False, inline="none", out_dir=str(Path(td) / "g"))
            self.assertTrue(p["ok"])
            self.assertTrue(p["ground"])
            with self.assertRaises(ToolError) as cm:
                preview_model(J20, views=["hero"], focus="does-not-exist", inline="none",
                              out_dir=str(Path(td) / "bad"))
            self.assertEqual(cm.exception.code, "focus_not_found")
            with self.assertRaises(ToolError) as cm2:
                preview_model(J20, views=["nope"], inline="none", out_dir=str(Path(td) / "bad2"))
            self.assertEqual(cm2.exception.code, "bad_views")

    @unittest.skipUnless(HAS_CLI and CAN_RENDER, "renderer unavailable")
    def test_doctor(self):
        r = doctor(probe_render=True)
        self.assertTrue(r["ok"], r)
        self.assertTrue(r["probe"]["compile_ok"])
        self.assertTrue(r["probe"]["render_ok"], r["probe"].get("issues"))
        self.assertTrue(Path(r["probe"]["render_image"]).is_file())


class ProtocolTests(unittest.TestCase):
    @unittest.skipUnless(HAS_CLI, "maque_mqm_cli not built")
    def test_stdio_protocol(self):
        srv = [sys.executable, str(TOOL_DIR / "run_server.py")]
        proc = subprocess.Popen(srv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True, encoding="utf-8", cwd=str(REPO_ROOT))
        try:
            def send(obj):
                proc.stdin.write(json.dumps(obj, ensure_ascii=False) + "\n")
                proc.stdin.flush()

            def recv():
                line = proc.stdout.readline()
                if not line:
                    err = proc.stderr.read() if proc.stderr else ""
                    self.fail("server closed stdout; stderr=" + err)
                return json.loads(line)

            send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                  "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                             "clientInfo": {"name": "unit-test", "version": "1"}}})
            init = recv()
            self.assertEqual(init["result"]["protocolVersion"], "2025-11-25")
            self.assertEqual(init["result"]["serverInfo"]["name"], "maque-mqm-mcp")
            self.assertIn("tools", init["result"]["capabilities"])

            send({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
            tools = recv()["result"]["tools"]
            names = {t["name"] for t in tools}
            self.assertEqual(names, {"mqm_validate", "mqm_inspect", "mqm_preview", "mqm_compare", "mqm_doctor"})
            for t in tools:
                self.assertEqual(t["inputSchema"]["type"], "object")

            send({"jsonrpc": "2.0", "id": 3, "method": "tools/call",
                  "params": {"name": "mqm_validate", "arguments": {"model": "scenes/j20/models/j20.mqm"}}})
            r = recv()["result"]
            self.assertFalse(r["isError"])
            payload = json.loads(r["content"][0]["text"])
            self.assertTrue(payload["ok"])
            self.assertEqual(payload["stats"]["parts"], 48)

            send({"jsonrpc": "2.0", "id": 4, "method": "tools/call",
                  "params": {"name": "mqm_validate", "arguments": {"model": "no/such/file.mqm"}}})
            r4 = recv()["result"]
            self.assertTrue(r4["isError"])
            err = json.loads(r4["content"][0]["text"])
            self.assertEqual(err["error"]["code"], "missing_model")

            send({"jsonrpc": "2.0", "id": 5, "method": "resources/list"})
            res = recv()["result"]["resources"]
            self.assertTrue(any(x["uri"] == "mqm://guide/quickstart" for x in res))
            send({"jsonrpc": "2.0", "id": 6, "method": "resources/read",
                  "params": {"uri": "mqm://guide/quickstart"}})
            rr = recv()["result"]
            self.assertIn("MQM quick reference", rr["contents"][0]["text"])

            send({"jsonrpc": "2.0", "id": 7, "method": "tools/call",
                  "params": {"name": "mqm_preview", "arguments": {
                      "model": "scenes/j20/models/j20.mqm", "views": ["hero", "wire:top"],
                      "width": 480, "height": 320, "inline": "sheet",
                      "out_dir": str(REPO_ROOT / ".cache" / "mqm_mcp" / "test_protocol")}}})
            rp = recv()["result"]
            if CAN_RENDER:
                self.assertFalse(rp["isError"], rp["content"][0]["text"][:300])
                types = [c["type"] for c in rp["content"]]
                self.assertIn("image", types)
                payload = json.loads(rp["content"][0]["text"])
                self.assertTrue(payload["ok"])
                self.assertEqual(len(payload["views"]), 2)
                self.assertTrue(all(Path(v["path"]).is_file() for v in payload["views"]))
            else:
                self.assertTrue(rp["isError"])

            send({"jsonrpc": "2.0", "id": 8, "method": "tools/call",
                  "params": {"name": "mqm_does_not_exist", "arguments": {}}})
            r8 = recv()["result"]
            self.assertTrue(r8["isError"])
            self.assertEqual(json.loads(r8["content"][0]["text"])["error"]["code"], "unknown_tool")

            send({"jsonrpc": "2.0", "id": 9, "method": "ping"})
            self.assertEqual(recv()["result"], {})
        finally:
            try:
                proc.stdin.close()
            except Exception:
                pass
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
            for stream in (proc.stdout, proc.stderr):
                if stream:
                    stream.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)

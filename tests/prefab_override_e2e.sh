#!/usr/bin/env bash
# Prefab override / variant 端到端（docs/39）：
#   · 实例级 overrides（路径选择、空路径唯一根、重名 [n]、嵌套字段、字符串/数值）；
#   · variant_of 链（base ← variant_mid ← variant_leaf，实例覆盖优先；variant 追加实体）；
#   · 内联 source 简写的 overrides；
#   · 非法 override / 循环 variant / 缺失 base 的诊断且不崩溃；
#   · 未 bake 保存只写 PrefabInstance（不写展开子树）→ 重载仍为同构实体且 override 生效；
#   · bake 后保存写展开子树 → 重载不再展开（实体数不翻倍）、嵌套字段值已固化；
#   · 同一输入两次保存产物逐字节一致（确定性）。
set -u

PLAYER="${1:?player path}"
FIXTURES="${2:?fixture dir}"
WORK="${3:?work dir}"

[ -x "$PLAYER" ] || { echo "prefab_override_e2e: skip（缺 maque_player: $PLAYER）"; exit 77; }
[ -f "$FIXTURES/main.scn" ] || { echo "prefab_override_e2e: skip（缺夹具 $FIXTURES）"; exit 77; }

# shellcheck source=tests/maque_python.sh
. "$(dirname "$0")/maque_python.sh"
if [ "$HAVE_PY" -ne 1 ]; then
    echo "prefab_override_e2e: skip（需要 Python 3）"
    exit 77
fi

rm -rf "$WORK"
mkdir -p "$WORK/fixture"
cp -R "$FIXTURES/." "$WORK/fixture/"

"$PY" - "$PLAYER" "$WORK" <<'PY'
import json
import os
import subprocess
import sys
from pathlib import Path

player, work_arg = os.path.abspath(sys.argv[1]), sys.argv[2]
work = Path(work_arg)
scene = work / "fixture" / "main.scn"
saved = scene.parent / "saved.scn"
saved2 = scene.parent / "saved2.scn"
baked = scene.parent / "baked.scn"

def fail(msg):
    raise SystemExit(f"prefab_override_e2e: FAIL {msg}")

def check(cond, msg):
    if not cond:
        fail(msg)

def run_requests(scene_path, requests, label):
    env = os.environ.copy()
    env.update({
        "MAQUE_HEADLESS": "1",
        "MAQUE_CONTROL": "-",
        "MAQUE_STORAGE": "mem://",
    })
    text = "\n".join(json.dumps(r, ensure_ascii=False) for r in requests) + "\n"
    proc = subprocess.run(
        [player, str(scene_path)],
        input=text,
        text=True,
        capture_output=True,
        timeout=60,
        env=env,
        cwd=str(work),
    )
    out = proc.stdout + proc.stderr
    check(proc.returncode == 0, f"{label}: player exit={proc.returncode}\n{out[-2000:]}")
    resp = {}
    for line in out.splitlines():
        line = line.strip()
        if not line.startswith('{"jsonrpc"'):
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError:
            continue
        if "id" in obj:
            resp[obj["id"]] = obj.get("result", obj.get("error"))
    return out, resp

def parse_entities(ents):
    by_id = {e["id"]: e for e in ents}
    kids = {}
    for e in ents:
        kids.setdefault(e.get("parent", -1), []).append(e["id"])
    for v in kids.values():
        v.sort()
    return by_id, kids

def child(by_id, kids, parent, name, occ=0):
    hits = [i for i in kids.get(parent, []) if by_id[i]["name"] == name]
    check(len(hits) > occ, f"缺少子节点 {name}[{occ}]（parent={parent}）")
    return hits[occ]

def roots(by_id, kids):
    return [by_id[i]["name"] for i in kids.get(-1, [])]

def expect_close(actual, expected, label):
    check(isinstance(actual, (int, float)) and abs(actual - expected) < 1e-4,
          f"{label}: 期望 {expected}，实际 {actual!r}")

EXPECTED_ROOTS = ["InstA", "InstB", "VariantMid", "VariantLeaf", "inl_Actor", "Bad", "Cycle", "MissingBase"]
EXPECTED_COUNT = 45

# ---------------- ① 首次加载：结构 + 诊断 + 未 bake 保存 ----------------
out1, resp1 = run_requests(scene, [
    {"jsonrpc": "2.0", "id": 1, "method": "Scene.entities"},
    {"jsonrpc": "2.0", "id": 2, "method": "Scene.save", "params": {"path": str(saved)}},
], "main load")

ents1 = resp1.get(1)
check(isinstance(ents1, list), "Scene.entities 无响应")
check(len(ents1) == EXPECTED_COUNT, f"实体数应为 {EXPECTED_COUNT}，实际 {len(ents1)}")
by_id, kids = parse_entities(ents1)
check(roots(by_id, kids) == EXPECTED_ROOTS, f"根实体异常: {roots(by_id, kids)}")
check(not any(e["name"] == "InlineA" for e in ents1), "source 简写不应生成壳实体 InlineA")
check(resp1.get(2, {}).get("ok") is True, f"Scene.save 失败: {resp1.get(2)}")

# 结构：每个有效实例都有 Actor；variant 追加 Badge；非法/循环实例只有壳
root_ids = {by_id[i]["name"]: i for i in kids.get(-1, [])}
actor_a = child(by_id, kids, root_ids["InstA"], "Actor")
body_a = child(by_id, kids, actor_a, "Body")
child(by_id, kids, actor_a, "Dup", 0)
child(by_id, kids, actor_a, "Dup", 1)
actor_vm = child(by_id, kids, root_ids["VariantMid"], "Actor")
child(by_id, kids, root_ids["VariantMid"], "Badge")
actor_vl = child(by_id, kids, root_ids["VariantLeaf"], "Actor")
child(by_id, kids, root_ids["VariantLeaf"], "Badge")
inl = root_ids["inl_Actor"]
child(by_id, kids, inl, "Body")
check(not kids.get(root_ids["Cycle"]), "循环 variant 不应展开出子实体")
check(not kids.get(root_ids["MissingBase"]), "缺失 base 的 variant 不应展开出子实体")

# 诊断：6 条非法 override + 循环 variant + 缺失 base
check(out1.count("prefab override ignored") == 6,
      f"应有 6 条 invalid override 诊断，实际 {out1.count('prefab override ignored')}")
for needle in (
    "node 'Nope' not found on path 'Actor/Nope'",
    "unknown component type 'scn.NoSuchComponent'",
    "field 'nope' not found in type 'scn.Sprite'",
    "invalid value_json",
    "value_json does not match field type 'number'",
    "missing value_json",
    "cyclic prefab reference 'cycle_a.prefab.json'",
    "prefab variant 'prefabs/cycle_a.prefab.json' skipped",
    "prefab not found 'nope.prefab.json'",
    "prefab variant 'prefabs/missing_base.prefab.json' skipped",
):
    check(needle in out1, f"缺少诊断: {needle}")

# 未 bake 保存：壳不写展开子树，但保留 source/overrides；内联 source 展开结果直接落盘
doc = json.loads(saved.read_text(encoding="utf-8"))
top = doc["entities"]
check([e["name"] for e in top] == EXPECTED_ROOTS,
      f"saved.scn 顶层实体异常: {[e['name'] for e in top]}")
def art(name):
    hit = [e for e in top if e["name"] == name]
    check(len(hit) == 1, f"saved.scn 缺少顶层 {name}")
    return hit[0]
for name in ("InstA", "InstB", "VariantMid", "VariantLeaf", "Bad"):
    check(not art(name).get("children"), f"saved.scn: 未 bake 的 {name} 不应写展开子树")
inst_a = art("InstA")
pi = next(c for c in inst_a["components"] if c.get("type") == "scn.PrefabInstance")
check(pi.get("source") == "prefabs/base.prefab.json", "saved.scn: PrefabInstance.source 丢失")
check(len(pi.get("overrides", [])) == 6, "saved.scn: overrides 未完整序列化")
ovs = {(o["node"], o["field"]): o["value_json"] for o in pi.get("overrides", [])}
check(ovs.get(("Actor/Body", "local.position.x")) == "77.5", "saved.scn: 嵌套字段 override 丢失")
check(ovs.get(("Actor", "texture")) == '"override_a.png"', "saved.scn: 字符串 override 未转义往返")
inl_node = art("inl_Actor")
check(bool(inl_node.get("children")), "saved.scn: 内联 source 展开结果应作为普通节点落盘")
inl_body = next(c for c in inl_node["children"] if c["name"] == "Body")
inl_x = next(c for c in inl_body["components"] if c.get("type") == "scn.Transform2D")["x"]
expect_close(inl_x, 44.0, "saved.scn inl_Actor/Body Transform2D.x")

# ---------------- ② 覆盖值读取 + 两次保存字节一致 ----------------
reqs2 = []
expected2 = {}
next_id = 1
def want(label, ent_id, path, expected, is_str=False):
    global next_id
    rid = next_id
    next_id += 1
    reqs2.append({"jsonrpc": "2.0", "id": rid, "method": "Scene.get",
                  "params": {"id": ent_id, "path": path}})
    expected2[rid] = (label, expected, is_str)

# InstA
want("InstA root r", actor_a, "scn.Sprite.r", 0.11)
want("InstA root texture", actor_a, "scn.Sprite.texture", "override_a.png", True)
want("InstA body r", body_a, "scn.Sprite.r", 0.91)
want("InstA body label", body_a, "scn.Label.text", "A", True)
want("InstA body Transform2D.x", body_a, "scn.Transform2D.x", 10.0)
want("InstA Dup[1] radius", child(by_id, kids, actor_a, "Dup", 1), "scn.Sprite.radius", 22.0)
want("InstA Dup[0] radius", child(by_id, kids, actor_a, "Dup", 0), "scn.Sprite.radius", 1.0)

# InstB（空路径覆盖唯一根；不得被 InstA 污染）
actor_b = child(by_id, kids, root_ids["InstB"], "Actor")
body_b = child(by_id, kids, actor_b, "Body")
want("InstB root r", actor_b, "scn.Sprite.r", 0.1)
want("InstB root texture", actor_b, "scn.Sprite.texture", "base.png", True)
want("InstB body b", body_b, "scn.Sprite.b", 0.8)
want("InstB body r(no bleed)", body_b, "scn.Sprite.r", 0.25)
want("InstB body g(base)", body_b, "scn.Sprite.g", 0.5)

# VariantMid：自身 override + 追加节点
want("VariantMid actor radius", actor_vm, "scn.Sprite.radius", 12.0)
want("VariantMid body g", child(by_id, kids, actor_vm, "Body"), "scn.Sprite.g", 0.65)
want("VariantMid body r", child(by_id, kids, actor_vm, "Body"), "scn.Sprite.r", 0.25)
want("VariantMid body b", child(by_id, kids, actor_vm, "Body"), "scn.Sprite.b", 0.75)
want("VariantMid Badge r", child(by_id, kids, root_ids["VariantMid"], "Badge"), "scn.Sprite.r", 0.7)

# VariantLeaf：实例 override > 叶子 variant > 中间 variant > base
want("VariantLeaf actor radius(inherited)", actor_vl, "scn.Sprite.radius", 12.0)
want("VariantLeaf body g(instance wins)", child(by_id, kids, actor_vl, "Body"), "scn.Sprite.g", 0.95)
want("VariantLeaf body r(leaf)", child(by_id, kids, actor_vl, "Body"), "scn.Sprite.r", 0.8)
want("VariantLeaf body b(base)", child(by_id, kids, actor_vl, "Body"), "scn.Sprite.b", 0.75)
want("VariantLeaf Badge b(leaf)", child(by_id, kids, root_ids["VariantLeaf"], "Badge"), "scn.Sprite.b", 0.9)

# 内联 source 简写
want("Inline root r", inl, "scn.Sprite.r", 0.33)
want("Inline body Transform2D.x", child(by_id, kids, inl, "Body"), "scn.Transform2D.x", 44.0)

# 非法 override 全部忽略，base 值保留
actor_bad = child(by_id, kids, root_ids["Bad"], "Actor")
body_bad = child(by_id, kids, actor_bad, "Body")
want("Bad body r", body_bad, "scn.Sprite.r", 0.25)
want("Bad body b", body_bad, "scn.Sprite.b", 0.75)
want("Bad body label", body_bad, "scn.Label.text", "base", True)

save2_id = next_id
reqs2.append({"jsonrpc": "2.0", "id": save2_id, "method": "Scene.save",
              "params": {"path": str(saved2)}})
out2, resp2 = run_requests(scene, reqs2, "override reads")
for rid, (label, expected, is_str) in expected2.items():
    r = resp2.get(rid)
    check(isinstance(r, dict) and r.get("ok") is True, f"{label}: Scene.get 失败: {r}")
    if is_str:
        check(r.get("value") == expected, f"{label}: 期望 {expected!r}，实际 {r.get('value')!r}")
    else:
        expect_close(r.get("value"), expected, label)
check(resp2.get(save2_id, {}).get("ok") is True, "第二次 Scene.save 失败")
check(saved.read_bytes() == saved2.read_bytes(), "同一输入两次保存产物不一致（非确定性）")

# ---------------- ③ 重载未 bake 场景：同构 + override 仍生效 ----------------
out3, resp3 = run_requests(saved, [
    {"jsonrpc": "2.0", "id": 1, "method": "Scene.entities"},
], "saved reload")
ents3 = resp3.get(1)
check(isinstance(ents3, list) and len(ents3) == EXPECTED_COUNT,
      f"saved.scn 重载实体数异常: {len(ents3) if isinstance(ents3, list) else ents3}")
by3, kids3 = parse_entities(ents3)
check(roots(by3, kids3) == EXPECTED_ROOTS, f"saved.scn 重载根实体异常: {roots(by3, kids3)}")
root3 = {by3[i]["name"]: i for i in kids3.get(-1, [])}
actor3 = child(by3, kids3, root3["InstA"], "Actor")
body3 = child(by3, kids3, actor3, "Body")
vl3 = child(by3, kids3, root3["VariantLeaf"], "Actor")
vl_body3 = child(by3, kids3, vl3, "Body")
reqs3b = [
    {"jsonrpc": "2.0", "id": 1, "method": "Scene.get", "params": {"id": actor3, "path": "scn.Sprite.r"}},
    {"jsonrpc": "2.0", "id": 2, "method": "Scene.get", "params": {"id": body3, "path": "scn.Sprite.r"}},
    {"jsonrpc": "2.0", "id": 3, "method": "Scene.get", "params": {"id": vl_body3, "path": "scn.Sprite.g"}},
]
_, resp3b = run_requests(saved, reqs3b, "saved reload values")
expect_close(resp3b[1]["value"], 0.11, "saved 重载 InstA root r")
expect_close(resp3b[2]["value"], 0.91, "saved 重载 InstA body r")
expect_close(resp3b[3]["value"], 0.95, "saved 重载 VariantLeaf body g")

# ---------------- ④ bake 后保存：子树固化、重载不再展开 ----------------
out4, resp4 = run_requests(scene, [
    {"jsonrpc": "2.0", "id": 1, "method": "Scene.expand_prefabs"},
    {"jsonrpc": "2.0", "id": 2, "method": "Scene.save", "params": {"path": str(baked)}},
], "bake flow")
check(resp4.get(1, {}).get("expanded") == 7, f"expand_prefabs 计数异常: {resp4.get(1)}")
check(resp4.get(2, {}).get("ok") is True, "bake 后 Scene.save 失败")
baked_doc = json.loads(baked.read_text(encoding="utf-8"))
btop = baked_doc["entities"]
check([e["name"] for e in btop] == EXPECTED_ROOTS,
      f"baked.scn 顶层实体异常: {[e['name'] for e in btop]}")
def bart(name):
    hit = [e for e in btop if e["name"] == name]
    check(len(hit) == 1, f"baked.scn 缺少顶层 {name}")
    return hit[0]
b_inst_a = bart("InstA")
b_actor_a = next(c for c in b_inst_a.get("children", []) if c["name"] == "Actor")
b_body_a = next(c for c in b_actor_a.get("children", []) if c["name"] == "Body")
b_t3 = next(c for c in b_body_a["components"] if c.get("type") == "scene.Transform3D")
expect_close(b_t3["local"]["position"]["x"], 77.5, "baked InstA/Body Transform3D.local.position.x")
b_spr = next(c for c in b_body_a["components"] if c.get("type") == "scn.Sprite")
expect_close(b_spr["r"], 0.91, "baked InstA/Body Sprite.r")
b_actor_spr = next(c for c in b_actor_a["components"] if c.get("type") == "scn.Sprite")
check(b_actor_spr["texture"] == "override_a.png", "baked InstA/Actor texture")
b_inst_pi = next(c for c in b_inst_a["components"] if c.get("type") == "scn.PrefabInstance")
check(b_inst_pi.get("detached") is True, "baked.scn: PrefabInstance.detached 应为 true")
b_vm = bart("VariantMid")
b_vm_names = {c["name"] for c in b_vm.get("children", [])}
check({"Actor", "Badge"} <= b_vm_names, f"baked VariantMid 子节点异常: {b_vm_names}")
b_vl = bart("VariantLeaf")
b_vl_actor = next(c for c in b_vl.get("children", []) if c["name"] == "Actor")
b_vl_body = next(c for c in b_vl_actor.get("children", []) if c["name"] == "Body")
b_vl_spr = next(c for c in b_vl_body["components"] if c.get("type") == "scn.Sprite")
expect_close(b_vl_spr["g"], 0.95, "baked VariantLeaf Body g")
expect_close(b_vl_spr["r"], 0.8, "baked VariantLeaf Body r")

out5, resp5 = run_requests(baked, [
    {"jsonrpc": "2.0", "id": 1, "method": "Scene.entities"},
], "baked reload")
ents5 = resp5.get(1)
check(isinstance(ents5, list) and len(ents5) == EXPECTED_COUNT,
      f"baked.scn 重载实体数异常: {len(ents5) if isinstance(ents5, list) else ents5}")
by5, kids5 = parse_entities(ents5)
check(roots(by5, kids5) == EXPECTED_ROOTS, f"baked.scn 重载根实体异常: {roots(by5, kids5)}")
check("instantiated under entity" not in out5, "baked.scn 重载不应再展开 prefab")
check("prefab override ignored" not in out5, "baked.scn 重载不应再处理 override")

print("prefab_override_e2e: ok（实例 override / variant 链 / 内联简写 / 诊断 / 保存重载 / bake 幂等）")
PY

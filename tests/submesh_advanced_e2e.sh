#!/usr/bin/env bash
# 高级批量网格上传端到端（蒙皮 layout2 + morph + mesh_morph_set + LOD 低模/阴影）：
#   scenes/submesh_advanced/skin_morph.scn（+skin_morph.js、assets/adv_skin.skel.json）
#   scenes/submesh_advanced/lod.scn（+lod.js）
#
# 覆盖点（任一功能缺失必须让本脚本 FAIL；关键像素坐标推导见两个 JS 文件顶部注释）：
#   A 蒙皮（skin_morph.scn）：batch vertex_layout=2（72B/顶点）、2 个 submesh（红/绿）、2 个关节实体
#     + adv_skin.skel.json（非 identity IBM）。
#     - 默认：joint world × IBM 使绿色右面板上移 1.4（像素 (348,226) 绿），红色左面板不动 (172,349)；
#       蒙皮节点 local=(3,-2.5,0) 必须被忽略；默认与 MAQUE_SKIN=0（identity palette → bind pose）截图不同。
#     - MAQUE_SKIN=0：绿色面板回到 bind 位置 (348,349)，(348,226) 为背景。
#     - 两个不同颜色 submesh 在两种姿态下都可见（红/绿像素计数）。
#     - 蒙皮未生效/回退静态 → 默认绿在 (348,349) 而 (348,226) 背景 → FAIL；
#       节点 world 未忽略 → 面板整体偏移 → FAIL；submesh 材质覆盖错 → 红/绿区域错色 → FAIL。
#   B morph（skin_morph.scn）：batch vertex_layout=0 + 2 targets（上边拉伸 / 整体右移）+ default_weights=[0.3,0]。
#     - 默认权重：A=(656,248) 黄、B=(656,164) 背景；MAQUE_MORPH=0 基础网格：A 背景、C 黄。
#     - mesh_morph_set(entity, [1,0])→1：B 变黄；[0,1]→1：D=(849,358) 黄、C/A 背景；
#       [0,0]→1：回到基础网格（与 MAQUE_MORPH=0 画面一致）；先设 [1,0] 再空 bytes 清除 → 返回 1/1 且截图与默认逐字节一致。
#     - mesh_morph_set 失败路径（9 f32 / 5 字节 / 实体 -1 / 无 morph 实体）全返回 0 且不改画面。
#     - 句柄/枚举：3 参旧调用（蒙皮批）与 4 参 morph 批句柄分别为 [1]、[2]。
#   C LOD（lod.scn）：3 个 batch 网格句柄 [1,2,3] 静态写进 render.LodGroup.levels[].mesh_path
#     （LOD0 小面板 2 submesh 红/绿；LOD1 大面板 2 submesh 蓝/青；LOD2 超大门板**无 submesh 表**用节点品红材质），
#     shadow_lod_bias=1，脚本按 ADV_LOD_LEVEL 调 lod_set_force：
#     - force0：红/绿小面板；force1：蓝/青大面板（batch submesh 材质）；force2：品红大面板（节点材质）。
#       三个 force 的颜色采样点互斥 → LOD 切换/材质失效必 FAIL。
#     - 低模阴影：
#         force0 主 LOD0、阴影 LOD1（主/低模 submesh 数同为 2 → 逐子网格范围）→ 地面 (319,459)/(490,459)/(641,459)
#            阴影开启变暗；仅 LOD2 覆盖的 (230,459)/(730,459) 不变暗（误用 LOD2 当阴影 → FAIL）。
#         force1 主 LOD1、阴影 LOD2（主 2 submesh / 低模无表 → 整张低模投一次）→ 外点也变暗，
#            且与 force2（主=阴影=LOD2）的阴影 mask 基本一致（IoU≥0.9）；force1 阴影面积 > force0×1.15。
#         MAQUE_SHADOW=0 对照：阴影差异像素全部"开启更暗"且集中在地面（y>435）；控制点 (490,500) 不变。
#         未用低模投阴影（force0 用 LOD0 小面板）→ 内点不变暗、diff 面积过小 → FAIL。
#   D 失败路径/确定性：
#     - skin_morph 先跑 4 个非法批次（权重和 0 / morph target_count=9 / morph 数据不足 / byte_first 越界），
#       每个返回单个 4B -1，随后合法句柄必须仍从 1、2 开始（失败不占句柄）；失败的 mesh_morph_set 返回 0。
#     - 同帧两次独立进程截图逐字节一致（skin 默认、lod0）；清除 morph 覆盖后与默认截图逐字节一致。
#
# 用法：submesh_advanced_e2e.sh <maque_player> <scenes/submesh_advanced/skin_morph.scn> <work_dir>
#       （lod.scn 取同一目录；CTest 注册见交付报告）
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"
PLAYER="$1"; SCN="$2"; WORK="$3"

_mq_is_windows() { case "$(uname -s 2>/dev/null || echo unknown)" in MINGW*|MSYS*|CYGWIN*) return 0 ;; *) return 1 ;; esac; }
if ! _mq_is_windows && [ -z "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ]; then
    echo "submesh_advanced_e2e: skip（无显示环境）"
    exit 77
fi
[ -n "${PY:-}" ] || { echo "submesh_advanced_e2e: skip（无 python3）"; exit 77; }
[ -f "$PLAYER" ] || { echo "submesh_advanced_e2e: skip（缺 player）"; exit 77; }
[ -f "$SCN" ] || { echo "submesh_advanced_e2e: skip（缺 $SCN）"; exit 77; }
DIR="$(dirname "$SCN")"
LOD_SCN="$DIR/lod.scn"
[ -f "$LOD_SCN" ] || { echo "submesh_advanced_e2e: skip（缺 $LOD_SCN）"; exit 77; }
fail() { echo "submesh_advanced_e2e: FAIL $*" >&2; exit 1; }

rm -rf "$WORK"; mkdir -p "$WORK"
unset MAQUE_HEADLESS MAQUE_PRESENT MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_CAPTURE_FRAMES \
      MAQUE_MAX_FRAMES MAQUE_IMGUI MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_SHOT_FRAMES MAQUE_ENV_IBL \
      MAQUE_RENDER3D_INFO MAQUE_SHADOW MAQUE_CULL MAQUE_CULL_INFO MAQUE_SKIN MAQUE_ANIM \
      MAQUE_MORPH MAQUE_MORPH_GPU MAQUE_LOD_FORCE MAQUE_LOD_BIAS MAQUE_LOD_INFO \
      ADV_MORPH_MODE ADV_LOD_LEVEL PROBE_RELOAD PROBE_CULL 2>/dev/null || true
export MAQUE_WINDOW=0x0 MAQUE_PRESENT=off

run_shot() {  # run_shot <ppm> <frame> <scene> [env...]
    local ppm="$1" frame="$2" scene="$3"; shift 3
    local log="$WORK/$(basename "$ppm" .ppm).log"
    timeout 120 env "$@" "$PLAYER" --shot "$ppm" --shot-frame "$frame" --frames "$((frame + 1))" "$scene" \
        >"$log" 2>&1 || { cat "$log"; fail "$(basename "$ppm") 渲染失败"; }
    # 注意：失败日志也会带 "runtime: shot 写入失败 ..."，必须先精确匹配成功行（带单引号路径）。
    if grep -q "runtime: shot 写入失败" "$log"; then
        cat "$log"; fail "$(basename "$ppm") 截图写入失败（检查 --shot 路径/目录）"
    fi
    grep -q "runtime: shot '" "$log" || { cat "$log"; fail "$(basename "$ppm") 截图未写入"; }
    if grep -qiE 'validation|WGSL|pipeline.*error|shader.*error' "$log"; then
        cat "$log"; fail "$(basename "$ppm") shader/管线错误"
    fi
}

# 平均绝对像素差（0..255）
mean_diff() { "$PY" - "$1" "$2" <<'PY'
import sys
from pathlib import Path

def load(n):
    d = Path(n).read_bytes()
    magic, dims, _m, px = d.split(b'\n', 3)
    assert magic == b'P6', magic
    w, h = map(int, dims.split())
    assert len(px) == w * h * 3, (n, w, h, len(px))
    return w, h, px

wa, ha, pa = load(sys.argv[1])
wb, hb, pb = load(sys.argv[2])
assert (wa, ha) == (wb, hb), ((wa, ha), (wb, hb))
total = 0
for i in range(0, len(pa), 3):
    total += abs(pa[i] - pb[i]) + abs(pa[i + 1] - pb[i + 1]) + abs(pa[i + 2] - pb[i + 2])
print(f'{total / (len(pa) / 3):.4f}')
PY
}

# =====================================================================================
# A/B 蒙皮 + morph（skin_morph.scn）
# =====================================================================================
check_skin_common() {  # <log>
    local log="$1" tag; tag="$(basename "$log")"
    grep -qF "[adv] invalid=1,1,1,1 bytes=4,4,4,4" "$log" \
        || { cat "$log"; fail "$tag 非法批次未全部返回单个 4B -1"; }
    grep -qF "[adv] upload skin=[1] morph=[2] ok=1" "$log" \
        || { cat "$log"; fail "$tag 合法批次句柄不是 skin=[1]/morph=[2]（失败占用了句柄？）"; }
    grep -qF "[adv] assign skin=3 morph=4 set=1,1" "$log" \
        || { cat "$log"; fail "$tag 两个节点的 runtime:// mesh_path 赋值失败（实体 id 变化？）"; }
    grep -qF "[adv] morph_invalid=0,0,0,0" "$log" \
        || { cat "$log"; fail "$tag mesh_morph_set 失败路径未全部返回 0"; }
    [ "$(grep -c 'runtime: mesh_upload_batch handles=' "$log")" -eq 2 ] \
        || { cat "$log"; fail "$tag 成功批次日志应恰好 2 条（4 个非法批次不得产生句柄）"; }
}

# 默认：蒙皮默认姿态 + morph 默认权重
run_shot "$WORK/skin_default.ppm" 4 "$SCN"
check_skin_common "$WORK/skin_default.log"
grep -qF "[adv] morph_mode=default" "$WORK/skin_default.log" \
    || { cat "$WORK/skin_default.log"; fail "skin_default 未进入 default morph 模式"; }
if grep -q "回退静态" "$WORK/skin_default.log"; then
    cat "$WORK/skin_default.log"; fail "skin_default 蒙皮回退静态（layout2/skeleton/关节实体解析失败）"
fi
if grep -qE "蒙皮.*回退|skin.*fallback" "$WORK/skin_default.log"; then
    cat "$WORK/skin_default.log"; fail "skin_default 出现蒙皮回退/告警"
fi

# A 确定性：同帧两次独立进程逐字节一致
run_shot "$WORK/skin_default2.ppm" 4 "$SCN"
check_skin_common "$WORK/skin_default2.log"
cmp -s "$WORK/skin_default.ppm" "$WORK/skin_default2.ppm" || fail "skin 两次渲染不一致（非确定性）"

# A 对照：MAQUE_SKIN=0 → identity palette（bind pose）；morph 仍默认
run_shot "$WORK/skin_noskin.ppm" 4 "$SCN" MAQUE_SKIN=0
check_skin_common "$WORK/skin_noskin.log"
grep -qF "[adv] morph_mode=default" "$WORK/skin_noskin.log" || { cat "$WORK/skin_noskin.log"; fail "skin_noskin 未进入 default 模式"; }
[ "$(mean_diff "$WORK/skin_default.ppm" "$WORK/skin_noskin.ppm")" != "0.0000" ] \
    || fail "默认蒙皮与 MAQUE_SKIN=0 截图相同（蒙皮未生效）"
awk -v d="$(mean_diff "$WORK/skin_default.ppm" "$WORK/skin_noskin.ppm")" 'BEGIN { exit !(d > 0.5) }' \
    || fail "默认蒙皮与 MAQUE_SKIN=0 像素差过小（<0.5/255；蒙皮未生效）"

# B 对照：MAQUE_MORPH=0 → 基础网格；蒙皮仍默认
run_shot "$WORK/skin_nomorph.ppm" 4 "$SCN" MAQUE_MORPH=0
check_skin_common "$WORK/skin_nomorph.log"
grep -qF "[adv] morph_mode=default" "$WORK/skin_nomorph.log" || { cat "$WORK/skin_nomorph.log"; fail "skin_nomorph 未进入 default 模式"; }
awk -v d="$(mean_diff "$WORK/skin_default.ppm" "$WORK/skin_nomorph.ppm")" 'BEGIN { exit !(d > 0.3) }' \
    || fail "MAQUE_MORPH=0 与默认权重画面几乎相同（morph 关闭开关未生效）"

# B mesh_morph_set 改权重：set0=[1,0]（上边拉伸）、set1=[0,1]（整体右移）
run_shot "$WORK/skin_set0.ppm" 4 "$SCN" ADV_MORPH_MODE=set0
check_skin_common "$WORK/skin_set0.log"
grep -qF "[adv] morph_set mode=set0 rc1=1" "$WORK/skin_set0.log" \
    || { cat "$WORK/skin_set0.log"; fail "mesh_morph_set([1,0]) 未返回 1"; }
awk -v d="$(mean_diff "$WORK/skin_default.ppm" "$WORK/skin_set0.ppm")" 'BEGIN { exit !(d > 0.5) }' \
    || fail "mesh_morph_set([1,0]) 后画面与默认权重几乎相同（覆盖权重未生效）"

run_shot "$WORK/skin_set1.ppm" 4 "$SCN" ADV_MORPH_MODE=set1
check_skin_common "$WORK/skin_set1.log"
grep -qF "[adv] morph_set mode=set1 rc1=1" "$WORK/skin_set1.log" \
    || { cat "$WORK/skin_set1.log"; fail "mesh_morph_set([0,1]) 未返回 1"; }
awk -v d="$(mean_diff "$WORK/skin_default.ppm" "$WORK/skin_set1.ppm")" 'BEGIN { exit !(d > 0.5) }' \
    || fail "mesh_morph_set([0,1]) 后画面与默认权重几乎相同（第二个 target 未生效）"
awk -v d="$(mean_diff "$WORK/skin_set0.ppm" "$WORK/skin_set1.ppm")" 'BEGIN { exit !(d > 0.5) }' \
    || fail "set0 与 set1 画面几乎相同（weights[1] 未参与 morph 权重）"

# B mesh_morph_set 设 0 权重 [0,0] → 回到基础网格（与 MAQUE_MORPH=0 对照一致）
run_shot "$WORK/skin_zero.ppm" 4 "$SCN" ADV_MORPH_MODE=zero
check_skin_common "$WORK/skin_zero.log"
grep -qF "[adv] morph_set mode=zero rc1=1" "$WORK/skin_zero.log" \
    || { cat "$WORK/skin_zero.log"; fail "mesh_morph_set([0,0]) 未返回 1"; }
awk -v d="$(mean_diff "$WORK/skin_nomorph.ppm" "$WORK/skin_zero.ppm")" 'BEGIN { exit !(d <= 0.05) }' \
    || fail "mesh_morph_set([0,0]) 与 MAQUE_MORPH=0 基础网格画面不一致（设 0 未回到基础网格）"

# B 清除覆盖：先设 [1,0] 再传空 bytes 清除 → 返回 1/1，回到默认权重（截图与默认逐字节一致）
run_shot "$WORK/skin_clear.ppm" 4 "$SCN" ADV_MORPH_MODE=clear
check_skin_common "$WORK/skin_clear.log"
grep -qF "[adv] morph_set mode=clear rc1=1 rc2=1" "$WORK/skin_clear.log" \
    || { cat "$WORK/skin_clear.log"; fail "清除 morph 覆盖未返回 rc1=1/rc2=1"; }
cmp -s "$WORK/skin_default.ppm" "$WORK/skin_clear.ppm" \
    || fail "清除 morph 覆盖后画面未回到默认权重（与默认截图不一致）"

# A/B 像素与颜色结构断言（skin 5 张 + morph 4 种模式 + 清除）
"$PY" - "$WORK" <<'PY' || exit 1
import sys
from pathlib import Path

work = Path(sys.argv[1])


def load(name):
    d = (work / f"{name}.ppm").read_bytes()
    magic, dims, _max, px = d.split(b'\n', 3)
    assert magic == b'P6', magic
    w, h = map(int, dims.split())
    assert len(px) == w * h * 3, (name, w, h, len(px))
    return w, h, px


def rgb(px, w, x, y):
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]


def mean(px, w, cx, cy, r):
    n = 0
    s = [0, 0, 0]
    for y in range(cy - r, cy + r):
        for x in range(cx - r, cx + r):
            c = rgb(px, w, x, y)
            s[0] += c[0]; s[1] += c[1]; s[2] += c[2]
            n += 1
    return tuple(v / n for v in s)


def is_bg_at(px, w, x, y, bg, r=3):
    m = mean(px, w, x, y, r)
    return sum(abs(m[i] - bg[i]) for i in range(3)) <= 16, m


def check_colors(px, w, h, tag, need_red=True, need_green=True, need_yellow=True):
    red = green = yellow = 0
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r, g, b = rgb(px, w, x, y)
            if r > 180 and r > g + 70 and r > b + 70:
                red += 1
            elif g > 180 and g > r + 70 and g > b + 70:
                green += 1
            elif r > 180 and g > 180 and b < 70:
                yellow += 1
    # step=2 采样：区域像素数约 /4；阈值留足余量，但必须能区分"整块缺失"
    if need_red:
        assert red > 1500, (tag, '红色 submesh 区域过小/缺失', red)
    if need_green:
        assert green > 1500, (tag, '绿色 submesh 区域过小/缺失', green)
    if need_yellow:
        assert yellow > 3000, (tag, '黄色 morph 区域过小/缺失', yellow)
    return red, green, yellow


def check_skin(name, noskin):
    w, h, px = load(name)
    assert (w, h) == (960, 540), (name, w, h)
    bg = rgb(px, w, 10, 10)
    assert sum(bg) < 120, (name, '背景应偏暗', bg)
    for pt in ((950, 10), (10, 530), (950, 530)):
        ok, c = is_bg_at(px, w, pt[0], pt[1], bg, 3)
        assert ok, (name, '角落应为均匀背景', pt, c, bg)

    # 红色左面板：两种姿态都不动（joint_root world×IBM=I）；颜色必须纯红（submesh 0）
    r, g, b = mean(px, w, 172, 349, 8)
    assert r > 180 and r > g + 70 and r > b + 70, (name, '红色左面板应在 (172,349)', (r, g, b))

    if not noskin:
        # 默认：绿色右面板被 joint_b 的 palette 上移 1.4（world 1.2,2.0 × IBM -1.2,-0.6 = +1.4 y）
        g0, g1, g2 = mean(px, w, 348, 226, 8)
        assert g1 > 180 and g1 > g0 + 70 and g1 > g2 + 70, \
            (name, '默认蒙皮：绿色右面板应上移到 (348,226)（palette=world×IBM 生效）', (g0, g1, g2))
        ok, c = is_bg_at(px, w, 348, 349, bg, 4)
        assert ok, (name, '默认蒙皮：bind 位置 (348,349) 应为背景（绿面板应已上移）', c, bg)
        # 左红面板若被错误地随绿面板一起动/节点 world 未忽略 → 采样点失配
        ok, c = is_bg_at(px, w, 172, 130, bg, 4)
        assert ok, (name, '默认蒙皮：节点 local(3,-2.5,0) 应被忽略（(172,130) 不应有面板）', c, bg)
    else:
        # MAQUE_SKIN=0：identity palette → 绿面板回到 bind 位置
        g0, g1, g2 = mean(px, w, 348, 349, 8)
        assert g1 > 180 and g1 > g0 + 70 and g1 > g2 + 70, \
            (name, 'MAQUE_SKIN=0：绿色右面板应在 bind 位置 (348,349)', (g0, g1, g2))
        ok, c = is_bg_at(px, w, 348, 226, bg, 4)
        assert ok, (name, 'MAQUE_SKIN=0：(348,226) 应为背景（bind pose 面板未上移）', c, bg)

    # 红/绿/黄三种区域必须都存在（防"采样点巧合"与整张图偏移）
    return check_colors(px, w, h, name, need_red=True, need_green=True, need_yellow=True)


# morph 采样点 → 期望（'y'=黄色 / 'b'=背景）
MORPH_PTS = {
    'A': (656, 248, 6),   # world (2.0, 0.25)：default 上边 0.54 → 覆盖；base 顶 0.0 → 不覆盖；set0 覆盖
    'B': (656, 164, 8),   # world (2.0, 1.2)：set0（上边 1.8）覆盖
    'C': (656, 358, 8),   # world (2.0,-1.0)：base 内；set1 右移后不覆盖
    'D': (849, 358, 8),   # world (4.2,-1.0)：仅 set1（x+2）覆盖
    'E': (603, 358, 8),   # world (1.4,-1.0)：base 内；set1 不覆盖
}
MODES = {
    'skin_default': ('default', {'A': 'y', 'B': 'b', 'C': 'y', 'D': 'b', 'E': 'y'}),
    'skin_noskin':  ('noskin',  {'A': 'y', 'B': 'b', 'C': 'y', 'D': 'b', 'E': 'y'}),
    'skin_nomorph': ('nomorph', {'A': 'b', 'B': 'b', 'C': 'y', 'D': 'b', 'E': 'y'}),
    'skin_set0':    ('set0',    {'A': 'y', 'B': 'y', 'C': 'y', 'D': 'b', 'E': 'y'}),
    'skin_set1':    ('set1',    {'A': 'b', 'B': 'b', 'C': 'b', 'D': 'y', 'E': 'b'}),
    'skin_zero':    ('zero',    {'A': 'b', 'B': 'b', 'C': 'y', 'D': 'b', 'E': 'y'}),
    'skin_clear':   ('default', {'A': 'y', 'B': 'b', 'C': 'y', 'D': 'b', 'E': 'y'}),
}

for name, (kind, want) in MODES.items():
    w, h, px = load(name)
    assert (w, h) == (960, 540), (name, w, h)
    bg = rgb(px, w, 10, 10)
    assert sum(bg) < 120, (name, '背景应偏暗', bg)
    red, green, yellow = check_skin(name, noskin=(kind == 'noskin'))
    for key, (cx, cy, rad) in MORPH_PTS.items():
        m = mean(px, w, cx, cy, rad)
        if want[key] == 'y':
            assert m[0] > 180 and m[1] > 180 and m[2] < 70, \
                (name, 'morph 采样点应为黄色', key, (cx, cy), m)
        else:
            assert sum(abs(m[i] - bg[i]) for i in range(3)) <= 18, \
                (name, 'morph 采样点应为背景', key, (cx, cy), m, bg)
    # 黄色区域是否存在（防采样点巧合：如整张图偏移）
    if kind in ('nomorph', 'zero'):
        assert yellow > 3000, (name, '基础网格黄色区域过小', yellow)
    print(f'submesh_advanced_e2e: {name} ({kind}) pixels PASS red={red} green={green} yellow={yellow}')

print('submesh_advanced_e2e: A/B 蒙皮+morph 像素 PASS')
PY

# =====================================================================================
# C LOD 低模 + 主/次 LOD batch submesh 材质 + 低模阴影（lod.scn）
# =====================================================================================
check_lod_log() {  # <log> <level>
    local log="$1" level="$2" tag; tag="$(basename "$log")"
    grep -qF "[adv] lod_upload handles=[1,2,3] ok=1" "$log" \
        || { cat "$log"; fail "$tag batch 句柄不是 [1,2,3]（LodGroup 静态 runtime:// 路径将失效）"; }
    grep -qF "[adv] lod_paths rc=1,1,1 ok=1" "$log" \
        || { cat "$log"; fail "$tag lod_set_mesh_path 动态绑定失败"; }
    grep -qF "[adv] lod_force entity=3 level=$level rc=1" "$log" \
        || { cat "$log"; fail "$tag lod_set_force(level=$level) 未成功"; }
    grep -qF "[adv] lod_active=$level expect=$level ok=1" "$log" \
        || { cat "$log"; fail "$tag lod_get_active 不是强制级别 $level（LOD 切换未生效）"; }
    [ "$(grep -c 'runtime: mesh_upload_batch handles=' "$log")" -eq 1 ] \
        || { cat "$log"; fail "$tag 成功批次日志应恰好 1 条（3 个 LOD 网格同批）"; }
    if grep -q "回退静态" "$log"; then cat "$log"; fail "$tag 出现回退静态"; fi
}

for L in 0 1 2; do
    run_shot "$WORK/lod${L}_on.ppm" 4 "$LOD_SCN" ADV_LOD_LEVEL=$L
    check_lod_log "$WORK/lod${L}_on.log" "$L"
    run_shot "$WORK/lod${L}_off.ppm" 4 "$LOD_SCN" ADV_LOD_LEVEL=$L MAQUE_SHADOW=0
    check_lod_log "$WORK/lod${L}_off.log" "$L"
done

# C 确定性：同帧两次独立进程逐字节一致（force LOD0）
run_shot "$WORK/lod0_on2.ppm" 4 "$LOD_SCN" ADV_LOD_LEVEL=0
check_lod_log "$WORK/lod0_on2.log" 0
cmp -s "$WORK/lod0_on.ppm" "$WORK/lod0_on2.ppm" || fail "lod 两次渲染不一致（非确定性）"

# C 画面差异：force0/1/2 两两必须不同（颜色/几何）
for pair in "0 1" "0 2" "1 2"; do
    set -- $pair
    awk -v d="$(mean_diff "$WORK/lod$1_on.ppm" "$WORK/lod$2_on.ppm")" 'BEGIN { exit !(d > 1.0) }' \
        || fail "强制 LOD$1 与 LOD$2 画面几乎相同（LOD 级别切换未生效）"
done

# C 像素：面板颜色区域 + 低模阴影覆盖（force0=阴影 LOD1；force1/2=阴影 LOD2）
"$PY" - "$WORK" <<'PY' || exit 1
import sys
from pathlib import Path

work = Path(sys.argv[1])


def load(name):
    d = (work / f"{name}.ppm").read_bytes()
    magic, dims, _max, px = d.split(b'\n', 3)
    assert magic == b'P6', magic
    w, h = map(int, dims.split())
    assert len(px) == w * h * 3, (name, w, h, len(px))
    return w, h, px


def rgb(px, w, x, y):
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]


def mean(px, w, cx, cy, r):
    n = 0
    s = [0, 0, 0]
    for y in range(cy - r, cy + r):
        for x in range(cx - r, cx + r):
            c = rgb(px, w, x, y)
            s[0] += c[0]; s[1] += c[1]; s[2] += c[2]
            n += 1
    return tuple(v / n for v in s)


def is_bg_at(px, w, x, y, bg, r=5, tol=18):
    m = mean(px, w, x, y, r)
    return sum(abs(m[i] - bg[i]) for i in range(3)) <= tol, m


def is_red(m):
    return m[0] > 180 and m[0] > m[1] + 70 and m[0] > m[2] + 70


def is_green(m):
    return m[1] > 180 and m[1] > m[0] + 70 and m[1] > m[2] + 70


def is_blue(m):
    return m[2] > 180 and m[2] > m[0] + 70 and m[2] > m[1] + 70


def is_cyan(m):
    return m[1] > 180 and m[2] > 180 and m[0] < 70


def is_magenta(m):
    return m[0] > 180 and m[2] > 180 and m[1] < 70


# 面板采样点（世界坐标 → 像素推导见 lod.js 顶部）：
#   small_half  : (454,337)=x-0.35 / (506,337)=x+0.35（y=0.9，LOD0 面板内、左右 submesh 各半）
#   lod1_only_l : (332,351)=x-2.0  / lod1_only_r: (628,351)=x+2.0（LOD1 内、LOD0 外）
#   lod2_only   : (199,351)=x-3.8（LOD2 内、LOD1 外）
#   far_left    : (100,337)（LOD2 面板外）
SMALL_L = (454, 337)
SMALL_R = (506, 337)
LOD1_L = (332, 351)
LOD1_R = (628, 351)
LOD2_ONLY = (199, 351)
FAR_LEFT = (100, 337)
GROUND_CTRL = (490, 500)
SHADOW_INNER = [(319, 459), (490, 459), (641, 459)]     # LOD1/LOD2 阴影内；LOD0 阴影只在 (438..540,456..463)
SHADOW_OUTER = [(230, 459), (730, 459)]                 # 仅 LOD2 阴影内（LOD1 阴影外）

report = {}
for level in (0, 1, 2):
    on_name = f'lod{level}_on'
    off_name = f'lod{level}_off'
    w, h, on = load(on_name)
    w2, h2, off = load(off_name)
    assert (w, h) == (960, 540) and (w2, h2) == (960, 540)
    bg = rgb(on, w, 10, 10)
    assert sum(bg) < 120, (on_name, '背景应偏暗', bg)
    ok, c = is_bg_at(on, w, 950, 10, bg, 4)
    assert ok, (on_name, '右上角应为背景', c, bg)
    # 阴影关闭不应改变背景
    assert sum(abs(rgb(on, w, 10, 10)[i] - rgb(off, w, 10, 10)[i]) for i in range(3)) <= 6

    # ---- 主画面颜色：证明 LOD 级别切换 + batch submesh 材质（force2 用节点材质） ----
    if level == 0:
        m = mean(on, w, *SMALL_L, 8)
        assert is_red(m), ('force LOD0：小面板左半应为红（submesh0）', SMALL_L, m)
        m = mean(on, w, *SMALL_R, 8)
        assert is_green(m), ('force LOD0：小面板右半应为绿（submesh1）', SMALL_R, m)
        for pt in (LOD1_L, LOD1_R, LOD2_ONLY, FAR_LEFT):
            ok, m = is_bg_at(on, w, *pt, bg)
            assert ok, ('force LOD0：小面板外应为背景（不得画出 LOD1/LOD2）', pt, m, bg)
    elif level == 1:
        m = mean(on, w, *LOD1_L, 8)
        assert is_blue(m), ('force LOD1：大面板左半应为蓝（batch submesh0）', LOD1_L, m)
        m = mean(on, w, *LOD1_R, 8)
        assert is_cyan(m), ('force LOD1：大面板右半应为青（batch submesh1）', LOD1_R, m)
        m = mean(on, w, *SMALL_L, 8)
        assert is_blue(m), ('force LOD1：小面板位置应被大面板蓝覆盖', SMALL_L, m)
        m = mean(on, w, *SMALL_R, 8)
        assert is_cyan(m), ('force LOD1：小面板位置应被大面板青覆盖', SMALL_R, m)
        ok, m = is_bg_at(on, w, *LOD2_ONLY, bg)
        assert ok, ('force LOD1：LOD1 外应为背景（不得画出 LOD2）', LOD2_ONLY, m, bg)
        ok, m = is_bg_at(on, w, *FAR_LEFT, bg)
        assert ok, ('force LOD1：远左应为背景', FAR_LEFT, m, bg)
    else:
        for pt in (LOD2_ONLY, LOD1_L, LOD1_R, SMALL_L, SMALL_R):
            m = mean(on, w, *pt, 8)
            assert is_magenta(m), ('force LOD2：整体应为品红（无 submesh 表 → 节点 PbrMaterial）', pt, m)
        ok, m = is_bg_at(on, w, *FAR_LEFT, bg)
        assert ok, ('force LOD2：面板外远左应为背景', FAR_LEFT, m, bg)

    # ---- 阴影 mask：阴影开启 vs MAQUE_SHADOW=0 ----
    diff = set()
    darker = 0
    off_ground = 0
    for y in range(h):
        row_on = y * w * 3
        for x in range(w):
            i = row_on + x * 3
            a = (on[i], on[i + 1], on[i + 2])
            b = (off[i], off[i + 1], off[i + 2])
            d = abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
            if d > 12:
                diff.add((x, y))
                if sum(a) < sum(b):
                    darker += 1
                if y > 435:
                    off_ground += 1
    assert len(diff) > 0, (on_name, '阴影开启/关闭无差异（阴影未生效）')
    assert darker == len(diff), (on_name, '阴影开启后差异像素应全部变暗', darker, len(diff))
    assert off_ground * 100 >= len(diff) * 95, (on_name, '阴影差异应集中在地面区域', off_ground, len(diff))
    report[level] = (diff, on, off, w, h, bg)

    # 平均颜色采样：阴影内/外/控制点
    def point_darker(px_on, px_off, pt, r=5, margin=15):
        a = mean(px_on, w, pt[0], pt[1], r)
        b = mean(px_off, w, pt[0], pt[1], r)
        return sum(b) - sum(a) > margin, a, b

    inner_dark = []
    for pt in SHADOW_INNER:
        d, a, b = point_darker(on, off, pt)
        inner_dark.append(d)
        assert d, (on_name, '阴影内采样点应在地面阴影中变暗', pt, a, b)
    outer_dark = []
    for pt in SHADOW_OUTER:
        d, a, b = point_darker(on, off, pt)
        outer_dark.append(d)

    # 控制点（无阴影）：不变暗
    d, a, b = point_darker(on, off, GROUND_CTRL, r=5, margin=10)
    assert not d, (on_name, '无阴影控制点 (490,500) 不应受阴影影响', a, b)

    if level == 0:
        # 主 LOD0（小），阴影 LOD1（大）：外点(仅 LOD2 覆盖)不得变暗
        assert not any(outer_dark), \
            ('force LOD0：仅 LOD2 覆盖的 (230,459)/(730,459) 不应变暗（阴影误用 LOD2 当低模？）', outer_dark)
        # 阴影来自 LOD1（大低模），不是 LOD0：面积/范围必须远大于小面板阴影
        assert len(diff) > 2500, ('force LOD0：阴影面积过小（低模 LOD1 未参与阴影？）', len(diff))
        xs = [p[0] for p in diff]
        assert min(xs) < 300 and max(xs) > 680, \
            ('force LOD0：阴影应横向覆盖大低模 LOD1（非 LOD0 小面板）', min(xs), max(xs))
    else:
        # force1 / force2：阴影来自 LOD2（超大门板，无 submesh 表）→ 外点也变暗
        assert all(outer_dark), \
            ('force LOD%d：仅 LOD2 覆盖的 (230,459)/(730,459) 应被阴影覆盖（低模 LOD2 未参与阴影？）' % level, outer_dark)
        assert len(diff) > 4000, ('force LOD%d：阴影面积过小（LOD2 低模阴影未生效？）' % level, len(diff))

    # 地面可见/受光：无阴影对照在控制点应较亮（防止地面没画出来）
    ctrl_off = mean(off, w, *GROUND_CTRL, 6)
    assert min(ctrl_off) > 70 and sum(ctrl_off) > 220, ('地面应在控制点可见且受光', ctrl_off)
    print(f'submesh_advanced_e2e: lod{level} pixels PASS shadow_px={len(diff)} bbox_x=[{min(p[0] for p in diff)},{max(p[0] for p in diff)}]')

# force0 阴影来自 LOD1（更窄），force1/2 来自 LOD2（更宽）；面积与 mask 关系证明低模选择
m0 = report[0][0]; m1 = report[1][0]; m2 = report[2][0]
assert len(m1) > len(m0) * 1.15, ('force1 阴影面积应明显大于 force0（阴影应来自更大的 LOD2）', len(m0), len(m1))
assert len(m2) > len(m0) * 1.15, ('force2 阴影面积应明显大于 force0（LOD2 自身阴影）', len(m0), len(m2))
inter01 = len(m0 & m1)
assert inter01 >= 0.9 * len(m0), ('force0 阴影应基本包含在 force1 阴影内（LOD1 ⊂ LOD2）', inter01, len(m0))
iou12 = len(m1 & m2) / len(m1 | m2)
assert iou12 >= 0.9, ('force1 与 force2 阴影 mask 应基本一致（都用 LOD2 作阴影低模）', iou12)
print(f'submesh_advanced_e2e: LOD 低模阴影 mask PASS m0={len(m0)} m1={len(m1)} m2={len(m2)} iou12={iou12:.3f}')
print('submesh_advanced_e2e: C LOD 像素 PASS')
PY

echo "submesh_advanced_e2e: PASS（A 蒙皮 / B morph / C LOD 低模阴影 / D 失败路径+确定性）"

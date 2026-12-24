'use strict'

/**
 * TypeScript 类型声明（generated/maque.d.ts）结构与语义单测。
 *
 * 覆盖：
 *   · genTypeScriptDts 输出与入库 generated/maque.d.ts 逐字节一致；
 *   · 全部 schema struct 均生成 Data/Like/活代理接口并收入 MaqueComponentMap；
 *   · 全部 schema enum 均在对应命名空间内生成 enum；
 *   · math 扁平 float POD 值构造器（vec2/vec3/vec4/color/rgba/quat/rect）全局 + math.* 齐全；
 *   · api_list 全部函数（含 node_add_component / node_get_component 泛型重载）与 callbacks 完整覆盖；
 *   · readonly 标量与 readonly 嵌套结构体（MaqueReadonly<T>）均带只读修饰；
 *   · 若本机装有 tsc，额外跑 `tsc --noEmit --strict` 验证 maque.d.ts、正向/负向 TS 探针与 scenes/nature/meadow.js。
 *
 * CLI: node tests/dts_test.js
 */

const fs = require('fs')
const os = require('os')
const path = require('path')
const { spawnSync } = require('child_process')

const {
  loadSchema,
  parseSchemaTree,
  buildRegistry,
  validate,
  fnv1a32,
  genTypeScriptDts,
} = require('../parser.js')

let pass = 0
const fails = []

function check(name, cond, detail) {
  if (cond) { pass++; return }
  fails.push(`${name}${detail ? ` — ${detail}` : ''}`)
}

const dataDir = path.resolve(__dirname, '..')
const repoRoot = path.resolve(dataDir, '..', '..', '..')
const schemaDir = path.join(dataDir, 'schema')
const generatedPath = path.join(dataDir, 'generated', 'maque.d.ts')

const tree = loadSchema(schemaDir)
const namespaces = parseSchemaTree(tree)
const registry = buildRegistry(namespaces)
for (const ns of namespaces) {
  for (const t of ns.types) t.typeId = fnv1a32(t.fqName)
}
const { errors } = validate(namespaces, registry)
check('schema 校验通过', errors.length === 0, errors.join(' | '))

const dts = genTypeScriptDts(namespaces)
const tracked = fs.readFileSync(generatedPath, 'utf8')
check('generated/maque.d.ts 与 genTypeScriptDts 输出逐字节一致', dts === tracked)

// 1. 全部 struct / enum 覆盖
let structCount = 0
let enumCount = 0
for (const ns of namespaces) {
  for (const t of ns.types) {
    if (t.kind === 'struct') {
      structCount++
      check(`MaqueComponentMap 含 ${t.fqName}`, dts.includes(`"${t.fqName}": ${t.fqName};`))
      check(`含活接口 ${t.fqName}`, dts.includes(`interface ${t.name} extends MaqueComponent {`))
      check(`含快照接口 ${t.fqName}Data`, dts.includes(`interface ${t.name}Data {`))
      check(`含输入类型 ${t.fqName}Like`, dts.includes(`type ${t.name}Like =`))
    } else if (t.kind === 'enum') {
      enumCount++
      check(`含枚举 ${t.fqName}`, dts.includes(`enum ${t.name} {`))
    }
  }
}
check('struct 数量正常', structCount >= 140, `got ${structCount}`)
check('enum 数量正常', enumCount >= 120, `got ${enumCount}`)

// 2. 值构造器（全局 + math.*）
for (const c of ['vec2', 'vec3', 'vec4', 'color', 'rgba', 'quat', 'rect']) {
  check(`全局构造器 ${c}`, new RegExp(`declare function ${c}\\(`).test(dts))
  check(`math.${c} 构造器`, new RegExp(`\\s+function ${c}\\(`).test(dts))
}

// 3. 关键 API 泛型重载与 readonly 保护
check('node_add_component 泛型重载',
  dts.includes('declare function node_add_component<K extends MaqueComponentTypeName>(id: number, type: K): MaqueComponentMap[K] | null;'))
check('node_get_component 泛型重载',
  dts.includes('declare function node_get_component<K extends MaqueComponentTypeName>(id: number, type: K): MaqueComponentMap[K] | null;'))
check('readonly 标量 ParticleField3D.count', dts.includes('readonly count: number;'))
check('readonly 嵌套结构 MaqueReadonly<math.Vec3>', dts.includes('readonly linear_velocity: MaqueReadonly<math.Vec3>;'))

// 4. 全部 api_list 函数与 callbacks 覆盖
for (const ns of namespaces) {
  for (const a of ns.apis || []) {
    const pat = ns.global
      ? new RegExp(`declare function ${a.name}[<(]`)
      : new RegExp(`\\s+function ${a.name}[<(]`)
    check(`API ${ns.name}.${a.name}`, pat.test(dts))
  }
  for (const cb of ns.callbacks || []) {
    check(`Callback ${cb.name}`, new RegExp(`\\s+${cb.name}\\?\\(`).test(dts))
  }
}

// 5. 若本机有 tsc，执行严格类型校验（含正向与 @ts-expect-error 负向断言）
const runTsc = (args) => (process.platform === 'win32'
  ? spawnSync('cmd.exe', ['/d', '/s', '/c', 'tsc.cmd', ...args], { encoding: 'utf8' })
  : spawnSync('tsc', args, { encoding: 'utf8' }))
const tscProbe = runTsc(['--version'])
if (tscProbe.status === 0) {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'maque-dts-'))
  try {
    const probeTs = path.join(tmpDir, 'probe.ts')
    fs.writeFileSync(probeTs, [
      'function test_bindings() {',
      '  const id = entity_spawn();',
      '  node_set_name(id, "box");',
      '  const mr = node_add_component(id, "render.MeshRenderer");',
      '  if (!mr) return;',
      '  mr.geometry = 0;',
      '  mr.geometry = render.MeshGeometry.Sphere;',
      '  mr.geometry = "Torus";',
      '  const g: render.MeshGeometry = mr.geometry;',
      '  mr.geometry_size = vec3(1, 2, 3);',
      '  mr.geometry_size = [1, 2, 3];',
      '  mr.geometry_size = { x: 4 };',
      '  mr.geometry_size.y = 5;',
      '  mr.max_draw_distance = 32.0;',
      '  mr.occlusion_culled = true;',
      '  mr.occlusion_culled = 1;',
      '  const occ: boolean = mr.occlusion_culled;',
      '  const mat = node_add_component(id, "asset.PbrMaterial");',
      '  if (!mat) return;',
      '  mat.base_color = color(0.85, 0.35, 0.25);',
      '  mat.base_color = { r: 0.2, g: 0.4, b: 0.6 };',
      '  mat.base_color.r = 0.9;',
      '  mat.roughness = 0.68;',
      '  const tf = node_get_component(id, "scene.Transform3D");',
      '  if (tf) {',
      '    tf.local.position = vec3(1, 2, 3);',
      '    const wp: math.Vec3Data = node_local_to_world(id, tf.local.position);',
      '    const wp2: math.Vec3Data = node_local_to_world(id, 1, 2, 3);',
      '    void wp; void wp2;',
      '  }',
      '  const pf = node_add_component(id, "render.ParticleField3D");',
      '  if (pf) {',
      '    const cnt: number = pf.count;',
      '    // @ts-expect-error count is readonly',
      '    pf.count = 99;',
      '    void cnt;',
      '  }',
      '  const rb = node_add_component(id, "physics.RigidBody3D");',
      '  if (rb) {',
      '    const vx: number = rb.linear_velocity.x;',
      '    // @ts-expect-error linear_velocity is readonly nested struct',
      '    rb.linear_velocity.x = 5;',
      '    void vx;',
      '  }',
      '  // @ts-expect-error unknown property on MeshRenderer',
      '  mr.does_not_exist = 123;',
      '  void g; void occ;',
      '}',
      'void test_bindings;',
      '',
    ].join('\n'))

    const r1 = runTsc(['--noEmit', '--strict', '--target', 'ES2023', '--lib', 'ES2023', generatedPath, probeTs])
    check('tsc --strict 校验 maque.d.ts 与正/负向探针通过', r1.status === 0, (r1.stdout || '') + (r1.stderr || ''))

    const meadowJs = path.join(repoRoot, 'scenes', 'nature', 'meadow.js')
    const r2 = runTsc(['--noEmit', '--allowJs', '--checkJs', '--target', 'ES2023', '--lib', 'ES2023', generatedPath, meadowJs])
    check('tsc --checkJs 校验 scenes/nature/meadow.js 通过', r2.status === 0, (r2.stdout || '') + (r2.stderr || ''))
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true })
  }
}

if (fails.length) {
  for (const f of fails) console.error(`FAIL: ${f}`)
  console.error(`dts_test: ${fails.length} failure(s), ${pass} passed`)
  process.exit(1)
}
console.log(`dts_test: all ${pass} checks passed${tscProbe.status === 0 ? ' (with tsc --strict)' : ''}`)

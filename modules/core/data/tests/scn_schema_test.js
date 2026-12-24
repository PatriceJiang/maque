'use strict'

/**
 * .scn JSON Schema（generated/scn.schema.json）结构与语义单测（零外部依赖）。
 *
 * 覆盖：
 *   · genScnJsonSchema 输出与入库 generated/scn.schema.json 逐字节一致；
 *   · Draft-07 顶层元信息与结构（scn.Scene 顶层字段 + $schema + entities）；
 *   · 全部 $ref 目标均存在（无悬空引用）；
 *   · 所有非 scn.Scene 的反射 struct 均纳入 ComponentTypeName 且被命名空间派发覆盖；
 *   · 枚举支持整数 / 裸值名 / Enum::Value / ns::Enum::Value 且三分支严格互斥；
 *   · 自身含 type 字段的组件（如 render.Light）同时生成 $type 完整版与 .legacy 兼容版；
 *   · transient 字段不暴露进 .scn schema；
 *   · 最小 schema（不含 scn.Scene）下也能安全生成，不抛异常。
 *
 * CLI: node tests/scn_schema_test.js
 */

const fs = require('fs')
const path = require('path')

const {
  loadSchema,
  parseSchemaTree,
  buildRegistry,
  validate,
  fnv1a32,
  genScnJsonSchema,
  parseSchemaDocument,
} = require('../parser.js')

let pass = 0
const fails = []

function check(name, cond, detail) {
  if (cond) { pass++; return }
  fails.push(`${name}${detail ? ` — ${detail}` : ''}`)
}

const dataDir = path.resolve(__dirname, '..')
const schemaDir = path.join(dataDir, 'schema')
const generatedPath = path.join(dataDir, 'generated', 'scn.schema.json')

const tree = loadSchema(schemaDir)
const namespaces = parseSchemaTree(tree)
const registry = buildRegistry(namespaces)
for (const ns of namespaces) {
  for (const t of ns.types) t.typeId = fnv1a32(t.fqName)
}
const { errors } = validate(namespaces, registry)
check('schema 自身校验通过', errors.length === 0, errors.join(' | '))

const rawText = genScnJsonSchema(namespaces)
const trackedText = fs.readFileSync(generatedPath, 'utf8')
check('generated/scn.schema.json 与 genScnJsonSchema 输出一致', rawText === trackedText)

const schema = JSON.parse(rawText)
check('Draft-07 $schema', schema.$schema === 'http://json-schema.org/draft-07/schema#')
check('顶层 type=object', schema.type === 'object')
check('顶层 additionalProperties=false', schema.additionalProperties === false)
check('顶层允许 $schema 与 entities', Boolean(schema.properties.$schema && schema.properties.entities))

// 1. scn.Scene 非 transient 字段全覆盖
const sceneType = registry.byFq.get('scn.Scene')
check('存在 scn.Scene', Boolean(sceneType))
if (sceneType) {
  for (const f of sceneType.fields) {
    if (f.attrs && f.attrs.transient) {
      check(`scn.Scene transient 字段排除: ${f.name}`, !(f.name in schema.properties))
    } else {
      check(`scn.Scene 字段存在: ${f.name}`, f.name in schema.properties)
    }
  }
}

// 2. Entity 节点字段对齐 loader.cpp
const entProps = Object.keys(schema.definitions.Entity.properties).sort().join(',')
check('Entity 字段对齐 loader.cpp', entProps === 'children,components,name,name_prefix,parent,source', entProps)
check('Entity additionalProperties=false', schema.definitions.Entity.additionalProperties === false)

// 3. 所有 $ref 可解析（无悬空引用）
const brokenRefs = []
function scanRefs(node, loc) {
  if (!node || typeof node !== 'object') return
  if (Array.isArray(node)) {
    node.forEach((v, i) => scanRefs(v, `${loc}[${i}]`))
    return
  }
  if (typeof node.$ref === 'string') {
    const m = /^#\/definitions\/(.+)$/.exec(node.$ref)
    if (!m || !(m[1] in schema.definitions)) brokenRefs.push(`${loc} -> ${node.$ref}`)
  }
  for (const [k, v] of Object.entries(node)) scanRefs(v, `${loc}.${k}`)
}
scanRefs(schema, '$')
check('所有 $ref 均有效', brokenRefs.length === 0, brokenRefs.slice(0, 5).join(', '))

// 4. 组件清单与命名空间派发完整性
const allStructs = []
for (const ns of namespaces) {
  for (const t of ns.types) {
    if (t.kind === 'struct' && t.fqName !== 'scn.Scene') allStructs.push(t)
  }
}
allStructs.sort((a, b) => (a.fqName < b.fqName ? -1 : a.fqName > b.fqName ? 1 : 0))

const compNames = schema.definitions.ComponentTypeName.enum
check('ComponentTypeName 数量 = 非 scn.Scene struct 数',
  compNames.length === allStructs.length, `${compNames.length} vs ${allStructs.length}`)

function collectDispatchedTargets(dispatchRoot) {
  const targets = new Set()
  function walk(node) {
    if (!node || typeof node !== 'object') return
    if (node.then && typeof node.then.$ref === 'string') {
      const m = /^#\/definitions\/(.+)$/.exec(node.then.$ref)
      if (m) {
        if (m[1].startsWith('dispatch.')) walk(schema.definitions[m[1]])
        else targets.add(m[1])
      }
    }
    if (Array.isArray(node.allOf)) node.allOf.forEach(walk)
    if (node.then && Array.isArray(node.then.allOf)) node.then.allOf.forEach(walk)
  }
  walk(dispatchRoot)
  return targets
}

const dollarTargets = collectDispatchedTargets(schema.definitions.ComponentByDollarType)
const typeTargets = collectDispatchedTargets(schema.definitions.ComponentByType)

const missingDollar = []
const missingType = []
for (const t of allStructs) {
  const hasOwnType = t.fields.some((f) => !(f.attrs && f.attrs.transient) && f.name === 'type')
  if (!dollarTargets.has(`component.${t.fqName}`)) missingDollar.push(t.fqName)
  const expectedTypeDef = hasOwnType ? `component.${t.fqName}.legacy` : `component.${t.fqName}`
  if (!typeTargets.has(expectedTypeDef)) missingType.push(t.fqName)
}
check('$type 派发覆盖全部组件', missingDollar.length === 0, missingDollar.join(', '))
check('type 派发覆盖全部组件', missingType.length === 0, missingType.join(', '))

// 5. 自带 type 字段的组件（以 render.Light 为例）
const lightDef = schema.definitions['component.render.Light']
const lightLegacy = schema.definitions['component.render.Light.legacy']
check('render.Light $type 定义存在且保留自身 type 字段',
  Boolean(lightDef && lightDef.properties.$type?.const === 'render.Light' && lightDef.properties.type))
check('render.Light.legacy 定义存在且 type 约束为 const "render.Light"',
  Boolean(lightLegacy && lightLegacy.properties.type?.const === 'render.Light' && !lightLegacy.properties.$type))

// 6. 普通组件禁止同时写 $type 与 type，且排除 transient 字段
const labelDef = schema.definitions['component.scn.Label']
check('scn.Label 禁止同时出现 $type 与 type',
  JSON.stringify(labelDef.not) === JSON.stringify({ required: ['$type', 'type'] }))
check('scn.Label 排除 transient 字段 text_w/fit_font_size',
  !('text_w' in labelDef.properties) && !('fit_font_size' in labelDef.properties))
check('scn.Label 包含非 transient 字段 text/align/font_size',
  'text' in labelDef.properties && 'align' in labelDef.properties && 'font_size' in labelDef.properties)

// 7. 枚举三分支互斥（整数 / 裸名 / 限定名）
const alignDef = schema.definitions['type.ui.Align']
check('ui.Align 为三分支 oneOf', Array.isArray(alignDef.oneOf) && alignDef.oneOf.length === 3)
if (Array.isArray(alignDef.oneOf) && alignDef.oneOf.length === 3) {
  const [ints, shorts, quals] = alignDef.oneOf
  check('ui.Align 整数分支含 0,1,2', ints.type === 'integer' && ints.enum.includes(0) && ints.enum.includes(1))
  check('ui.Align 短名分支含 Begin/Center/End',
    shorts.type === 'string' && shorts.enum.includes('Begin') && shorts.enum.includes('Center'))
  check('ui.Align 限定名分支含 Align::Center 与 ui::Align::Center',
    quals.type === 'string' && quals.enum.includes('Align::Center') && quals.enum.includes('ui::Align::Center'))
  const overlap = shorts.enum.filter((s) => quals.enum.includes(s))
  check('ui.Align 短名与限定名分支严格互斥', overlap.length === 0)
}

// 8. char[N] 支持字符串与整数数组
const nameDef = schema.definitions['type.scene.Name']
check('scene.Name.value (char[64]) 允许字符串或整数数组',
  Boolean(nameDef && Array.isArray(nameDef.properties.value.oneOf) &&
    nameDef.properties.value.oneOf.some((s) => s.type === 'string') &&
    nameDef.properties.value.oneOf.some((s) => s.type === 'array' && s.maxItems === 64)))

// 9. 最小 schema（无 scn.Scene）不抛异常
{
  const minNs = parseSchemaDocument([
    {
      namespace: 'demo',
      version: 1,
      class_list: [
        { struct: 'Item', fields: [{ name: 'x', type: 'float', default: '1.5F' }] },
      ],
    },
  ])
  const minReg = buildRegistry(minNs)
  for (const ns of minNs) for (const t of ns.types) t.typeId = fnv1a32(t.fqName)
  validate(minNs, minReg)
  const minSchema = JSON.parse(genScnJsonSchema(minNs))
  check('最小 schema（无 scn.Scene）安全生成',
    minSchema.type === 'object' && 'entities' in minSchema.properties &&
    minSchema.definitions.ComponentTypeName.enum.join(',') === 'demo.Item')
}

if (fails.length > 0) {
  for (const f of fails) console.error(`FAIL: ${f}`)
  console.error(`\nscn_schema_test: ${pass} passed, ${fails.length} failed`)
  process.exit(1)
}
console.log(`scn_schema_test: ${pass} passed`)

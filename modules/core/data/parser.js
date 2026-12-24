'use strict'

/**
 * maque schema codegen (SCHEMA.md v1)
 *
 * Reads the schema directory (schema/, entry schema/schema.yaml) and produces, from the same
 * canonical IR:
 *   1. generated/maque_types.h   -- C++ types (enum class / struct / defaults / static_assert)
 *   2. generated/maque_desc.h+c  -- C ABI descriptors + registry (mq_schema_types[])
 *   3. generated/maque_schema.json -- normalized, sorted, machine readable schema
 *   4. generated/scn.schema.json -- JSON Schema Draft-07 for .scn scene documents
 *   (+ maque_api.h / maque_bindings.cpp / maque_control.* / maque_events.* / abi/*.h / API.md / TYPES.md)
 *
 * CLI: node parser.js [--schema schema/] [--out generated] [--check]
 *   --schema 接受目录（内含 schema.yaml 入口）或单个 YAML 文件（旧式单文件 schema）。
 *
 * Output is deterministic: types are emitted in a stable (name + dependency) order,
 * and type_id is FNV-1a 32bit of the fully qualified name (never a sequence number).
 */

const fs = require('fs')
const path = require('path')
const YAML = require('yaml')

// ---------------------------------------------------------------------------
// constants
// ---------------------------------------------------------------------------

const FNV_OFFSET = 0x811c9dc5
const FNV_PRIME = 0x01000193

// scalar -> byte size
const SCALARS = {
  bool: 1,
  char: 1,
  int8_t: 1,
  uint8_t: 1,
  int16_t: 2,
  uint16_t: 2,
  int32_t: 4,
  uint32_t: 4,
  int64_t: 8,
  uint64_t: 8,
  float: 4,
  double: 8,
}

// scalar -> mq_type_kind suffix
const SCALAR_KIND = {
  bool: 'BOOL',
  char: 'I8',
  int8_t: 'I8',
  uint8_t: 'U8',
  int16_t: 'I16',
  uint16_t: 'U16',
  int32_t: 'I32',
  uint32_t: 'U32',
  int64_t: 'I64',
  uint64_t: 'U64',
  float: 'F32',
  double: 'F64',
}

const INTEGER_SCALARS = new Set([
  'char', 'int8_t', 'uint8_t', 'int16_t', 'uint16_t',
  'int32_t', 'uint32_t', 'int64_t', 'uint64_t',
])

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

function fnv1a32(str) {
  let hash = FNV_OFFSET
  for (let i = 0; i < str.length; i++) {
    hash ^= str.charCodeAt(i)
    // Math.imul keeps 32bit unsigned semantics
    hash = Math.imul(hash, FNV_PRIME) >>> 0
  }
  return hash >>> 0
}

function alignUp(value, align) {
  if (align <= 1) return value
  return Math.ceil(value / align) * align
}

function mangle(name) {
  return String(name).replace(/[^A-Za-z0-9_]/g, '_')
}

/* 类型 id 常量名：fully-qualified name → MQ_TID_<NS>_<NAME>。
 * 必须用 fqName：短名会撞车（scn.Button / ui.Button 并存）。 */
function typeIdMacro(fqName) {
  return `MQ_TID_${mangle(fqName).toUpperCase()}`
}

/* 类型 id 唯一性校验（生成前）：32 位 FNV 哈希理论上可能碰撞，而 id 是模板 key /
 * descriptor 分派键 —— 碰撞会静默取错类型。名字 mangling 后也可能撞（a.b_c / a_b.c）。 */
function validateTypeIds(namespaces) {
  const errors = []
  const byId = new Map()
  const byMacro = new Map()
  for (const ns of namespaces) {
    for (const t of ns.types) {
      const prev = byId.get(t.typeId)
      if (prev === undefined) byId.set(t.typeId, t.fqName)
      else errors.push(`type id collision: "${prev}" and "${t.fqName}" share id ${t.typeId}`)
      const macro = typeIdMacro(t.fqName)
      const prevName = byMacro.get(macro)
      if (prevName === undefined) byMacro.set(macro, t.fqName)
      else errors.push(`type id constant collision: "${prevName}" and "${t.fqName}" both map to ${macro}`)
    }
  }
  return errors
}

class SchemaError extends Error {}

// The schema grammar allows bare type expressions such as `type: float[9]` or
// `type: math.Vec3[]`. Inside YAML flow mappings (`{ name: m, type: float[9] }`)
// the `[` / `<` / `,` make those values invalid YAML, so authors are forced to
// quote them. As a convenience we transparently re-quote such values when the
// strict parse fails; this never touches already-quoted values.
function repairUnquotedTypeValues(text) {
  const re = /(^|[\s,{])type:[ \t]*/gm
  const edits = []
  let m
  while ((m = re.exec(text))) {
    const start = m.index + m[0].length
    const first = text[start]
    if (first === undefined || first === '"' || first === "'" || first === '\n') continue
    let i = start
    let angle = 0
    let bracket = 0
    while (i < text.length) {
      const c = text[i]
      if (c === '\n') break
      if (c === '<') angle++
      else if (c === '>') angle--
      else if (c === '[') bracket++
      else if (c === ']') bracket--
      else if ((c === ',' || c === '}') && angle <= 0 && bracket <= 0) break
      i++
    }
    const value = text.slice(start, i).replace(/\s+$/, '')
    if (value) edits.push([start, i, `"${value}"`])
  }
  for (let k = edits.length - 1; k >= 0; k--) {
    const [s, e, v] = edits[k]
    text = text.slice(0, s) + v + text.slice(e)
  }
  return text
}

function parseYamlDocument(text) {
  try {
    return YAML.parse(text)
  } catch (strictError) {
    const repaired = repairUnquotedTypeValues(text)
    if (repaired !== text) {
      try {
        return YAML.parse(repaired)
      } catch (_) {
        /* fall through to the original, more accurate error */
      }
    }
    throw strictError
  }
}


// ---------------------------------------------------------------------------
// type expression parser
//
// grammar:
//   type   := base array*
//   array  := '[' number ']' | '[' ']'
//   base   := scalar | 'string' | 'entity_ref'
//           | 'asset_ref' ('<' type '>')?
//           | 'map' '<' type ',' type '>'
//           | 'optional' '<' type '>'
//           | named
//   named  := identifier ('.' identifier)?
// ---------------------------------------------------------------------------

function tokenizeType(input) {
  const text = String(input)
  const tokens = []
  let i = 0
  while (i < text.length) {
    const ch = text[i]
    if (/\s/.test(ch)) { i++; continue }
    if (ch === '<' || ch === '>' || ch === '[' || ch === ']' || ch === ',') {
      tokens.push(ch)
      i++
      continue
    }
    let m = /^[0-9]+/.exec(text.slice(i))
    if (m) {
      tokens.push({ number: Number(m[0]) })
      i += m[0].length
      continue
    }
    m = /^[A-Za-z_][A-Za-z0-9_.]*/.exec(text.slice(i))
    if (m) {
      tokens.push({ ident: m[0] })
      i += m[0].length
      continue
    }
    throw new SchemaError(`cannot tokenize type expression near "${text.slice(i)}"`)
  }
  return tokens
}

function parseTypeExpr(input) {
  const tokens = tokenizeType(input)
  let pos = 0

  const peek = () => tokens[pos]
  const next = () => tokens[pos++]
  const expect = (sym) => {
    const t = tokens[pos]
    if (t !== sym) throw new SchemaError(`expected "${sym}" in type expression "${input}"`)
    pos++
  }

  function parseBase() {
    const t = next()
    if (t === undefined) throw new SchemaError(`unexpected end of type expression "${input}"`)
    if (typeof t === 'object' && t.number !== undefined) {
      throw new SchemaError(`unexpected number in type expression "${input}"`)
    }
    if (typeof t === 'object' && t.ident !== undefined) {
      const name = t.ident
      if (SCALARS[name] !== undefined) return { cat: 'scalar', name }
      switch (name) {
        case 'string': return { cat: 'string' }
        case 'entity_ref': return { cat: 'entity_ref' }
        case 'asset_ref': {
          if (peek() === '<') {
            expect('<')
            const inner = parseType()
            expect('>')
            return { cat: 'asset_ref', inner }
          }
          return { cat: 'asset_ref' }
        }
        case 'map': {
          expect('<')
          const key = parseType()
          expect(',')
          const value = parseType()
          expect('>')
          return { cat: 'map', key, value }
        }
        case 'optional': {
          expect('<')
          const inner = parseType()
          expect('>')
          return { cat: 'optional', inner }
        }
        default:
          if (!/^[A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z_][A-Za-z0-9_]*)*$/.test(name)) {
            throw new SchemaError(`invalid named type "${name}"`)
          }
          return { cat: 'named', name }
      }
    }
    throw new SchemaError(`unexpected token in type expression "${input}"`)
  }

  function parseType() {
    let node = parseBase()
    while (peek() === '[') {
      expect('[')
      const t = peek()
      if (t === ']') {
        expect(']')
        node = { cat: 'array_dyn', elem: node }
      } else if (typeof t === 'object' && t.number !== undefined) {
        const count = next().number
        expect(']')
        if (count <= 0) throw new SchemaError(`array length must be > 0 in "${input}"`)
        node = { cat: 'array_fixed', elem: node, count }
      } else {
        throw new SchemaError(`expected array length or "]" in "${input}"`)
      }
    }
    return node
  }

  const result = parseType()
  if (pos !== tokens.length) {
    throw new SchemaError(`trailing tokens in type expression "${input}"`)
  }
  return result
}

// ---------------------------------------------------------------------------
// schema loading
// ---------------------------------------------------------------------------

function parseAttrs(raw) {
  if (!raw || typeof raw !== 'object') return {}
  const attrs = {}
  for (const key of Object.keys(raw)) attrs[key] = raw[key]
  return attrs
}

function attrsFlags(attrs) {
  let flags = 0
  if (attrs.transient) flags |= 1
  if (attrs.readonly) flags |= 2
  if (attrs.deprecated) flags |= 4
  return flags
}

function parseSchemaDocument(root) {
  if (!Array.isArray(root)) {
    throw new SchemaError('schema root must be an array of namespaces')
  }

  const namespaces = []
  const seenNamespaces = new Set()

  for (const nsEntry of root) {
    if (!nsEntry || typeof nsEntry !== 'object') {
      throw new SchemaError('each namespace entry needs a "namespace" key')
    }
    if (nsEntry.interface !== undefined) continue   // 接口条目另由 parseInterfaces 处理
    if (nsEntry.namespace === undefined) {
      throw new SchemaError('each namespace entry needs a "namespace" key')
    }
    const nsName = String(nsEntry.namespace)
    if (seenNamespaces.has(nsName)) {
      throw new SchemaError(`duplicate namespace "${nsName}"`)
    }
    seenNamespaces.add(nsName)

    const list = nsEntry.class_list || nsEntry.type_list || []
    if (!Array.isArray(list)) {
      throw new SchemaError(`namespace "${nsName}" type list must be an array`)
    }

    const types = []
    for (const def of list) {
      types.push(parseTypeDef(nsName, def))
    }
    const apis = []
    if (Array.isArray(nsEntry.api_list)) {
      for (const a of nsEntry.api_list) apis.push(parseApiDef(nsName, a))
    }
    // 控制平面方法（AI/工具公开面，docs/11 §3、docs/21 §6.3）
    const controls = []
    const mutatingSet = new Set(Array.isArray(nsEntry.control_mutating) ? nsEntry.control_mutating.map(String) : [])
    if (Array.isArray(nsEntry.control_list)) {
      for (const c of nsEntry.control_list) {
        if (!c || c.method === undefined) {
          throw new SchemaError(`invalid control definition in namespace "${nsName}"`)
        }
        controls.push({
          ns: nsName,
          method: String(c.method),
          args: Array.isArray(c.args)
            ? c.args.map((a) => ({ name: String(a.name), type: String(a.type) }))
            : [],
          summary: c.summary === undefined ? null : String(c.summary),
          mutating: c.mutating === true || mutatingSet.has(String(c.method)),   // 权限（D2 默认只读）
        })
      }
    }
    // 模块 C ABI（docs/02/21）：跨模块公开接口也只声明一次，头文件由生成器产出
    let moduleAbi = null
    if (nsEntry.module_abi) {
      const ma = nsEntry.module_abi
      if (!ma.module) throw new SchemaError(`module_abi in "${nsName}" needs a module name`)
      moduleAbi = {
        module: String(ma.module),
        version: ma.version === undefined ? 1 : Number(ma.version),
        // language: c | cxx；cxx 时声明包在 namespace 内（无 extern "C"）
        language: ma.language === undefined ? 'c' : String(ma.language),
        nameSpace: ma.namespace === undefined ? null : String(ma.namespace),
        abiName: ma.abi_name === undefined ? `maque.${ma.module}` : String(ma.abi_name),
        summary: ma.summary === undefined ? null : String(ma.summary),
        includes: Array.isArray(ma.includes) ? ma.includes.map(String) : [],
        opaque: Array.isArray(ma.opaque) ? ma.opaque.map(String) : [],
        enums: Array.isArray(ma.enums) ? ma.enums.map((e) => ({
          name: e.name === undefined ? null : String(e.name),
          doc: e.doc === undefined ? null : String(e.doc),
          values: (e.values || []).map((v) => ({
            name: String(v.name), value: Number(v.value),
            doc: v.doc === undefined ? null : String(v.doc),
          })),
        })) : [],
        structs: Array.isArray(ma.structs) ? ma.structs.map((st) => ({
          name: String(st.name),
          doc: st.doc === undefined ? null : String(st.doc),
          fields: (st.fields || []).map((f) => ({
            name: String(f.name), type: String(f.type),
            doc: f.doc === undefined ? null : String(f.doc),
          })),
        })) : [],
        // code：原样输出的 C/C++ 代码段（如 static inline 辅助函数）
        code: ma.code === undefined ? null : String(ma.code),
        consts: Array.isArray(ma.consts) ? ma.consts.map((c) => ({
          name: String(c.name), type: String(c.type), value: String(c.value),
          doc: c.doc === undefined ? null : String(c.doc),
        })) : [],
        typedefs: Array.isArray(ma.typedefs) ? ma.typedefs.map((t) => ({
          name: String(t.name), type: String(t.type),
        })) : [],
        macros: Array.isArray(ma.macros) ? ma.macros.map((m) => ({
          name: String(m.name), value: String(m.value),
          // value_cxx：C++ 与 C 取值不同的宏（如复合字面量 vs 列表初始化）
          valueCxx: m.value_cxx === undefined ? null : String(m.value_cxx),
          // raw：整段原样输出（含 #if defined(_WIN32) 等平台条件）
          raw: m.raw === undefined ? null : String(m.raw),
          doc: m.doc === undefined ? null : String(m.doc),
        })) : [],
        fns: (ma.fns || []).map((f) => ({
          name: String(f.fn),
          returns: f.returns === undefined ? 'void' : String(f.returns),
          doc: f.doc === undefined ? null : String(f.doc),
          args: (f.args || []).map((a) => ({
            name: String(a.name), type: String(a.type),
            doc: a.doc === undefined ? null : String(a.doc),
          })),
        })),
      }
      if (!moduleAbi.fns.length) {
        throw new SchemaError(`module_abi "${moduleAbi.module}" has no fns`)
      }
    }

    // 脚本事件回调（docs/14 §4、docs/19 §8）
    const callbacks = []
    if (Array.isArray(nsEntry.callbacks)) {
      for (const cb of nsEntry.callbacks) {
        if (!cb || cb.name === undefined) {
          throw new SchemaError(`invalid callback definition in namespace "${nsName}"`)
        }
        callbacks.push({
          ns: nsName,
          name: String(cb.name),
          // on：该回调响应的输入事件（mq_input_event_type 名，如 pointer_down）；无则不由输入触发
          on: cb.on === undefined ? null : String(cb.on),
          args: Array.isArray(cb.args)
            ? cb.args.map((a) => ({ name: String(a.name), type: String(a.type) }))
            : [],
        })
      }
    }
    namespaces.push({
      name: nsName,
      version: nsEntry.version === undefined ? 1 : Number(nsEntry.version),
      types,
      apis,
      controls,
      callbacks,
      moduleAbi,
      global: !!nsEntry.global,     // api 绑定到脚本全局（无命名空间前缀）
    })
  }
  return namespaces
}

// 函数接口声明：{ fn, args:[{name,type}], returns }（类型为标量/string）。
function parseApiDef(nsName, def) {
  if (!def || typeof def !== 'object' || def.fn === undefined) {
    throw new SchemaError(`invalid api definition in namespace "${nsName}"`)
  }
  const args = Array.isArray(def.args)
    ? def.args.map((a) => ({ name: String(a.name), type: String(a.type) }))
    : []
  if (args.length > 16) {
    throw new SchemaError(`api "${nsName}.${def.fn}" has ${args.length} args; script ABI limit is 16`)
  }
  const names = new Set()
  for (const arg of args) {
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(arg.name) || names.has(arg.name)) {
      throw new SchemaError(`invalid or duplicate api arg "${arg.name}" in "${nsName}.${def.fn}"`)
    }
    names.add(arg.name)
    /* 标量 / string / bytes，或具名 struct 值类型（docs/21 §6.1；由 validate 期的
     * resolveApiValueTypes 解析为扁平 float 字段）。这里只做语法级白名单。 */
    if (!API_SCALARS.has(arg.type) && arg.type !== 'string' && arg.type !== 'bytes' &&
        !/^[A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z_][A-Za-z0-9_]*)$/.test(arg.type)) {
      throw new SchemaError(`unsupported api arg type "${arg.type}" in "${nsName}.${def.fn}"`)
    }
  }
  const returns = def.returns === undefined ? 'void' : String(def.returns)
  if (returns !== 'void' && returns !== 'string' && returns !== 'bytes' && returns !== 'component' &&
      !API_SCALARS.has(returns) &&
      !/^[A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z_][A-Za-z0-9_]*)$/.test(returns)) {
    throw new SchemaError(`unsupported api return type "${returns}" in "${nsName}.${def.fn}"`)
  }
  if ((returns === 'bytes' || args.some((a) => a.type === 'bytes')) &&
      !(returns === 'bytes' && args.every((a) => a.type === 'bytes' || API_SCALARS.has(a.type)))) {
    throw new SchemaError(`api "${nsName}.${def.fn}": bytes bindings require a bytes return and only bytes/numeric args`)
  }
  return {
    ns: nsName,
    name: String(def.fn),
    args,
    returns,
    // MANUAL：实现的头文件（生成器只 include，不重复声明；docs/21）
    manual: def.manual === undefined || def.manual === null ? null : String(def.manual),
    // ctx：函数首参为实例上下文 void* ctx（宿主 API；绑定注册时注入）
    ctx: !!def.ctx,
    // doc：给 AI/人读的一句话说明（进 API.md 与 JSON）
    doc: def.doc === undefined || def.doc === null ? null : String(def.doc),
  }
}

function parseTypeDef(nsName, def) {
  if (!def || typeof def !== 'object') {
    throw new SchemaError(`invalid type definition in namespace "${nsName}"`)
  }

  if (def.struct !== undefined || def.class !== undefined) {
    const name = String(def.struct !== undefined ? def.struct : def.class)
    const fields = Array.isArray(def.fields) ? def.fields : []
    return {
      kind: 'struct',
      ns: nsName,
      name,
      fqName: `${nsName}.${name}`,
      size: def.size === undefined ? null : Number(def.size),
      align: def.align === undefined ? null : Number(def.align),
      fields: fields.map((f) => parseField(nsName, name, f)),
      roles: Array.isArray(def.roles) ? def.roles.map(String) : [],
      values: null,
      underlying: null,
      aliasNode: null,
      aliasText: null,
    }
  }

  if (def.enum !== undefined) {
    const name = String(def.enum)
    const values = Array.isArray(def.values) ? def.values : []
    return {
      kind: 'enum',
      ns: nsName,
      name,
      fqName: `${nsName}.${name}`,
      size: null,
      align: null,
      fields: [],
      values: values.map((v) => ({
        name: String(v.name),
        rawValue: v.value === undefined ? null : Number(v.value),
      })),
      underlying: def.underlying === undefined ? 'int32_t' : String(def.underlying),
      aliasNode: null,
      aliasText: null,
    }
  }

  if (def.alias !== undefined) {
    let name
    let targetText
    if (typeof def.alias === 'string') {
      const m = /^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+?)\s*$/.exec(def.alias)
      if (!m) throw new SchemaError(`invalid alias "${def.alias}" in namespace "${nsName}"`)
      name = m[1]
      targetText = m[2]
    } else if (def.alias && typeof def.alias === 'object') {
      name = String(def.alias.name)
      targetText = String(def.alias.target)
    } else {
      throw new SchemaError(`invalid alias definition in namespace "${nsName}"`)
    }
    return {
      kind: 'alias',
      ns: nsName,
      name,
      fqName: `${nsName}.${name}`,
      size: null,
      align: null,
      fields: [],
      values: null,
      underlying: null,
      aliasNode: parseTypeExpr(targetText),
      aliasText: targetText,
    }
  }

  throw new SchemaError(`type definition in namespace "${nsName}" has no struct/class/enum/alias key`)
}

function parseField(nsName, typeName, f) {
  if (!f || typeof f !== 'object' || f.name === undefined || f.type === undefined) {
    throw new SchemaError(`invalid field in ${nsName}.${typeName} (needs name + type)`)
  }
  const typeNode = parseTypeExpr(f.type)
  return {
    name: String(f.name),
    typeText: String(f.type),
    typeNode,
    default: f.default === undefined ? null : f.default,
    doc: f.doc === undefined || f.doc === null ? null : String(f.doc),
    attrs: parseAttrs(f.attrs),
  }
}

// ---------------------------------------------------------------------------
// resolution + derived properties (pod / dynamic / layout)
// ---------------------------------------------------------------------------

function buildRegistry(namespaces, errors) {
  const byFq = new Map()
  const bySimple = new Map()
  for (const ns of namespaces) {
    for (const t of ns.types) {
      if (byFq.has(t.fqName)) {
        if (errors) {
          errors.push(`duplicate type name "${t.fqName}"`)
          continue
        }
        throw new SchemaError(`duplicate type name "${t.fqName}"`)
      }
      byFq.set(t.fqName, t)
      if (!bySimple.has(t.name)) bySimple.set(t.name, [])
      bySimple.get(t.name).push(t)
    }
  }
  return { byFq, bySimple }
}

function resolveNamedNode(node, currentNs, registry, errors) {
  if (!node || typeof node !== 'object') return
  switch (node.cat) {
    case 'named': {
      const ref = node.name
      let target = null
      if (ref.includes('.')) {
        target = registry.byFq.get(ref) || null
        if (!target) {
          errors.push(`unknown type reference "${ref}" (fully qualified)`)
          return
        }
      } else {
        const local = registry.byFq.get(`${currentNs}.${ref}`)
        if (local) {
          target = local
        } else {
          const candidates = registry.bySimple.get(ref) || []
          if (candidates.length === 1) {
            target = candidates[0]
          } else if (candidates.length === 0) {
            errors.push(`unknown type reference "${ref}"`)
            return
          } else {
            errors.push(
              `ambiguous type reference "${ref}" (candidates: ${candidates.map((c) => c.fqName).join(', ')})`
            )
            return
          }
        }
      }
      node.resolved = target
      return
    }
    case 'asset_ref':
      if (node.inner) resolveNamedNode(node.inner, currentNs, registry, errors)
      return
    case 'optional':
      resolveNamedNode(node.inner, currentNs, registry, errors)
      return
    case 'map':
      resolveNamedNode(node.key, currentNs, registry, errors)
      resolveNamedNode(node.value, currentNs, registry, errors)
      return
    case 'array_fixed':
    case 'array_dyn':
      resolveNamedNode(node.elem, currentNs, registry, errors)
      return
    default:
      return
  }
}

function resolveTypes(namespaces, registry, errors) {
  for (const ns of namespaces) {
    for (const t of ns.types) {
      if (t.kind === 'struct') {
        for (const f of t.fields) resolveNamedNode(f.typeNode, ns.name, registry, errors)
      } else if (t.kind === 'alias') {
        resolveNamedNode(t.aliasNode, ns.name, registry, errors)
      }
    }
  }
}

/* ---- api_list 值类型（docs/21 §6.1「具名 struct 值传递」）----
 * 只接受**扁平 float POD**（math.Vec2/3/4、math.Color、math.Quat 等）：
 * 每个字段都是 float（无嵌套 struct/数组/容器）→ 可无损映射成 N 个 double 编组。
 * 描述符挂在 arg.value / fn.retValue 上，生成器据此产出 C++ 形参、JS 对象、
 * Lua table、C guest 的 float* 平铺形参。 */
function apiValueDescriptor(fqName, registry) {
  const t = registry.byFq.get(fqName)
  if (!t || t.kind !== 'struct') return null
  if (!typePod(t)) return null
  const flat = []
  for (const f of t.fields) {
    if (f.typeNode.cat !== 'scalar' || f.typeNode.name !== 'float') return null
    flat.push(f.name)
  }
  if (flat.length === 0) return null
  return {
    fqName,
    cpp: fqName.replace(/\./g, '::'),
    flat,
    count: flat.length,
    names: flat.join(','),
  }
}

function resolveApiValueTypes(namespaces, registry, errors) {
  const scalarish = (t) => t === 'void' || t === 'string' || t === 'bytes' || t === 'component' || API_SCALARS.has(t)
  for (const ns of namespaces) {
    for (const fn of ns.apis || []) {
      for (const a of fn.args) {
        if (scalarish(a.type)) continue
        const d = apiValueDescriptor(a.type, registry)
        if (!d) {
          errors.push(`api ${ns.name}.${fn.name}: arg "${a.name}" type "${a.type}" is not a flat float POD value type`)
          continue
        }
        a.value = d
      }
      if (!scalarish(fn.returns)) {
        const d = apiValueDescriptor(fn.returns, registry)
        if (!d) errors.push(`api ${ns.name}.${fn.name}: return type "${fn.returns}" is not a flat float POD value type`)
        else fn.retValue = d
      }
      if ((fn.retValue || fn.args.some((a) => a.value)) &&
          (fn.returns === 'bytes' || fn.args.some((a) => a.type === 'bytes'))) {
        errors.push(`api ${ns.name}.${fn.name}: value types cannot mix with bytes`)
      }
    }
  }
}

// pod / dynamic determination, memoized per type with cycle guard
function typePod(t, guard = new Set()) {
  if (t._pod !== undefined) return t._pod
  if (guard.has(t)) return true // recursive by-value cycle: treat as trivially pod to break the loop
  guard.add(t)
  let result
  if (t.kind === 'enum') {
    result = true
  } else if (t.kind === 'alias') {
    result = nodePod(t.aliasNode, guard)
  } else {
    result = t.fields.every((f) => nodePod(f.typeNode, guard))
  }
  guard.delete(t)
  t._pod = result
  return result
}

function nodePod(node, guard) {
  if (!node) return true
  switch (node.cat) {
    case 'scalar':
    case 'entity_ref':
    case 'asset_ref':
      return true
    case 'named':
      return node.resolved ? typePod(node.resolved, guard) : true
    case 'array_fixed':
      return nodePod(node.elem, guard)
    case 'string':
    case 'map':
    case 'optional':
    case 'array_dyn':
      return false
    default:
      return true
  }
}

function typeHasDynamic(t, guard = new Set()) {
  if (t._dyn !== undefined) return t._dyn
  if (guard.has(t)) return false
  guard.add(t)
  let result
  if (t.kind === 'enum') {
    result = false
  } else if (t.kind === 'alias') {
    result = nodeHasDynamic(t.aliasNode, guard)
  } else {
    result = t.fields.some((f) => nodeHasDynamic(f.typeNode, guard))
  }
  guard.delete(t)
  t._dyn = result
  return result
}

function nodeHasDynamic(node, guard) {
  if (!node) return false
  switch (node.cat) {
    case 'string':
    case 'map':
    case 'optional':
    case 'array_dyn':
      return true
    case 'named':
      return node.resolved ? typeHasDynamic(node.resolved, guard) : false
    case 'array_fixed':
      return nodeHasDynamic(node.elem, guard)
    default:
      return false
  }
}

// size / align model -- returns null when it cannot be computed in JS

function nodeSize(node, guard = new Set()) {
  if (!node) return null
  switch (node.cat) {
    case 'scalar':
      return SCALARS[node.name]
    case 'named':
      return node.resolved ? typeSize(node.resolved, guard) : null
    case 'array_fixed': {
      const s = nodeSize(node.elem, guard)
      return s === null ? null : s * node.count
    }
    default:
      return null // dynamic containers and refs (ref size unknown here)
  }
}

function nodeAlign(node, guard = new Set()) {
  if (!node) return 1
  switch (node.cat) {
    case 'scalar':
      return SCALARS[node.name] || 1
    case 'named':
      return node.resolved ? typeAlign(node.resolved, guard) : 1
    case 'array_fixed':
      return nodeAlign(node.elem, guard)
    case 'entity_ref':
    case 'asset_ref':
      return 4 // assumed handle alignment
    default:
      return 8 // dynamic containers / unknown
  }
}

function typeSize(t, guard = new Set()) {
  if (t.kind === 'enum') return SCALARS[t.underlying] === undefined ? null : SCALARS[t.underlying]
  if (t.kind === 'alias') return nodeSize(t.aliasNode, guard)
  if (t.size !== null) return t.size
  const layout = structLayout(t, guard)
  return layout ? layout.size : null
}

function typeAlign(t, guard = new Set()) {
  if (t.kind === 'enum') return SCALARS[t.underlying] === undefined ? 1 : SCALARS[t.underlying]
  if (t.kind === 'alias') return nodeAlign(t.aliasNode, guard)
  if (t.align !== null) return t.align
  const layout = structLayout(t, guard)
  return layout ? layout.align : 1
}

function structLayout(t, guard = new Set()) {
  if (t._layout !== undefined) return t._layout
  if (guard.has(t)) return null
  guard.add(t)
  let offset = 0
  let maxAlign = 1
  let ok = true
  for (const f of t.fields) {
    const s = nodeSize(f.typeNode, guard)
    const a = nodeAlign(f.typeNode, guard)
    if (s === null || a === null || a <= 0) { ok = false; break }
    offset = alignUp(offset, a)
    offset += s
    if (a > maxAlign) maxAlign = a
  }
  guard.delete(t)
  const result = ok ? { size: alignUp(offset, maxAlign), align: maxAlign } : null
  if (ok) t._layout = result
  return result
}

// ---------------------------------------------------------------------------
// validation (SCHEMA.md v1 §9)
// ---------------------------------------------------------------------------

function validate(namespaces, registry) {
  const errors = []
  const warnings = []

  // 1. unique type names (already enforced in buildRegistry), unique ns (parse),
  //    unique field names within a type, duplicate enum values
  for (const ns of namespaces) {
    for (const t of ns.types) {
      if (t.kind === 'struct') {
        const seen = new Set()
        for (const f of t.fields) {
          if (seen.has(f.name)) errors.push(`duplicate field "${f.name}" in ${t.fqName}`)
          seen.add(f.name)
        }
      } else if (t.kind === 'enum') {
        const seenNames = new Set()
        const seenValues = new Set()
        let auto = -1
        for (const v of t.values) {
          if (seenNames.has(v.name)) errors.push(`duplicate enum member "${v.name}" in ${t.fqName}`)
          seenNames.add(v.name)
          const value = v.rawValue === null ? auto + 1 : v.rawValue
          v.value = value
          auto = value
          if (seenValues.has(value)) errors.push(`duplicate enum value ${value} in ${t.fqName}`)
          seenValues.add(value)
        }
        if (SCALARS[t.underlying] === undefined || !INTEGER_SCALARS.has(t.underlying)) {
          errors.push(`enum ${t.fqName} has non-integer underlying type "${t.underlying}"`)
        }
      } else if (t.kind === 'alias') {
        const target = t.aliasNode
        if (target && target.cat === 'scalar' && SCALARS[target.name] === undefined) {
          errors.push(`alias ${t.fqName} targets unknown scalar`)
        }
      }
    }
  }

  // resolve references (unknown/ambiguous)
  resolveTypes(namespaces, registry, errors)
  // api_list 的值类型（具名 struct 值传递；docs/21 §6.1）
  resolveApiValueTypes(namespaces, registry, errors)

  // 3. size/align: only POD may declare size/align, and a declared POD size must
  //    equal the computed layout exactly (not merely be "large enough").
  const sizeMismatches = []
  for (const ns of namespaces) {
    for (const t of ns.types) {
      if (t.kind !== 'struct') continue
      const pod = typePod(t)
      if ((t.size !== null || t.align !== null) && !pod) {
        errors.push(
          `${t.fqName} declares size/align but is not POD (contains dynamic container/string/map/optional)`
        )
        continue
      }
      const layout = structLayout(t)
      if (t.size !== null) {
        if (layout) {
          if (t.size !== layout.size) {
            errors.push(
              `POD size mismatch: ${t.fqName} | declared ${t.size} | computed ${layout.size}`
            )
            sizeMismatches.push({ name: t.fqName, declared: t.size, computed: layout.size })
          }
        } else {
          warnings.push(
            `${t.fqName} declares size ${t.size} but its layout cannot be computed in JS (contains handle/reference types); relying on compiler static_assert`
          )
        }
      }
      if (t.align !== null && layout && t.align !== layout.align) {
        warnings.push(
          `${t.fqName} declared align ${t.align} differs from computed alignment ${layout.align}`
        )
      }
    }
  }

  // 4. default value sanity (best effort, warnings only)
  for (const ns of namespaces) {
    for (const t of ns.types) {
      if (t.kind !== 'struct') continue
      for (const f of t.fields) {
        if (f.default === null) continue
        const node = f.typeNode
        if (node.cat === 'scalar' && node.name !== 'bool' && node.name !== 'char') {
          const text = String(f.default).trim()
          const numeric =
            /^[{(\[]/.test(text) ||
            /^[-+]?0[xX][0-9a-fA-F]+[uUlL]*$/.test(text) ||
            /^[-+]?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?[fFuUlL]*$/.test(text)
          if (!numeric) {
            warnings.push(`${t.fqName}.${f.name} default "${text}" does not look numeric`)
          }
        }
        if (node.cat === 'named' && node.resolved && node.resolved.kind === 'enum') {
          const text = String(f.default)
          const target = node.resolved
          const memberMatch = /([A-Za-z_][A-Za-z0-9_]*)\s*$/.exec(text)
          if (memberMatch && target.values) {
            const memberName = memberMatch[1]
            if (!target.values.some((v) => v.name === memberName)) {
              warnings.push(
                `${t.fqName}.${f.name} default "${text}" is not a member of enum ${target.fqName}`
              )
            }
          }
        }
      }
    }
  }

  return { errors, warnings, sizeMismatches }
}

// ---------------------------------------------------------------------------
// C++ rendering
// ---------------------------------------------------------------------------

function cppTypeName(node) {
  switch (node.cat) {
    case 'scalar':
      return node.name
    case 'named':
      return node.resolved ? node.resolved.fqName.replace(/\./g, '::') : node.name.replace(/\./g, '::')
    case 'string':
      return 'std::string'
    case 'entity_ref':
      return 'maque::EntityRef'
    case 'asset_ref':
      return 'maque::AssetRef'
    case 'map':
      return `std::map<${cppTypeName(node.key)},${cppTypeName(node.value)}>`
    case 'optional':
      return `std::optional<${cppTypeName(node.inner)}>`
    case 'array_dyn':
      return `std::vector<${cppTypeName(node.elem)}>`
    case 'array_fixed':
      return cppTypeName(node.elem)
    default:
      throw new SchemaError(`cannot render C++ type for node ${node.cat}`)
  }
}

function cppFieldDecl(node, name) {
  if (node.cat === 'array_fixed') {
    return `${cppTypeName(node.elem)} ${name}[${node.count}]`
  }
  return `${cppTypeName(node)} ${name}`
}

// Normalize a schema `default:` expression for C++ emission:
//   - `null` / `nullptr` -> `{}` (works for handle/aggregate defaults)
//   - `ns.Name...` -> `ns::Name...` for any *defined* namespace, so authors may
//     write `anim.InterpMode::Linear`. Numeric literals such as `1.0F` are left
//     untouched because the token before `.` is a digit, not a namespace name.
// String defaults (e.g. "0xFFFFFFFFFFFFFFFFULL") are emitted verbatim.
function normalizeDefaultValue(value, nsSet) {
  if (value === null || value === undefined) return null
  let text = String(value)
  if (/^\s*(null|nullptr)\s*$/.test(text)) return '{}'
  text = text.replace(/([A-Za-z_][A-Za-z0-9_]*)\.(?=[A-Za-z_])/g, (match, name) =>
    nsSet.has(name) ? `${name}::` : match
  )
  return text
}

// deterministic ordering: dependency aware, name tiebreak
function topoSort(items, depsOf) {
  const remaining = new Map()
  items.forEach((it) => remaining.set(it, new Set()))
  for (const it of items) {
    for (const dep of depsOf(it)) {
      if (dep !== it && remaining.has(dep)) remaining.get(it).add(dep)
    }
  }
  const ordered = []
  const byName = (a, b) => keyOf(a).localeCompare(keyOf(b))
  function keyOf(x) { return x.fqName || x.name }
  while (remaining.size > 0) {
    const ready = [...remaining.entries()]
      .filter(([, deps]) => deps.size === 0)
      .map(([it]) => it)
      .sort(byName)
    if (ready.length === 0) {
      // cycle: fall back to name order for the rest (deterministic)
      const rest = [...remaining.keys()].sort(byName)
      ordered.push(...rest)
      break
    }
    for (const it of ready) {
      ordered.push(it)
      remaining.delete(it)
    }
    for (const deps of remaining.values()) {
      for (const it of ready) deps.delete(it)
    }
  }
  return ordered
}

function namedRefsOf(node, out = new Set()) {
  if (!node) return out
  switch (node.cat) {
    case 'named':
      if (node.resolved) out.add(node.resolved)
      break
    case 'asset_ref':
      // emits maque::AssetRef regardless of T -> no C++ declaration dependency
      break
    case 'optional':
      namedRefsOf(node.inner, out)
      break
    case 'map':
      namedRefsOf(node.key, out); namedRefsOf(node.value, out)
      break
    case 'array_fixed':
    case 'array_dyn':
      namedRefsOf(node.elem, out)
      break
    default:
      break
  }
  return out
}

function typeDeps(t) {
  const out = new Set()
  if (t.kind === 'struct') {
    for (const f of t.fields) namedRefsOf(f.typeNode, out)
  } else if (t.kind === 'alias') {
    namedRefsOf(t.aliasNode, out)
  }
  return out
}

function orderNamespaces(namespaces) {
  const depsOf = (ns) => {
    const out = new Set()
    for (const t of ns.types) {
      for (const dep of typeDeps(t)) {
        if (dep.ns !== ns.name) out.add(namespaces.find((n) => n.name === dep.ns))
      }
    }
    out.delete(undefined)
    out.delete(ns)
    return out
  }
  return topoSort(namespaces, depsOf)
}

function genTypesHeader(namespaces) {
  const namespacesByName = new Set(namespaces.map((n) => n.name))
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Source: schema/ (SCHEMA.md v1)')
  lines.push('')
  lines.push('#pragma once')
  lines.push('')
  lines.push('#include <cstdint>')
  lines.push('#include <cstdio>')
  lines.push('#include <string>')
  lines.push('#include <vector>')
  lines.push('#include <map>')
  lines.push('#include <optional>')
  lines.push('')
  lines.push('#ifndef MAQUE_REFLECT_REFS_DEFINED')
  lines.push('#define MAQUE_REFLECT_REFS_DEFINED')
  lines.push('namespace maque {')
  lines.push('struct EntityRef { uint32_t id = 0; uint32_t generation = 0; };')
  lines.push('struct AssetRef { uint64_t id = 0; };')
  lines.push('} // namespace maque')
  lines.push('#endif // MAQUE_REFLECT_REFS_DEFINED')

  for (const ns of orderNamespaces(namespaces)) {
    lines.push('')
    lines.push(`namespace ${ns.name} {`)
    lines.push('')
    const ordered = topoSort(ns.types, typeDeps)
    for (const t of ordered) {
      if (t.kind === 'enum') {
        lines.push(`enum class ${t.name} : ${t.underlying} {`)
        const width = t.values.reduce((w, v) => Math.max(w, v.name.length), 0)
        for (const v of t.values) {
          lines.push(`    ${v.name.padEnd(width)} = ${v.value},`)
        }
        lines.push('};')
        lines.push('')
      } else if (t.kind === 'alias') {
        lines.push(`using ${t.name} = ${cppTypeName(t.aliasNode)};`)
        lines.push('')
      } else {
        lines.push(`struct ${t.name} {`)
        for (const f of t.fields) {
          const decl = cppFieldDecl(f.typeNode, f.name)
          const isString = cppTypeName(f.typeNode) === 'std::string'
          if (f.default !== null && f.default !== undefined) {
            const dv = isString
              ? JSON.stringify(String(f.default))          // 正确的 C++ 字符串字面量
              : normalizeDefaultValue(f.default, namespacesByName)
            lines.push(`    ${decl} = ${dv};`)
          } else {
            lines.push(`    ${decl};`)                     // std::string 默认即空串
          }
        }
        lines.push('};')
        if (t.size !== null && typePod(t)) {
          lines.push(
            `static_assert(sizeof(${t.name}) == ${t.size}, "${t.name} must be ${t.size} bytes");`
          )
        }
        if (t.align !== null && typePod(t)) {
          lines.push(
            `static_assert(alignof(${t.name}) == ${t.align}, "${t.name} must be ${t.align}-byte aligned");`
          )
        }
        lines.push('')
      }
    }
    lines.push(`} // namespace ${ns.name}`)
  }

  /* 生成类型 id 常量：引擎/绑定按 type_id 直接判型并 reinterpret_cast 到生成的 struct，
   * 不再用字段名反射查找。 */
  lines.push('')
  lines.push('namespace mq {')
  lines.push('namespace schema {')
  lines.push('template <class T> inline constexpr uint32_t type_id_v = 0;')
  for (const ns of namespaces) {
    for (const t of ns.types) {
      const cpp = t.fqName.replace(/\./g, '::')
      lines.push(`template <> inline constexpr uint32_t type_id_v<${cpp}> = ${t.typeId}u;`)
    }
  }
  /* 反向表：类型 id → 生成类型。用 type_id 做编译期分派时（component_of<Id> 等）
   * 由它把常量还原成 T；未特化的 id 是"不是 schema 类型"，编译期立即报错。 */
  lines.push('')
  lines.push('template <uint32_t Id> struct type_of;')
  for (const ns of namespaces) {
    for (const t of ns.types) {
      const cpp = t.fqName.replace(/\./g, '::')
      lines.push(`template <> struct type_of<${t.typeId}u> { using type = ${cpp}; };`)
    }
  }
  lines.push('} // namespace schema')
  lines.push('} // namespace mq')

  return lines.join('\n') + '\n'
}

// ---------------------------------------------------------------------------
// descriptor rendering
// ---------------------------------------------------------------------------

function fieldKind(node) {
  switch (node.cat) {
    case 'scalar':
      return SCALAR_KIND[node.name]
    case 'named':
      return node.resolved && node.resolved.kind === 'enum' ? 'ENUM' : 'STRUCT'
    case 'string':
      return 'STRING'
    case 'map':
      return 'MAP'
    case 'entity_ref':
      return 'ENTITY_REF'
    case 'asset_ref':
      return 'ASSET_REF'
    case 'array_fixed':
      return 'ARRAY_FIXED'
    case 'array_dyn':
      return 'ARRAY_DYN'
    case 'optional':
      return 'OPTIONAL'
    default:
      return 'STRUCT'
  }
}

function fieldTypeId(node) {
  switch (node.cat) {
    case 'named':
      return node.resolved ? node.resolved.typeId : 0
    case 'array_fixed':
    case 'array_dyn':
      return fieldTypeId(node.elem)
    case 'optional':
      return fieldTypeId(node.inner)
    default:
      return 0
  }
}

function fieldCount(node) {
  return node.cat === 'array_fixed' ? node.count : 0
}

function typeFlags(t) {
  let flags = 0
  if (t.kind === 'enum') flags |= 1
  if (typePod(t)) flags |= 2
  if (typeHasDynamic(t)) flags |= 4
  return flags
}

function sortedTypes(namespaces) {
  const all = []
  for (const ns of namespaces) for (const t of ns.types) all.push(t)
  return all.sort((a, b) => a.fqName.localeCompare(b.fqName))
}

function genDescHeader(types) {
  /* 类型 id 常量：与 descriptor 的 type_id 同源生成（C/C++ 都能作为编译期常量使用）。
   * 命名按 fully-qualified name（scn.Button → MQ_TID_SCN_BUTTON）：短名会撞车
   * （scn.Button / ui.Button / scn|scene|math.Transform2D 并存）。 */
  const typeIdLines = types.map((t) => `#define ${typeIdMacro(t.fqName)} ${t.typeId}u`)
  return `// Generated by parser.js -- DO NOT EDIT
// C ABI reflection descriptors (SCHEMA.md v1 §6)
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum mq_type_kind {
    MQ_TK_BOOL, MQ_TK_I8, MQ_TK_U8, MQ_TK_I16, MQ_TK_U16, MQ_TK_I32, MQ_TK_U32,
    MQ_TK_I64, MQ_TK_U64, MQ_TK_F32, MQ_TK_F64, MQ_TK_ENUM, MQ_TK_STRUCT,
    MQ_TK_ARRAY_FIXED, MQ_TK_ARRAY_DYN, MQ_TK_STRING, MQ_TK_MAP,
    MQ_TK_ENTITY_REF, MQ_TK_ASSET_REF, MQ_TK_OPTIONAL
} mq_type_kind;

/* 动态数组的元素类型哨兵：元素是字符串（无具名类型可引用）。
 * 反射/persist 据此按 std::string 处理（此前 string[] 因 elem_type_id=0 被整体跳过）。 */
#define MQ_ELEM_TYPE_STRING 0xFFFFFFFFu

/* 生成的结构体字段访问器（docs/06 §5 零开销原则）：
 * 热路径/脚本绑定直接调用这些函数读取成员，不再用 offset + 类型 switch。
 * 容器字段（T[] / map / optional）没有标量访问器，仍走容器算子/反射 visitor。 */
typedef struct mq_field_accessor {
    double      (*get_f64)(const void* obj);
    void        (*set_f64)(void* obj, double v);
    const char* (*get_str)(const void* obj);
    void        (*set_str)(void* obj, const char* v);
    const void* (*get_ptr)(const void* obj);     /* struct / ref / fixed array / string */
    void*       (*get_mut_ptr)(void* obj);
} mq_field_accessor;

typedef struct mq_field_desc {
    const char*  name;
    uint32_t     offset;       /* offsetof(Type, field) */
    mq_type_kind kind;
    uint32_t     type_id;      /* named/element type id; 0 if not named */
    uint32_t     count;        /* fixed array length; 0 otherwise */
    uint32_t     attrs_flags;  /* bit0 transient, bit1 readonly, bit2 deprecated */
    /* 动态数组（T[]）的容器算子（其余字段为 0）——使反射可类型化地增删/取元素 */
    uint32_t     elem_type_id;                    /* 具名元素类型 id；0 否则 */
    void       (*container_clear)(void* field);      /* 置空（不释放容量）：构造/析构用 */
    uint32_t   (*container_size)(const void* field);
    void       (*container_resize)(void* field, uint32_t n);
    void*      (*container_elem)(void* field, uint32_t i);
    /* 生成的直读/直写访问器（无 offset、无类型分支）；容器字段为 0。 */
    const mq_field_accessor* accessor;
    /* 定长/动态数组与 optional 的元素种类（供标量/引用数组反射与持久化使用）。 */
    mq_type_kind elem_kind;
} mq_field_desc;

/* 组件语义角色（由 schema 的 roles 声明；引擎据此通用处理，不硬编码类型）。 */
#define MQ_ROLE_TRANSFORM2D (1u << 0)
#define MQ_ROLE_SPRITE      (1u << 1)
#define MQ_ROLE_UI_BUTTON   (1u << 2)
#define MQ_ROLE_UI_LABEL    (1u << 3)
#define MQ_ROLE_CAMERA      (1u << 4)
#define MQ_ROLE_ANIM_PLAYER (1u << 5)
#define MQ_ROLE_PARTICLE    (1u << 6)
#define MQ_ROLE_NAV_AGENT   (1u << 7)
#define MQ_ROLE_UI_CONTROL  (1u << 8)    /* 2D 盒模型/节点属性（visible/opacity/scale/angle/z_index） */
#define MQ_ROLE_UI_LAYOUT   (1u << 9)    /* 自动布局（H/V/GRID，Layout 等价） */
#define MQ_ROLE_UI_PROGRESS (1u << 10)   /* 进度条（填充子节点宽度/缩放） */
#define MQ_ROLE_UI_SLIDER   (1u << 11)   /* 滑块（拖拽改值 + changed 事件） */
#define MQ_ROLE_UI_CHECK    (1u << 12)   /* 复选框（点击切换 + toggled 事件） */
#define MQ_ROLE_UI_OPACITY  (1u << 13)   /* 子树透明度 */
#define MQ_ROLE_UI_SAFEAREA (1u << 14)   /* 安全区（内缩 + 目标尺寸） */
#define MQ_ROLE_UI_SCROLL   (1u << 15)   /* 滚动视图（内容偏移 + 裁剪范围） */
#define MQ_ROLE_PHYSICS_BODY (1u << 16)  /* 2D 刚体：装配期入物理世界，帧内回写变换 */
#define MQ_ROLE_PHYSICS_COLLIDER (1u << 17) /* 2D 碰撞体：形状来自 Collider 组件 */
#define MQ_ROLE_UI_TEXT     (1u << 18)   /* 文本：Label/RichText（排版 + 字形渲染） */
#define MQ_ROLE_UI_CANVAS   (1u << 19)   /* 画布：UI 根 + 分辨率策略（设计分辨率 → 设备像素） */
#define MQ_ROLE_SPINE       (1u << 20)   /* 骨骼动画（Spine）：装配期建实例，帧内步进 + 网格绘制 */
#define MQ_ROLE_AUDIO_SOURCE  (1u << 21)  /* 音频发射源（docs/30）：装配期/帧边界同步 voice */
#define MQ_ROLE_AUDIO_LISTENER (1u << 22) /* 音频听者：每 instance 至多一个（取稳定首个） */
#define MQ_ROLE_UI_MASK     (1u << 23)   /* UI 裁剪（ui.Mask / ClippingNode）：Rect + invert */
#define MQ_ROLE_UI_LIST     (1u << 24)   /* 大文本列表（ui.ListView）：滚动 + 视口裁剪 */
#define MQ_ROLE_DRAGONBONES (1u << 25)   /* 骨骼动画（DragonBones）：装配期建实例，帧内步进 + 网格绘制 */
#define MQ_ROLE_PHYSICS_BODY3D (1u << 26) /* 3D 刚体（maque.physics3d）：装配期入 3D 世界，帧内回写 Transform3D */
#define MQ_ROLE_PHYSICS_COLLIDER3D (1u << 27) /* 3D 碰撞体：形状来自 Collider3D 组件 */
#define MQ_ROLE_PBR_MATERIAL (1u << 28)   /* PBR 材质组件（asset.PbrMaterial） */

/* 类型 id 常量（唯一性由 codegen 的 validateTypeIds 校验）。
 * 注意：MQ_TYPE_* 已被"类型标志"占用（MQ_TYPE_ENUM/POD/DYNAMIC，见 abi/reflect.h），
 * 故类型 id 用 MQ_TID_*；值 = FNV-1a(fqName)，与 mq_type_<mangled>.type_id 逐一相同。 */
${typeIdLines.join('\n')}

/* 枚举字面量（供 JSON 文本按名字读写、AI 自省；docs/06） */
typedef struct mq_enum_value {
    const char* name;    /* 短名（如 "Vertical"；写入也接受 "Type::Vertical"） */
    int64_t     value;
} mq_enum_value;

typedef struct mq_type_desc {
    const char*          name;   /* fully qualified ns.Name */
    uint32_t             type_id;
    uint32_t             size;
    uint32_t             align;
    uint32_t             field_count;
    const mq_field_desc* fields;
    uint32_t             flags;  /* bit0 is_enum, bit1 is_pod, bit2 has_dynamic */
    uint32_t             role;   /* MQ_ROLE_* 位标志 */
    const mq_enum_value* values;      /* 枚举值表（仅 is_enum） */
    uint32_t             value_count; /* 枚举值个数 */
    /* 默认构造：placement-new 生成的 C++ 类型（应用 schema 默认值 + 正确构造 string/vector）。
     * 组件/资源实例必须先调用它，否则字段是零字节而非 schema 默认值（docs/06）。 */
    void               (*init_defaults)(void* obj);
    /* 析构器：显式调用 ~T()，完整释放 string/vector/map/optional 及嵌套结构堆内存。 */
    void               (*destroy)(void* obj);
} mq_type_desc;

/* registry (lookup by type_id / name) */
extern const mq_type_desc* const mq_schema_types[];
extern const uint32_t            mq_schema_type_count;

/* 生成式字段查找：type_id + FNV-1a(字段名) → descriptor（O(1)，无线性 strcmp）。
 * 未命中返回 0（自定义类型/字段可由调用方回退线性扫描）。 */
extern const mq_field_desc* mq_schema_field(const mq_type_desc* type, const char* name);

#ifdef __cplusplus
}
#endif
`
}

const ROLE_BIT = {
  transform2d: 'MQ_ROLE_TRANSFORM2D',
  sprite: 'MQ_ROLE_SPRITE',
  ui_button: 'MQ_ROLE_UI_BUTTON',
  ui_label: 'MQ_ROLE_UI_LABEL',
  camera: 'MQ_ROLE_CAMERA',
  anim_player: 'MQ_ROLE_ANIM_PLAYER',
  particle_emitter: 'MQ_ROLE_PARTICLE',
  nav_agent: 'MQ_ROLE_NAV_AGENT',
  ui_control: 'MQ_ROLE_UI_CONTROL',
  ui_layout: 'MQ_ROLE_UI_LAYOUT',
  ui_progress: 'MQ_ROLE_UI_PROGRESS',
  ui_slider: 'MQ_ROLE_UI_SLIDER',
  ui_check: 'MQ_ROLE_UI_CHECK',
  ui_opacity: 'MQ_ROLE_UI_OPACITY',
  ui_safe_area: 'MQ_ROLE_UI_SAFEAREA',
  ui_scroll: 'MQ_ROLE_UI_SCROLL',
  physics_body: 'MQ_ROLE_PHYSICS_BODY',
  physics_collider: 'MQ_ROLE_PHYSICS_COLLIDER',
  ui_text: 'MQ_ROLE_UI_TEXT',
  ui_canvas: 'MQ_ROLE_UI_CANVAS',
  spine_skeleton: 'MQ_ROLE_SPINE',
  audio_source: 'MQ_ROLE_AUDIO_SOURCE',
  audio_listener: 'MQ_ROLE_AUDIO_LISTENER',
  ui_mask: 'MQ_ROLE_UI_MASK',
  ui_list: 'MQ_ROLE_UI_LIST',
  dragonbones_skeleton: 'MQ_ROLE_DRAGONBONES',
  physics_body3d: 'MQ_ROLE_PHYSICS_BODY3D',
  physics_collider3d: 'MQ_ROLE_PHYSICS_COLLIDER3D',
  pbr_material: 'MQ_ROLE_PBR_MATERIAL',
}
function roleBits(t) {
  const parts = (t.roles || []).map((r) => ROLE_BIT[r]).filter(Boolean)
  return parts.length ? parts.join(' | ') : '0u'
}

function genDescSource(types) {
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// C ABI reflection descriptors + registry (SCHEMA.md v1 §6)')
  lines.push('//')
  lines.push('// Compiled as C++ (it includes maque_types.h for offsetof/sizeof), but every')
  lines.push('// exported symbol keeps C linkage (extern "C") so the descriptor table is a')
  lines.push('// stable C ABI consumable across .so / processes / languages.')
  lines.push('')
  lines.push('#include "maque_desc.h"')
  lines.push('#include "maque_types.h"')
  lines.push('#include <cstddef>')
  lines.push('#include <cstring>')
  lines.push('#include <new>')
  lines.push('')
  // offsetof on non-standard-layout (container-bearing) types is intentional:
  // those fields are flagged has_dynamic and only ever walked by the visitor.
  lines.push('#if defined(__GNUC__) || defined(__clang__)')
  lines.push('#pragma GCC diagnostic ignored "-Winvalid-offsetof"')
  lines.push('#endif')
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('extern "C" {')
  lines.push('#endif')
  lines.push('')

  // 动态数组（T[]）的容器算子元素：字符串 / 具名 struct·enum / 非 bool 标量 / entity_ref·asset_ref
  const dynElem = (node) => {
    if (!node || node.cat !== 'array_dyn' || !node.elem) return null
    if (node.elem.cat === 'string') {
      return { elemCpp: 'std::string', elemId: 'MQ_ELEM_TYPE_STRING' }
    }
    if (node.elem.cat === 'named' && node.elem.resolved) {
      return { elemCpp: cppTypeName(node.elem), elemId: `${node.elem.resolved.typeId}u` }
    }
    if ((node.elem.cat === 'scalar' && node.elem.name !== 'bool') ||
        node.elem.cat === 'entity_ref' || node.elem.cat === 'asset_ref') {
      return { elemCpp: cppTypeName(node.elem), elemId: '0u' }
    }
    return null
  }

  const fieldElemKind = (node) => {
    if (node.cat === 'array_fixed' || node.cat === 'array_dyn') return fieldKind(node.elem)
    if (node.cat === 'optional') return fieldKind(node.inner)
    return 'BOOL'
  }

  for (const t of types) {
    if (t.kind !== 'struct' || t.fields.length === 0) continue
    const sym = `mq_fields_${mangle(t.fqName)}`
    const accSym = `mq_acc_${mangle(t.fqName)}`
    const cpp = t.fqName.replace(/\./g, '::')
    /* 每个字段生成直读/直写访问器：函数体直接访问生成的结构体成员（无 offset/类型 switch）。 */
    for (const f of t.fields) {
      const kind = fieldKind(f.typeNode)
      const base = `mq_acc_${mangle(t.fqName)}_${mangle(f.name)}`
      f._acc = { base, kind, getf: '0', setf: '0', gets: '0', sets: '0', getp: '0', setp: '0' }
      if (kind === 'STRING') {
        lines.push(`static const char* ${base}_gets(const void* p) { const auto& s = *static_cast<const ${cpp}*>(p); return s.${f.name}.c_str(); }`)
        lines.push(`static void ${base}_sets(void* p, const char* v) { auto& s = *static_cast<${cpp}*>(p); s.${f.name} = v ? v : ""; }`)
        lines.push(`static const void* ${base}_getp(const void* p) { const auto& s = *static_cast<const ${cpp}*>(p); return &s.${f.name}; }`)
        lines.push(`static void* ${base}_getmp(void* p) { auto& s = *static_cast<${cpp}*>(p); return &s.${f.name}; }`)
        f._acc.gets = `${base}_gets`; f._acc.sets = `${base}_sets`
        f._acc.getp = `${base}_getp`; f._acc.setp = `${base}_getmp`
      } else if (kind === 'STRUCT' || kind === 'ENTITY_REF' || kind === 'ASSET_REF' ||
                 kind === 'ARRAY_FIXED' || kind === 'OPTIONAL') {
        lines.push(`static const void* ${base}_getp(const void* p) { const auto& s = *static_cast<const ${cpp}*>(p); return &s.${f.name}; }`)
        lines.push(`static void* ${base}_getmp(void* p) { auto& s = *static_cast<${cpp}*>(p); return &s.${f.name}; }`)
        f._acc.getp = `${base}_getp`; f._acc.setp = `${base}_getmp`
      } else if (kind !== 'ARRAY_DYN' && kind !== 'MAP') {
        /* 标量 / 枚举 / bool：数值访问器。 */
        if (kind === 'BOOL') {
          lines.push(`static double ${base}_getf(const void* p) { const auto& s = *static_cast<const ${cpp}*>(p); return s.${f.name} ? 1.0 : 0.0; }`)
          lines.push(`static void ${base}_setf(void* p, double v) { auto& s = *static_cast<${cpp}*>(p); s.${f.name} = v != 0.0; }`)
        } else if (kind === 'ENUM') {
          lines.push(`static double ${base}_getf(const void* p) { const auto& s = *static_cast<const ${cpp}*>(p); return static_cast<double>(static_cast<int64_t>(s.${f.name})); }`)
          lines.push(`static void ${base}_setf(void* p, double v) { auto& s = *static_cast<${cpp}*>(p); s.${f.name} = static_cast<decltype(s.${f.name})>(v); }`)
        } else {
          lines.push(`static double ${base}_getf(const void* p) { const auto& s = *static_cast<const ${cpp}*>(p); return static_cast<double>(s.${f.name}); }`)
          lines.push(`static void ${base}_setf(void* p, double v) { auto& s = *static_cast<${cpp}*>(p); s.${f.name} = static_cast<decltype(s.${f.name})>(v); }`)
        }
        f._acc.getf = `${base}_getf`; f._acc.setf = `${base}_setf`
      }
    }
    lines.push(`static const mq_field_accessor ${accSym}[] = {`)
    for (const f of t.fields) {
      const a = f._acc
      if (a) lines.push(`    { ${a.getf}, ${a.setf}, ${a.gets}, ${a.sets}, ${a.getp}, ${a.setp} },`)
      else lines.push('    { 0, 0, 0, 0, 0, 0 },')
    }
    lines.push('};')
    for (const f of t.fields) {
      const de = dynElem(f.typeNode)
      if (!de) continue
      const base = `mq_dyn_${mangle(t.fqName)}_${mangle(f.name)}`
      const elemCpp = de.elemCpp
      lines.push(`static void ${base}_clear(void* f) { static_cast<std::vector<${elemCpp}>*>(f)->clear(); }`)
      lines.push(`static uint32_t ${base}_size(const void* f) { return (uint32_t)static_cast<const std::vector<${elemCpp}>*>(f)->size(); }`)
      lines.push(`static void ${base}_resize(void* f, uint32_t n) { static_cast<std::vector<${elemCpp}>*>(f)->resize(n); }`)
      lines.push(`static void* ${base}_elem(void* f, uint32_t i) { return &static_cast<std::vector<${elemCpp}>*>(f)->at(i); }`)
    }
    lines.push(`static const mq_field_desc ${sym}[] = {`)
    for (let fi = 0; fi < t.fields.length; ++fi) {
      const f = t.fields[fi]
      const kind = fieldKind(f.typeNode)
      const typeId = fieldTypeId(f.typeNode)
      const count = fieldCount(f.typeNode)
      const attrs = attrsFlags(f.attrs)
      const de = dynElem(f.typeNode)
      const elemKind = fieldElemKind(f.typeNode)
      let extra
      if (de) {
        const base = `mq_dyn_${mangle(t.fqName)}_${mangle(f.name)}`
        extra = `${de.elemId}, ${base}_clear, ${base}_size, ${base}_resize, ${base}_elem`
      } else {
        extra = `0u, 0, 0, 0, 0`
      }
      lines.push(
        `    { "${f.name}", (uint32_t)offsetof(${cpp}, ${f.name}), ` +
        `MQ_TK_${kind}, ${typeId}u, ${count}u, ${attrs}u, ${extra}, &${accSym}[${fi}], MQ_TK_${elemKind} },`
      )
    }
    lines.push('};')
    lines.push('')
  }

  /* 枚举值表：JSON 文本可按名字读写枚举（"Vertical" 或 "ContainerMode::Vertical"） */
  for (const t of types) {
    if (t.kind !== 'enum') continue
    lines.push(`static const mq_enum_value mq_values_${mangle(t.fqName)}[] = {`)
    for (const v of t.values) lines.push(`    { "${v.name}", (int64_t)${v.value} },`)
    lines.push('};')
    lines.push('')
  }

  /* 默认构造器与析构器：直接调用生成类型的 C++ 构造/析构（默认值 + 完整容器释放一次到位） */
  for (const t of types) {
    const cpp = t.fqName.replace(/\./g, '::')
    lines.push(`static void mq_defaults_${mangle(t.fqName)}(void* p) { new (p) ${cpp}{}; }`)
    if (t.kind === 'struct') {
      lines.push(`static void mq_destroy_${mangle(t.fqName)}(void* p) { using T = ${cpp}; static_cast<T*>(p)->~T(); }`)
    } else {
      lines.push(`static void mq_destroy_${mangle(t.fqName)}(void*) {}`)
    }
  }
  lines.push('')

  for (const t of types) {
    const cpp = t.fqName.replace(/\./g, '::')
    const fieldsSym = t.kind === 'struct' && t.fields.length > 0
      ? `mq_fields_${mangle(t.fqName)}`
      : '0'
    const valuesSym = t.kind === 'enum' ? `mq_values_${mangle(t.fqName)}` : '0'
    const valueCount = t.kind === 'enum' ? t.values.length : 0
    lines.push(`extern const mq_type_desc mq_type_${mangle(t.fqName)} = {`)
    lines.push(`    "${t.fqName}",`)
    lines.push(`    ${t.typeId}u,`)
    lines.push(`    (uint32_t)sizeof(${cpp}),`)
    lines.push(`    (uint32_t)alignof(${cpp}),`)
    lines.push(`    ${t.kind === 'struct' ? t.fields.length : 0}u,`)
    lines.push(`    ${fieldsSym},`)
    lines.push(`    ${typeFlags(t)}u,`)
    lines.push(`    ${roleBits(t)},`)
    lines.push(`    ${valuesSym},`)
    lines.push(`    ${valueCount}u,`)
    lines.push(`    mq_defaults_${mangle(t.fqName)},`)
    lines.push(`    mq_destroy_${mangle(t.fqName)},`)
    lines.push('};')
    lines.push('')
  }

  /* 生成式字段查找：按 type_id + 字段名 FNV-1a 直接返回 descriptor。 */
  lines.push('static uint32_t mq_field_hash(const char* s) {')
  lines.push('    uint32_t h = 2166136261u;')
  lines.push('    while (s && *s) { h ^= (uint32_t)(uint8_t)*s++; h *= 16777619u; }')
  lines.push('    return h;')
  lines.push('}')
  lines.push('')
  lines.push('extern const mq_field_desc* mq_schema_field(const mq_type_desc* type, const char* name) {')
  lines.push('    if (!type || !name) return 0;')
  lines.push('    const uint32_t h = mq_field_hash(name);')
  lines.push('    switch (type->type_id) {')
  for (const t of types) {
    if (t.kind !== 'struct' || t.fields.length === 0) continue
    const byHash = new Map()
    t.fields.forEach((f, i) => {
      const h = fnv1a32(f.name)
      if (!byHash.has(h)) byHash.set(h, [])
      byHash.get(h).push({ f, i })
    })
    lines.push(`    case ${t.typeId}u:`)
    lines.push('        switch (h) {')
    for (const [h, items] of byHash) {
      lines.push(`        case ${h}u:`)
      for (const { f, i } of items)
        lines.push(`            if (std::strcmp(name, "${f.name}") == 0) return &type->fields[${i}];`)
      lines.push('            break;')
    }
    lines.push('        }')
    lines.push('        break;')
  }
  lines.push('    }')
  lines.push('    return 0;')
  lines.push('}')
  lines.push('')
  lines.push('const mq_type_desc* const mq_schema_types[] = {')
  for (const t of types) {
    lines.push(`    &mq_type_${mangle(t.fqName)},`)
  }
  lines.push('};')
  lines.push('')
  lines.push(`const uint32_t mq_schema_type_count = ${types.length}u;`)
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('} // extern "C"')
  lines.push('#endif')
  lines.push('')

  return lines.join('\n')
}

// ---------------------------------------------------------------------------
// JSON rendering
// ---------------------------------------------------------------------------

function jsonField(f) {
  const node = f.typeNode
  const attrs = {}
  for (const key of Object.keys(f.attrs).sort()) attrs[key] = f.attrs[key]
  return {
    name: f.name,
    type: f.typeText,
    kind: fieldKind(node).toLowerCase(),
    type_id: fieldTypeId(node),
    count: fieldCount(node),
    offset: f._jsonOffset === undefined ? null : f._jsonOffset,
    attrs,
  }
}

function computeJsonOffsets(t) {
  for (const f of t.fields) f._jsonOffset = null
  if (!typePod(t)) return
  let offset = 0
  for (const f of t.fields) {
    const s = nodeSize(f.typeNode)
    const a = nodeAlign(f.typeNode)
    if (s === null || a === null || a <= 0) return
    offset = alignUp(offset, a)
    f._jsonOffset = offset
    offset += s
  }
}

function genJson(namespaces, tree) {
  const types = sortedTypes(namespaces).map((t) => {
    computeJsonOffsets(t)
    const entry = {
      name: t.fqName,
      namespace: t.ns,
      kind: t.kind,
      type_id: t.typeId,
      size: t.size !== null ? t.size : typeSize(t),
      align: t.align !== null ? t.align : (typePod(t) ? typeAlign(t) : null),
      pod: typePod(t),
      has_dynamic: typeHasDynamic(t),
    }
    if (t.source) entry.source = t.source
    if (t.roles && t.roles.length) entry.roles = t.roles
    if (t.kind === 'enum') {
      entry.underlying = t.underlying
      entry.values = t.values.map((v) => ({ name: v.name, value: v.value }))
      entry.fields = []
    } else if (t.kind === 'alias') {
      entry.alias_of = t.aliasText
      entry.fields = []
    } else {
      entry.fields = t.fields.map(jsonField)
    }
    return entry
  })

  /* 函数/控制面/回调/模块 ABI 也进 JSON：AI 消费同一份声明（docs/11/21 §6.3）。 */
  const apis = []
  const controls = []
  const callbacks = []
  const modules = []
  for (const ns of namespaces) {
    for (const a of ns.apis || []) {
      apis.push({
        name: `${ns.name}.${a.name}`, namespace: ns.name, fn: a.name,
        // global：脚本里的**可调用名**（global 命名空间无前缀，如 host.log → log）
        global: !!ns.global,
        args: a.args, returns: a.returns, ctx: a.ctx, doc: a.doc || null,
        manual: a.manual ? String(a.manual) : null,
      })
    }
    for (const c of ns.controls || []) {
      controls.push({ method: c.method, namespace: ns.name, args: c.args })
    }
    for (const cb of ns.callbacks || []) {
      callbacks.push({ name: cb.name, args: cb.args, on: cb.on })
    }
    const ma = ns.moduleAbi
    if (ma) {
      modules.push({
        module: ma.module, abi_name: ma.abiName, version: ma.version,
        language: ma.language, header: `abi/${ma.module}.h`,
        fns: ma.fns.map((f) => ({ name: f.name, returns: f.returns, args: f.args })),
        structs: ma.structs.map((st) => ({ name: st.name, fields: st.fields })),
        enums: ma.enums.map((e) => ({ name: e.name, values: e.values })),
      })
    }
  }
  const doc = {
    schema_version: 1,
    generated_by: 'parser.js',
    type_count: types.length,
    api_count: apis.length,
    control_count: controls.length,
    callback_count: callbacks.length,
    module_count: modules.length,
    types,
    apis,
    controls,
    callbacks,
    modules,
  }
  /* schema 目录布局：哪个文件声明了哪个 namespace / 依赖谁（AI/工具据此定位「改哪个文件」）。 */
  if (tree) {
    doc.files = tree.files.map((f) => ({
      path: f.rel,
      namespaces: namespaces.filter((ns) => ns.source === f.rel).map((ns) => ns.name),
      imports: f.imports.map((d) => d.rel),
    }))
  }
  return JSON.stringify(doc, null, 2) + '\n'
}

// ---------------------------------------------------------------------------
// .scn JSON Schema (Draft-07) rendering
//
// 与 modules/runtime/src/scene/loader.cpp 及 modules/data/persist/src/persist.cpp
// 的实际反序列化语义保持 100% 一致：
//   · 顶层对象 = scn.Scene 非 transient 字段 + "$schema" + "entities[]"
//   · 实体节点 = name / parent / components[] / children[] / source / name_prefix
//   · 组件对象 = "$type"（优先，RFC 8259 安全）或 "type" 判别 + 对应反射 struct 字段
//   · 枚举接受数值、裸值名、Enum::Value、ns::Enum::Value（persist.cpp apply_field）
// ---------------------------------------------------------------------------

const SCALAR_JSON_BOUNDS = {
  char:     { type: 'integer', minimum: -128, maximum: 127 },
  int8_t:   { type: 'integer', minimum: -128, maximum: 127 },
  uint8_t:  { type: 'integer', minimum: 0, maximum: 255 },
  int16_t:  { type: 'integer', minimum: -32768, maximum: 32767 },
  uint16_t: { type: 'integer', minimum: 0, maximum: 65535 },
  int32_t:  { type: 'integer', minimum: -2147483648, maximum: 2147483647 },
  uint32_t: { type: 'integer', minimum: 0, maximum: 4294967295 },
  int64_t:  { type: 'integer' },
  uint64_t: { type: 'integer', minimum: 0 },
  float:    { type: 'number' },
  double:   { type: 'number' },
  bool:     { type: 'boolean' },
}

function parseJsonNumberLiteral(raw, isInt, bounds) {
  if (typeof raw === 'number') {
    if (!Number.isFinite(raw)) return undefined
    if (isInt && !Number.isSafeInteger(raw)) return undefined
    if (bounds) {
      if (bounds.minimum !== undefined && raw < bounds.minimum) return undefined
      if (bounds.maximum !== undefined && raw > bounds.maximum) return undefined
    }
    return Object.is(raw, -0) ? 0 : raw
  }
  if (typeof raw !== 'string') return undefined
  const s = raw.trim().replace(/[fFlLuU]+$/, '')
  if (!/^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$/.test(s)) return undefined
  const n = Number(s)
  if (!Number.isFinite(n)) return undefined
  if (isInt && !Number.isSafeInteger(n)) return undefined
  if (bounds) {
    if (bounds.minimum !== undefined && n < bounds.minimum) return undefined
    if (bounds.maximum !== undefined && n > bounds.maximum) return undefined
  }
  return Object.is(n, -0) ? 0 : n
}

function parseJsonDefault(raw, typeNode) {
  if (raw === null || raw === undefined) return undefined
  switch (typeNode.cat) {
    case 'scalar': {
      if (typeNode.name === 'bool') {
        if (typeof raw === 'boolean') return raw
        if (raw === 'true') return true
        if (raw === 'false') return false
        return undefined
      }
      const bounds = SCALAR_JSON_BOUNDS[typeNode.name]
      const isInt = bounds && bounds.type === 'integer'
      return parseJsonNumberLiteral(raw, isInt, bounds)
    }
    case 'string':
      return typeof raw === 'string' ? raw : undefined
    case 'array_fixed': {
      if (typeNode.elem.cat === 'scalar' && typeNode.elem.name === 'char' && typeof raw === 'string') {
        const m = /^"(.*)"$/.exec(raw.trim())
        return m ? m[1] : raw
      }
      return undefined
    }
    case 'named': {
      const target = typeNode.resolved
      if (!target) return undefined
      if (target.kind === 'alias') return parseJsonDefault(raw, target.aliasNode)
      if (target.kind === 'enum') {
        if (typeof raw === 'number' && Number.isSafeInteger(raw)) {
          if (target.values.some((v) => v.value === raw)) return raw
          return undefined
        }
        if (typeof raw === 'string') {
          const trimmed = raw.trim()
          const sep = trimmed.lastIndexOf('::')
          const shortName = sep >= 0 ? trimmed.slice(sep + 2) : trimmed
          if (target.values.some((v) => v.name === shortName)) return shortName
        }
        return undefined
      }
      if (target.kind === 'struct' && typeof raw === 'string') {
        const m = /^\{\s*([^{}]+?)\s*\}$/.exec(raw.trim())
        if (!m) return undefined
        const parts = m[1].split(',').map((p) => p.trim())
        const serializable = target.fields.filter((f) => !(f.attrs && f.attrs.transient))
        if (parts.length !== serializable.length) return undefined
        const obj = {}
        for (let i = 0; i < serializable.length; i++) {
          const sf = serializable[i]
          const parsed = parseJsonDefault(parts[i], sf.typeNode)
          if (parsed === undefined) return undefined
          obj[sf.name] = parsed
        }
        return obj
      }
      return undefined
    }
    default:
      return undefined
  }
}

function formatFieldDescription(f) {
  const parts = []
  if (f.doc) parts.push(f.doc)
  else if (f.attrs && f.attrs.tooltip) parts.push(String(f.attrs.tooltip))
  const meta = []
  if (f.attrs) {
    if (f.attrs.unit) meta.push(`unit: ${f.attrs.unit}`)
    if (Array.isArray(f.attrs.range) && f.attrs.range.length === 2) {
      meta.push(`range: [${f.attrs.range[0]}, ${f.attrs.range[1]}]`)
    }
    if (f.attrs.ref) meta.push(`ref: ${f.attrs.ref}`)
    if (f.attrs.readonly) meta.push('readonly')
    if (f.attrs.deprecated) meta.push('deprecated')
  }
  if (f.typeNode.cat === 'array_fixed' && f.typeNode.elem.cat === 'scalar' && f.typeNode.elem.name === 'char') {
    meta.push(`max ${f.typeNode.count} bytes`)
  }
  if (meta.length) parts.push(`(${meta.join(', ')})`)
  return parts.length ? parts.join(' ') : null
}

function typeNodeToJsonSchema(node) {
  switch (node.cat) {
    case 'scalar':
      return { ...(SCALAR_JSON_BOUNDS[node.name] || { type: 'number' }) }
    case 'string':
      return { type: 'string' }
    case 'entity_ref':
    case 'asset_ref':
      return {
        oneOf: [
          { type: 'string', pattern: '^(0[xX])?[0-9a-fA-F]+$' },
          { type: 'integer', minimum: 0 },
        ],
      }
    case 'named': {
      const target = node.resolved
      if (!target) return {}
      return { $ref: `#/definitions/type.${target.fqName}` }
    }
    case 'array_fixed': {
      if (node.elem.cat === 'scalar' && node.elem.name === 'char') {
        return {
          oneOf: [
            { type: 'string' },
            {
              type: 'array',
              items: { type: 'integer', minimum: -128, maximum: 127 },
              maxItems: node.count,
            },
          ],
        }
      }
      return {
        type: 'array',
        items: typeNodeToJsonSchema(node.elem),
        maxItems: node.count,
      }
    }
    case 'array_dyn':
      return {
        type: 'array',
        items: typeNodeToJsonSchema(node.elem),
      }
    case 'map':
      return {
        type: 'object',
        additionalProperties: typeNodeToJsonSchema(node.value),
      }
    case 'optional':
      return {
        oneOf: [
          typeNodeToJsonSchema(node.inner),
          { type: 'null' },
        ],
      }
    default:
      return {}
  }
}

function fieldToJsonSchema(f) {
  const base = typeNodeToJsonSchema(f.typeNode)
  const desc = formatFieldDescription(f)
  const defVal = parseJsonDefault(f.default, f.typeNode)
  const isReadOnly = !!(f.attrs && f.attrs.readonly)
  const isDeprecated = !!(f.attrs && f.attrs.deprecated)
  const hasAnnotations = desc !== null || defVal !== undefined || isReadOnly || isDeprecated

  // Draft-07: $ref 旁的同级关键字会被规范忽略 → 带注解时包一层 allOf
  const out = (base.$ref && hasAnnotations) ? { allOf: [base] } : { ...base }
  if (desc !== null) out.description = desc
  if (defVal !== undefined) out.default = defVal
  if (isReadOnly) out.readOnly = true
  if (isDeprecated) out.deprecated = true
  return out
}

function structFieldsProperties(t, skipNames) {
  const props = {}
  for (const f of t.fields) {
    if (f.attrs && f.attrs.transient) continue
    if (skipNames && skipNames.has(f.name)) continue
    props[f.name] = fieldToJsonSchema(f)
  }
  return props
}

function enumToJsonSchema(t) {
  if (!t.values || t.values.length === 0) {
    return { type: 'integer', description: t.fqName }
  }
  const intVals = []
  const shortNames = []
  const qualifiedNames = []
  const seenInt = new Set()
  const seenShort = new Set()
  const seenQual = new Set()
  const legend = []
  for (const v of t.values) {
    legend.push(`${v.value}=${v.name}`)
    if (!seenInt.has(v.value)) { seenInt.add(v.value); intVals.push(v.value) }
    if (!seenShort.has(v.name)) { seenShort.add(v.name); shortNames.push(v.name) }
    const q1 = `${t.name}::${v.name}`
    const q2 = `${t.ns}::${t.name}::${v.name}`
    if (!seenQual.has(q1)) { seenQual.add(q1); qualifiedNames.push(q1) }
    if (!seenQual.has(q2)) { seenQual.add(q2); qualifiedNames.push(q2) }
  }
  return {
    description: `${t.fqName}: ${legend.join(', ')}`,
    oneOf: [
      { type: 'integer', enum: intVals },
      { type: 'string', enum: shortNames },
      { type: 'string', enum: qualifiedNames },
    ],
  }
}

function genScnJsonSchema(namespaces) {
  const types = sortedTypes(namespaces)
  const sceneType = types.find((t) => t.kind === 'struct' && t.fqName === 'scn.Scene') || null
  const componentTypes = types.filter((t) => t.kind === 'struct' && t.fqName !== 'scn.Scene')
  const componentNames = componentTypes.map((t) => t.fqName)

  const definitions = {}

  definitions.Entity = {
    type: 'object',
    description: 'Scene node (entity) or inline prefab expansion directive',
    additionalProperties: false,
    properties: {
      name: {
        type: 'string',
        description: 'Entity name (used by entity_find and parent lookup)',
      },
      parent: {
        type: 'string',
        description: 'Optional parent entity name for flat entity lists (resolved after load; nested children take precedence)',
      },
      components: {
        type: 'array',
        description: 'Heterogeneous components attached to this entity',
        items: { $ref: '#/definitions/Component' },
      },
      children: {
        type: 'array',
        description: 'Child entities in the node hierarchy',
        items: { $ref: '#/definitions/Entity' },
      },
      source: {
        type: 'string',
        description: 'Inline prefab (.prefab.json) path relative to scene directory (expands flat as siblings when components/children are empty)',
      },
      name_prefix: {
        type: 'string',
        description: 'Prefix prepended to root entity names expanded from inline prefab source',
      },
    },
  }

  definitions.ComponentTypeName = {
    type: 'string',
    description: 'Fully qualified reflected component type name',
    enum: componentNames,
  }

  // 按命名空间分桶派发（~12 桶，每桶 ~10 项），避免校验器/IDE 对每个组件线性扫描全部 145 个分支。
  const componentsByNs = new Map()
  for (const t of componentTypes) {
    if (!componentsByNs.has(t.ns)) componentsByNs.set(t.ns, [])
    componentsByNs.get(t.ns).push(t)
  }
  const sortedNsKeys = [...componentsByNs.keys()].sort()

  function buildDispatch(discKey, useLegacyForOwnType) {
    const nsAllOf = []
    for (const nsName of sortedNsKeys) {
      const list = componentsByNs.get(nsName)
      const makeLeaf = (t) => {
        const hasOwnType = t.fields.some((f) => !(f.attrs && f.attrs.transient) && f.name === 'type')
        const suffix = (useLegacyForOwnType && hasOwnType) ? '.legacy' : ''
        return {
          if: { properties: { [discKey]: { const: t.fqName } } },
          then: { $ref: `#/definitions/component.${t.fqName}${suffix}` },
        }
      }
      if (list.length === 1) {
        nsAllOf.push(makeLeaf(list[0]))
      } else {
        const bucketDef = `dispatch.${useLegacyForOwnType ? 'type' : 'dollar'}.${nsName}`
        definitions[bucketDef] = { allOf: list.map(makeLeaf) }
        nsAllOf.push({
          if: { properties: { [discKey]: { enum: list.map((t) => t.fqName) } } },
          then: { $ref: `#/definitions/${bucketDef}` },
        })
      }
    }
    return nsAllOf
  }

  definitions.ComponentByDollarType = {
    type: 'object',
    required: ['$type'],
    properties: {
      $type: {
        allOf: [{ $ref: '#/definitions/ComponentTypeName' }],
        description: 'Fully qualified component type name (preferred when the component itself has a "type" field, e.g. render.Light)',
      },
    },
    if: { required: ['$type'] },
    then: { allOf: buildDispatch('$type', false) },
  }

  definitions.ComponentByType = {
    type: 'object',
    required: ['type'],
    properties: {
      type: {
        allOf: [{ $ref: '#/definitions/ComponentTypeName' }],
        description: 'Fully qualified component type name',
      },
    },
    if: { required: ['type'] },
    then: { allOf: buildDispatch('type', true) },
  }

  definitions.Component = {
    type: 'object',
    description: 'Component record attached to an entity. Discriminated by "$type" (preferred, RFC 8259 safe) or "type".',
    properties: {
      $type: {
        allOf: [{ $ref: '#/definitions/ComponentTypeName' }],
        description: 'Fully qualified component type name (preferred when the component itself has a "type" field, e.g. render.Light)',
      },
    },
    if: { required: ['$type'] },
    then: { $ref: '#/definitions/ComponentByDollarType' },
    else: { $ref: '#/definitions/ComponentByType' },
  }

  // 全部反射类型的值定义（enum / struct / alias）
  for (const t of types) {
    if (t.kind === 'enum') {
      definitions[`type.${t.fqName}`] = enumToJsonSchema(t)
    } else if (t.kind === 'alias') {
      definitions[`type.${t.fqName}`] = typeNodeToJsonSchema(t.aliasNode)
    } else if (t.kind === 'struct') {
      const descParts = [t.fqName]
      if (t.roles && t.roles.length) descParts.push(`roles: ${t.roles.join(', ')}`)
      if (t.source) descParts.push(`source: ${t.source}`)
      definitions[`type.${t.fqName}`] = {
        type: 'object',
        description: descParts.join(' | '),
        additionalProperties: false,
        properties: structFieldsProperties(t),
      }
    }
  }

  // 可挂载组件定义（带判别符 + 自身非 transient 字段）
  for (const t of componentTypes) {
    const hasOwnTypeField = t.fields.some((f) => !(f.attrs && f.attrs.transient) && f.name === 'type')
    const descParts = [t.fqName]
    if (t.roles && t.roles.length) descParts.push(`roles: ${t.roles.join(', ')}`)
    if (t.source) descParts.push(`source: ${t.source}`)
    const desc = descParts.join(' | ')

    if (hasOwnTypeField) {
      definitions[`component.${t.fqName}`] = {
        type: 'object',
        description: desc,
        additionalProperties: false,
        properties: {
          $type: { const: t.fqName, description: 'Component type discriminator' },
          ...structFieldsProperties(t),
        },
      }
      definitions[`component.${t.fqName}.legacy`] = {
        type: 'object',
        description: `${desc} (legacy "type" discriminator; use "$type": "${t.fqName}" to also set the "type" field)`,
        additionalProperties: false,
        properties: {
          type: {
            const: t.fqName,
            description: `Component type discriminator (use "$type": "${t.fqName}" to also set the "type" field)`,
          },
          ...structFieldsProperties(t, new Set(['type'])),
        },
      }
    } else {
      definitions[`component.${t.fqName}`] = {
        type: 'object',
        description: desc,
        additionalProperties: false,
        not: { required: ['$type', 'type'] },
        properties: {
          $type: { const: t.fqName, description: 'Component type discriminator' },
          type: { const: t.fqName, description: 'Component type discriminator' },
          ...structFieldsProperties(t),
        },
      }
    }
  }

  const rootProps = {
    $schema: {
      type: 'string',
      description: 'Optional JSON Schema URI for editor validation and completion',
    },
    ...(sceneType ? structFieldsProperties(sceneType) : {}),
    entities: {
      type: 'array',
      description: 'Root entities of the scene node tree',
      items: { $ref: '#/definitions/Entity' },
    },
  }

  const schema = {
    $schema: 'http://json-schema.org/draft-07/schema#',
    $id: 'https://maque.dev/schemas/scn.schema.json',
    title: 'Maque Scene (.scn)',
    description: 'Maque engine scene document format (auto-generated by modules/core/data/parser.js from schema/)',
    type: 'object',
    additionalProperties: false,
    properties: rootProps,
    definitions,
  }
  return JSON.stringify(schema, null, 2) + '\n'
}

// ---------------------------------------------------------------------------
// schema 目录与 import（SCHEMA.md §1）
//
// 入口 = 一个 YAML 文件（`--schema <目录>` → 目录内 schema.yaml；也接受单个文件）。
// 文件的顶层条目是 namespace / interface 声明，或 import 指令：
//     - import: <路径>            # 单个
//     - imports: [<路径>, …]      # 多个
//
// 语义：
//   · import 路径相对**当前文件**，必须落在 schema 根目录内且存在；
//   · 合并顺序 = 从入口出发的**后序遍历**（被 import 的文件先于本文件、按声明顺序、去重）
//     → 全局顺序完全由 import 图决定，确定且可复现（docs/06 §4）；
//   · import 图必须**无环**；目录内未被入口（间接）import 的文件 = 错误（防死文件）；
//   · 同一 namespace 可由多个文件共同声明（版本必须一致；module_abi / global 只能声明一次）；
//   · 结构依赖强校验：字段类型引用的类型，其声明文件必须在引用文件的 import 闭包内。
// ---------------------------------------------------------------------------

const SCHEMA_ENTRY_NAME = 'schema.yaml'
const SCHEMA_FILE_RE = /\.ya?ml$/i

function isEntryObject(v) {
  return v !== null && typeof v === 'object' && !Array.isArray(v)
}

function isImportEntry(e) {
  return isEntryObject(e) && (e.import !== undefined || e.imports !== undefined)
}

function importPathsOf(entry, rel) {
  const out = []
  const push = (v) => {
    if (typeof v !== 'string' || !v.trim()) {
      throw new SchemaError(`${rel}: import 路径必须是非空字符串`)
    }
    out.push(v.trim())
  }
  if (entry.import !== undefined) push(entry.import)
  if (entry.imports !== undefined) {
    if (!Array.isArray(entry.imports)) throw new SchemaError(`${rel}: imports 必须是路径数组`)
    for (const p of entry.imports) push(p)
  }
  return out
}

/* 读取 schema 树：入口 + import 闭包。files 按合并顺序（依赖在前）排列。 */
function loadSchema(schemaArg) {
  const abs = path.resolve(schemaArg)
  let stat = null
  try { stat = fs.statSync(abs) } catch (_) { stat = null }
  if (!stat) throw new SchemaError(`schema 不存在: ${abs}`)
  const dirMode = stat.isDirectory()
  const entryPath = dirMode ? path.join(abs, SCHEMA_ENTRY_NAME) : abs
  if (dirMode && !fs.existsSync(entryPath)) {
    throw new SchemaError(`schema 目录缺少入口文件 ${SCHEMA_ENTRY_NAME}: ${abs}`)
  }
  const rootDir = path.dirname(entryPath)
  const relOf = (p) => path.relative(rootDir, p).split(path.sep).join('/')

  const files = []
  const byPath = new Map()
  const stack = []

  const visit = (file) => {
    const canonical = path.resolve(file)
    const cycleAt = stack.indexOf(canonical)
    if (cycleAt >= 0) {
      throw new SchemaError(`import 成环: ${stack.slice(cycleAt).concat(canonical).map(relOf).join(' → ')}`)
    }
    if (byPath.has(canonical)) return byPath.get(canonical)
    if (!fs.existsSync(canonical)) {
      throw new SchemaError(`import 的文件不存在: ${relOf(canonical)}`)
    }
    if (fs.statSync(canonical).isDirectory()) {
      throw new SchemaError(`import 目标是目录（应为文件）: ${relOf(canonical)}`)
    }

    const raw = fs.readFileSync(canonical, 'utf8')
    let doc
    try {
      doc = parseYamlDocument(raw)
    } catch (err) {
      throw new SchemaError(`${relOf(canonical)}: YAML 解析失败: ${err.message}`)
    }
    if (doc === null || doc === undefined) doc = []
    if (!Array.isArray(doc)) {
      throw new SchemaError(`${relOf(canonical)}: 顶层必须是条目数组（namespace / interface / import）`)
    }

    const rec = { path: canonical, rel: relOf(canonical), raw, imports: [], entries: [] }
    byPath.set(canonical, rec)
    stack.push(canonical)
    // import 一律先于本文件条目合并（与它在文件中的书写位置无关）
    for (const e of doc) {
      if (!isImportEntry(e)) continue
      for (const p of importPathsOf(e, rec.rel)) {
        const target = path.resolve(path.dirname(canonical), p)
        const outside = path.relative(rootDir, target)
        if (outside.startsWith('..') || path.isAbsolute(outside)) {
          throw new SchemaError(`${rec.rel}: import "${p}" 越出 schema 根目录`)
        }
        rec.imports.push(visit(target))
      }
    }
    for (const e of doc) {
      if (isImportEntry(e)) continue
      if (!isEntryObject(e)) {
        throw new SchemaError(`${rec.rel}: 顶层条目必须是 namespace / interface / import 映射`)
      }
      rec.entries.push(e)
    }
    stack.pop()
    files.push(rec)   // 后序：依赖在前
    return rec
  }

  visit(entryPath)
  return { entryPath, rootDir, dirMode, files, entries: files.flatMap((f) => f.entries) }
}

/* 目录内全部 schema 文件（供「未被入口覆盖」检查；排序保证报错顺序确定）。 */
function scanSchemaFiles(rootDir) {
  const skipDirs = new Set(['generated', 'node_modules'])
  const out = []
  const walk = (dir) => {
    let entries = []
    try { entries = fs.readdirSync(dir, { withFileTypes: true }) } catch (_) { return }
    for (const e of entries) {
      if (e.name.startsWith('.')) continue
      const p = path.join(dir, e.name)
      if (e.isDirectory()) {
        if (!skipDirs.has(e.name)) walk(p)
      } else if (SCHEMA_FILE_RE.test(e.name)) {
        out.push(path.resolve(p))
      }
    }
  }
  walk(rootDir)
  return out.sort()
}

/* 解析合并条目 → namespace 列表（按首次出现定序），并标注每个类型/命名空间的来源文件。 */
function parseSchemaTree(tree) {
  const namespaces = []
  const byName = new Map()
  for (const file of tree.files) {
    const seen = new Set()
    for (const entry of file.entries) {
      if (entry.namespace !== undefined) {
        const name = String(entry.namespace)
        if (seen.has(name)) {
          throw new SchemaError(`${file.rel}: namespace "${name}" 在同一文件内重复声明`)
        }
        seen.add(name)
      }
      for (const ns of parseSchemaDocument([entry])) {
        if (ns.source === undefined) ns.source = file.rel
        for (const t of ns.types) if (t.source === undefined) t.source = file.rel
        const prev = byName.get(ns.name)
        if (!prev) {
          byName.set(ns.name, ns)
          namespaces.push(ns)
          continue
        }
        // 跨文件扩展同一 namespace
        if (prev.version !== ns.version) {
          throw new SchemaError(
            `namespace "${ns.name}" 版本不一致: ${prev.source} v${prev.version} vs ${file.rel} v${ns.version}`)
        }
        if (prev.global !== ns.global) {
          throw new SchemaError(`namespace "${ns.name}": global 只能声明一次 (${prev.source} / ${file.rel})`)
        }
        if (prev.moduleAbi && ns.moduleAbi) {
          throw new SchemaError(`namespace "${ns.name}": module_abi 只能声明一次 (${prev.source} / ${file.rel})`)
        }
        if (ns.moduleAbi !== null) prev.moduleAbi = ns.moduleAbi
        prev.types.push(...ns.types)
        prev.apis.push(...ns.apis)
        prev.controls.push(...ns.controls)
        prev.callbacks.push(...ns.callbacks)
      }
    }
  }
  return namespaces
}

/* import 校验：孤儿文件 / 结构依赖覆盖 / 未使用 import。须在 resolveTypes 之后调用。 */
function checkSchemaImports(tree, namespaces) {
  const errors = []
  const warnings = []
  const byRel = new Map(tree.files.map((f) => [f.rel, f]))

  const reachable = new Map()
  const closureOf = (file) => {
    let set = reachable.get(file.rel)
    if (set) return set
    set = new Set([file.rel])
    reachable.set(file.rel, set)   // 先登记：import 图已保证无环
    for (const dep of file.imports) for (const r of closureOf(dep)) set.add(r)
    return set
  }
  for (const f of tree.files) closureOf(f)

  // 1. 目录内未被入口（经 import）覆盖的文件 = 死文件
  if (tree.dirMode) {
    const seen = new Set(tree.files.map((f) => f.rel))
    for (const p of scanSchemaFiles(tree.rootDir)) {
      const rel = path.relative(tree.rootDir, p).split(path.sep).join('/')
      if (!seen.has(rel)) {
        errors.push(`schema 文件未被 import 覆盖: ${rel}（在 ${SCHEMA_ENTRY_NAME} 中登记，或由某个文件 import）`)
      }
    }
  }

  // 2. 结构依赖：字段类型引用的类型必须来自本文件或 import 闭包
  for (const ns of namespaces) {
    for (const t of ns.types) {
      const closure = t.source ? closureOf(byRel.get(t.source)) : null
      for (const dep of typeDeps(t)) {
        if (!dep || dep.ns === ns.name || !dep.source) continue
        if (dep.source === t.source || !closure) continue
        if (closure.has(dep.source)) continue
        const hint = path.relative(path.dirname(t.source), dep.source).split(path.sep).join('/')
        const importPath = hint.startsWith('.') ? hint : `./${hint}`
        errors.push(
          `${t.source}: ${t.fqName} 引用 ${dep.fqName}（${dep.source}），但该文件不在 import 闭包内` +
          ` —— 在 ${t.source} 的 imports 中加入 "${importPath}"`)
      }
    }
  }

  // 3. 未使用的 import（保守启发：闭包内的类型名一个都没在本文件出现）
  const namesByFile = new Map()
  for (const ns of namespaces) {
    for (const t of ns.types) {
      if (!namesByFile.has(t.source)) namesByFile.set(t.source, new Set())
      namesByFile.get(t.source).add(t.name)
    }
  }
  for (const file of tree.files) {
    if (path.resolve(file.path) === path.resolve(tree.entryPath)) continue   // 入口 = 清单，import 即其内容
    for (const dep of file.imports) {
      const names = new Set()
      for (const rel of closureOf(dep)) for (const n of (namesByFile.get(rel) || [])) names.add(n)
      const used = [...names].some((n) => new RegExp(`\\b${n}\\b`).test(file.raw))
      if (!used) {
        warnings.push(`${file.rel}: import "${dep.rel}" 未被使用（其闭包内没有任何类型名出现在本文件）`)
      }
    }
  }
  return { errors, warnings }
}

/* schema 文件表（--check 输出：文件 → namespace + 依赖）。 */
function schemaFileSummary(tree, namespaces) {
  const nsOfFile = new Map()
  for (const ns of namespaces) {
    if (!nsOfFile.has(ns.source)) nsOfFile.set(ns.source, [])
    nsOfFile.get(ns.source).push(ns.name)
  }
  const width = Math.max(0, ...tree.files.map((f) => f.rel.length))
  return tree.files.map((f) => {
    const nss = (nsOfFile.get(f.rel) || []).join(', ') || '—'
    const deps = f.imports.length ? `  ← ${f.imports.map((d) => d.rel).join(', ')}` : ''
    return `  ${f.rel.padEnd(width)}  ${nss}${deps}`
  })
}

// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------

function parseArgs(argv) {
  const args = { schema: null, out: null, check: false }
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i]
    if (a === '--check') {
      args.check = true
    } else if (a === '--schema') {
      args.schema = argv[++i]
    } else if (a.startsWith('--schema=')) {
      args.schema = a.slice('--schema='.length)
    } else if (a === '--out') {
      args.out = argv[++i]
    } else if (a.startsWith('--out=')) {
      args.out = a.slice('--out='.length)
    } else if (a === '-h' || a === '--help') {
      args.help = true
    } else {
      throw new SchemaError(`unknown argument "${a}"`)
    }
  }
  return args
}

function printHelp() {
  console.log('usage: node parser.js [--schema schema/ | <file>.yaml] [--out generated] [--check]')
  console.log('  --schema <dir|file>  schema 目录（内含 schema.yaml 入口，默认 schema/）或单文件')
  console.log('  --out <dir>          输出目录（默认 schema 同级的 generated/）')
  console.log('  --check              只校验（import / 引用 / 布局 / 尺寸），不写文件')
}

// ---- 接口 DSL（插件 ABI）：从声明生成 C vtable（docs/02, docs/21）----
function parseInterfaces(root) {
  const out = []
  const C_SCALARS = new Set(['float', 'double', 'bool', 'int8_t', 'uint8_t',
    'int16_t', 'uint16_t', 'int32_t', 'uint32_t', 'int64_t', 'uint64_t'])
  for (const e of root) {
    if (!e || e.interface === undefined) continue
    const records = (e.records || []).map((r) => ({
      name: String(r.record),
      fields: (r.fields || []).map((f) => ({ name: String(f.name), type: String(f.type) })),
    }))
    const methods = (e.methods || []).map((m) => ({
      fn: String(m.fn),
      args: (m.args || []).map((a) => ({ name: String(a.name), type: String(a.type) })),
      returns: m.returns === undefined ? 'void' : String(m.returns),
    }))
    out.push({ name: String(e.interface), apiName: String(e.abi_name || `maque.${e.interface}`),
      version: Number(e.version || 1), records, methods, scalars: C_SCALARS })
  }
  return out
}
function ifaceCType(t, iface, isSelf) {
  if (t === 'self') return 'void*'
  if (iface.scalars.has(t)) return t
  return t   // 透传 C 类型（如 const uint8_t*）
}
/* 记录字段声明：支持**定长数组**类型（如 float[16] → `float m[16];`），
 * 供 3D/PBR 记录表达矩阵/向量/纹理槽（plans/18-pbr-3d.md）。 */
function ifaceMemberDecl(t, name, iface) {
  const m = /^(.+)\[(\d+)\]$/.exec(String(t))
  if (m) return `${ifaceCType(m[1], iface)} ${name}[${m[2]}]`
  return `${ifaceCType(t, iface)} ${name}`
}
function genInterfacesHeader(interfaces) {
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Plugin interface ABI (C vtables) from schema interfaces.')
  lines.push('#pragma once')
  lines.push('#include <stdint.h>')
  lines.push('#include <stddef.h>')
  lines.push('#include "core/module/mq_module.h"   // mq_api_header')
  lines.push('')
  for (const it of interfaces) {
    const V = it.version
    for (const r of it.records) {
      lines.push(`typedef struct mq_${it.name}_${r.name} {`)
      for (const f of r.fields) lines.push(`    ${ifaceMemberDecl(f.type, f.name, it)};`)
      lines.push(`} mq_${it.name}_${r.name};`)
      lines.push('')
    }
    lines.push(`#define MQ_${it.name.toUpperCase()}_API_NAME "${it.apiName}"`)
    lines.push(`#define MQ_${it.name.toUpperCase()}_API_VERSION ${V}u`)
    lines.push(`typedef struct mq_${it.name}_v${V} {`)
    lines.push('    mq_api_header header;')
    for (const m of it.methods) {
      const ret = m.returns === 'void' ? 'void' : ifaceCType(m.returns, it)
      const ps = m.args.map((a) => `${ifaceCType(a.type, it)} ${a.name}`).join(', ')
      lines.push(`    ${ret} (*${m.fn})(${ps});`)
    }
    lines.push(`} mq_${it.name}_v${V};`)
    lines.push('')
  }
  return lines.join('\n')
}

// 函数接口：标量类型映射到 C++ / 数值编组。
const API_SCALARS = new Set(['float', 'double', 'bool', 'int8_t', 'uint8_t',
  'int16_t', 'uint16_t', 'int32_t', 'uint32_t', 'int64_t', 'uint64_t'])
function apiCppType(t, isReturn = false) {
  if (API_SCALARS.has(t)) return t
  if (t === 'string') return 'const char*'
  if (t === 'bytes') return isReturn ? 'mq_script_bytes_result' : 'mq_script_bytes_view'
  if (t === 'component' && isReturn) return 'mq_script_comp_ref'
  return null
}
/* 值类型（具名扁平 float POD）走原生 struct 值；其余仍按标量映射。 */
function apiArgType(a) { return a.value ? a.value.cpp : apiCppType(a.type, false) }
function apiRetType(fn) {
  if (fn.retValue) return fn.retValue.cpp
  return fn.returns === 'void' ? 'void' : apiCppType(fn.returns, true)
}
function apiUsesValueTypes(namespaces) {
  return namespaces.some((ns) => (ns.apis || []).some((fn) =>
    fn.retValue || (fn.args || []).some((a) => a.value)))
}
function apiKinds(fn) {
  return fn.args.map((a) => (a.value ? String(a.value.count) : (a.type === 'string' ? 's' : 'n'))).join('')
}
function apiNumeric(t) { return t === 'void' || API_SCALARS.has(t) }
function apiCast(t, expr) {
  if (t === 'bool') return `(${expr} != 0.0)`
  if (t === 'float') return `(float)${expr}`
  if (t === 'double') return expr
  return `(${t})${expr}`
}

function genApiHeader(namespaces) {
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Engine API declarations (from schema/ api_list)')
  lines.push('')
  lines.push('#pragma once')
  lines.push('')
  const hasBytes = namespaces.some((ns) => (ns.apis || []).some((fn) =>
    fn.returns === 'bytes' || fn.returns === 'component' || (fn.args || []).some((a) => a.type === 'bytes')))
  if (hasBytes) {
    lines.push('#include "core/script/mq_script.h"')
    lines.push('')
  }
  /* 值类型（math.Vec3 等）的 C++ 定义来自生成类型头。 */
  if (apiUsesValueTypes(namespaces)) {
    lines.push('#include "maque_types.h"')
    lines.push('')
  }
  // MANUAL：收集需要在头文件中内联实现的外部头
  const manualIncludes = new Set()
  for (const ns of namespaces)
    for (const fn of ns.apis || []) if (fn.manual) manualIncludes.add(fn.manual)
  for (const inc of manualIncludes) lines.push(`#include "${inc}"`)
  if (manualIncludes.size) lines.push('')
  for (const ns of namespaces) {
    if (!ns.apis || ns.apis.length === 0) continue
    const declared = ns.apis.filter((fn) => {
      if (fn.manual) return false                     // 由 manual 头提供声明+实现
      const rt = apiRetType(fn)
      return rt !== null && fn.args.every((a) => apiArgType(a) !== null)
    })
    if (declared.length === 0) continue
    lines.push(`namespace ${ns.name} {`)
    for (const fn of declared) {
      const ps = []
      if (fn.ctx) ps.push('void* ctx')
      for (const a of fn.args) ps.push(`${apiArgType(a)} ${a.name}`)
      lines.push(`  ${apiRetType(fn)} ${fn.name}(${ps.join(', ')});`)
    }
    lines.push('}')
    lines.push('')
  }
  return lines.join('\n')
}

function genBindingsSource(namespaces) {
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Script bindings for engine APIs declared in schema/ api_list.')
  lines.push('#include "maque_api.h"')
  lines.push('#include "core/script/mq_script.h"')
  lines.push('#include <cstdint>')
  lines.push('#include <cstdio>')
  lines.push('')
  lines.push('namespace {')
  lines.push('')

  // 分类：str 绑定（单个 string 参数）；num 绑定（全标量）
  const fns = []
  for (const ns of namespaces) {
    for (const fn of ns.apis || []) {
      const args = fn.args || []
      const bytesBinding = fn.returns === 'bytes' &&
                           args.every((a) => a.type === 'bytes' || API_SCALARS.has(a.type))
      if (fn.returns === 'bytes' || args.some((a) => a.type === 'bytes')) {
        if (!bytesBinding) throw new SchemaError(`unsupported bytes binding shape: ${ns.name}.${fn.name}`)
        fns.push({ ns: ns.name, global: !!ns.global, fn, bytesBinding: true,
                   compBinding: false, strBinding: false, mixedBinding: false, multiBinding: false, retStr: false })
        continue
      }
      /* 组件句柄返回（node_add_component / node_get_component）：返回带 schema 生成 getter/setter 的原生对象。 */
      if (fn.returns === 'component') {
        const validCompArgs = args.every((a) => a.type === 'string' || API_SCALARS.has(a.type) || a.value)
        if (!validCompArgs) throw new SchemaError(`unsupported component binding shape: ${ns.name}.${fn.name}`)
        fns.push({ ns: ns.name, global: !!ns.global, fn, bytesBinding: false,
                   compBinding: true, strBinding: false, mixedBinding: false, multiBinding: false, retStr: false })
        continue
      }
      /* 值类型（math.Vec3 等）：参数按 kinds 里的数字（2/3/4 = 分量数）从
       * JS 对象/Lua table 或连续的 N 个数字展开；返回值写回 ret[] → 调用方
       * 组装 {x,y,z} 对象（mq_script_register_value）。 */
      const valueBinding = !!fn.retValue || args.some((a) => a.value)
      if (valueBinding) {
        fns.push({ ns: ns.name, global: !!ns.global, fn, valueBinding: true,
                   compBinding: false, strBinding: false, mixedBinding: false, multiBinding: false, retStr: false })
        continue
      }
      const retStr = fn.returns === 'string'
      /* 返回字符串的 api 只能走 ret_str / multi_ret_str（str/mixed 的返回是 double）——
       * 含字符串参数的（如 storage.get(key) → string）必须落到 multi_ret_str，否则会被静默丢弃。 */
      const strBinding = !retStr && args.length === 1 && args[0].type === 'string'
      // 数值 + 单个尾部字符串（如 set_label(id, text)）也支持：字符串作为 s 参数传入
      const strArg = args.filter((a) => a.type === 'string')
      const mixedBinding = !strBinding && !retStr && strArg.length === 1 &&
                           args[args.length - 1].type === 'string' &&
                           args.every((a) => a.type === 'string' || API_SCALARS.has(a.type))
      const numBinding = args.every((a) => API_SCALARS.has(a.type))
      /* multi：任意数量/位置的 string（如 node_set_number(id, comp, field, value)）。
       * 生成 'n'/'s' 类型串 → mq_script_register_multi 通用编组（docs/21 §6.1）。 */
      const general = args.every((a) => a.type === 'string' || API_SCALARS.has(a.type))
      /* 其余任意组合（含"单个 string 但不在末尾"，如 tween_start(id, field, to, dur)）
       * 一律走通用编组：不再静默跳过（docs/21 §6.1）。 */
      const multiBinding = general && !numBinding && !strBinding && !mixedBinding
      /* 字符串返回：数值参数走 num/ret_str；含字符串参数时走 multi_ret_str（此前被静默丢弃） */
      if (retStr && !numBinding && !multiBinding) continue
      if (!strBinding && !numBinding && !mixedBinding && !multiBinding) continue
      fns.push({ ns: ns.name, global: !!ns.global, fn, strBinding, mixedBinding, multiBinding, retStr })
    }
  }
  for (const { ns, fn, bytesBinding, compBinding, strBinding, mixedBinding, multiBinding, valueBinding } of fns) {
    const sym = `b_${ns}_${fn.name}`
    if (bytesBinding) {
      const parts = []
      if (fn.ctx) parts.push('user')
      let ni = 0, bi = 0
      for (const a of fn.args) {
        parts.push(a.type === 'bytes'
          ? `mq_script_bytes_view{(${bi} < nb && b) ? b[${bi}] : nullptr, (${bi} < nb && z) ? z[${bi++}] : 0}`
          : apiCast(a.type, `(${ni} < na && a ? a[${ni++}] : 0.0)`))
      }
      lines.push(`int ${sym}(void* user, int na, const double* a, int nb, const void** b, const size_t* z, mq_script_bytes_result* ret) {`)
      lines.push('  if (!ret) return 1;')
      lines.push(`  *ret = ${ns}::${fn.name}(${parts.join(', ')});`)
      lines.push('  return ret->size != 0 && !ret->data ? 1 : 0;')
      lines.push(`}  /* kinds=${fn.args.map((a) => (a.type === 'bytes' ? 'b' : 'n')).join('')} */`)
    } else if (compBinding) {
      const kinds = apiKinds(fn)
      const parts = []
      if (fn.ctx) parts.push('user')
      let ni = 0, si = 0
      for (const a of fn.args) {
        if (a.value) {
          const comps = []
          for (let k = 0; k < a.value.count; ++k) comps.push(`(float)(${ni} < na && a ? a[${ni++}] : 0.0)`)
          parts.push(`${a.value.cpp}{${comps.join(', ')}}`)
        } else if (a.type === 'string') {
          parts.push(`(${si} < ns && s && s[${si}] ? s[${si++}] : "")`)
        } else {
          parts.push(apiCast(a.type, `(${ni} < na && a ? a[${ni++}] : 0.0)`))
        }
      }
      lines.push(`int ${sym}(void* user, int na, const double* a, int ns, const char** s, mq_script_comp_ref* ret) {`)
      lines.push('  if (!ret) return 1;')
      lines.push(`  *ret = ${ns}::${fn.name}(${parts.join(', ')});`)
      lines.push('  return 0;')
      lines.push(`}  /* kinds=${kinds} */`)
    } else if (strBinding) {
      lines.push(`int ${sym}(void* user, const char* s, double* ret) {`)
      const args = fn.ctx ? 'user, (s ? s : "")' : '(s ? s : "")'
      const call = `${ns}::${fn.name}(${args})`
      if (fn.returns === 'void') lines.push(`  ${call}; return 0;`)
      else lines.push(`  *ret = (double)${call}; return 0;`)
      lines.push('}')
    } else if (mixedBinding) {
      const parts = []
      if (fn.ctx) parts.push('user')
      let ai = 0
      for (const a of fn.args) {
        parts.push(a.type === 'string' ? '(s ? s : "")' : apiCast(a.type, `(${ai} < argc && a ? a[${ai++}] : 0.0)`))
      }
      lines.push(`int ${sym}(void* user, int argc, const double* a, const char* s, double* ret) {`)
      const call = `${ns}::${fn.name}(${parts.join(', ')})`
      if (fn.returns === 'void') lines.push(`  ${call}; return 0;`)
      else lines.push(`  *ret = (double)${call}; return 0;`)
      lines.push('}')
    } else if (valueBinding) {
      const kinds = apiKinds(fn)
      const parts = []
      if (fn.ctx) parts.push('user')
      let ni = 0, si = 0
      for (const a of fn.args) {
        if (a.value) {
          const comps = []
          // JS/Lua 侧数值是 double；值类型构造（math::Vec3 等）的成员是 float →
          // 显式转换，否则 clang-cl 报 -Wc++11-narrowing（init-list 不允许窄化）。
          for (let k = 0; k < a.value.count; ++k) comps.push(`(float)(${ni} < na && a ? a[${ni++}] : 0.0)`)
          parts.push(`${a.value.cpp}{${comps.join(', ')}}`)
        } else if (a.type === 'string') {
          parts.push(`(${si} < ns && s && s[${si}] ? s[${si++}] : "")`)
        } else {
          parts.push(apiCast(a.type, `(${ni} < na && a ? a[${ni++}] : 0.0)`))
        }
      }
      const call = `${ns}::${fn.name}(${parts.join(', ')})`
      lines.push(`int ${sym}(void* user, int na, const double* a, int ns, const char** s, double* ret) {`)
      if (fn.retValue) {
        lines.push(`  const ${fn.retValue.cpp} r = ${call};`)
        fn.retValue.flat.forEach((f, i) => lines.push(`  ret[${i}] = (double)r.${f};`))
        lines.push('  return 0;')
      } else if (fn.returns === 'void') {
        lines.push(`  ${call}; return 0;`)
      } else {
        lines.push(`  *ret = (double)${call}; return 0;`)
      }
      lines.push(`}  /* kinds=${kinds} */`)
    } else if (multiBinding) {
      const kinds = fn.args.map((a) => (a.type === 'string' ? 's' : 'n')).join('')
      const parts = []
      if (fn.ctx) parts.push('user')
      let ni = 0, si = 0
      for (const a of fn.args) {
        parts.push(a.type === 'string'
          ? `(${si} < ns && s && s[${si}] ? s[${si++}] : "")`
          : apiCast(a.type, `(${ni} < na && a ? a[${ni++}] : 0.0)`))
      }
      const call = `${ns}::${fn.name}(${parts.join(', ')})`
      const retStrMulti = fn.returns === 'string'
      if (retStrMulti) {
        lines.push(`int ${sym}(void* user, int na, const double* a, int ns, const char** s, char* ret, int cap) {`)
        lines.push(`  const char* r = ${call}; std::snprintf(ret, (size_t)cap, "%s", r ? r : ""); return 0;`)
      } else {
        lines.push(`int ${sym}(void* user, int na, const double* a, int ns, const char** s, double* ret) {`)
        if (fn.returns === 'void') lines.push(`  ${call}; return 0;`)
        else lines.push(`  *ret = (double)${call}; return 0;`)
      }
      lines.push(`}  /* kinds=${kinds} */`)
    } else if (fn.returns === 'string') {
      const parts = []
      if (fn.ctx) parts.push('user')
      fn.args.forEach((a, i) => parts.push(apiCast(a.type, `(${i} < argc && a ? a[${i}] : 0.0)`)))
      lines.push(`int ${sym}(void* user, int argc, const double* a, char* ret, int cap) {`)
      lines.push(`  const char* r = ${ns}::${fn.name}(${parts.join(', ')}); std::snprintf(ret, (size_t)cap, "%s", r ? r : ""); return 0;`)
      lines.push('}')
    } else {
      const parts = []
      if (fn.ctx) parts.push('user')
      fn.args.forEach((a, i) => parts.push(apiCast(a.type, `(${i} < argc && a ? a[${i}] : 0.0)`)))
      lines.push(`int ${sym}(void* user, int argc, const double* a, double* ret) {`)
      const call = `${ns}::${fn.name}(${parts.join(', ')})`
      if (fn.returns === 'void') lines.push(`  ${call}; return 0;`)
      else lines.push(`  *ret = (double)${call}; return 0;`)
      lines.push('}')
    }
  }
  lines.push('} // namespace')
  lines.push('')
  lines.push('extern "C" void mq_bind_generated(mq_script_vm* vm, void* ctx) {')
  for (const { ns, global, fn, bytesBinding, compBinding, strBinding, mixedBinding, multiBinding, valueBinding } of fns) {
    const sym = `b_${ns}_${fn.name}`
    const user = fn.ctx ? 'ctx' : 'nullptr'
    const kinds = bytesBinding ? fn.args.map((a) => (a.type === 'bytes' ? 'b' : 'n')).join('')
                : (compBinding || multiBinding || valueBinding) ? apiKinds(fn) : null
    const reg = bytesBinding ? 'mq_script_register_bytes'
              : compBinding ? 'mq_script_register_comp'
              : strBinding ? 'mq_script_register_str'
              : mixedBinding ? 'mq_script_register_mixed'
              : valueBinding ? (fn.retValue ? 'mq_script_register_value' : 'mq_script_register_multi')
              : multiBinding ? (fn.returns === 'string' ? 'mq_script_register_multi_ret_str'
                                                        : 'mq_script_register_multi')
              : (fn.returns === 'string' ? 'mq_script_register_ret_str' : 'mq_script_register_num')
    const jsName = global ? fn.name : `${ns}.${fn.name}`
    if (valueBinding && fn.retValue) {
      lines.push(`  ${reg}(vm, "${jsName}", "${kinds}", ${fn.retValue.count}, "${fn.retValue.names}", ${sym}, ${user});`)
    } else {
      lines.push(kinds ? `  ${reg}(vm, "${jsName}", "${kinds}", ${sym}, ${user});`
                       : `  ${reg}(vm, "${jsName}", ${sym}, ${user});`)
    }
  }
  lines.push('}')
  lines.push('')
  return lines.join('\n')
}

/* ---------------------------------------------------------------------------
 * Schema 驱动的组件 / 结构体脚本属性绑定生成（JS QuickJS + Lua 5.4 共用同一 C 表）
 *
 * 每个 schema struct 生成：
 *   · 每个字段的直访 C++ getter/setter（编译期直访 T::field，无反射查表/strcmp/switch）；
 *   · mq_script_class_desc（扁平 float POD 附带 set_flat/get_flat/defaults；非扁平支持递归对象赋值）；
 * 每个 schema enum 生成 mq_script_enum_desc（脚本枚举表 + 字符串名赋值）；
 * math 命名空间的扁平 float POD 自动生成值构造器（vec2/vec3/vec4/color/rgba/quat/rect）。
 * VM 侧按需懒建原型/元表，未用到的类零开销。
 * ------------------------------------------------------------------------- */
function genComponentBindingsSource(namespaces) {
  const types = sortedTypes(namespaces)
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Schema-driven component & struct getter/setter bindings for JS and Lua.')
  lines.push('#include "maque_bind.h"')
  lines.push('#include "maque_types.h"')
  lines.push('#include <cstddef>')
  lines.push('#include <cstdint>')
  lines.push('#include <cstdio>')
  lines.push('')
  lines.push('#if defined(__GNUC__) || defined(__clang__)')
  lines.push('#pragma GCC diagnostic ignored "-Winvalid-offsetof"')
  lines.push('#endif')
  lines.push('')
  lines.push('namespace {')
  lines.push('')

  /* ① 枚举描述符 */
  const enums = types.filter((t) => t.kind === 'enum')
  for (const t of enums) {
    const m = mangle(t.fqName)
    if (t.values.length > 0) {
      lines.push(`const mq_script_enum_entry kEnumVals_${m}[] = {`)
      for (const v of t.values) {
        lines.push(`    { "${v.name}", (int64_t)${v.value} },`)
      }
      lines.push('};')
    }
    const valsPtr = t.values.length > 0 ? `kEnumVals_${m}` : 'nullptr'
    lines.push(`const mq_script_enum_desc kEnum_${m} = { "${t.fqName}", "${t.ns}", "${t.name}", ${t.typeId}u, ${t.values.length}u, ${valsPtr} };`)
  }
  lines.push('')
  lines.push('const mq_script_enum_desc* const kEnums[] = {')
  for (const t of enums) lines.push(`    &kEnum_${mangle(t.fqName)},`)
  lines.push('};')
  lines.push('')

  /* ② 结构体类描述符与每字段直访 getter/setter */
  const structs = types.filter((t) => t.kind === 'struct')
  for (const t of structs) {
    lines.push(`extern const mq_script_class_desc kClass_${mangle(t.fqName)};`)
  }
  lines.push('')
  const isFlatFloatStruct = (t) =>
    typePod(t) &&
    t.fields.length >= 2 &&
    t.fields.length <= 4 &&
    t.fields.every((f) => f.typeNode.cat === 'scalar' && f.typeNode.name === 'float')

  for (const t of structs) {
    const m = mangle(t.fqName)
    const cpp = t.fqName.replace(/\./g, '::')
    const flat = isFlatFloatStruct(t)
    lines.push(`void cdef_${m}(void* p) { *static_cast<${cpp}*>(p) = ${cpp}{}; }`)
    lines.push(`void ccpy_${m}(void* d, const void* s) { *static_cast<${cpp}*>(d) = *static_cast<const ${cpp}*>(s); }`)
    if (flat) {
      const setStmts = t.fields.map((f, i) => `s.${f.name} = static_cast<float>(v[${i}]);`).join(' ')
      const getStmts = t.fields.map((f, i) => `v[${i}] = static_cast<double>(s.${f.name});`).join(' ')
      lines.push(`void csetf_${m}(void* p, const double* v) { auto& s = *static_cast<${cpp}*>(p); ${setStmts} }`)
      lines.push(`void cgetf_${m}(const void* p, double* v) { const auto& s = *static_cast<const ${cpp}*>(p); ${getStmts} }`)
    }

    const propRows = []
    for (const f of t.fields) {
      const node = f.typeNode
      const readonly = !!(f.attrs && f.attrs.readonly)
      const flags = attrsFlags(f.attrs)
      const fb = `p_${m}_${mangle(f.name)}`
      let kind = null
      let offsetExpr = '0u'
      let subTypeId = '0u'
      let subClassPtr = 'nullptr'
      let enumDescPtr = 'nullptr'
      let elemKind = 'MQ_SCRIPT_ELEM_NUM'
      let count = '0u'
      let getNum = 'nullptr', setNum = 'nullptr'
      let getBool = 'nullptr', setBool = 'nullptr'
      let getStr = 'nullptr', setStr = 'nullptr'
      let arrLen = 'nullptr', arrResize = 'nullptr'
      let arrGetNum = 'nullptr', arrSetNum = 'nullptr'
      let arrGetStr = 'nullptr', arrSetStr = 'nullptr'
      let arrElem = 'nullptr', arrElemMut = 'nullptr'

      if (node.cat === 'scalar' && node.name === 'bool') {
        kind = 'MQ_SCRIPT_PROP_BOOL'
        lines.push(`int ${fb}_gb(const void* p) { return static_cast<const ${cpp}*>(p)->${f.name} ? 1 : 0; }`)
        getBool = `${fb}_gb`
        if (!readonly) {
          lines.push(`void ${fb}_sb(void* p, int v) { static_cast<${cpp}*>(p)->${f.name} = (v != 0); }`)
          setBool = `${fb}_sb`
        }
      } else if (node.cat === 'scalar') {
        kind = 'MQ_SCRIPT_PROP_NUM'
        lines.push(`double ${fb}_gn(const void* p) { return static_cast<double>(static_cast<const ${cpp}*>(p)->${f.name}); }`)
        getNum = `${fb}_gn`
        if (!readonly) {
          lines.push(`void ${fb}_sn(void* p, double v) { auto& s = *static_cast<${cpp}*>(p); s.${f.name} = static_cast<decltype(s.${f.name})>(v); }`)
          setNum = `${fb}_sn`
        }
      } else if (node.cat === 'named' && node.resolved && node.resolved.kind === 'enum') {
        kind = 'MQ_SCRIPT_PROP_ENUM'
        subTypeId = `${node.resolved.typeId}u`
        enumDescPtr = `&kEnum_${mangle(node.resolved.fqName)}`
        lines.push(`double ${fb}_gn(const void* p) { return static_cast<double>(static_cast<int64_t>(static_cast<const ${cpp}*>(p)->${f.name})); }`)
        getNum = `${fb}_gn`
        if (!readonly) {
          lines.push(`void ${fb}_sn(void* p, double v) { auto& s = *static_cast<${cpp}*>(p); s.${f.name} = static_cast<decltype(s.${f.name})>(static_cast<int64_t>(v)); }`)
          setNum = `${fb}_sn`
        }
      } else if (node.cat === 'entity_ref') {
        kind = 'MQ_SCRIPT_PROP_NUM'
        lines.push(`double ${fb}_gn(const void* p) { return static_cast<double>(static_cast<const ${cpp}*>(p)->${f.name}.id); }`)
        getNum = `${fb}_gn`
        if (!readonly) {
          lines.push(`void ${fb}_sn(void* p, double v) { static_cast<${cpp}*>(p)->${f.name}.id = static_cast<uint32_t>(v); }`)
          setNum = `${fb}_sn`
        }
      } else if (node.cat === 'asset_ref') {
        kind = 'MQ_SCRIPT_PROP_NUM'
        lines.push(`double ${fb}_gn(const void* p) { return static_cast<double>(static_cast<const ${cpp}*>(p)->${f.name}.id); }`)
        getNum = `${fb}_gn`
        if (!readonly) {
          lines.push(`void ${fb}_sn(void* p, double v) { static_cast<${cpp}*>(p)->${f.name}.id = static_cast<uint64_t>(v); }`)
          setNum = `${fb}_sn`
        }
      } else if (node.cat === 'string') {
        kind = 'MQ_SCRIPT_PROP_STR'
        lines.push(`const char* ${fb}_gs(const void* p) { return static_cast<const ${cpp}*>(p)->${f.name}.c_str(); }`)
        getStr = `${fb}_gs`
        if (!readonly) {
          lines.push(`void ${fb}_ss(void* p, const char* v) { static_cast<${cpp}*>(p)->${f.name} = v ? v : ""; }`)
          setStr = `${fb}_ss`
        }
      } else if (node.cat === 'array_fixed' && node.elem && node.elem.cat === 'scalar' && node.elem.name === 'char') {
        kind = 'MQ_SCRIPT_PROP_STR'
        lines.push(`const char* ${fb}_gs(const void* p) { return static_cast<const ${cpp}*>(p)->${f.name}; }`)
        getStr = `${fb}_gs`
        if (!readonly) {
          lines.push(`void ${fb}_ss(void* p, const char* v) { auto& s = *static_cast<${cpp}*>(p); std::snprintf(s.${f.name}, sizeof(s.${f.name}), "%s", v ? v : ""); }`)
          setStr = `${fb}_ss`
        }
      } else if (node.cat === 'named' && node.resolved && node.resolved.kind === 'struct') {
        kind = 'MQ_SCRIPT_PROP_STRUCT'
        offsetExpr = `static_cast<uint32_t>(offsetof(${cpp}, ${f.name}))`
        subTypeId = `${node.resolved.typeId}u`
        subClassPtr = `&kClass_${mangle(node.resolved.fqName)}`
      } else if (node.cat === 'array_fixed' && node.elem) {
        const n = node.count
        if (node.elem.cat === 'scalar') {
          kind = 'MQ_SCRIPT_PROP_ARRAY_FIXED'
          elemKind = 'MQ_SCRIPT_ELEM_NUM'
          count = `${n}u`
          lines.push(`uint32_t ${fb}_al(const void*) { return ${n}u; }`)
          lines.push(`double ${fb}_ag(const void* p, uint32_t i) { return i < ${n}u ? static_cast<double>(static_cast<const ${cpp}*>(p)->${f.name}[i]) : 0.0; }`)
          arrLen = `${fb}_al`; arrGetNum = `${fb}_ag`
          if (!readonly) {
            lines.push(`void ${fb}_as(void* p, uint32_t i, double v) { if (i < ${n}u) { auto& s = *static_cast<${cpp}*>(p); s.${f.name}[i] = static_cast<${node.elem.name}>(v); } }`)
            arrSetNum = `${fb}_as`
          }
        } else if (node.elem.cat === 'named' && node.elem.resolved && node.elem.resolved.kind === 'struct') {
          kind = 'MQ_SCRIPT_PROP_ARRAY_FIXED'
          elemKind = 'MQ_SCRIPT_ELEM_STRUCT'
          subTypeId = `${node.elem.resolved.typeId}u`
          subClassPtr = `&kClass_${mangle(node.elem.resolved.fqName)}`
          count = `${n}u`
          lines.push(`uint32_t ${fb}_al(const void*) { return ${n}u; }`)
          lines.push(`const void* ${fb}_ae(const void* p, uint32_t i) { return i < ${n}u ? &static_cast<const ${cpp}*>(p)->${f.name}[i] : nullptr; }`)
          arrLen = `${fb}_al`; arrElem = `${fb}_ae`
          if (!readonly) {
            lines.push(`void* ${fb}_aem(void* p, uint32_t i) { return i < ${n}u ? &static_cast<${cpp}*>(p)->${f.name}[i] : nullptr; }`)
            arrElemMut = `${fb}_aem`
          }
        }
      } else if (node.cat === 'array_dyn' && node.elem) {
        const el = node.elem
        if (el.cat === 'scalar' && el.name !== 'bool') {
          kind = 'MQ_SCRIPT_PROP_ARRAY_DYN'
          elemKind = 'MQ_SCRIPT_ELEM_NUM'
          lines.push(`uint32_t ${fb}_al(const void* p) { return static_cast<uint32_t>(static_cast<const ${cpp}*>(p)->${f.name}.size()); }`)
          lines.push(`double ${fb}_ag(const void* p, uint32_t i) { const auto& v = static_cast<const ${cpp}*>(p)->${f.name}; return i < v.size() ? static_cast<double>(v[i]) : 0.0; }`)
          arrLen = `${fb}_al`; arrGetNum = `${fb}_ag`
          if (!readonly) {
            lines.push(`void ${fb}_ar(void* p, uint32_t n) { static_cast<${cpp}*>(p)->${f.name}.resize(n); }`)
            lines.push(`void ${fb}_as(void* p, uint32_t i, double x) { auto& v = static_cast<${cpp}*>(p)->${f.name}; if (i < v.size()) v[i] = static_cast<${el.name}>(x); }`)
            arrResize = `${fb}_ar`; arrSetNum = `${fb}_as`
          }
        } else if (el.cat === 'entity_ref' || el.cat === 'asset_ref') {
          kind = 'MQ_SCRIPT_PROP_ARRAY_DYN'
          elemKind = 'MQ_SCRIPT_ELEM_NUM'
          lines.push(`uint32_t ${fb}_al(const void* p) { return static_cast<uint32_t>(static_cast<const ${cpp}*>(p)->${f.name}.size()); }`)
          lines.push(`double ${fb}_ag(const void* p, uint32_t i) { const auto& v = static_cast<const ${cpp}*>(p)->${f.name}; return i < v.size() ? static_cast<double>(v[i].id) : 0.0; }`)
          arrLen = `${fb}_al`; arrGetNum = `${fb}_ag`
          if (!readonly) {
            lines.push(`void ${fb}_ar(void* p, uint32_t n) { static_cast<${cpp}*>(p)->${f.name}.resize(n); }`)
            lines.push(`void ${fb}_as(void* p, uint32_t i, double x) { auto& v = static_cast<${cpp}*>(p)->${f.name}; if (i < v.size()) v[i].id = static_cast<decltype(v[i].id)>(x); }`)
            arrResize = `${fb}_ar`; arrSetNum = `${fb}_as`
          }
        } else if (el.cat === 'string') {
          kind = 'MQ_SCRIPT_PROP_ARRAY_DYN'
          elemKind = 'MQ_SCRIPT_ELEM_STR'
          lines.push(`uint32_t ${fb}_al(const void* p) { return static_cast<uint32_t>(static_cast<const ${cpp}*>(p)->${f.name}.size()); }`)
          lines.push(`const char* ${fb}_ags(const void* p, uint32_t i) { const auto& v = static_cast<const ${cpp}*>(p)->${f.name}; return i < v.size() ? v[i].c_str() : ""; }`)
          arrLen = `${fb}_al`; arrGetStr = `${fb}_ags`
          if (!readonly) {
            lines.push(`void ${fb}_ar(void* p, uint32_t n) { static_cast<${cpp}*>(p)->${f.name}.resize(n); }`)
            lines.push(`void ${fb}_ass(void* p, uint32_t i, const char* x) { auto& v = static_cast<${cpp}*>(p)->${f.name}; if (i < v.size()) v[i] = x ? x : ""; }`)
            arrResize = `${fb}_ar`; arrSetStr = `${fb}_ass`
          }
        } else if (el.cat === 'named' && el.resolved && el.resolved.kind === 'struct') {
          kind = 'MQ_SCRIPT_PROP_ARRAY_DYN'
          elemKind = 'MQ_SCRIPT_ELEM_STRUCT'
          subTypeId = `${el.resolved.typeId}u`
          subClassPtr = `&kClass_${mangle(el.resolved.fqName)}`
          lines.push(`uint32_t ${fb}_al(const void* p) { return static_cast<uint32_t>(static_cast<const ${cpp}*>(p)->${f.name}.size()); }`)
          lines.push(`const void* ${fb}_ae(const void* p, uint32_t i) { const auto& v = static_cast<const ${cpp}*>(p)->${f.name}; return i < v.size() ? &v[i] : nullptr; }`)
          arrLen = `${fb}_al`; arrElem = `${fb}_ae`
          if (!readonly) {
            lines.push(`void ${fb}_ar(void* p, uint32_t n) { static_cast<${cpp}*>(p)->${f.name}.resize(n); }`)
            lines.push(`void* ${fb}_aem(void* p, uint32_t i) { auto& v = static_cast<${cpp}*>(p)->${f.name}; return i < v.size() ? &v[i] : nullptr; }`)
            arrResize = `${fb}_ar`; arrElemMut = `${fb}_aem`
          }
        } else if (el.cat === 'named' && el.resolved && el.resolved.kind === 'enum') {
          kind = 'MQ_SCRIPT_PROP_ARRAY_DYN'
          elemKind = 'MQ_SCRIPT_ELEM_NUM'
          subTypeId = `${el.resolved.typeId}u`
          enumDescPtr = `&kEnum_${mangle(el.resolved.fqName)}`
          lines.push(`uint32_t ${fb}_al(const void* p) { return static_cast<uint32_t>(static_cast<const ${cpp}*>(p)->${f.name}.size()); }`)
          lines.push(`double ${fb}_ag(const void* p, uint32_t i) { const auto& v = static_cast<const ${cpp}*>(p)->${f.name}; return i < v.size() ? static_cast<double>(static_cast<int64_t>(v[i])) : 0.0; }`)
          arrLen = `${fb}_al`; arrGetNum = `${fb}_ag`
          if (!readonly) {
            lines.push(`void ${fb}_ar(void* p, uint32_t n) { static_cast<${cpp}*>(p)->${f.name}.resize(n); }`)
            lines.push(`void ${fb}_as(void* p, uint32_t i, double x) { auto& v = static_cast<${cpp}*>(p)->${f.name}; if (i < v.size()) v[i] = static_cast<decltype(v[i])>(static_cast<int64_t>(x)); }`)
            arrResize = `${fb}_ar`; arrSetNum = `${fb}_as`
          }
        }
      }
      if (!kind) continue
      propRows.push(
        `    { "${f.name}", ${kind}, ${flags}u, ${offsetExpr}, ${subTypeId}, ${elemKind}, ${count}, ` +
        `${getNum}, ${setNum}, ${getBool}, ${setBool}, ${getStr}, ${setStr}, ` +
        `${arrLen}, ${arrResize}, ${arrGetNum}, ${arrSetNum}, ${arrGetStr}, ${arrSetStr}, ${arrElem}, ${arrElemMut}, ` +
        `${subClassPtr}, ${enumDescPtr} },`
      )
    }

    if (propRows.length > 0) {
      lines.push(`const mq_script_prop_desc kProps_${m}[] = {`)
      for (const r of propRows) lines.push(r)
      lines.push('};')
    }
    const flatDefs = flat
      ? [0, 1, 2, 3].map((i) => i < t.fields.length ? `static_cast<double>(${cpp}{}.${t.fields[i].name})` : '0.0').join(', ')
      : '0.0, 0.0, 0.0, 0.0'
    const propsPtr = propRows.length > 0 ? `kProps_${m}` : 'nullptr'
    lines.push(
      `const mq_script_class_desc kClass_${m} = { "${t.fqName}", ${t.typeId}u, static_cast<uint32_t>(sizeof(${cpp})), ` +
      `${propRows.length}u, ${propsPtr}, ${flat ? '1u' : '0u'}, { ${flatDefs} }, ` +
      `cdef_${m}, ccpy_${m}, ${flat ? `csetf_${m}` : 'nullptr'}, ${flat ? `cgetf_${m}` : 'nullptr'} };`
    )
    lines.push('')
  }

  lines.push('const mq_script_class_desc* const kClasses[] = {')
  for (const t of structs) lines.push(`    &kClass_${mangle(t.fqName)},`)
  lines.push('};')
  lines.push('')

  /* ③ 值构造器（由 math.yaml 的扁平 float POD 自动生成：vec2/vec3/vec4/color/rgba/quat/rect） */
  const ctors = structs.filter((t) => t.ns === 'math' && isFlatFloatStruct(t))
  lines.push('const mq_script_value_ctor_desc kCtors[] = {')
  for (const t of ctors) {
    const cpp = t.fqName.replace(/\./g, '::')
    const fieldLits = [0, 1, 2, 3].map((i) => i < t.fields.length ? `"${t.fields[i].name}"` : 'nullptr').join(', ')
    const defLits = [0, 1, 2, 3].map((i) => i < t.fields.length ? `static_cast<double>(${cpp}{}.${t.fields[i].name})` : '0.0').join(', ')
    lines.push(`    { "${t.name.toLowerCase()}", ${t.typeId}u, ${t.fields.length}u, { ${fieldLits} }, { ${defLits} } },`)
  }
  lines.push('};')
  lines.push('')
  lines.push('} // namespace')
  lines.push('')
  lines.push('extern "C" void mq_bind_components(mq_script_vm* vm, const mq_script_comp_host* host) {')
  lines.push('    if (!vm) return;')
  lines.push('    mq_script_set_classes(vm,')
  lines.push(`                          kClasses, ${structs.length}u,`)
  lines.push(`                          kEnums,   ${enums.length}u,`)
  lines.push(`                          kCtors,   ${ctors.length}u,`)
  lines.push('                          host);')
  lines.push('}')
  lines.push('')
  return lines.join('\n')
}

/* ---------------------------------------------------------------------------
 * TypeScript 全局类型声明生成（generated/maque.d.ts）
 *
 * 与 maque_bindings.cpp / maque_component_bindings.cpp 同源（单一真相 = schema/）：
 *   · 所有 schema enum → declare namespace <ns> { enum <Name> { ... } }
 *   · 所有 schema struct → <Name>（活组件/子结构代理，含 getter/setter）、<Name>Data（纯快照）、<Name>Like（可赋值输入）
 *   · math 扁平 float POD → 值构造器 vec2/vec3/vec4/color/rgba/quat/rect（全局 + math.*）
 *   · MaqueComponentMap → node_add_component / node_get_component 按组件全名精确推导返回类型
 *   · api_list（全局 host 与命名空间 math / storage / zstd / zlib）
 *   · callbacks → MaqueScriptCallbacks / MaqueScriptInstance（ESM this 上下文）
 * ------------------------------------------------------------------------- */
function genTypeScriptDts(namespaces) {
  const types = sortedTypes(namespaces)
  const structs = types.filter((t) => t.kind === 'struct')
  const enums = types.filter((t) => t.kind === 'enum')
  const isFlatFloatStruct = (t) =>
    typePod(t) &&
    t.fields.length >= 2 &&
    t.fields.length <= 4 &&
    t.fields.every((f) => f.typeNode.cat === 'scalar' && f.typeNode.name === 'float')
  const mathCtors = structs.filter((t) => t.ns === 'math' && isFlatFloatStruct(t))
  const mathCtorSet = new Set(mathCtors.map((t) => t.fqName))

  const TS_RESERVED = new Set([
    'break', 'case', 'catch', 'class', 'const', 'continue', 'debugger', 'default', 'delete', 'do',
    'else', 'enum', 'export', 'extends', 'false', 'finally', 'for', 'function', 'if', 'import',
    'in', 'instanceof', 'new', 'null', 'return', 'super', 'switch', 'this', 'throw', 'true',
    'try', 'typeof', 'var', 'void', 'while', 'with', 'yield', 'let', 'static', 'implements',
    'interface', 'package', 'private', 'protected', 'public',
  ])
  const safeParam = (name) => (TS_RESERVED.has(name) ? `${name}_` : name)
  const escDoc = (s) => String(s).replace(/\*\//g, '* /').replace(/\r?\n/g, ' ')
  const refName = (target, curNs) => (target.ns === curNs ? target.name : target.fqName)

  const fieldJsDoc = (f, indent) => {
    const tags = []
    if (f.attrs && f.attrs.tooltip) tags.push(escDoc(f.attrs.tooltip))
    if (f.attrs && f.attrs.unit) tags.push(`@unit ${escDoc(f.attrs.unit)}`)
    if (f.attrs && f.attrs.range !== undefined) tags.push(`@range ${escDoc(JSON.stringify(f.attrs.range))}`)
    if (f.default !== null && f.default !== undefined && String(f.default) !== '') {
      const dv = Array.isArray(f.default) ? `{${f.default.join(', ')}}` : String(f.default)
      tags.push(`@default ${escDoc(dv)}`)
    }
    if (f.attrs && f.attrs.transient) tags.push('@transient')
    if (f.attrs && f.attrs.deprecated) tags.push('@deprecated')
    if (!tags.length) return null
    return `${indent}/** ${tags.join(' ')} */`
  }

  /* 与 genComponentBindingsSource 1:1 对齐的字段分类 */
  const fieldTs = (f, curNs) => {
    const node = f.typeNode
    const readonly = !!(f.attrs && f.attrs.readonly)
    if (node.cat === 'scalar' && node.name === 'bool') {
      return { readonly, get: 'boolean', set: 'boolean | number', data: 'boolean', like: 'boolean | number' }
    }
    if (node.cat === 'scalar' || node.cat === 'entity_ref' || node.cat === 'asset_ref') {
      return { readonly, get: 'number', set: 'number', data: 'number', like: 'number' }
    }
    if (node.cat === 'named' && node.resolved && node.resolved.kind === 'enum') {
      const er = refName(node.resolved, curNs)
      const input = `${er} | number | keyof typeof ${er}`
      return { readonly, get: er, set: input, data: er, like: input }
    }
    if (node.cat === 'string' ||
        (node.cat === 'array_fixed' && node.elem && node.elem.cat === 'scalar' && node.elem.name === 'char')) {
      return { readonly, get: 'string', set: 'string', data: 'string', like: 'string' }
    }
    if (node.cat === 'named' && node.resolved && node.resolved.kind === 'struct') {
      const sr = refName(node.resolved, curNs)
      return {
        readonly,
        get: readonly ? `MaqueReadonly<${sr}>` : sr,
        set: `${sr}Like`,
        data: `${sr}Data`,
        like: `${sr}Like`,
      }
    }
    if (node.cat === 'array_fixed' && node.elem) {
      if (node.elem.cat === 'scalar') {
        return { readonly, get: 'number[]', set: 'readonly number[]', data: 'number[]', like: 'readonly number[]' }
      }
      if (node.elem.cat === 'named' && node.elem.resolved && node.elem.resolved.kind === 'struct') {
        const sr = refName(node.elem.resolved, curNs)
        return { readonly, get: `${sr}Data[]`, set: `readonly ${sr}Like[]`, data: `${sr}Data[]`, like: `readonly ${sr}Like[]` }
      }
    }
    if (node.cat === 'array_dyn' && node.elem) {
      const el = node.elem
      if ((el.cat === 'scalar' && el.name !== 'bool') || el.cat === 'entity_ref' || el.cat === 'asset_ref') {
        return { readonly, get: 'number[]', set: 'readonly number[]', data: 'number[]', like: 'readonly number[]' }
      }
      if (el.cat === 'string') {
        return { readonly, get: 'string[]', set: 'readonly string[]', data: 'string[]', like: 'readonly string[]' }
      }
      if (el.cat === 'named' && el.resolved && el.resolved.kind === 'struct') {
        const sr = refName(el.resolved, curNs)
        return { readonly, get: `${sr}Data[]`, set: `readonly ${sr}Like[]`, data: `${sr}Data[]`, like: `readonly ${sr}Like[]` }
      }
      if (el.cat === 'named' && el.resolved && el.resolved.kind === 'enum') {
        const er = refName(el.resolved, curNs)
        return { readonly, get: `${er}[]`, set: `readonly (${er} | number)[]`, data: `${er}[]`, like: `readonly (${er} | number)[]` }
      }
    }
    return null
  }

  const tsApiArgType = (a, fn) => {
    if (a.value) return `${a.value.fqName}Like`
    if (a.type === 'bool') return 'boolean | number'
    if (API_SCALARS.has(a.type)) return 'number'
    if (a.type === 'bytes') return 'Uint8Array | ArrayBuffer | string'
    if (a.type === 'string') {
      if (fn && ((fn.name === 'node_has_component' || fn.name === 'node_remove_component' ||
                  fn.name === 'node_child_with_component') && a.name === 'type') ||
          (fn && fn.name.startsWith('node_') && a.name === 'comp')) {
        return 'MaqueComponentTypeName | (string & {})'
      }
      return 'string'
    }
    return 'unknown'
  }

  const tsApiRetType = (fn) => {
    if (fn.retValue) return `${fn.retValue.fqName}Data`
    if (fn.returns === 'void') return 'void'
    if (fn.returns === 'bool') return 'boolean'
    if (API_SCALARS.has(fn.returns)) return 'number'
    if (fn.returns === 'string') return 'string'
    if (fn.returns === 'bytes') return 'Uint8Array'
    if (fn.returns === 'component') return 'MaqueComponent | null'
    return 'unknown'
  }

  const emitApiFn = (L, fn, indent, declarePrefix) => {
    if (fn.doc) L.push(`${indent}/** ${escDoc(fn.doc)} */`)
    const pfx = declarePrefix ? 'declare ' : ''
    /* returns: component 且含组件类型名字符串参数 → 生成泛型重载，按组件全名精确推导返回接口 */
    if (fn.returns === 'component') {
      const typeIdx = fn.args.findIndex((a) => a.type === 'string' && a.name === 'type')
      if (typeIdx >= 0) {
        const genericParams = fn.args
          .map((a, i) => (i === typeIdx ? `${safeParam(a.name)}: K` : `${safeParam(a.name)}: ${tsApiArgType(a, fn)}`))
          .join(', ')
        L.push(`${indent}${pfx}function ${fn.name}<K extends MaqueComponentTypeName>(${genericParams}): MaqueComponentMap[K] | null;`)
        const fallbackParams = fn.args.map((a) => `${safeParam(a.name)}: ${tsApiArgType(a, fn)}`).join(', ')
        L.push(`${indent}${pfx}function ${fn.name}(${fallbackParams}): MaqueComponent | null;`)
        return
      }
    }
    /* 运行时 message shim 支持直接传回调函数与省略尾部载荷（modules/runtime/src/api/message.cpp） */
    if (fn.name === 'msg_subscribe' && fn.args.length === 4) {
      L.push(`${indent}${pfx}function msg_subscribe(bus: string, subject: string, event: string, callback: string | ((a: number, b: number, c: number) => void)): number;`)
      return
    }
    if (fn.name === 'msg_publish' && fn.args.length === 6) {
      L.push(`${indent}${pfx}function msg_publish(bus: string, subject: string, event: string, a?: number, b?: number, c?: number): number;`)
      return
    }
    const params = fn.args.map((a) => `${safeParam(a.name)}: ${tsApiArgType(a, fn)}`).join(', ')
    const ret = tsApiRetType(fn)
    L.push(`${indent}${pfx}function ${fn.name}(${params}): ${ret};`)
    /* 值类型实参（math.Vec3 等）在运行时同时接受平铺的 N 个数字分量（js_backend.cpp marshal_args） */
    if (fn.args.some((a) => a.value)) {
      const flatParams = []
      for (const a of fn.args) {
        if (a.value) {
          for (const comp of a.value.flat) flatParams.push(`${safeParam(`${a.name}_${comp}`)}: number`)
        } else {
          flatParams.push(`${safeParam(a.name)}: ${tsApiArgType(a, fn)}`)
        }
      }
      L.push(`${indent}${pfx}function ${fn.name}(${flatParams.join(', ')}): ${ret};`)
    }
  }

  const L = []
  L.push('// Generated by parser.js -- DO NOT EDIT')
  L.push('// Maque Engine TypeScript global ambient declarations (from schema/)')
  L.push('//')
  L.push('// 用法：在场景目录放 jsconfig.json（include 本文件），或在脚本顶部写：')
  L.push('//   /// <reference path="../../modules/core/data/generated/maque.d.ts" />')
  L.push('')
  L.push('/** 所有原生组件与嵌套结构体代理句柄的公共基接口 */')
  L.push('interface MaqueComponent {')
  L.push('  /** 底层节点与组件是否仍然存活（销毁后为 false，读写安全空操作） */')
  L.push('  readonly valid: boolean;')
  L.push('  /** 所属实体节点 id */')
  L.push('  readonly entity_id: number;')
  L.push('  /** schema 全限定类型名（如 "render.MeshRenderer"） */')
  L.push('  readonly type_name: string;')
  L.push('  toJSON(): unknown;')
  L.push('  toString(): string;')
  L.push('  valueOf(): number;')
  L.push('  [Symbol.toPrimitive](hint: "number"): number;')
  L.push('  [Symbol.toPrimitive](hint: "string" | "default"): string;')
  L.push('}')
  L.push('')
  L.push('/** 只读嵌套结构体代理：阻止在编译期修改 readonly 嵌套子字段 */')
  L.push('type MaqueReadonly<T> = {')
  L.push('  readonly [K in keyof T]: T[K] extends MaqueComponent ? MaqueReadonly<T[K]> : T[K];')
  L.push('};')
  L.push('')

  /* 按命名空间聚合 types + 非全局 apis + math 值构造器 */
  const nsNames = new Set()
  for (const t of types) if (t.kind === 'struct' || t.kind === 'enum') nsNames.add(t.ns)
  for (const ns of namespaces) if (!ns.global && (ns.apis || []).length > 0) nsNames.add(ns.name)
  const sortedNsNames = [...nsNames].sort()

  const typesByNs = new Map()
  for (const t of types) {
    if (t.kind !== 'struct' && t.kind !== 'enum') continue
    if (!typesByNs.has(t.ns)) typesByNs.set(t.ns, [])
    typesByNs.get(t.ns).push(t)
  }
  const apisByNs = new Map()
  for (const ns of namespaces) {
    if (ns.global || !(ns.apis || []).length) continue
    if (!apisByNs.has(ns.name)) apisByNs.set(ns.name, [])
    apisByNs.get(ns.name).push(...ns.apis)
  }

  for (const nsName of sortedNsNames) {
    const nsTypes = typesByNs.get(nsName) || []
    const nsApis = apisByNs.get(nsName) || []
    const nsEnums = nsTypes.filter((t) => t.kind === 'enum')
    const nsStructs = nsTypes.filter((t) => t.kind === 'struct')

    L.push(`declare namespace ${nsName} {`)
    for (const e of nsEnums) {
      L.push(`  enum ${e.name} {`)
      for (const v of e.values) L.push(`    ${v.name} = ${v.value},`)
      L.push('  }')
      L.push('')
    }
    for (const st of nsStructs) {
      const flat = isFlatFloatStruct(st)
      const hasCtor = mathCtorSet.has(st.fqName)
      const mappedFields = st.fields.map((f) => ({ f, ts: fieldTs(f, nsName) })).filter((x) => x.ts !== null)

      /* 纯数据快照接口（toJSON / 数组元素 / 值类型 API 返回值） */
      L.push(`  interface ${st.name}Data {`)
      for (const { f, ts } of mappedFields) {
        L.push(`    ${f.name}: ${ts.data};`)
      }
      L.push('  }')

      /* 值装箱接口（math.vec2/vec3/vec4/color/rgba/quat/rect 返回值） */
      if (hasCtor) {
        L.push(`  interface ${st.name}Value extends ${st.name}Data {`)
        L.push(`    toJSON(): ${st.name}Data;`)
        L.push('    toString(): string;')
        L.push('  }')
      }

      /* 可赋值输入类型（组件 setter 与值类型 API 实参） */
      if (flat) {
        const tuple = `readonly [${st.fields.map(() => 'number').join(', ')}]`
        const parts = [st.name]
        if (hasCtor) parts.push(`${st.name}Value`)
        parts.push(`Partial<${st.name}Data>`)
        const names = st.fields.map((f) => f.name).join(',')
        if (names === 'x,y' || names === 'x,y,z' || names === 'x,y,z,w') {
          const rgbaFields = ['r', 'g', 'b', 'a'].slice(0, st.fields.length).map((k) => `${k}?: number`).join('; ')
          parts.push(`{ ${rgbaFields} }`)
        } else if (names === 'r,g,b,a') {
          parts.push('{ x?: number; y?: number; z?: number; w?: number }')
        }
        parts.push(tuple)
        L.push(`  type ${st.name}Like = ${parts.join(' | ')};`)
      } else {
        const writable = mappedFields.filter(({ ts }) => !ts.readonly)
        if (writable.length === 0) {
          L.push(`  type ${st.name}Like = ${st.name};`)
        } else {
          L.push(`  type ${st.name}Like = ${st.name} | {`)
          for (const { f, ts } of writable) L.push(`    ${f.name}?: ${ts.like};`)
          L.push('  };')
        }
      }

      /* 活组件 / 子结构体代理接口 */
      L.push(`  interface ${st.name} extends MaqueComponent {`)
      for (const { f, ts } of mappedFields) {
        const doc = fieldJsDoc(f, '    ')
        if (doc) L.push(doc)
        if (ts.readonly) {
          L.push(`    readonly ${f.name}: ${ts.get};`)
        } else if (ts.get === ts.set) {
          L.push(`    ${f.name}: ${ts.get};`)
        } else {
          L.push(`    get ${f.name}(): ${ts.get};`)
          L.push(`    set ${f.name}(value: ${ts.set});`)
        }
      }
      L.push(`    toJSON(): ${st.name}Data;`)
      L.push('  }')
      L.push('')
    }

    /* math 命名空间值构造器别名（math.vec3 / math.color 等） */
    if (nsName === 'math') {
      for (const ct of mathCtors) {
        const params = ct.fields.map((f) => `${safeParam(f.name)}?: number`).join(', ')
        L.push(`  function ${ct.name.toLowerCase()}(${params}): ${ct.name}Value;`)
      }
      if (mathCtors.length && nsApis.length) L.push('')
    }
    for (const fn of nsApis) emitApiFn(L, fn, '  ', false)
    L.push('}')
    L.push('')
  }

  /* 全限定组件名 → 接口映射表（驱动 node_add_component / node_get_component 自动补全与类型推导） */
  L.push('/** 组件全限定名到原生组件接口的映射（由 schema/ class_list 自动生成） */')
  L.push('interface MaqueComponentMap {')
  for (const st of structs) {
    L.push(`  "${st.fqName}": ${st.fqName};`)
  }
  L.push('}')
  L.push('')
  L.push('type MaqueComponentTypeName = keyof MaqueComponentMap;')
  L.push('')

  /* 全局值构造器（vec2/vec3/vec4/color/rgba/quat/rect） */
  L.push('// ---- 全局值类型构造器（由 math.yaml 自动生成，缺省参数取 schema 默认值） ----')
  for (const ct of mathCtors) {
    const defs = ct.fields.map((f) => `${f.name}=${f.default !== null ? f.default : 0}`).join(', ')
    const params = ct.fields.map((f) => `${safeParam(f.name)}?: number`).join(', ')
    L.push(`/** 构造 math.${ct.name} 值对象（默认：${escDoc(defs)}） */`)
    L.push(`declare function ${ct.name.toLowerCase()}(${params}): math.${ct.name}Value;`)
  }
  L.push('')

  /* 全局宿主 API（host 命名空间，global: true） */
  L.push('// ---- 全局宿主 API（schema/runtime/host.yaml） ----')
  for (const ns of namespaces) {
    if (!ns.global || !(ns.apis || []).length) continue
    for (const fn of ns.apis) emitApiFn(L, fn, '', true)
  }
  L.push('')

  /* 脚本事件回调与 ESM 实例上下文 */
  const cbs = []
  for (const ns of namespaces) for (const cb of ns.callbacks || []) cbs.push(cb)
  L.push('/** 脚本生命周期与输入事件回调（schema/script.yaml callbacks） */')
  L.push('interface MaqueScriptCallbacks {')
  for (const cb of cbs) {
    const params = cb.args
      .map((a) => `${safeParam(a.name)}: ${a.type === 'string' ? 'string' : 'number'}`)
      .join(', ')
    if (cb.on) L.push(`  /** 响应输入事件: ${escDoc(cb.on)} */`)
    L.push(`  ${cb.name}?(${params}): void;`)
  }
  L.push('}')
  L.push('')
  L.push('/** ESM 包脚本挂载实例（docs/34：this 上下文） */')
  L.push('interface MaqueScriptInstance extends MaqueScriptCallbacks {')
  L.push('  readonly node: number;')
  L.push('  readonly scene: number;')
  L.push('  readonly package: string;')
  L.push('  readonly params: Record<string, unknown>;')
  L.push('  readonly props: Record<string, unknown>;')
  L.push('}')
  L.push('')
  return L.join('\n')
}

/* ---------------------------------------------------------------------------
 * C/C++ 脚本：host API 表 + guest SDK（plans/26-cpp-scripts.md）
 *
 * 与 JS/Lua 绑定同源：全部来自 schema/ api_list + callbacks。
 *   maque_guest_api.h      —— C 函数表（guest 只读；api_hash 守卫漂移）
 *   maque_guest_api_gen.cpp—— 引擎侧聚合初始化（maque_genbind 编译）
 *   maque/script.hpp       —— C++ SDK：Context 代理 + Script 回调基类 + MAQUE_SCRIPT
 * ------------------------------------------------------------------------- */

function guestApiHash(namespaces) {
  const parts = []
  for (const ns of namespaces) {
    for (const fn of ns.apis || []) {
      const args = []
      if (fn.ctx) args.push('ctx')
      for (const a of fn.args) args.push(a.type)
      parts.push(`${ns.name}.${fn.name}(${args.join(',')})->${fn.returns}`)
    }
  }
  return fnv1a32(parts.join('\n'))
}

function guestApiFields(namespaces) {
  const out = []
  for (const ns of namespaces) {
    for (const fn of ns.apis || []) {
      const hasValue = !!fn.retValue || fn.args.some((a) => a.value)
      /* C ABI 不传 struct 值：值参数平铺为 const float*，值返回用尾部 float* out。 */
      const ret = fn.retValue ? 'void' : (fn.returns === 'void' ? 'void' : apiCppType(fn.returns, true))
      const ps = []
      if (fn.ctx) ps.push('void* ctx')
      for (const a of fn.args) ps.push(a.value ? `const float* ${a.name}` : `${apiCppType(a.type, false)} ${a.name}`)
      if (fn.retValue) ps.push('float* out')
      out.push({ ns: ns.name, fn, field: `${ns.name}_${fn.name}`, ret, params: ps.join(', '),
                 hasValue, retValue: fn.retValue })
    }
  }
  return out
}

function genGuestApiHeader(namespaces) {
  const lines = []
  const hash = guestApiHash(namespaces)
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// C/C++ guest host-API table (from schema/ api_list; plans/26-cpp-scripts.md)')
  lines.push('#pragma once')
  lines.push('')
  lines.push('#include <stdbool.h>')
  lines.push('#include <stdint.h>')
  lines.push('#include "core/module/mq_module.h"')
  lines.push('#include "abi/script.h"')
  lines.push('')
  lines.push('#define MQ_SCRIPT_API_VERSION 1u')
  lines.push(`#define MQ_SCRIPT_API_HASH 0x${hash.toString(16).padStart(8, '0')}u`)
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('extern "C" {')
  lines.push('#endif')
  lines.push('')
  lines.push('/* 宿主 API 表：进程级常量，由 mq_script_api_v1_get() 返回；guest 只读。 */')
  lines.push('typedef struct mq_script_api_v1 {')
  lines.push('    mq_api_header header;          /* struct_size / abi_version */')
  lines.push('    uint32_t      api_hash;        /* 有序签名哈希；不匹配即拒绝 */')
  lines.push('    const char*   target;          /* MQ_TARGET_KEY */')
  lines.push('    const char*   engine_version;')
  for (const f of guestApiFields(namespaces)) {
    const doc = f.fn.doc ? `  /* ${String(f.fn.doc).replace(/\*\//g, '* /')} */` : ''
    lines.push(`    ${f.ret} (*${f.field})(${f.params});${doc}`)
  }
  lines.push('} mq_script_api_v1;')
  lines.push('')
  lines.push('/* 引擎侧聚合初始化（maque_guest_api_gen.cpp）；进程级常量。 */')
  lines.push('const mq_script_api_v1* mq_script_api_v1_get(void);')
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('}')
  lines.push('#endif')
  lines.push('')
  return lines.join('\n')
}

function genGuestApiSource(namespaces) {
  const fields = guestApiFields(namespaces)
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Host API table implementation: aggregates maque_api.h declarations.')
  lines.push('#include "maque_guest_api.h"')
  lines.push('#include "maque_api.h"')
  lines.push('')
  lines.push('#ifndef MQ_TARGET_KEY')
  lines.push('#  define MQ_TARGET_KEY "unknown"')
  lines.push('#endif')
  lines.push('#ifndef MQ_ENGINE_VERSION')
  lines.push('#  define MQ_ENGINE_VERSION "0.0.0"')
  lines.push('#endif')
  lines.push('')
  lines.push('namespace {')
  lines.push('')
  /* 值类型 thunk：C 平铺 float* ↔ C++ struct 值（guest 侧没有 C++ 类型）。 */
  for (const f of fields) {
    if (!f.hasValue) continue
    const ps = []
    if (f.fn.ctx) ps.push('void* ctx')
    for (const a of f.fn.args) ps.push(a.value ? `const float* ${a.name}` : `${apiCppType(a.type, false)} ${a.name}`)
    if (f.retValue) ps.push('float* out')
    /* 值参数 thunk 的返回类型必须与 guest 表里的函数指针一致：
     * retValue → void（结果经尾部 out），否则沿用 API 的标量返回类型。 */
    const thunkRet = f.retValue ? 'void' : (f.fn.returns === 'void' ? 'void' : apiCppType(f.fn.returns, true))
    lines.push(`${thunkRet} gapi_${f.ns}_${f.fn.name}(${ps.join(', ')}) {`)
    const callArgs = []
    if (f.fn.ctx) callArgs.push('ctx')
    for (const a of f.fn.args) {
      if (a.value) {
        const comps = []
        for (let k = 0; k < a.value.count; ++k) comps.push(`${a.name}[${k}]`)
        callArgs.push(`${a.value.cpp}{${comps.join(', ')}}`)
      } else {
        callArgs.push(a.name)
      }
    }
    const call = `${f.ns}::${f.fn.name}(${callArgs.join(', ')})`
    if (f.retValue) {
      lines.push(`    const ${f.retValue.cpp} r = ${call};`)
      f.retValue.flat.forEach((name, i) => lines.push(`    out[${i}] = r.${name};`))
    } else if (thunkRet !== 'void') {
      lines.push(`    return ${call};`)
    } else {
      lines.push(`    ${call};`)
    }
    lines.push('}')
    lines.push('')
  }
  lines.push('constexpr bool api_all_set(const mq_script_api_v1& a) {')
  lines.push('    return ' + fields.map((f) => `a.${f.field}`).join('\n        && ') + ';')
  lines.push('}')
  lines.push('')
  lines.push('constexpr mq_script_api_v1 kApi = {')
  lines.push('    { (uint32_t)sizeof(mq_script_api_v1), MQ_SCRIPT_API_VERSION },')
  lines.push('    MQ_SCRIPT_API_HASH,')
  lines.push('    MQ_TARGET_KEY,')
  lines.push('    MQ_ENGINE_VERSION,')
  for (const f of fields) lines.push(`    ${f.hasValue ? `&gapi_${f.ns}_${f.fn.name}` : `&${f.ns}::${f.fn.name}`},`)
  lines.push('};')
  lines.push('')
  lines.push('static_assert(api_all_set(kApi), "maque: API table has a null entry (schema/parser drift)");')
  lines.push('')
  lines.push('} // namespace')
  lines.push('')
  lines.push('extern "C" const mq_script_api_v1* mq_script_api_v1_get(void) { return &kApi; }')
  lines.push('')
  return lines.join('\n')
}

function sdkParamDecl(a) {
  if (a.value) return `${a.value.cpp} ${a.name}`
  if (a.type === 'string') return `std::string_view ${a.name}`
  if (a.type === 'bytes') return `mq_script_bytes_view ${a.name}`
  return `${a.type} ${a.name}`
}

function sdkReturnType(fn) {
  if (fn.retValue) return fn.retValue.cpp
  if (fn.returns === 'void') return 'void'
  if (fn.returns === 'string') return 'std::string'
  if (fn.returns === 'bytes') return 'Bytes'
  if (fn.returns === 'component') return 'mq_script_comp_ref'
  return fn.returns
}

function sdkMethodBody(fn, nsName) {
  const decls = []
  const args = []
  let si = 0
  let vi = 0
  if (fn.ctx) args.push('c.host_ctx()')
  for (const a of fn.args) {
    if (a.value) {
      const v = `_v${vi++}`
      decls.push(`const float ${v}[${a.value.count}] = { ${a.value.flat.map((f) => `${a.name}.${f}`).join(', ')} };`)
      args.push(v)
    } else if (a.type === 'string') {
      const v = `_s${si++}`
      decls.push(`const std::string ${v}(${a.name});`)
      args.push(`${v}.c_str()`)
    } else {
      args.push(a.name)
    }
  }
  let outParam = null
  if (fn.retValue) {
    outParam = '_out'
    decls.push(`float ${outParam}[${fn.retValue.count}] = { 0 };`)
    args.push(outParam)
  }
  const call = `c.api_ptr()->${nsName}_${fn.name}(${args.join(', ')})`
  let stmt
  if (fn.retValue) {
    stmt = `${call}; return ${fn.retValue.cpp}{ ${fn.retValue.flat.map((_, i) => `${outParam}[${i}]`).join(', ')} };`
  } else if (fn.returns === 'void') stmt = `${call};`
  else if (fn.returns === 'string') stmt = `return ::maque::detail::to_string(${call});`
  else if (fn.returns === 'bytes') stmt = `return Bytes(${call});`
  else stmt = `return ${call};`
  return { decls, stmt }
}

function genSdkProxy(ns, indent) {
  const lines = []
  const className = ns.name.charAt(0).toUpperCase() + ns.name.slice(1) + 'Api'
  lines.push(`${indent}struct ${className} {`)
  lines.push(`${indent}    Context& c;`)
  for (const fn of ns.apis || []) {
    const { decls, stmt } = sdkMethodBody(fn, ns.name)
    const params = fn.args.map(sdkParamDecl).join(', ')
    lines.push(`${indent}    ${sdkReturnType(fn)} ${fn.name}(${params}) const {`)
    for (const d of decls) lines.push(`${indent}        ${d}`)
    lines.push(`${indent}        ${stmt}`)
    lines.push(`${indent}    }`)
  }
  lines.push(`${indent}} ${ns.name}{*this};`)
  return lines
}

function genScriptSdkHeader(namespaces) {
  const cbs = []
  for (const ns of namespaces) for (const cb of ns.callbacks || []) cbs.push(cb)
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// C/C++ guest SDK: host API proxies + Script callback base (plans/26-cpp-scripts.md)')
  lines.push('#pragma once')
  lines.push('')
  lines.push('#include "maque_guest_api.h"')
  lines.push('#include "abi/script_guest.h"')
  /* 值类型（math.Vec3 等）的 C++ 定义来自生成类型头。 */
  if (apiUsesValueTypes(namespaces)) lines.push('#include "maque_types.h"')
  lines.push('')
  lines.push('#include <cstddef>')
  lines.push('#include <cstdio>')
  lines.push('#include <cstring>')
  lines.push('#include <exception>')
  lines.push('#include <memory>')
  lines.push('#include <string>')
  lines.push('#include <string_view>')
  lines.push('#include <type_traits>')
  lines.push('#include <utility>')
  lines.push('#include <vector>')
  lines.push('')
  lines.push('#ifndef MQ_TARGET_KEY')
  lines.push('#  define MQ_TARGET_KEY "unknown"')
  lines.push('#endif')
  lines.push('')
  lines.push('/* guest ABI 的前向声明由 abi/script_guest.h 给出；这里补完整定义。 */')
  lines.push('struct mq_script_guest { virtual ~mq_script_guest() = default; };')
  lines.push('struct mq_script_guest_instance { virtual ~mq_script_guest_instance() = default; };')
  lines.push('')
  lines.push('namespace maque {')
  lines.push('')
  lines.push('/* 二进制返回值 RAII：析构时调用 guest ABI 的 release（若有）。 */')
  lines.push('class Bytes {')
  lines.push('public:')
  lines.push('    Bytes() = default;')
  lines.push('    explicit Bytes(mq_script_bytes_result r) : r_(r) {}')
  lines.push('    Bytes(Bytes&& o) noexcept : r_(o.r_) { o.r_ = {}; }')
  lines.push('    Bytes& operator=(Bytes&& o) noexcept {')
  lines.push('        if (this != &o) { reset(); r_ = o.r_; o.r_ = {}; }')
  lines.push('        return *this;')
  lines.push('    }')
  lines.push('    Bytes(const Bytes&) = delete;')
  lines.push('    Bytes& operator=(const Bytes&) = delete;')
  lines.push('    ~Bytes() { reset(); }')
  lines.push('    const void* data() const { return r_.data; }')
  lines.push('    std::size_t size() const { return r_.size; }')
  lines.push('    explicit operator bool() const { return r_.data != nullptr || r_.size == 0; }')
  lines.push('private:')
  lines.push('    void reset() {')
  lines.push('        if (r_.release) r_.release(r_.release_user, r_.data);')
  lines.push('        r_ = {};')
  lines.push('    }')
  lines.push('    mq_script_bytes_result r_{};')
  lines.push('};')
  lines.push('')
  lines.push('namespace detail {')
  lines.push('inline std::string to_string(const char* s) { return s ? std::string(s) : std::string(); }')
  lines.push('inline void write_err(char* err, int cap, const char* msg) {')
  lines.push('    if (!err || cap <= 0) return;')
  lines.push('    std::snprintf(err, (size_t)cap, "%s", msg ? msg : "");')
  lines.push('}')
  lines.push('} // namespace detail')
  lines.push('')
  lines.push('/* Context：api 表 + 宿主上下文 + 挂载点信息；各命名空间以成员代理暴露。 */')
  lines.push('class Context {')
  lines.push('private:')
  lines.push('    const mq_script_api_v1* api_ = nullptr;')
  lines.push('    void* host_ = nullptr;')
  lines.push('    int node_ = -1;')
  lines.push('    int scene_ = 0;')
  lines.push('    std::string module_key_;')
  lines.push('public:')
  lines.push('    void bind(const mq_script_api_v1* api, void* host, const mq_script_guest_mount* mount) {')
  lines.push('        api_ = api; host_ = host;')
  lines.push('        node_ = mount ? mount->node : -1;')
  lines.push('        scene_ = mount ? mount->scene : 0;')
  lines.push('        module_key_ = (mount && mount->module_key) ? mount->module_key : "";')
  lines.push('    }')
  lines.push('    const mq_script_api_v1* api_ptr() const { return api_; }')
  lines.push('    void* host_ctx() const { return host_; }')
  lines.push('    int node() const { return node_; }')
  lines.push('    int scene() const { return scene_; }')
  lines.push('    std::string_view module_key() const { return module_key_; }')
  lines.push('')
  for (const ns of namespaces) {
    if (!ns.apis || !ns.apis.length) continue
    lines.push(...genSdkProxy(ns, '    '))
    lines.push('')
  }
  lines.push('};')
  lines.push('')
  lines.push('/* Script：回调基类；回调参数统一用 double（与总线的 double 载荷一致）。 */')
  lines.push('class Script : public Context {')
  lines.push('public:')
  lines.push('    virtual ~Script() = default;')
  for (const cb of cbs) {
    const params = cb.args.map((a) => (a.type === 'string' ? `std::string_view ${a.name}` : `double ${a.name}`)).join(', ')
    lines.push(`    virtual void ${cb.name}(${params}) {}`)
  }
  lines.push('')
  lines.push('    int invoke(const char* fn, int nnum, const double* nums, const char* text, double* ret) {')
  lines.push('        (void)ret;')
  lines.push('        if (!fn) return 1;')
  for (const cb of cbs) {
    const numeric = cb.args.filter((a) => a.type !== 'string')
    const args = []
    let ni = 0
    for (const a of cb.args) {
      if (a.type === 'string') args.push('(text ? std::string_view(text) : std::string_view())')
      else args.push(`nums[${ni++}]`)
    }
    const guards = []
    if (numeric.length) {
      guards.push(`if (nnum < ${numeric.length} || !nums) return 2;`)
    }
    lines.push(`        if (std::strcmp(fn, "${cb.name}") == 0) { ${guards.join(' ')}${guards.length ? ' ' : ''}${cb.name}(${args.join(', ')}); return 0; }`)
  }
  lines.push('        return 1;')
  lines.push('    }')
  lines.push('')
  lines.push('    int has(const char* fn) const {')
  lines.push('        if (!fn) return 0;')
  lines.push('        static const char* const kNames[] = {')
  for (const cb of cbs) lines.push(`            "${cb.name}",`)
  lines.push('        };')
  lines.push('        for (const char* n : kNames) if (std::strcmp(fn, n) == 0) return 1;')
  lines.push('        return 0;')
  lines.push('    }')
  lines.push('};')
  lines.push('')
  lines.push('} // namespace maque')
  lines.push('')
  lines.push('namespace maque::detail {')
  lines.push('')
  lines.push('template <class T> struct Instance final : mq_script_guest_instance {')
  lines.push('    mq_script_guest* owner = nullptr;')
  lines.push('    std::unique_ptr<T> script;')
  lines.push('};')
  lines.push('')
  lines.push('template <class T> struct Guest final : mq_script_guest {')
  lines.push('    const mq_script_api_v1* api = nullptr;')
  lines.push('    void* host = nullptr;')
  lines.push('    std::vector<std::unique_ptr<Instance<T>>> instances;')
  lines.push('};')
  lines.push('')
  lines.push('template <class T>')
  lines.push('mq_script_guest* guest_create(const mq_script_api_v1* api, void* host, char* err, int cap) {')
  lines.push('    static_assert(std::is_base_of<Script, T>::value, "MAQUE_SCRIPT class must derive from maque::Script");')
  lines.push('    if (!api) { write_err(err, cap, "native guest: null API table"); return nullptr; }')
  lines.push('    if (api->header.abi_version != MQ_SCRIPT_API_VERSION) {')
  lines.push('        write_err(err, cap, "native guest: API version mismatch");')
  lines.push('        return nullptr;')
  lines.push('    }')
  lines.push('    if (api->header.struct_size < (uint32_t)sizeof(mq_script_api_v1)) {')
  lines.push('        write_err(err, cap, "native guest: API table too small (engine is older)");')
  lines.push('        return nullptr;')
  lines.push('    }')
  lines.push('    if (api->api_hash != MQ_SCRIPT_API_HASH) {')
  lines.push('        char msg[192];')
  lines.push('        std::snprintf(msg, sizeof msg, "native guest: API hash mismatch (guest 0x%08x, host 0x%08x)",')
  lines.push('                      (unsigned)MQ_SCRIPT_API_HASH, (unsigned)api->api_hash);')
  lines.push('        write_err(err, cap, msg);')
  lines.push('        return nullptr;')
  lines.push('    }')
  lines.push('    if (!api->target || std::strcmp(api->target, MQ_TARGET_KEY) != 0) {')
  lines.push('        char msg[192];')
  lines.push('        std::snprintf(msg, sizeof msg, "native guest: target mismatch (guest %s, host %s)",')
  lines.push('                      MQ_TARGET_KEY, api->target ? api->target : "?");')
  lines.push('        write_err(err, cap, msg);')
  lines.push('        return nullptr;')
  lines.push('    }')
  lines.push('    try {')
  lines.push('        auto* g = new Guest<T>();')
  lines.push('        g->api = api;')
  lines.push('        g->host = host;')
  lines.push('        return g;')
  lines.push('    } catch (const std::exception& e) {')
  lines.push('        write_err(err, cap, e.what());')
  lines.push('        return nullptr;')
  lines.push('    } catch (...) {')
  lines.push('        write_err(err, cap, "native guest: create failed");')
  lines.push('        return nullptr;')
  lines.push('    }')
  lines.push('}')
  lines.push('')
  lines.push('template <class T>')
  lines.push('void guest_destroy(mq_script_guest* base) {')
  lines.push('    try { delete static_cast<Guest<T>*>(base); } catch (...) {}')
  lines.push('}')
  lines.push('')
  lines.push('template <class T>')
  lines.push('mq_script_guest_instance* guest_instantiate(mq_script_guest* base,')
  lines.push('                                             const mq_script_guest_mount* mount, char* err, int cap) {')
  lines.push('    auto* g = static_cast<Guest<T>*>(base);')
  lines.push('    if (!g) { write_err(err, cap, "native guest: null module"); return nullptr; }')
  lines.push('    try {')
  lines.push('        auto inst = std::make_unique<Instance<T>>();')
  lines.push('        inst->owner = base;')
  lines.push('        inst->script = std::make_unique<T>();')
  lines.push('        inst->script->bind(g->api, g->host, mount);')
  lines.push('        auto* p = inst.get();')
  lines.push('        g->instances.push_back(std::move(inst));')
  lines.push('        return p;')
  lines.push('    } catch (const std::exception& e) {')
  lines.push('        write_err(err, cap, e.what());')
  lines.push('        return nullptr;')
  lines.push('    } catch (...) {')
  lines.push('        write_err(err, cap, "native guest: instantiate failed");')
  lines.push('        return nullptr;')
  lines.push('    }')
  lines.push('}')
  lines.push('')
  lines.push('template <class T>')
  lines.push('void guest_instance_destroy(mq_script_guest_instance* base) {')
  lines.push('    auto* inst = static_cast<Instance<T>*>(base);')
  lines.push('    if (!inst) return;')
  lines.push('    auto* g = static_cast<Guest<T>*>(inst->owner);')
  lines.push('    if (!g) { delete inst; return; }')
  lines.push('    for (auto it = g->instances.begin(); it != g->instances.end(); ++it) {')
  lines.push('        if (it->get() == inst) { g->instances.erase(it); return; }')
  lines.push('    }')
  lines.push('}')
  lines.push('')
  lines.push('template <class T>')
  lines.push('int guest_instance_has(mq_script_guest_instance* base, const char* fn) {')
  lines.push('    auto* inst = static_cast<Instance<T>*>(base);')
  lines.push('    return (inst && inst->script) ? inst->script->has(fn) : 0;')
  lines.push('}')
  lines.push('')
  lines.push('template <class T>')
  lines.push('int guest_instance_call(mq_script_guest_instance* base, const char* fn, int nnum,')
  lines.push('                        const double* nums, const char* text, double* ret, char* err, int cap) {')
  lines.push('    auto* inst = static_cast<Instance<T>*>(base);')
  lines.push('    if (!inst || !inst->script) { write_err(err, cap, "native guest: null instance"); return 2; }')
  lines.push('    try {')
  lines.push('        return inst->script->invoke(fn, nnum, nums, text, ret);')
  lines.push('    } catch (const std::exception& e) {')
  lines.push('        write_err(err, cap, e.what());')
  lines.push('        return 2;')
  lines.push('    } catch (...) {')
  lines.push('        write_err(err, cap, "native guest: unknown C++ exception");')
  lines.push('        return 2;')
  lines.push('    }')
  lines.push('}')
  lines.push('')
  lines.push('template <class T>')
  lines.push('void* guest_query(const char* name, uint32_t min_version) {')
  lines.push('    if (!name || std::strcmp(name, MQ_SCRIPT_GUEST_IFACE_NAME) != 0) return nullptr;')
  lines.push('    if (min_version > MQ_SCRIPT_GUEST_ABI_VERSION) return nullptr;')
  lines.push('    static const mq_script_guest_vt vt = {')
  lines.push('        { (uint32_t)sizeof(mq_script_guest_vt), MQ_SCRIPT_GUEST_ABI_VERSION },')
  lines.push('        &guest_create<T>,')
  lines.push('        &guest_destroy<T>,')
  lines.push('        &guest_instantiate<T>,')
  lines.push('        &guest_instance_destroy<T>,')
  lines.push('        &guest_instance_has<T>,')
  lines.push('        &guest_instance_call<T>,')
  lines.push('    };')
  lines.push('    return const_cast<mq_script_guest_vt*>(&vt);')
  lines.push('}')
  lines.push('')
  lines.push('} // namespace maque::detail')
  lines.push('')
  lines.push('/* 一个 .so 一个脚本类；P0 单类。 */')
  lines.push('#define MAQUE_SCRIPT(Class) \\')
  lines.push('    extern "C" MQ_MODULE_EXPORT void* mq_module_query(const char* name, uint32_t min_version) { \\')
  lines.push('        return ::maque::detail::guest_query<Class>(name, min_version); \\')
  lines.push('    }')
  lines.push('')
  lines.push('/* 静态注册：每个 guest 生成唯一符号，避免多个 guest 重复定义 mq_module_query。 */')
  lines.push('#define MAQUE_SCRIPT_STATIC(Class, Id) \\')
  lines.push('    extern "C" const mq_script_guest_vt* mq_guest_vt_##Id(void) { \\')
  lines.push('        return static_cast<const mq_script_guest_vt*>( \\')
  lines.push('            ::maque::detail::guest_query<Class>(MQ_SCRIPT_GUEST_IFACE_NAME, MQ_SCRIPT_GUEST_ABI_VERSION)); \\')
  lines.push('    }')
  lines.push('')
  return lines.join('\n')
}

/* 控制平面方法：声明头（引擎实现语义）+ 注册表（替代手写 mq_control_register）
 * + 类型化 MCP inputSchema（docs/11 §3、docs/21 §6.3）。 */
function controlSym(method) {
  return `mq_control_${String(method).replace(/[^A-Za-z0-9]/g, '_')}`
}
function jsonTypeFor(t) {
  switch (t) {
    case 'float': case 'double': case 'int8_t': case 'uint8_t': case 'int16_t': case 'uint16_t':
    case 'int32_t': case 'uint32_t': case 'int64_t': case 'uint64_t':
      return 'number'
    case 'bool': return 'boolean'
    case 'string': return 'string'
    case 'json': return 'object'
    default: return 'string'
  }
}
/* 绑定入口契约（docs/21 §3）：mq_bind_generated 的声明由生成器拥有，
 * 避免手写头与生成绑定签名漂移。 */
function genBindHeader() {
  return [
    '// Generated by parser.js -- DO NOT EDIT',
    '// Script binding entry points (from schema/ api_list & class_list)',
    '#pragma once',
    '',
    '#include "core/script/mq_script.h"',
    '',
    '#ifdef __cplusplus',
    'extern "C" {',
    '#endif',
    '',
    '/* 把 api_list 声明的全部 <ns>.<fn> 注册进脚本 VM；ctx 为宿主实例上下文。 */',
    'void mq_bind_generated(mq_script_vm* vm, void* ctx);',
    '',
    '/* 把 schema class_list 生成的全部组件/结构 getter/setter、枚举与值构造器绑定到脚本 VM。 */',
    'void mq_bind_components(mq_script_vm* vm, const mq_script_comp_host* host);',
    '',
    '#ifdef __cplusplus',
    '}',
    '#endif',
    '',
  ].join('\n')
}

function genControlHeader(namespaces) {
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Control-plane method handlers (from schema/ control_list)')
  lines.push('//')
  lines.push('// 契约（docs/11 §3、docs/21）：方法名/参数/返回形态只在此声明一次；')
  lines.push('// 引擎只实现 mq_control_<method> 的语义，注册与 MCP schema 由生成代码完成。')
  lines.push('#pragma once')
  lines.push('')
  lines.push('#include <stddef.h>')
  lines.push('#include "core/control/mq_control.h"')
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('extern "C" {')
  lines.push('#endif')
  lines.push('')
  for (const ns of namespaces) {
    for (const c of ns.controls || []) {
      lines.push(`/* ${c.method}(${c.args.map((a) => a.name + ': ' + a.type).join(', ')}) */`)
      lines.push(`int ${controlSym(c.method)}(void* user, const mq_json* params, char* out, size_t out_cap);`)
    }
  }
  lines.push('')
  lines.push('/* 注册全部控制面方法（runtime 调用；不再手写 mq_control_register）。 */')
  lines.push('void mq_control_register_generated(mq_control* c, void* user);')
  lines.push('/* 生成的方法名列表（JSON 数组，含类型化 inputSchema），供 MCP tools/list 使用。 */')
  lines.push('const char* mq_control_tools_json(void);')
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('}')
  lines.push('#endif')
  lines.push('')
  return lines.join('\n')
}
function genControlSource(namespaces) {
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Control-plane registration + typed MCP tool schema (from control_list)')
  lines.push('#include "maque_control.h"')
  lines.push('')
  lines.push('#include <cstdio>')
  lines.push('#include <cstring>')
  lines.push('')
  lines.push('namespace {')
  lines.push('struct Entry { const char* method; mq_control_handler fn; };')
  for (const ns of namespaces) {
    for (const c of ns.controls || []) {
      lines.push(`int tramp_${controlSym(c.method)}(void* user, const char*, const mq_json* params, char* out, size_t cap) {`)
      lines.push(`  return ${controlSym(c.method)}(user, params, out, cap);`)
      lines.push('}')
    }
  }
  lines.push('} // namespace')
  lines.push('')
  lines.push('static const Entry kEntries[] = {')
  for (const ns of namespaces) {
    for (const c of ns.controls || []) {
      lines.push(`  { "${c.method}", tramp_${controlSym(c.method)} },`)
    }
  }
  lines.push('};')
  lines.push('')
  lines.push('// 权限判定单一真相（D2）：变更类方法由 control_list 的 mutating 标记决定')
  lines.push('static const char* kMutating[] = {')
  for (const ns of namespaces) {
    for (const c of ns.controls || []) {
      if (c.mutating) lines.push(`  "${c.method}",`)
    }
  }
  lines.push('};')
  lines.push('')
  lines.push('extern "C" int mq_control_is_mutating(const char* method) {')
  lines.push('  if (!method) return 0;')
  lines.push('  for (const char* m : kMutating) if (std::strcmp(m, method) == 0) return 1;')
  lines.push('  return 0;')
  lines.push('}')
  lines.push('')
  lines.push('extern "C" void mq_control_register_generated(mq_control* c, void* user) {')
  lines.push('  if (!c) return;')
  lines.push('  for (const Entry& e : kEntries) mq_control_register(c, e.method, e.fn, user);')
  lines.push('}')
  lines.push('')
  lines.push('extern "C" const char* mq_control_tools_json(void) {')
  /* MCP 工具表：JSON 含大量引号 → 以 C++ 原始字符串字面量输出（避免转义地狱）。 */
  const tools = []
  for (const ns of namespaces) {
    for (const c of ns.controls || []) {
      const props = c.args.map((a) => `"${a.name}":{"type":"${jsonTypeFor(a.type)}"}`).join(',')
      tools.push(`{"name":"${c.method}","description":"maque ${c.ns} domain method",` +
                 `"inputSchema":{"type":"object","properties":{${props}},"additionalProperties":false}}`)
    }
  }
  /* 必须单行：控制面 stdio 传输按行分隔 JSON-RPC（docs/11 §2）。 */
  lines.push(`  static const char* kJson = R\"MQTOOLS([${tools.join(',')}])MQTOOLS\";`)
  lines.push('  return kJson;')
  lines.push('}')
  lines.push('')
  return lines.join('\n')
}
/* 脚本事件回调：名字 + 参数个数 + 输入事件映射（docs/14 §4、docs/19 §8）。 */
function genEventsHeader(namespaces) {
  const cbs = []
  for (const ns of namespaces) for (const cb of ns.callbacks || []) cbs.push(cb)
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Script event callbacks (from schema/ callbacks)')
  lines.push('#pragma once')
  lines.push('')
  lines.push('#include <stdint.h>')
  lines.push('#include "core/script/mq_script.h"')
  lines.push('#include "core/input/mq_input.h"   // 输入事件枚举（回调 on: 映射用）')
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('extern "C" {')
  lines.push('#endif')
  lines.push('')
  lines.push('typedef enum mq_event_kind {')
  cbs.forEach((cb, i) => lines.push(`  MQ_EVENT_${cb.name.toUpperCase()} = ${i},`))
  lines.push(`  MQ_EVENT_COUNT = ${cbs.length}`)
  lines.push('} mq_event_kind;')
  lines.push('')
  lines.push('typedef struct mq_event_desc { const char* name; uint32_t argc; } mq_event_desc;')
  lines.push('const mq_event_desc* mq_event_table(uint32_t* out_count);')
  lines.push('/* 输入事件类型（mq_input_event_type 值）→ 回调 kind；无对应回调返回 -1。 */')
  lines.push('int mq_event_for_input(uint32_t input_event_type);')
  lines.push('/* 按声明派发：数值参数依序取 a/b/c，字符串参数取 text；未定义的回调被跳过。成功 0。 */')
  lines.push('int mq_event_dispatch(mq_script_vm* vm, int kind, double a, double b, double c, const char* text);')
  lines.push('')
  lines.push('#ifdef __cplusplus')
  lines.push('}')
  lines.push('#endif')
  lines.push('')
  return lines.join('\n')
}
function genEventsSource(namespaces) {
  const cbs = []
  for (const ns of namespaces) for (const cb of ns.callbacks || []) cbs.push(cb)
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push('// Script event routing (from callbacks)')
  lines.push('#include "maque_events.h"')
  lines.push('')
  lines.push('#include <cstring>')
  lines.push('')
  lines.push('static const mq_event_desc kEvents[] = {')
  for (const cb of cbs) lines.push(`  { "${cb.name}", ${cb.args.length}u },`)
  lines.push('};')
  lines.push('')
  lines.push('extern "C" const mq_event_desc* mq_event_table(uint32_t* out_count) {')
  lines.push(`  if (out_count) *out_count = ${cbs.length}u;`)
  lines.push('  return kEvents;')
  lines.push('}')
  lines.push('')
  lines.push('extern "C" int mq_event_for_input(uint32_t t) {')
  lines.push('  switch (t) {')
  const INPUT_TYPES = {
    pointer_down: 'MQ_INPUT_POINTER_DOWN', pointer_up: 'MQ_INPUT_POINTER_UP',
    pointer_move: 'MQ_INPUT_POINTER_MOVE', pointer_wheel: 'MQ_INPUT_POINTER_WHEEL',
    click: 'MQ_INPUT_CLICK', key_down: 'MQ_INPUT_KEY_DOWN', key_up: 'MQ_INPUT_KEY_UP',
    text: 'MQ_INPUT_TEXT', pointer_cancel: 'MQ_INPUT_POINTER_CANCEL',
  }
  for (const cb of cbs) {
    if (!cb.on) continue
    const macro = INPUT_TYPES[cb.on]
    if (!macro) throw new SchemaError(`callback "${cb.name}" has unknown on: ${cb.on}`)
    lines.push(`    case ${macro}: return MQ_EVENT_${cb.name.toUpperCase()};`)
  }
  lines.push('    default: return -1;')
  lines.push('  }')
  lines.push('}')
  lines.push('')
  /* 每个回调按声明的参数类型生成精确调用（DSL 是唯一真相，不再按 argc 猜测）。 */
  lines.push('extern "C" int mq_event_dispatch(mq_script_vm* vm, int kind, double a, double b, double c, const char* text) {')
  lines.push('  if (!vm || kind < 0 || kind >= (int)MQ_EVENT_COUNT) return 1;')
  lines.push('  switch (kind) {')
  cbs.forEach((cb, i) => {
    const nums = cb.args.filter((x) => x.type !== 'string')
    const hasStr = cb.args.some((x) => x.type === 'string')
    const undef = `MQ_EVENT_${cb.name.toUpperCase()}`
    lines.push(`    case ${undef}: {`)
    lines.push(`      if (!mq_script_has(vm, "${cb.name}")) return 0;   // 脚本未定义 → 跳过`)
    const argv = ['a', 'b', 'c'].slice(0, nums.length)
    if (hasStr) {
      lines.push(`      return mq_script_call${nums.length}s(vm, "${cb.name}", ${argv.join(', ') || '0.0'}, text ? text : "", nullptr);`)
    } else {
      lines.push(`      return mq_script_call${nums.length}(vm, "${cb.name}"${argv.length ? ', ' + argv.join(', ') : ''}, nullptr);`)
    }
    lines.push('    }')
  })
  lines.push('    default: return 1;')
  lines.push('  }')
  lines.push('}')

  return lines.join('\n')
}

/* 模块 C ABI 头（docs/02「跨模块只暴露 C ABI」、docs/21「声明一次」）：
 * 生成的 <module>.h 与原手写头等价，原头退化为 #include shim（路径不变，消费者无需改动）。 */
/* C 声明符：把「类型 + 名字」渲染成合法 C 声明。
 * 支持 指针数组 `char(*)[256]` → `char (*name)[256]`、函数指针 `ret (*)(args)` → `ret (*name)(args)`、
 * 数组 `T[N]` → `T name[N]`、其余 `T name`。 */
function cDecl(type, name) {
  const ptrArr = type.match(/^(.+?)\(\*\)(\[[^\]]*\])$/)
  if (ptrArr) return `${ptrArr[1]} (*${name})${ptrArr[2]}`
  if (type.includes('(*)')) return type.replace('(*)', `(*${name})`)
  const arr = type.match(/^(.*)\[([^\]]*)\]$/)
  if (arr) return `${arr[1]} ${name}[${arr[2]}]`
  return `${type} ${name}`
}

function genModuleAbi(mod) {
  const up = mod.module.toUpperCase()
  const lines = []
  lines.push('// Generated by parser.js -- DO NOT EDIT')
  lines.push(`// ${mod.abiName} C ABI v${mod.version}（跨模块仅 C ABI + 版本化，docs/02）`)
  if (mod.summary) lines.push(`// ${mod.summary}`)
  lines.push('#pragma once')
  lines.push('')
  for (const inc of mod.includes) lines.push(`#include ${inc}`)
  lines.push('')
  lines.push(`#define MQ_${up}_ABI_VERSION ${mod.version}u`)
  lines.push(`#define MQ_${up}_IFACE_NAME "${mod.abiName}.v${mod.version}"`)
  lines.push(`#define MQ_${up}_ABI_NAME "${mod.abiName}"`)
  lines.push('')
  const cxx = mod.language === 'cxx'
  if (cxx) {
    if (mod.nameSpace) lines.push(`namespace ${mod.nameSpace} {`)
  } else {
    lines.push('#ifdef __cplusplus')
    lines.push('extern "C" {')
    lines.push('#endif')
  }
  lines.push('')
  /* ① 前向声明：不透明句柄 + 全部结构体（避免 typedef/字段的前向引用顺序问题） */
  const fwd = [...mod.opaque, ...mod.structs.map((st) => st.name)]
  for (const o of fwd) lines.push(`typedef struct ${o} ${o};`)
  if (fwd.length) lines.push('')
  for (const e of mod.enums) {
    if (e.doc) lines.push(`/* ${e.doc} */`)
    lines.push(e.name ? `typedef enum ${e.name} {` : 'enum {')
    e.values.forEach((v, i) => {
      const comma = i + 1 < e.values.length ? ',' : ''
      lines.push(`    ${v.name} = ${v.value}${comma}${v.doc ? '   /* ' + v.doc + ' */' : ''}`)
    })
    lines.push(e.name ? `} ${e.name};` : '};')
    lines.push('')
  }
  for (const st of mod.structs) {
    if (st.doc) lines.push(`/* ${st.doc} */`)
    lines.push(`typedef struct ${st.name} {`)
    for (const f of st.fields) {
      /* 三种 C 声明形态：函数指针 `ret (*)(args)` → `ret (*name)(args)`；
       * 数组 `T[N]` → `T name[N]`；其余 `T name`。 */
      lines.push(`    ${cDecl(f.type, f.name)};${f.doc ? '   /* ' + f.doc + ' */' : ''}`)
    }
    lines.push(`} ${st.name};`)
    lines.push('')
  }
  for (const k of mod.consts) {
    if (k.doc) lines.push(`/* ${k.doc} */`)
    lines.push(`constexpr ${k.type} ${k.name} = ${k.value};`)
  }
  if (mod.consts.length) lines.push('')
  /* ④ 函数指针等类型别名（结构体已定义完毕） */
  for (const td of mod.typedefs) {
    lines.push(`typedef ${cDecl(td.type, td.name)};`)
  }
  if (mod.typedefs.length) lines.push('')
  /* ⑤ 宏 */
  if (mod.code) {
    for (const ln of mod.code.split('\n')) lines.push(ln)
    lines.push('')
  }
  for (const mc of mod.macros) {
    if (mc.doc) lines.push(`/* ${mc.doc} */`)
    if (mc.raw) {
      for (const ln of mc.raw.split('\n')) lines.push(ln)
    } else if (mc.valueCxx) {
      lines.push('#ifdef __cplusplus')
      lines.push(`#define ${mc.name} ${mc.valueCxx}`)
      lines.push('#else')
      lines.push(`#define ${mc.name} ${mc.value}`)
      lines.push('#endif')
    } else {
      lines.push(`#define ${mc.name} ${mc.value}`)
    }
  }
  if (mod.macros.length) lines.push('')
  for (const f of mod.fns) {
    if (f.doc) lines.push(`/* ${f.doc} */`)
    const args = f.args.length ? f.args.map((a) => cDecl(a.type, a.name)).join(', ') : 'void'
    lines.push(`${f.returns} ${f.name}(${args});`)
  }
  lines.push('')
  if (cxx) {
    if (mod.nameSpace) lines.push(`} // namespace ${mod.nameSpace}`)
  } else {
    lines.push('#ifdef __cplusplus')
    lines.push('}')
    lines.push('#endif')
  }
  lines.push('')
  return lines.join('\n')
}


/* ---------------------------------------------------------------------------
 * 文档生成（docs/21 §6.5：从声明生成参考文档）
 *   API.md    —— 脚本 API / 控制面方法 / 事件回调 / 插件接口 / 模块 C ABI
 *   TYPES.md  —— 数据类型（字段、默认值、attrs、role）
 * 生成物随 codegen 一起产出；`tools/gen_api_docs.sh` 会同步一份到 docs/api/ 供阅读。
 * ------------------------------------------------------------------------- */
function mdEsc(v) {
  return String(v === undefined || v === null ? '' : v).replace(/\|/g, '\\|')
}
function roleNames(t) {
  return (t.roles || []).join(', ')
}
function attrsStr(attrs) {
  const keys = Object.keys(attrs || {})
  if (!keys.length) return ''
  return keys.map((k) => {
    const v = attrs[k]
    return v === true ? k : `${k}: ${v}`
  }).join(', ')
}

function genApiDoc(namespaces, interfaces) {
  const L = []
  let apiCount = 0, ctrlCount = 0, cbCount = 0, modCount = 0
  for (const ns of namespaces) {
    apiCount += (ns.apis || []).length
    ctrlCount += (ns.controls || []).length
    cbCount += (ns.callbacks || []).length
    if (ns.moduleAbi) modCount++
  }
  L.push('# maque API 参考（自动生成）')
  L.push('')
  L.push('> ⚠️ 本文件由 `modules/core/data/parser.js` 从 `schema/`（**唯一真相**）生成，**请勿手工编辑**。')
  L.push('> 重新生成：`cmake --build build --target maque_codegen`，再运行 `tools/gen_api_docs.sh` 同步到 `docs/api/`。')
  L.push('')
  L.push(`统计：脚本 API **${apiCount}** 个 · 控制面方法 **${ctrlCount}** 个 · 事件回调 **${cbCount}** 个 · 模块 C ABI **${modCount}** 个 · 插件接口 **${interfaces.length}** 个。`)
  L.push('')
  L.push('## 目录')
  L.push('')
  L.push('1. [脚本 API（api_list）](#1-脚本-apiapilist)')
  L.push('2. [控制面方法（control_list，AI/MCP）](#2-控制面方法control_listaimcp)')
  L.push('3. [脚本事件回调（callbacks）](#3-脚本事件回调callbacks)')
  L.push('4. [插件接口（interface → C vtable）](#4-插件接口interface--c-vtable)')
  L.push('5. [模块 C ABI（module_abi）](#5-模块-c-abimodule_abi)')
  L.push('6. [数据类型与组件](TYPES.md)')
  L.push('')

  /* 1. 脚本 API */
  L.push('## 1. 脚本 API（api_list）')
  L.push('')
  L.push('脚本里直接调用（`host` 命名空间为全局函数，无前缀；其余为 `<ns>.<fn>`）。')
  L.push('`ctx` = 首参注入引擎实例（脚本不可见）。')
  L.push('')
  for (const ns of namespaces) {
    if (!(ns.apis || []).length) continue
    const src = ns.source ? ` · \`${ns.source}\`` : ''
    L.push(`### ${ns.name}${ns.global ? '（全局，无前缀）' : ''}${src}`)
    L.push('')
    L.push('| 函数 | 参数 | 返回 | 说明 |')
    L.push('|------|------|------|------|')
    for (const a of ns.apis) {
      const name = ns.global ? a.name : `${ns.name}.${a.name}`
      const args = a.args.map((x) => `${x.name}: ${x.type}`).join(', ')
      const noteParts = []
      if (a.manual) noteParts.push(`MANUAL → \`${a.manual}\``)
      if (a.ctx) noteParts.push('ctx')
      if (a.doc) noteParts.push(a.doc)
      const note = noteParts.join(' · ')
      L.push(`| \`${name}\` | ${mdEsc(args) || '—'} | ${mdEsc(a.returns)} | ${note} |`)
    }
    L.push('')
  }

  /* 2. 控制面方法 */
  L.push('## 2. 控制面方法（control_list，AI/MCP）')
  L.push('')
  L.push('JSON-RPC（`{"jsonrpc":"2.0","id":N,"method":"<方法>","params":{…}}`）；')
  L.push('同一份声明还生成 MCP `tools/list`（含类型化 `inputSchema`）。')
  L.push('')
  L.push('| 方法 | 参数 | MCP 类型 |')
  L.push('|------|------|----------|')
  for (const ns of namespaces) {
    for (const c of ns.controls || []) {
      const args = c.args.map((x) => `${x.name}: ${x.type}`).join(', ')
      const types = c.args.map((x) => jsonTypeFor(x.type)).join(', ')
      L.push(`| \`${c.method}\` | ${mdEsc(args) || '—'} | ${types || '—'} |`)
    }
  }
  L.push('')

  /* 3. 回调 */
  L.push('## 3. 脚本事件回调（callbacks）')
  L.push('')
  L.push('引擎按名字调用脚本里的全局函数；`触发` 列为对应输入事件（无则非输入触发）。')
  L.push('')
  L.push('| 回调 | 参数 | 触发 |')
  L.push('|------|------|------|')
  for (const ns of namespaces) {
    for (const cb of ns.callbacks || []) {
      const args = cb.args.map((x) => `${x.name}: ${x.type}`).join(', ')
      L.push(`| \`${cb.name}\` | ${mdEsc(args) || '—'} | ${mdEsc(cb.on) || '—'} |`)
    }
  }
  L.push('')

  /* 4. 插件接口 */
  L.push('## 4. 插件接口（interface → C vtable）')
  L.push('')
  L.push('跨 `.so` 的唯一函数表；宿主经 `maque::module`(dlopen) 加载并校验版本/结构大小。')
  L.push('')
  for (const it of interfaces) {
    L.push(`### ${it.name} v${it.version} — \`${it.apiName}\``)
    L.push('')
    if ((it.records || []).length) {
      L.push('记录（POD）：')
      L.push('')
      for (const rec of it.records) {
        L.push(`- \`${rec.name}\`：${rec.fields.map((f) => `${f.name}: ${f.type}`).join(', ')}`)
      }
      L.push('')
    }
    L.push('| 方法 | 参数 | 返回 |')
    L.push('|------|------|------|')
    for (const m of it.methods) {
      const args = m.args.map((a) => `${a.name}: ${a.type}`).join(', ')
      L.push(`| \`${m.fn}\` | ${mdEsc(args) || '—'} | ${mdEsc(m.returns)} |`)
    }
    L.push('')
  }

  /* 5. 模块 C ABI */
  L.push('## 5. 模块 C ABI（module_abi）')
  L.push('')
  L.push('每模块的公开 C 头由 DSL 生成（原手写头是 `#include "abi/<mod>.h"` shim）；')
  L.push('`language: cxx` 的模块生成命名空间声明。')
  L.push('')
  for (const ns of namespaces) {
    const m = ns.moduleAbi
    if (!m) continue
    L.push(`### ${m.module} — \`${m.abiName}\` v${m.version}${m.language === 'cxx' ? '（C++）' : ''}`)
    L.push('')
    L.push(`头文件：\`build/modules/core/data/generated/abi/${m.module}.h\` · 宏：\`MQ_${m.module.toUpperCase()}_ABI_VERSION\` / \`_IFACE_NAME\``)
    L.push('')
    if (m.summary) { L.push(`${m.summary}`); L.push('') }
    if ((m.enums || []).length) {
      L.push('枚举：')
      L.push('')
      for (const e of m.enums) {
        L.push(`- ${e.name ? `\`${e.name}\`` : '(匿名)'}：${e.values.map((v) => `${v.name}=${v.value}`).join(', ')}`)
      }
      L.push('')
    }
    if ((m.structs || []).length) {
      L.push('结构体：')
      L.push('')
      for (const st of m.structs) {
        L.push(`- \`${st.name}\`：${st.fields.map((f) => `${f.name}: ${f.type}`).join(', ')}`)
      }
      L.push('')
    }
    L.push('| 函数 | 返回 | 参数 |')
    L.push('|------|------|------|')
    for (const f of m.fns) {
      const args = f.args.map((a) => `${a.name}: ${a.type}`).join(', ')
      L.push(`| \`${f.name}\` | ${mdEsc(f.returns)} | ${mdEsc(args) || '—'} |`)
    }
    L.push('')
  }
  return L.join('\n')
}

function genTypeDoc(namespaces) {
  const L = []
  const types = sortedTypes(namespaces)
  L.push('# maque 数据类型参考（自动生成）')
  L.push('')
  L.push('> ⚠️ 由 `modules/core/data/parser.js` 从 `schema/` 生成，**请勿手工编辑**。')
  L.push('> 这些类型同时生成 C++ 头（`maque_types.h`）与 C ABI 描述符（`maque_desc.*`）；`role` 表示引擎会通用处理该组件的语义。')
  L.push('')
  L.push(`共 **${types.length}** 个类型。字段格式：\`名称: 类型 = 默认值 (attrs)\`。`)
  L.push('')
  const byNs = new Map()
  for (const t of types) {
    if (!byNs.has(t.ns)) byNs.set(t.ns, [])
    byNs.get(t.ns).push(t)
  }
  for (const [ns, list] of byNs) {
    const src = list[0].source ? ` · \`${list[0].source}\`` : ''
    L.push(`## ${ns}（${list.length}）${src}`)
    L.push('')
    for (const t of list) {
      const sz = t.size !== null && t.size !== undefined ? t.size : typeSize(t)
      const szTxt = sz === null || sz === undefined ? '变长（含动态成员）' : `${sz}B`
      const head = t.kind === 'enum'
        ? `### ${t.fqName} — enum`
        : t.kind === 'alias' ? `### ${t.fqName} — alias \`${t.aliasText}\``
        : `### ${t.fqName} — struct (${szTxt})`
      L.push(head)
      L.push('')
      if (t.roles && t.roles.length) { L.push(`role: \`${roleNames(t)}\``); L.push('') }
      if (t.kind === 'enum') {
        L.push('| 值 | 数值 |')
        L.push('|----|------|')
        for (const v of t.values) L.push(`| \`${v.name}\` | ${v.value} |`)
      } else if (t.kind === 'struct') {
        if (!t.fields.length) { L.push('（无字段）') }
        else {
          L.push('| 字段 | 类型 | 默认值 | attrs |')
          L.push('|------|------|--------|-------|')
          for (const f of t.fields) {
            const def = f.default === null || f.default === undefined ? '—'
                      : String(Array.isArray(f.default) ? '{' + f.default.join(', ') + '}' : f.default)
            L.push(`| \`${f.name}\` | ${mdEsc(f.typeText)} | ${mdEsc(def)} | ${mdEsc(attrsStr(f.attrs))} |`)
          }
        }
      }
      L.push('')
    }
  }
  return L.join('\n')
}

// 写入生成物：**内容相同则完全不写**，否则原子写（临时文件 + rename）+ 重试。
//
// 为什么需要：
//   1. Windows 上并行构建会让多个 job 同时跑 codegen（maque_codegen 经 add_dependencies
//      变成 build-step），两个 node 进程同时写同一个 generated/maque_types.h 会撞文件锁：
//      "Error: UNKNOWN: unknown error, open '...\maque_types.h'"（实测约 1/3 概率）。
//   2. 内容没变就不该碰 mtime —— 否则会把依赖这些生成物的目标反复弄脏。
// 让重新生成变成幂等操作；codegen_drift 的逐字节比对语义不变。
function writeIfChanged(target, content) {
  try {
    if (fs.readFileSync(target, 'utf8') === content) return false
  } catch { /* 不存在 / 读不到 → 照常写 */ }

  const tmp = `${target}.tmp${process.pid}`
  fs.writeFileSync(tmp, content)
  for (let attempt = 0; ; attempt++) {
    try {
      fs.renameSync(tmp, target)          // 同目录 rename 原子；Windows 上可覆盖已存在文件
      return true
    } catch (err) {
      if (attempt >= 20) { try { fs.unlinkSync(tmp) } catch {} throw err }
      // 被其它进程短暂占用（并发 codegen / 杀软）→ 退避重试
      Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 10 + attempt * 10)
    }
  }
}

function main() {
  let args
  try {
    args = parseArgs(process.argv.slice(2))
  } catch (err) {
    console.error(`error: ${err.message}`)
    return 2
  }
  if (args.help) {
    printHelp()
    return 0
  }

  const schemaArg = path.resolve(args.schema || path.join(__dirname, 'schema'))

  let tree
  let namespaces
  try {
    tree = loadSchema(schemaArg)
    namespaces = parseSchemaTree(tree)
  } catch (err) {
    if (err instanceof SchemaError) {
      console.error(`error: ${err.message}`)
      return 1
    }
    throw err
  }

  const duplicateErrors = []
  const registry = buildRegistry(namespaces, duplicateErrors)

  // assign stable type ids
  for (const ns of namespaces) {
    for (const t of ns.types) t.typeId = fnv1a32(t.fqName)
  }

  const { errors, warnings, sizeMismatches } = validate(namespaces, registry)
  errors.unshift(...duplicateErrors)
  errors.push(...validateTypeIds(namespaces))
  // import 校验（结构依赖需要 validate 里已解析的引用）
  const importCheck = checkSchemaImports(tree, namespaces)
  errors.push(...importCheck.errors)
  warnings.push(...importCheck.warnings)
  const interfaces = parseInterfaces(tree.entries)
  // 接口校验（最小）：方法名唯一（必须在错误处理前执行，否则死代码）
  for (const it of interfaces) {
    const seen = new Set()
    for (const m of it.methods) {
      if (seen.has(m.fn)) errors.push(`interface ${it.name}: duplicate method ${m.fn}`)
      seen.add(m.fn)
    }
  }
  for (const w of warnings) console.warn(`warning: ${w}`)
  if (sizeMismatches.length > 0) {
    console.error('POD size mismatches (name | declared | computed):')
    for (const m of sizeMismatches) {
      console.error(`  ${m.name} | ${m.declared} | ${m.computed}`)
    }
  }
  if (errors.length > 0) {
    for (const e of errors) console.error(`error: ${e}`)
    console.error(`\n${errors.length} error(s); generation aborted`)
    return 1
  }

  if (args.check) {
    for (const line of schemaFileSummary(tree, namespaces)) console.log(line)
    console.log(
      `ok: ${registry.byFq.size} type(s) across ${namespaces.length} namespace(s), ${tree.files.length} file(s) valid`)
    return 0
  }

  const defaultOutDir = tree.dirMode
    ? path.join(tree.rootDir, '..', 'generated')
    : path.join(tree.rootDir, 'generated')
  const outDir = path.resolve(args.out || defaultOutDir)
  fs.mkdirSync(outDir, { recursive: true })

  const types = sortedTypes(namespaces)
  const files = [
    ['maque_types.h', genTypesHeader(namespaces)],
    ['maque_desc.h', genDescHeader(types)],
    ['maque_desc.cpp', genDescSource(types)],
    ['maque_schema.json', genJson(namespaces, tree)],
    ['scn.schema.json', genScnJsonSchema(namespaces)],
    ['maque_api.h', genApiHeader(namespaces)],
    ['maque_bindings.cpp', genBindingsSource(namespaces)],
    ['maque_component_bindings.cpp', genComponentBindingsSource(namespaces)],
    ['maque.d.ts', genTypeScriptDts(namespaces)],
    ['maque_ifaces.h', genInterfacesHeader(interfaces)],
    ['maque_bind.h', genBindHeader()],
    ['API.md', genApiDoc(namespaces, interfaces)],
    ['TYPES.md', genTypeDoc(namespaces)],
    ['maque_control.h', genControlHeader(namespaces)],
    ['maque_control_gen.cpp', genControlSource(namespaces)],
    ['maque_events.h', genEventsHeader(namespaces)],
    ['maque_events_gen.cpp', genEventsSource(namespaces)],
    ['maque_guest_api.h', genGuestApiHeader(namespaces)],
    ['maque_guest_api_gen.cpp', genGuestApiSource(namespaces)],
    ['maque/script.hpp', genScriptSdkHeader(namespaces)],
    ...namespaces.filter((ns) => ns.moduleAbi)
                     .map((ns) => [`abi/${ns.moduleAbi.module}.h`, genModuleAbi(ns.moduleAbi)]),
  ]
  for (const [name, content] of files) {
    const target = path.join(outDir, name)
    fs.mkdirSync(path.dirname(target), { recursive: true })
    writeIfChanged(target, content)
  }

  console.log(`generated ${types.length} type(s) -> ${outDir}`)
  for (const [name] of files) console.log(`  ${name}`)
  return 0
}

if (require.main === module) {
  process.exit(main())
}

module.exports = {
  parseSchemaDocument,
  parseTypeExpr,
  fnv1a32,
  validate,
  buildRegistry,
  genTypesHeader,
  genDescHeader,
  genDescSource,
  genJson,
  genScnJsonSchema,
  genTypeScriptDts,
  // schema 目录 / import（SCHEMA.md §1）
  loadSchema,
  parseSchemaTree,
  checkSchemaImports,
  scanSchemaFiles,
  schemaFileSummary,
}

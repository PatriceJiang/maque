#!/usr/bin/env node
'use strict'

/**
 * Compatibility CLI shim for maque_codegen (C++23).
 *
 * The schema code generator has been rewritten in C++23 under `modules/core/data/codegen/`
 * (see `docs/37-C++代码生成器架构与性能优化.md`). This zero-dependency shim preserves
 * `node parser.js [--schema ...] [--out ...] [--check]` ergonomics by delegating to the
 * compiled `maque_codegen` executable.
 */

const fs = require('fs')
const path = require('path')
const { spawnSync } = require('child_process')

const dataDir = __dirname
const repoRoot = path.resolve(dataDir, '..', '..', '..')
const exeName = process.platform === 'win32' ? 'maque_codegen.exe' : 'maque_codegen'

function findCodegenBinary() {
  if (process.env.MAQUE_CODEGEN && fs.existsSync(process.env.MAQUE_CODEGEN)) {
    return process.env.MAQUE_CODEGEN
  }

  const fixedCandidates = [
    path.join(repoRoot, 'build', 'modules', 'core', 'data', 'codegen', exeName),
    path.join(repoRoot, 'build-win', 'modules', 'core', 'data', 'codegen', exeName),
    path.join(repoRoot, 'build-win-release', 'modules', 'core', 'data', 'codegen', exeName),
    path.join(repoRoot, 'build-win-nmake', 'modules', 'core', 'data', 'codegen', exeName),
    path.join(repoRoot, 'build', 'modules', 'core', 'data', 'codegen', 'Release', exeName),
    path.join(repoRoot, 'build-win', 'modules', 'core', 'data', 'codegen', 'Release', exeName),
  ]
  for (const c of fixedCandidates) {
    if (fs.existsSync(c)) return c
  }

  // Fallback: scan build* directories under repo root.
  try {
    for (const ent of fs.readdirSync(repoRoot, { withFileTypes: true })) {
      if (!ent.isDirectory() || !ent.name.startsWith('build')) continue
      for (const rel of [
        path.join('modules', 'core', 'data', 'codegen', exeName),
        path.join('modules', 'core', 'data', 'codegen', 'Release', exeName),
        exeName,
      ]) {
        const cand = path.join(repoRoot, ent.name, rel)
        if (fs.existsSync(cand)) return cand
      }
    }
  } catch { /* ignore */ }

  return null
}

const bin = findCodegenBinary()
if (!bin) {
  console.error('error: maque_codegen binary not found.')
  console.error('hint : build it first with:')
  console.error('         cmake --build build --target maque_codegen_tool')
  console.error('       or set MAQUE_CODEGEN=/path/to/maque_codegen')
  process.exit(1)
}

const userArgs = process.argv.slice(2)
const hasSchemaArg = userArgs.some((a) => a === '--schema' || a.startsWith('--schema='))
const hasHelpArg = userArgs.some((a) => a === '-h' || a === '--help')
const finalArgs = (!hasSchemaArg && !hasHelpArg)
  ? ['--schema', path.join(dataDir, 'schema'), ...userArgs]
  : userArgs

const res = spawnSync(bin, finalArgs, { stdio: 'inherit' })
if (res.error) {
  console.error(`error: failed to launch ${bin}: ${res.error.message}`)
  process.exit(1)
}
process.exit(res.status === null ? 1 : res.status)

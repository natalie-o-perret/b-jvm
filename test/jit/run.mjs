import assert from 'node:assert/strict'
import {execFileSync} from 'node:child_process'
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import {join} from 'node:path'
import {fileURLToPath} from 'node:url'
import {runFrames} from './frames.mjs'

const classfiles = process.argv.includes('--classfiles')
const output = process.argv.slice(2).find(arg => arg !== '--classfiles')
const root = fileURLToPath(new URL('../..', import.meta.url))
const tmp = mkdtempSync(join(tmpdir(), 'bjvm-jit-'))
try {
  const enabled = new Set(['HAVE_GETENV', 'DCHECKS_ENABLED', 'HAVE_BYTESWAP_H'])
  const config = readFileSync(join(root, 'vm/config.h.in'), 'utf8')
  writeFileSync(join(tmp, 'config.h'), config.replace(/#cmakedefine01 (\w+)/g,
    (_, key) => `#define ${key} ${Number(enabled.has(key))}`))
  const emit = join(tmp, 'emit')
  const probes = classfiles ? ['JitProbe', 'DeoptProbe'] : []
  if (classfiles)
    execFileSync('javac', ['--release', '17', '-d', tmp, ...probes.map(n => 'test/jit/' + n + '.java')],
                 {cwd: root, stdio: 'inherit'})
  execFileSync(process.env.CC || 'cc', [
    '-std=gnu23', '-I' + tmp, '-Ivm', '-Ivendor', '-ffunction-sections', '-fdata-sections',
    ...(process.env.SANITIZE ? ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] : []),
    ...(classfiles ? ['-DTEST_CLASSFILES', 'vm/classfile.c', 'vm/analysis.c', 'vm/util.c', 'vm/stackmaptable.c'] : []),
    'test/jit/emit.c', 'vm/jit_order.c', 'vm/pretty_print.c', 'vm/wasm/wasm_utils.c', 'vm/adt.c', 'vendor/stb_ds.c',
    '-Wl,--gc-sections', '-lm', '-o', emit
  ], {cwd: root, stdio: 'inherit'})
  const bytes = execFileSync(emit, probes.map(n => join(tmp, n + '.class')), {stdio: ['ignore', 'pipe', 'inherit']})
  if (output) writeFileSync(output, bytes)
  const module = new WebAssembly.Module(bytes)
  const scanInputs = [-100, -1, 0, 1, 3, 5, 32, 91, 771]
  const scan = classfiles && execFileSync('java', ['-cp', tmp, 'DeoptProbe', ...scanInputs.map(String)],
    {encoding: 'utf8'}).trim().split(/\s+/).map(Number)
  const f = runFrames(module, classfiles && scanInputs.map((n, i) => [n, scan[i]]))
  if (classfiles) {
    const inputs = [-1, 0, 1, 2, 20, 100000]
    const reference = execFileSync('java', ['-cp', tmp, 'JitProbe', ...inputs.map(String)], {encoding: 'utf8'})
    assert.deepEqual(inputs.map(n => f.fromClass(0, 0, n)), reference.trim().split(/\s+/).map(Number))
    console.log('Class-file loop matched Java, 11 unsupported methods rejected before publication')
  }
  assert.equal(f.choose(0), -65)
  assert.equal(f.choose(-1), 129)
  assert.deepEqual(f.pair(), [3.25, -9223372036854775808n])
  assert.equal(f.remainder(), -1.75)
  assert.equal(f.add(35, 7), 42)
  assert.equal(f.add(2147483647, 1), -2147483648)
  assert.equal(f.moves(9, 2), 7)
  assert.equal(f.booleanField(3, 0), 1)
  assert.equal(f.booleanField(2, 0), 0)
  for (const compare of [f.cmpg, f.cmpl]) {
    assert.equal(compare(-0, 0), 0)
    assert.equal(compare(1, Infinity), -1)
    assert.equal(compare(1.5, 1), 1)
  }
  assert.equal(f.cmpg(NaN, 0), 1)
  assert.equal(f.cmpl(0, NaN), -1)
  assert.equal(f.run(0, 0, -7), -1)
  assert.equal(f.run(0, 0, 0), 1)
  assert.equal(f.run(0, 0, 9), 1)
  assert.equal(f.skip(), 23)
  assert.equal(f.empty(), undefined)
  console.log('JIT order, fallback and external Wasm codegen checks passed')
} finally {
  rmSync(tmp, {recursive: true, force: true})
}

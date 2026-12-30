import assert from 'node:assert/strict'

// Mirror jit_frame_entry. Each live Java value occupies one eight-byte slot,
// including doubles and longs. The PC is a decoded instruction index.
const RETURN = 0, RESUME = 1, EXCEPTION = 2
const thread = 64, pc = 128, locals = 256, stack = 512
const source = 1024, moved = 1280, allocated = 1536, klass = 0x800

export function runFrames(module, scanCases) {
  const memory = new WebAssembly.Memory({initial: 1})
  const view = new DataView(memory.buffer)
  const bytes = new Uint8Array(memory.buffer)
  const savedPC = () => view.getUint16(pc, true)
  const read = (base, index = 0) => view.getBigInt64(base + index * 8, true)
  const write = (base, index, value) => view.setBigInt64(base + index * 8, BigInt(value), true)
  let synthetic = true, fail = true, calls = 0

  function upcall(t, type, at) {
    calls++
    assert.equal(t, thread)
    if (!synthetic) {
      assert.equal(savedPC(), at)
      assert.equal(type, klass)
    }
  }
  const {exports: f} = new WebAssembly.Instance(module, {
    env2: {memory, table: new WebAssembly.Table({initial: 1, element: 'anyfunc'})},
    env: {
      wasm_runtime_drem: (x, y) => x % y,
      wasm_runtime_allocate_object(t, type) {
        upcall(t, type, 0)
        return fail ? 0 : allocated
      },
      wasm_runtime_checkcast(t, obj, type) {
        upcall(t, type, 1)
        if (!synthetic) assert.equal(obj, source)
        return Number(fail)
      },
      wasm_runtime_anewarray(t, type, length) {
        upcall(t, type, 1)
        if (!synthetic) assert.equal(length, 3)
        return fail ? 0 : allocated
      },
      wasm_runtime_newarray(t, type, length) {
        calls++
        assert.equal(t, thread)
        if (synthetic) return 0
        assert.equal(savedPC(), 3)
        assert.equal(type, f.intKind())
        assert.equal(length, 3)
        assert.equal(read(locals), BigInt(source))
        assert.equal(read(stack), BigInt(source))
        assert.equal(read(stack, 2), 3n)
        if (fail) return 0
        // Model a moving collection inside the allocating helper. The store
        // must use the relocated operand, the subsequent load the new local.
        write(locals, 0, moved)
        write(stack, 0, moved)
        view.setInt32(allocated + f.arrayLengthOffset(), length, true)
        return allocated
      }
    }
  })

  function run(name, args, expected, at, receiver = 0) {
    bytes.fill(synthetic ? 0 : 0xa5, locals, stack + 128)
    view.setUint32(pc, 0xcafeffff, true)
    calls = 0
    if (receiver) write(stack, 0, receiver)
    args.forEach((v, i) => write(locals, i, v))
    assert.equal(f[name](thread, locals, stack, pc), expected, name)
    assert.equal(view.getUint16(pc + 2, true), 0xcafe, name + ' wrote beyond u16 PC')
    if (at !== undefined) assert.equal(savedPC(), at, name + ' PC')
    const helper = ['frameNew', 'frameCast', 'frameObjects', 'frameAllocate'].includes(name)
    assert.equal(calls, Number(expected === EXCEPTION || helper), name + ' upcall count')
  }

  const guards = Object.keys(f).filter(n => /^(resume|exception)_/.test(n))
  assert.equal(guards.length, 62)
  // A null receiver must exit before checking bounds. Give address zero a
  // nonzero length to make a missing null guard observable. Then run each
  // supported indexed opcode on a non-null empty array to force its bounds guard.
  view.setInt32(f.arrayLengthOffset(), 1, true)
  for (const name of guards) {
    run(name, [], name.startsWith('resume') ? RESUME : EXCEPTION, 0)
    if (/_([abcdfils]aload|[cdfils]astore)$/.test(name)) {
      run(name, [], RESUME, 0, source)
      assert.equal(read(stack), BigInt(source))
    }
  }
  console.log(guards.length, 'single-instruction Wasm side exit cases passed')
  if (!scanCases) return f
  synthetic = false

  for (const name of ['frameDiv', 'frameRem', 'frameLongDiv', 'frameLongRem']) {
    run(name, [-37, 0], RESUME, 2)
    assert.equal(read(stack), -37n)
    assert.equal(read(stack, 1), 0n)
    run(name, [-37, 5], RETURN)
    assert.equal(read(stack), name.endsWith('Div') ? -7n : -2n)
    const min = name.includes('Long') ? -(1n << 63n) : -(1n << 31n)
    run(name, [min, -1], RETURN)
    assert.equal(read(stack), name.endsWith('Div') ? min : 0n)
  }
  const minLong = -(1n << 63n), maxLong = -minLong - 1n
  for (const [a, b, sum] of [[-3.5, 2 ** 33, 8589934589n], [NaN, -Infinity, minLong],
                             [Infinity, NaN, maxLong], [-Infinity, Infinity, -1n]]) {
    view.setFloat32(0, a, true)
    view.setFloat64(8, b, true)
    run('frameConversions', [view.getUint32(0, true), read(8)], RETURN)
    assert.equal(read(stack), sum)
  }
  const data = source + f.arrayDataOffset()
  view.setInt32(source + f.arrayLengthOffset(), 1, true)
  view.setInt32(moved + f.arrayLengthOffset(), 1, true)
  run('frameLength', [0], RESUME, 1)
  run('frameLength', [source], RETURN)
  assert.equal(read(stack), 1n)
  const bits = 0xc012000000000000n // -4.5
  view.setFloat64(data, 7.5, true)
  for (const [array, index] of [[0, 0], [source, -1], [source, 1]]) {
    run('frameLoad', [array, index], RESUME, 2)
    run('frameStore', [array, index, bits], RESUME, 3)
    assert.equal(read(stack), BigInt(array))
    assert.equal(read(stack, 1), BigInt(index))
    assert.equal(view.getFloat64(stack + 16, true), -4.5)
    assert.equal(view.getFloat64(data, true), 7.5)
  }
  run('frameStore', [source, 0, bits], RETURN)
  assert.equal(view.getFloat64(data, true), -4.5)
  run('frameThrow', [source], RESUME, 1)
  assert.equal(read(stack), BigInt(source))

  view.setInt32(data, 5, true)
  const mixed = [-6, 0x1234567887654321n, 0xbfc00000, bits, source]
  run('frameCall', mixed, RESUME, 14)
  const values = [-3n, ...mixed.slice(1).map(n => BigInt.asIntN(64, BigInt(n)))]
  assert.equal(read(stack), 7n)
  for (const [i, value] of values.entries()) {
    assert.equal(read(locals, i), value)
    assert.equal(read(stack, i + 1), value)
  }
  assert.equal(view.getInt32(data, true), 6)
  run('frameLoop', [source, 4], RETURN)
  assert.equal(read(stack), 10n)
  const iterations = f.backedgeBudget() + 1
  run('frameLoop', [source, iterations * 2], RESUME, 13)
  assert.equal(read(locals, 2), BigInt(iterations))
  assert.equal(view.getInt32(data, true), 10 + iterations)

  run('frameNew', [], EXCEPTION, 0)
  run('frameCast', [source], EXCEPTION, 1)
  run('frameObjects', [3], EXCEPTION, 1)
  run('frameAllocate', [source, 3], EXCEPTION, 3)
  fail = false
  // new succeeded. Resume at invokespecial with both aliases of the object.
  run('frameNew', [], RESUME, 2)
  assert.equal(read(stack), BigInt(allocated))
  assert.equal(read(stack, 1), BigInt(allocated))
  run('frameCast', [source], RETURN)
  assert.equal(read(stack), BigInt(source))
  run('frameObjects', [3], RETURN)
  assert.equal(read(stack), BigInt(allocated))
  run('frameAllocate', [source, 3], RETURN)
  assert.equal(read(stack), 3n)
  assert.equal(view.getInt32(moved + f.arrayDataOffset(), true), 3)
  assert.equal(view.getInt32(data, true), 10 + iterations)
  view.setInt32(source + f.arrayLengthOffset(), 32, true)
  for (const [input, expected] of scanCases) {
    bytes.fill(0, data, data + 32 * 4)
    run('frameScan', [input, source], RETURN)
    assert.equal(read(stack), BigInt(expected), 'frameScan(' + input + ')')
  }
  console.log('Frame guards, typed spills, loop budget, helpers and relocated roots passed')
  return f
}

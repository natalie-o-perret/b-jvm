# Running the experimental JIT outside Emscripten

On Linux with a GNU C23 compiler (tested with GCC 14) and Node 20 or
newer, run the following from the repository root.

```sh
node test/jit/run.mjs
SANITIZE=1 node test/jit/run.mjs
```

Set `CC` to choose another compiler. The driver creates a temporary
configuration and links the real VM code generator with section garbage
collection. Node compiles, instantiates and calls the resulting WebAssembly
module. A JDK, Emscripten and an installed JavaScript package tree are
unnecessary. The sanitised variant needs the compiler's ASan and UBSan
runtimes. In a sandbox that prevents LeakSanitizer from inspecting processes,
set `ASAN_OPTIONS=detect_leaks=0` for that run.

To inspect the exact tested bytes, supply a file name. Use Binaryen or WABT
to convert them to text.

```sh
node test/jit/run.mjs /tmp/jit.wasm
wasm-dis /tmp/jit.wasm --enable-multivalue -o /tmp/jit.wat
```

## Checking compiled Java classes

The optional class-file check requires `javac` and `java` from JDK 17 or
newer on PATH. It needs no Emscripten installation or browser.

```sh
node test/jit/run.mjs --classfiles
```

The driver compiles [JitProbe.java](JitProbe.java) in a temporary directory.
Bovine reads the resulting class file, analyses stack and local types, builds
the control-flow graph and lowers a counted loop. Node runs the exported
Wasm on six inputs, including a negative bound and an overflowing sum. The
driver compares each result with the same class executed by `java`.

Eleven other methods must fail compilation without a published function or
JIT entry. They exercise division, remainder, array operations, allocation,
exceptions, unresolved constants, casting and a method with a compilable
prefix before a field write.

## Adding a case

* Use `export_expr` in `emit.c` to test a serializer feature. Give the
  function a unique name and check the returned values in `run.mjs`.
* Use `lower_binary` for a single analysed basic block with two identical
  parameter types. Pass each instruction's **incoming** stack depth. For a
  method with branches, follow `check_method` and provide the per-PC stack
  summaries, block predecessor lists, dominators and DFS postorder numbers.
  `run` takes the thread and method addresses before Java parameters.
* Use `check_order` for pure ordering tests. It already includes invalid
  dominators, duplicated DFS numbers and a 65,535-block chain.
* Use `reject_instruction` for cached instructions that cannot occur in a
  freshly compiled class. Supply the incoming operand types in stack order.
  The letters `r`, `i`, `j`, `f` and `d` represent a reference, int, long,
  float and double. Each case gets a fresh module so no rejected import or
  local can leak into an accepted function.

## What fallback means here

The standalone cases cover unresolved operations, unsupported bytecodes,
null checks, array and field operations, virtual receiver guards, indirect
calls, exception checks and GC spill/reload helpers. They verify that
compilation is abandoned before a method can be published. The checks
construct the incoming stack summaries and inline caches directly.

There is currently no runtime transfer back into a partially executed Java
frame. The interpreter's `attempt_jit` returns immediately. In the backend,
`deopt` marks the entire compilation as requiring the interpreter and
`compile_bb` discards it. No generated guard is run in these fallback cases.
Testing mid-method resumption would first require an interpreter handoff
that restores the PC, typed operands and locals, publishes live GC roots,
and preserves side effects that have already happened.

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

The fallback tests verify that unresolved operations, null-check side exits
and GC spill requirements abandon compilation. A failed method must leave no
export behind. These checks cover rejection **before** execution. They do
not exercise resumption from a compiled frame, moving-GC root updates,
browser integration or automatic JIT selection. The interpreter still
disables automatic compilation.

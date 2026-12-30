# Testing the experimental Wasm JIT

## Standalone emitter and frame guards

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

The standalone tests generate two kinds of entry point. The typed entry has
no interpreter frame, so it must reject code that needs a side exit. The
frame entry has a 16-bit PC and arrays of eight-byte local and operand slots.
It can transfer control at a specific instruction.

The driver checks 63 compile-time rejections. One is an invalid opcode.
For each of the 62 valid cases, [frames.mjs](frames.mjs) also executes the
generated Wasm and checks the exit status and PC. These include unresolved
constants, cached invocation shapes, a null receiver, a zero divisor and
failed helper calls. Fourteen indexed array instructions run again with a
non-null empty array to check bounds independently of the null guard.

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

Eleven other methods must fail **frameless** compilation without a published
function or JIT entry. The separate [DeoptProbe.java](DeoptProbe.java)
fixture exercises 16 frame methods. A loop with nested branches is compared
against Java on nine inputs. The driver installs simulated class
caches for allocation and casting, then checks successful completion, saved
operands and locals, side effects, the loop budget and exceptions. An
allocation callback overwrites both live copies of a reference to simulate
a moving collector. The generated code must read the updated address for
both its store and its subsequent load.

## Interpreter handoff in Chromium

Build the [browser bridge](../../js/test/README.md) with
`-DBJVM_ENABLE_JIT=ON` added to the Emscripten CMake command. Set
`BOVINE_BUILD`, `BOVINE_RUNTIME` and `BROWSER_EXECUTABLE` as for the normal
bridge tests. Use `java` and `javac` from the same JDK.

```sh
node js/test/run.mjs --jit
```

The bridge warms the probe methods in Bovine and compares 16 results with
OpenJDK. It checks changes in compiled entry, resumption and pending
exception counters **for each call**. A purely interpreted run fails this
test. The cases include a local catch handler, exception propagation to a
caller, a mixed-type call after an array update and a loop that exhausts
its budget. Restarting either of the latter two methods at PC zero would
duplicate a visible update. Finally, 12,288 compiled allocations exceed
the default 64 MiB heap while keeping an array live in a local and an operand.

With `jitLoopsOnly: true`, the bridge checks that the sieve enters compiled
code and the equally warm increment method stays interpreted. Turning the
JIT off bypasses the cached sieve too.

The bridge also warms the same method in VMs created with `jit: false` and
`jit: true`. Entry counts check the initial thread, a newly created thread
and a sibling VM using the default. Calls to `vm.setJitEnabled(false)`
and `vm.setJitEnabled(true)` verify that a live VM can bypass and reuse
cached entries, and that an initially cold VM can start compiling.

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
  float and double. The rejected frameless method gets its own module.
  The frame version is exported to Node for execution.
* Add a `frame*` method to `DeoptProbe` to test decoded Java bytecode.
  Exercise it in `frames.mjs`, warm the method before the browser check and
  verify the relevant exit counter in [bridge.js](../../js/test/bridge.js).

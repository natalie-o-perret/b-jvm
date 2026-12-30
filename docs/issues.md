# Browser JVM fork

This table tracks the 20 issues open on [anematode/b-jvm](https://github.com/anematode/b-jvm/issues) at the fork point, `3fd56c7`. It describes changes in this branch. Upstream issue states are independent. “Tested” refers to the behaviour in the last column. It does not imply JVM conformance.

## Implemented and tested

| Issue | Change | Evidence |
| --- | --- | --- |
| [13](https://github.com/anematode/b-jvm/issues/13) | Keep linkage failures across retries and collections. Distinguish initialisation failures from linkage errors. | `Linkage` repeats failing field, method, class initialisation and bootstrap operations across GC. |
| [16](https://github.com/anematode/b-jvm/issues/16) | JS method and constructor overload selection by arity, primitive type and reference compatibility. Ambiguities list explicit signatures. | `js/test/bridge.js` covers null, handles, constructors, numeric arguments and arrays. No implicit boxing or JS varargs expansion. |
| [17](https://github.com/anematode/b-jvm/issues/17) | [Static Java playground](../js/playground/README.md) using the OpenJDK compiler. | Chromium compiles and executes Main.java, reports the line of an error, prints Unicode and supports Stop and Reset. |
| [19](https://github.com/anematode/b-jvm/issues/19) | Optional finalizer registration, referent retention and scheduling. Enable with `-DBJVM_ENABLE_FINALIZATION=ON`. The default remains off. | `ReferenceProcessing` and `Finalization` cover Cleaner, weak and phantom queues, inherited finalizers, resurrection and cloned cycles. No promise of finalisation at shutdown. |
| [26](https://github.com/anematode/b-jvm/issues/26) | Route startup failures through the requesting VM's stderr and JS exception. Preserve pending exceptions at the class-loading boundary. | The bridge retries after bad paths, a tiny heap, an empty runtime JAR and a throwing class initialiser. |
| [27](https://github.com/anematode/b-jvm/issues/27) | Track modules by loader, apply reads and exports on class resolution, and cache access failures. | [ModuleProbe](../test/modules/ModuleProbe.java) compares independent layers, dynamic updates, arrays, superclass access and reflection after GC with OpenJDK. |
| [29](https://github.com/anematode/b-jvm/issues/29) | [Repeatable CPU and bridge benchmarks](../js/test/README.md#benchmark-history) with JSONL records and SVG history. | Prime sum checked against 454396537. Plot accepts older records without a sieve measurement. |
| [32](https://github.com/anematode/b-jvm/issues/32) | Interactive JShell using the local execution provider. | The playground reuses a variable, reports rejected snippets, recovers and resets. One snippet per run, no JShell CLI commands. |
| [35](https://github.com/anematode/b-jvm/issues/35) | DirectMethodHandle.make produces fixed arity. Use the JDK's MemberName-based setVarargs conversion when linking a handle. | `Linkage` checks collector and fixed arity behaviour. |
| [62](https://github.com/anematode/b-jvm/issues/62) | Per-VM allocation ownership for asynchronous native contexts and Unsafe buffers. Dispose cancels scheduled calls, releases callbacks and invalidates handles. | Two simultaneous VMs, shutdown while sleeping, disposal in stdout, stale handles and repeated startup in Chromium. A full allocation audit remains useful. |
| [74](https://github.com/anematode/b-jvm/issues/74) | Compact in source order using a per-page bitmap and popcount relocation index. Keep a relocated scheduler root vector attached to the collector. | In a 64 MiB VM, allocate 96 MiB while retaining locked objects, cycles, arrays, JS handles and 640 queued strings. Repeat with explicit collections. |
| [77](https://github.com/anematode/b-jvm/issues/77) | Compile eligible hot methods into the existing frame. Spill roots at helper calls and return to the interpreter at a precise bytecode position. | A Chromium worker checks live references across collection, caught and propagated exceptions and side effects before resumption. |
| [78](https://github.com/anematode/b-jvm/issues/78) | [Standalone code generator tests](../test/jit/README.md) with an optional Wasm file for disassembly. | GCC builds the emitter, Node validates and executes 74 exports. Also exercised with ASan and UBSan. |
| [79](https://github.com/anematode/b-jvm/issues/79) | Exercise runtime guards separately from compile-time rejection. | 62 instruction cases and 14 extra bounds checks exercise frame exits. 16 compiled Java cases compare with OpenJDK and check entry and exit counters. |
| [80](https://github.com/anematode/b-jvm/issues/80) | Extract and validate block ordering for the experimental compiler. | The native harness covers malformed dominators, duplicated indexes and 65,535 blocks. |
| [97](https://github.com/anematode/b-jvm/issues/97) | Use the call-site descriptor for MethodHandle and VarHandle calls. Respect exact invocation and preserve Java exceptions. | `SignatureCalls` and `Linkage` exercise exact and adapted calls, boxing, widening, reference checks, null receivers, CAS, WrongMethodTypeException and BootstrapMethodError. |
| [103](https://github.com/anematode/b-jvm/issues/103) | [Interpreter guide](interpreter.md) and comments beside the dispatch, stack caching, suspension and root handling code. | Guide includes an instruction walkthrough and checks for changes. |
| [111](https://github.com/anematode/b-jvm/issues/111) | Split member resolution and VM metadata handling. Remove the unused getMembers stub after checking the JDK 21 and 23 call sites. | `MemberResolution` exercises overloaded methods, constructors, fields and invalid descriptors on OpenJDK and Wasm. |
| [113](https://github.com/anematode/b-jvm/issues/113) | Class loader regression fixtures, including independent definitions, delegation and rejected names. | `test/test_files/linkage` and `interface_defaults` run on OpenJDK and Wasm. |
| [114](https://github.com/anematode/b-jvm/issues/114) | Batch runnable calls, yield to browser timers and wake on new work. | Browser tests cover sleeping threads, ordering, joins, sync versus async calls and cancellation. |

## Scope and limits

* **Failures.** A failed bootstrap rejects VM creation. Discard that VM. A Java exception belongs to its thread. Native entry points return a failure status and leave the exception pending for the caller. Assertions still protect VM invariants. This work does not cover every host allocation failure.
* **Modules.** The VM consumes boot images and the Java layer API. There is no module-path launcher or module unloading. The legacy JDK 23 fixture has a single-module image and a larger flat runtime JAR. Use a matching multi-module image when testing platform module identity.
* **Compilation.** The experimental Wasm JIT is off by default. It targets a subset of methods. The tests cover the guards in the emitter, not every combination of instructions, object types and thread interleavings.

## Reproduce

For Java 27, see the [runtime build and compatibility notes](jdk.md). The commands below use the default Java 23 build.

Use Linux, Emscripten 4.0.2 with zlib, CMake, Ninja, Node 24, GCC 14, OpenJDK 23.0.1 and Chromium. Set `JAVA_HOME` and `BROWSER_EXECUTABLE`. Activate Emscripten, then run from the project root.

```sh
export PATH="$JAVA_HOME/bin:$PATH"
export BOVINE_BUILD="$PWD/out/browser"
emcmake cmake -GNinja -S . -B "$BOVINE_BUILD" -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DENABLE_LTO=OFF -DBJVM_EMIT_TYPES=OFF
cmake --build "$BOVINE_BUILD" --parallel 4 --target bjvm_main
(cd js/test && npm install)
node js/test/run.mjs --modules
node js/test/run.mjs --benchmark >> history.jsonl
node js/test/history.mjs < history.jsonl > history.svg
node test/jit/run.mjs --classfiles
emcmake cmake -GNinja -S . -B out/jit -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DENABLE_LTO=OFF -DBJVM_EMIT_TYPES=OFF -DBJVM_ENABLE_JIT=ON
cmake --build out/jit --parallel 4 --target bjvm_main
BOVINE_BUILD="$PWD/out/jit" node js/test/run.mjs --jit --modules
bash js/playground/build.sh
node js/playground/test.mjs
```

The JVM and verifier are experimental. Use trusted code on an isolated origin. The build postprocessor is essential. Use the finished JS and Wasm pair from the same build. Rebuild from source to exercise these changes. The checked-in browser pair predates them. The optional Java playground image is generated locally. See its README for redistribution notes.

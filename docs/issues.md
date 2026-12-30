# Browser JVM fork

This table tracks the 20 issues open on [anematode/b-jvm](https://github.com/anematode/b-jvm/issues) at the fork point, `3fd56c7`. It describes changes in this branch. Upstream issue states are independent. “Tested” refers to the behaviour in the last column. It does not imply JVM conformance.

## Implemented and tested

| Issue | Change | Evidence |
| --- | --- | --- |
| [13](https://github.com/anematode/b-jvm/issues/13) | Keep linkage failures across retries and collections. Distinguish initialisation failures from linkage errors. | `Linkage` repeats failing field, method, class initialisation and bootstrap operations across GC. |
| [16](https://github.com/anematode/b-jvm/issues/16) | JS method and constructor overload selection by arity, primitive type and reference compatibility. Ambiguities list explicit signatures. | `js/test/bridge.js` covers null, handles, constructors, numeric arguments and arrays. No implicit boxing or JS varargs expansion. |
| [17](https://github.com/anematode/b-jvm/issues/17) | [Static Java playground](../js/playground/README.md) using the OpenJDK compiler. | Chromium compiles and executes Main.java, reports the line of an error, prints Unicode and supports Stop and Reset. |
| [19](https://github.com/anematode/b-jvm/issues/19) | Optional finalizer registration, referent retention and scheduling. Enable with `-DBJVM_ENABLE_FINALIZATION=ON`. The default remains off. | `ReferenceProcessing` and `Finalization` cover Cleaner, weak and phantom queues, inherited finalizers, resurrection and cloned cycles. No promise of finalisation at shutdown. |
| [29](https://github.com/anematode/b-jvm/issues/29) | [Repeatable CPU and bridge benchmarks](../js/test/README.md#benchmark-history) with JSONL records and SVG history. | Prime sum checked against 454396537. Plot accepts older records without a sieve measurement. |
| [32](https://github.com/anematode/b-jvm/issues/32) | Interactive JShell using the local execution provider. | The playground reuses a variable, reports rejected snippets, recovers and resets. One snippet per run, no JShell CLI commands. |
| [35](https://github.com/anematode/b-jvm/issues/35) | DirectMethodHandle.make produces fixed arity. Use the JDK's MemberName-based setVarargs conversion when linking a handle. | `Linkage` checks collector and fixed arity behaviour. |
| [62](https://github.com/anematode/b-jvm/issues/62) | Per-VM allocation ownership for asynchronous native contexts and Unsafe buffers. Dispose cancels scheduled calls, releases callbacks and invalidates handles. | Two simultaneous VMs, shutdown while sleeping, disposal in stdout, stale handles and repeated startup in Chromium. A full allocation audit remains useful. |
| [74](https://github.com/anematode/b-jvm/issues/74) | Compact in source order using a per-page bitmap and popcount relocation index. Keep a relocated scheduler root vector attached to the collector. | In a 64 MiB VM, allocate 96 MiB while retaining locked objects, cycles, arrays, JS handles and 640 queued strings. Repeat with explicit collections. |
| [78](https://github.com/anematode/b-jvm/issues/78) | [Standalone code generator tests](../test/jit/README.md) with an optional Wasm file for disassembly. | GCC builds the emitter, Node validates and executes 11 exports. Also exercised with ASan and UBSan. |
| [80](https://github.com/anematode/b-jvm/issues/80) | Extract and validate block ordering for the experimental compiler. | The native harness covers malformed dominators, duplicated indexes and 65,535 blocks. |
| [97](https://github.com/anematode/b-jvm/issues/97) | Use the call-site descriptor for MethodHandle and VarHandle calls. Respect exact invocation and preserve Java exceptions. | `SignatureCalls` and `Linkage` exercise exact and adapted calls, boxing, widening, reference checks, null receivers, CAS, WrongMethodTypeException and BootstrapMethodError. |
| [103](https://github.com/anematode/b-jvm/issues/103) | [Interpreter guide](interpreter.md) and comments beside the dispatch, stack caching, suspension and root handling code. | Guide includes an instruction walkthrough and checks for changes. |
| [111](https://github.com/anematode/b-jvm/issues/111) | Split member resolution and VM metadata handling. Remove the unused getMembers stub after checking the JDK 21 and 23 call sites. | `MemberResolution` exercises overloaded methods, constructors, fields and invalid descriptors on OpenJDK and Wasm. |
| [113](https://github.com/anematode/b-jvm/issues/113) | Class loader regression fixtures, including independent definitions, delegation and rejected names. | `test/test_files/linkage` and `interface_defaults` run on OpenJDK and Wasm. |
| [114](https://github.com/anematode/b-jvm/issues/114) | Batch runnable calls, yield to browser timers and wake on new work. | Browser tests cover sleeping threads, ordering, joins, sync versus async calls and cancellation. |

## Still partial

| Issue | Working now | Remaining work |
| --- | --- | --- |
| [26](https://github.com/anematode/b-jvm/issues/26) | Classpath setup reports failures through the requesting VM's stderr and JS exceptions. Truncated JAR entries fail cleanly. Class definition checks offsets and names. Symbolic resolution preserves the cause of a missing dependency. | Other VM subsystems still mix assertions, Java exceptions and native status codes. |
| [27](https://github.com/anematode/b-jvm/issues/27) | Separate named and unnamed modules per loader, boot package ownership, primitive and array mirrors, and JavaCompiler service discovery. | Module reads, exports, access checks and independent module layers. The built-in loader can resolve a named platform class eagerly. |
| [77](https://github.com/anematode/b-jvm/issues/77) | More arithmetic, branch, ordering, helper and fallback cases in the experimental code generator. | GC spills, exception exits and handing a compiled frame back to the interpreter. Automatic JIT selection remains disabled. |
| [79](https://github.com/anematode/b-jvm/issues/79) | 63 fallback checks, 11 rejected Java methods and a compiled loop checked against OpenJDK for six inputs. | Run and check each runtime deoptimisation path after compiled-frame handoff exists. Compile-time fallback does not test deoptimisation. |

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
node js/test/run.mjs
node js/test/run.mjs --benchmark >> history.jsonl
node js/test/history.mjs < history.jsonl > history.svg
node test/jit/run.mjs --classfiles
bash js/playground/build.sh
node js/playground/test.mjs
```

The JVM and verifier are experimental. Use trusted code on an isolated origin. The build postprocessor is essential. Use the finished JS and Wasm pair from the same build. The checked-in browser pair uses the default finalisation setting. The optional Java playground image is generated locally. See its README for redistribution notes.

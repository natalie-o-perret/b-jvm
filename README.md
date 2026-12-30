## Browser JVM fork

[Issue tracker and build steps](docs/issues.md) · [Javac and JShell playground](js/playground/README.md) · [JS bridge and benchmarks](js/test/README.md) · [Interpreter guide](docs/interpreter.md) · [Code generator tests](test/jit/README.md)

This branch targets trusted Java and Clojure experiments in Web Workers.
It runs with [OpenJDK 23 or 27](docs/jdk.md) class libraries. The 27 build
also runs the browser tests compiled with Java 23, 24, 25 and 26.
The VM, verifier and code generator are experimental. See the tracker for
tested behaviour and outstanding work. The original project notes follow.

A JVM for the web. Bring back the applet! /s

**This project is not, in any way, affiliated with or endorsed by Oracle, Inc. or the OpenJDK project.**

## Why?

I (Timothy) have three overarching goals for the project, in roughly descending order: 1. to learn about compilers and runtimes; 2. to make it easy to run and interface with modern, OpenJDK-based Java projects in the browser, without extensive rewrites; 3. to push the envelope of WebAssembly a bit.

Regarding (2), existing solutions like [TeaVM](https://www.teavm.org/) and [GWT](https://www.gwtproject.org/)/J2CL are fantastic, but they require porting code, and make (reasonable) correctness compromises for the sake of performance (*e.g.*, omitting array bounds checks). In particular, they are compiled ahead of time, which rules out libraries that generate Java bytecode at runtime. (This includes modern OpenJDK.)

[CheerpJ](https://labs.leaningtech.com/blog/cheerpj-3.0) is closer to what I desire, and is an impressive piece of tech, but has some key deficiencies: it JITs to JavaScript, which is not sandboxable; it only supports Java 8 (although future Java version support is planned); its implementation of Java is incomplete (no ArrayStoreException, incomplete error messages, no line numbers in backtraces, *etc.*); and above all, it is closed source, requiring a license to use commercially. It's also fairly slow and heavyweight: bjvm starts up in a few hundred milliseconds, while theirs takes seconds.

Message me on Discord if you are interested in collaborating: forevermilk#0001. Java (testing), TypeScript (JS interop), C (VM and natives), C++ (testing) are the main languages used.

### Achieved
- JDK 23 support
  - VarHandle, MethodHandle, invokedynamic, etc. – all bytecodes are implemented (besides deprecated jsr/ret)
- Correct behavior in erroneous cases (including array out of bounds, stack overflow, memory exhaustion, array store exception, *etc.*)
- Line numbers in backtraces
- Some classfile verification (incomplete)
- Single-threaded compacting GC
- Integration with JS GC through handles and FinalizationRegistry
- Fast [tail call–based](https://blog.reverberate.org/2021/04/21/musttail-efficient-interpreters.html) interpreter (0–30% slower than interpreter-only HotSpot on native, ~2–3x slower on WASM)
- Multithreading support via context switching on a single thread (including special methods like Object.wait, Object.notify, Unsafe.park, *etc.*)
- Preëmption of threads
- Easy-to-use JavaScript interface
- Scheduler with JS event loop integration
- Basic features of class loaders (e.g. URLClassLoader works)
- DTrace probes for performance analysis
- Stack-sampling profiler

### Goals

- TypeScript type generation (including generics, which will require parsing the Java source)
- JIT compilation to WebAssembly with SSA-based IR
- JIT compilation to x86 and ARM64 (lower priority – more for fun)
- Generational GC (probably not concurrent though – that's too hard)
- Educational features
  - Emulated networking support
  - Debugger support
  - ?? (suggestions welcome)
- Easy integration with JS promises and callbacks
- True multithreading via Web Workers/SharedArrayBuffer
- Full implementation of the JVM spec (including esoteric things like classfile verification)
- Some JNI compatibility (e.g. for LWJGL. Modern Minecraft in the browser would be cool.)

### Non-goals (at least for now)

- Robust and/or secure desktop JVM – but useful for testing/debugging
- Swing, AWT, *etc.* – but not ruling it out
- "Elegant" code (roughly: correctness > performance > purity). We're using C instead of Rust for a reason.

## Notes to self

### Experimental WebAssembly JIT

Rebuild from source with `-DBJVM_ENABLE_JIT=ON` to try the compiler in an
Emscripten build. The default is off. After 16 entries the VM attempts to
compile eligible application methods in unnamed modules. Constructors,
class initialisers and synchronised methods stay in the interpreter.

In a JIT build, `os.makeVM({classpath: '/'})` and
`os.makeVM({classpath: '/', jit: true})` both allow compilation. Pass
`jit: false` to start that VM in the interpreter. Call
`vm.setJitEnabled(true)` or `vm.setJitEnabled(false)` to change the setting
without restarting the session. It takes effect on subsequent method entries
across all threads of that VM. Other VMs in the same worker keep their
settings. An interpreter-only build always runs interpreted code.

For code with many small functions, set `jitLoopsOnly: true` at VM
creation to limit compilation to methods with primitive arithmetic inside
a backwards branch. This policy survives switching the JIT off and on.

Compiled code uses the interpreter's frame. It saves live references before
calling an allocating helper and reloads them after collection. When a guard
fails, the interpreter resumes at the saved instruction. Java exceptions
use the usual handler lookup. See the [build steps](docs/issues.md#reproduce)
and [frame tests](test/jit/README.md).

### Useful

```
clang-format -i test/**/*.cc test/**/*.h vm/**/*.c vm/**/*.h natives/**/*.h natives/**/*.c
```

### Overloaded Java functions

The JS bridge selects compatible overloads by default. See the [overload guide](js/test/README.md#calling-overloaded-methods) for explicit signatures and ambiguous arguments. A Java method named `drop` is exposed as `drop$` because `drop()` releases a JS handle.

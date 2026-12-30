# Browser bridge checks

Build the Emscripten `bjvm_main` target before running these tests. The JS bridge and the native scheduler must come from the same revision. Use a JDK with a `javac` that accepts `--release 17`, Node 22 or newer and Chromium. Run from `js/test`.

```sh
npm install
export BOVINE_BUILD=/absolute/path/to/emscripten/build
export BROWSER_EXECUTABLE=/absolute/path/to/chromium
npm test
```

The build directory must contain `bjvm_main.js` and `bjvm_main.wasm`. The defaults are the repository's `build/` and Playwright's installed Chromium. Set `BOVINE_RUNTIME` to an alternative directory containing `jdk23.jar` and `jdk23/` to override the fixtures in `test/`. For a [JDK 27 build](../../docs/jdk.md), use javac 27 and point `BOVINE_RUNTIME` at the matching playground output containing `jdk27.jar` and `jdk27/`. The suite compiles and executes a stream reduction for every release from 23 through 27.

The suite compiles a small Java class and calls it from a Chromium worker over loopback. It checks overload selection, explicit signatures, Unicode strings, handle lifetime, synchronous and queued results, and scheduling across sleeping and runnable threads.

The startup checks use a missing JAR, a tiny heap and an empty replacement
boot JAR. They restore the image and create another VM in the same worker.
A failing Java initialiser must report `ExceptionInInitializerError` on first
use and `NoClassDefFoundError` on retry. An unrelated call must still work.

## Java modules

Run `node run.mjs --modules` from this directory. The harness compiles
[ModuleProbe](../../test/modules/ModuleProbe.java) and executes it on the host
JDK and in the browser. The probe creates independent layers with identical
module names and different class loaders. It checks read edges, qualified
exports, automatic and unnamed modules, package conflicts, class and array
literals, superclass access and cached errors after a graph update and GC.
Images that include `java.sql` also check named platform lookup and loader
identity. The test uses in-memory descriptors and local class files.

The legacy JDK 23 fixture contains only `java.base` in `lib/modules`. Its
runtime JAR includes extra JDK classes without their module descriptors.
These classes remain unnamed and can link to public classes in `java.base`
even when their original qualified exports are missing. This compatibility
rule only applies to entries in the runtime JAR for a base-only image.
The probe checks that logging initialises and that application code still
gets `IllegalAccessError` when linking to the same internal JDK class.

## Disposing a VM

Call `vm.dispose()` in a `finally` block when the VM is no longer needed.
Calling it again is safe. Unfinished calls and pending thread joins reject
with an error containing `disposed`. Drain those promises with
`Promise.allSettled` if you intentionally cancel work. A call whose result
has been delivered already is unaffected.

Cached classes, threads and handles belong to that VM. Subsequent access
fails before crossing into Wasm. Calling `drop()` on an old handle remains
safe. Disposal from a stdout or stderr hook marks the VM closed immediately
and defers native teardown until the active Wasm call unwinds.

The browser checks exercise two concurrent VMs, shutdown while sleeping,
a queued call, a completed call awaiting delivery, disposal from stdout and
reuse of Wasm callback slots. Other VMs on the same OS can keep running.
They share a Wasm memory whose allocated pages may be reused without
reducing the size of the underlying buffer.

## Calling overloaded methods

Use the original name, including `Probe['<init>'](2)` for constructors. The bridge first matches argument count. An integer fitting 32 bits prefers `int`, a fractional number prefers `double`, a bigint prefers `long` and a JS string prefers `String`. Java handles prefer their exact class over compatible supertypes. A tie or no compatible overload raises a TypeError listing explicit names. For example, `Probe.select_$D(2)` forces a double and `Probe.select_$Ljava_lang_String(null)` chooses a String parameter. There is no automatic boxing or varargs expansion.

## Benchmark history

```sh
npm run --silent benchmark >> history.jsonl
node history.mjs < history.jsonl > history.svg
```

Each line records the revision, time, browser, platform, workload sizes and raw timings. Each case warms up three times and records 15 samples. The chart plots median milliseconds per sample, in execution order, with separate scales for the two workloads.

- **Bridge** measures 100 sequential, batched or overloaded calls per sample, including scheduling and result conversion.
- **CPU** makes one Java call per sample. A sieve of Eratosthenes sums the primes below 100,000. Each result must equal 454,396,537. Older history entries without CPU data remain valid.

The measurements exclude startup and downloading the runtime. Compare runs using the same machine, browser, runtime and build settings.

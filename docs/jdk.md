# Running with OpenJDK 27

Bovine executes Java bytecode in a browser worker. The JDK supplies the class libraries, javac and JShell. Visitors need only the static files. Building the site requires the matching Linux x64 JDK and the Emscripten toolchain.

## Build and check

Use Emscripten 4.0.2 with zlib, CMake, Ninja, Node 24, Chromium and [OpenJDK 27](https://jdk.java.net/27/). The Linux x64 build tested here is 27.0.1.1+4-22 (SHA-256 `82172b79a4e4a8546e2538c525b63e020f419922a5d30f9873bbb832ce95637b`, [corresponding source](https://github.com/openjdk/jdk27u/tree/03d8fb0da157ce832839b05c99f2c9f78de25cb8)). Run from the repository root with Emscripten activated.

```sh
export JAVA_HOME=/path/to/jdk-27.0.1.1
export PATH="$JAVA_HOME/bin:$PATH"
export BROWSER_EXECUTABLE=/path/to/chromium
export BOVINE_BUILD="$PWD/out/jdk27"
emcmake cmake -GNinja -S . -B "$BOVINE_BUILD" -DCMAKE_BUILD_TYPE=Release \
  -DBJVM_JDK_VERSION=27 -DBUILD_TESTING=OFF -DENABLE_LTO=OFF -DBJVM_EMIT_TYPES=OFF
cmake --build "$BOVINE_BUILD" --parallel 4 --target bjvm_main
(cd js/test && npm install)
bash js/playground/build.sh
export BOVINE_RUNTIME="$PWD/js/playground/dist"
node js/test/run.mjs
node js/playground/test.mjs
```

Serve the resulting directory as described in the [playground guide](../js/playground/README.md). Keep the JS, Wasm, version marker and runtime files together. To return to the default build, use a separate build directory, JDK 23 and `-DBJVM_JDK_VERSION=23`. The binaries in `build/` use 23 for compatibility with the checked-in fixtures.

## What was checked

| Component | Check |
| --- | --- |
| Java bytecode | The 27 build loads real classes compiled by javac with `--release` 23 through 27. Each runs a lambda and a stream reduction. |
| Class format | `test/test_files/classfile_versions` exercises major version 71, older headers, invalid minor versions and newer versions. Preview classes are rejected. |
| JDK libraries | The playground checks `Runtime.version().feature()` in both javac output and JShell on each runtime. The JS bridge also checks the feature version at startup. |
| Paren | A separate offline build with Clojure 1.12.0 and Java 27 ran in Chromium without network access. The REPL kept definitions between calls and recovered from errors. |

A runtime image and an application's bytecode target are separate choices. The two native layouts correspond to 23 and 27. Libraries from 24 through 26 are not separate boot targets. For applications compiled with those releases use the 27 build. Accepting a class header does not guarantee that its library dependencies or native methods are implemented.

## Native layout and limits

The generator reads class files directly from the selected bootstrap JAR. This lets maintainers compare the structs in `vm/natives_gen.h` with the JDK before starting the VM. The two builds account for changes to Class, Thread, CallSite, ConstantPool and reflection objects. The loader selects versioned asset paths from the Wasm export. The 27 image omits the retired security policy files.

Only use trusted code. This is an experimental interpreter with incomplete verification, module access checks and platform natives. It does not implement virtual thread continuations. The smoke tests are not a Java compatibility certification. Review the [remaining work](issues.md#still-partial) before relying on additional JDK APIs.

# Browser javac and JShell playground

Edit `Main.java` and press **Run** or **Ctrl/Cmd + Enter**. OpenJDK's javac compiles the source in a fresh Bovine WebAssembly worker. An in-memory class loader invokes `Main.main(String[] args)`. The source stays in the browser. **Stop** terminates the worker. **Reset** restores the sample.

Choose **JShell** to evaluate one snippet at a time in the same worker.
Run `int n = 21;`, then replace the text with `n * 2` and run again to see
`42`. An invalid declaration reports a diagnostic without losing your
session. Reset, Stop and switching modes all discard the session.
The worker uses the JDK's local execution provider. There is no remote
agent or socket. Shell commands such as `/open` and external classpaths
are not supported.

## Build and test

Start at the repository root with a WebAssembly build of `bjvm_main`, Node 22+, npm and a Linux x64 OpenJDK 23 or 27. The JDK is only needed to build the static files. The tested [OpenJDK 23.0.1 archive](https://jdk.java.net/archive/) has SHA-256 `dc9b6adc1550afd95e30e131c1c38044925cb656923f92f6dbf0fbd8c1405629` for Linux x64.

The default is JDK 23. For JDK 27, configure the WebAssembly build with `-DBJVM_JDK_VERSION=27`, rebuild `bjvm_main` and set `JAVA_HOME` to the matching JDK. The script checks `BOVINE_BUILD/jdk-version.txt` before packaging and treats older builds without this file as JDK 23.

```sh
(cd js/test && npm install)
export JAVA_HOME=/path/to/jdk-23.0.1
export BOVINE_BUILD=/path/to/wasm/build
bash js/playground/build.sh
BROWSER_EXECUTABLE=/path/to/chromium node js/playground/test.mjs
python3 -m http.server 8080 --bind 127.0.0.1 --directory js/playground/dist
```

Open [localhost](http://127.0.0.1:8080/). The browser test serves the same files at a nested URL and checks the runtime version in both javac and JShell, the example, compiler errors, filesystem access, Unicode output, cancellation, reset, JShell state and recovery from compiler errors.

The build uses `jlink` to include `jdk.jshell`, `jdk.zipfs` and their dependencies. It extracts the runtime classes with `jimage`, builds the bootstrap JAR and indexes `java.base` for the file manager. The generated `dist/` directory is self-contained. The browser test includes both compressed and chunked responses. Serve Wasm as `application/wasm`.

## Limits

- Use trusted source on an isolated origin. This VM is experimental. The 60-second timeout and 64 KiB console limit only guard responsiveness.
- Provide one source file in the unnamed package with `public class Main` and `public static void main(String[] args)`. Platform lookup covers `java.*` and `javax.*` in `java.base`. Some runtime natives remain unavailable. External dependencies and annotation processing are disabled.
- The bridge discovers the compiler through `ToolProvider.getSystemJavaCompiler()`. The file manager supplies an in-memory index of java.base.
- The build copies the JDK's notices to `dist/legal/`. Before redistribution, review the licences and arrange to supply the source matching your exact JDK build, such as [OpenJDK 23.0.1](https://github.com/openjdk/jdk23u/tree/jdk-23.0.1-ga).

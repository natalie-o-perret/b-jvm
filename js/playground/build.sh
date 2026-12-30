#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
build=$(cd "${BOVINE_BUILD:-$here/../../build}" && pwd)
: "${JAVA_HOME:?Set JAVA_HOME to an OpenJDK 23 Linux x64 build}"
export PATH="$JAVA_HOME/bin:$PATH"
esbuild="$here/../test/node_modules/.bin/esbuild"
[[ -x "$esbuild" ]] || { echo "Run npm install in js/test first." >&2; exit 1; }
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
cd "$scratch"
mkdir -p site/jdk23/lib/security site/jdk23/conf/security js build classes bridge
jlink --add-modules jdk.jshell,jdk.zipfs --compress zip-6 --output jdk
jimage extract --dir=extracted jdk/lib/modules
for module in extracted/*; do cp -a "$module"/. classes/; done
rm classes/module-info.class
jar --create --no-manifest --date=2024-10-15T00:00:00Z --file site/jdk23.jar -C classes .
cp jdk/lib/{modules,tzdb.dat} site/jdk23/lib/
cp jdk/lib/security/default.policy site/jdk23/lib/security/
cp jdk/conf/security/{java.policy,java.security} site/jdk23/conf/security/
cp -a jdk/legal site/
(cd extracted/java.base && find java javax -name '*.class' | sed 's@[.]class$@@;s@/@.@g' | LC_ALL=C sort) > site/types.txt
javac -proc:none -d bridge "$here/CompilerBridge.java" "$here/ShellBridge.java"
mv bridge/ShellBridge.class site/
jar --create --no-manifest --date=2024-10-15T00:00:00Z --file site/bridge.jar -C bridge .
cp "$here"/../bjvm2.ts "$here"/worker.js js/
cp "$build"/bjvm_main.js build/
cp "$build"/bjvm_main.wasm "$here"/index.html "$here"/main.js site/
"$esbuild" js/worker.js --bundle --platform=browser --target=es2022 --format=esm --outfile=site/worker.js
mkdir -p "$here"/dist
cp -af site/. "$here"/dist/

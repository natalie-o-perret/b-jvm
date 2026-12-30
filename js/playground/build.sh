#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
build=$(cd "${BOVINE_BUILD:-$here/../../build}" && pwd)
: "${JAVA_HOME:?Set JAVA_HOME to a Linux x64 OpenJDK 23 or 27 build}"
JAVA_HOME=$(cd "$JAVA_HOME" && pwd)
version=$(sed -n 's/^JAVA_VERSION="\([0-9][0-9]*\).*"$/\1/p' "$JAVA_HOME/release")
case "$version" in
    23|27) ;;
    *) echo "JAVA_HOME must point to OpenJDK 23 or 27." >&2; exit 1 ;;
esac
build_version=23
if [[ -f "$build/jdk-version.txt" ]]; then
    build_version=$(<"$build/jdk-version.txt")
fi
if [[ "$version" != "$build_version" ]]; then
    echo "JAVA_HOME uses JDK $version but BOVINE_BUILD targets JDK $build_version. Rebuild with -DBJVM_JDK_VERSION=$version." >&2
    exit 1
fi
runtime="jdk$version"
export PATH="$JAVA_HOME/bin:$PATH"
esbuild="$here/../test/node_modules/.bin/esbuild"
[[ -x "$esbuild" ]] || { echo "Run npm install in js/test first." >&2; exit 1; }
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
cd "$scratch"
mkdir -p "site/$runtime/lib" "site/$runtime/conf/security" js build classes bridge
jlink --add-modules jdk.jshell,jdk.zipfs --compress zip-6 --output jdk
jimage extract --dir=extracted jdk/lib/modules
for module in extracted/*; do cp -a "$module"/. classes/; done
rm classes/module-info.class
jar --create --no-manifest --date=2024-10-15T00:00:00Z --file "site/$runtime.jar" -C classes .
cp jdk/lib/{modules,tzdb.dat} "site/$runtime/lib/"
cp jdk/conf/security/java.security "site/$runtime/conf/security/"
if [[ "$version" == 23 ]]; then
    mkdir -p "site/$runtime/lib/security"
    cp jdk/lib/security/default.policy "site/$runtime/lib/security/"
    cp jdk/conf/security/java.policy "site/$runtime/conf/security/"
fi
cp -a jdk/legal site/
(cd extracted/java.base && find java javax -name '*.class' | sed 's@[.]class$@@;s@/@.@g' | LC_ALL=C sort) > site/types.txt
javac -proc:none -d bridge "$here/CompilerBridge.java" "$here/ShellBridge.java"
mv bridge/ShellBridge.class site/
jar --create --no-manifest --date=2024-10-15T00:00:00Z --file site/bridge.jar -C bridge .
cp "$here"/../bjvm2.ts "$here"/worker.js js/
cp "$build"/bjvm_main.js build/
cp "$build"/bjvm_main.wasm "$here"/main.js site/
printf '%s\n' "$version" > site/jdk-version.txt
sed "s/__JDK_VERSION__/$version/g" "$here/index.html" > site/index.html
"$esbuild" js/worker.js --bundle --platform=browser --target=es2022 --format=esm \
    --define:__JDK_VERSION__="$version" --outfile=site/worker.js
mkdir -p "$here"/dist
# Do not ship the previous runtime or its notices when switching JDKs.
rm -rf "$here"/dist/jdk{23,27}{,.jar} "$here"/dist/legal
cp -af site/. "$here"/dist/

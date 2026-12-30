import {execFileSync, spawnSync} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync} from 'node:fs';
import {createServer} from 'node:http';
import {tmpdir} from 'node:os';
import {gzipSync} from 'node:zlib';
import {join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {build} from 'esbuild';
import {chromium} from 'playwright-core';

const here = fileURLToPath(new URL('.', import.meta.url));
const root = resolve(here, '../..');
const output = resolve(process.env.BOVINE_BUILD || join(root, 'build'));
const runtime = resolve(process.env.BOVINE_RUNTIME || join(root, 'test'));
const versionFile = join(output, 'jdk-version.txt');
const jdk = existsSync(versionFile) ? Number(readFileSync(versionFile, 'utf8')) : 23;
if (jdk !== 23 && jdk !== 27) throw new Error('Unsupported runtime layout ' + jdk);
const home = 'jdk' + jdk;
const benchmark = process.argv.includes('--benchmark');
const files = new Map([['/', Buffer.from('<!doctype html><title>Bovine test</title>')]]);
const tmp = mkdtempSync(join(tmpdir(), 'bovine-test-'));
let browser, server;
try {
    const extraFiles = [];
    let jitReference;
    if (process.argv.includes('--jit')) {
        execFileSync('javac', ['--release', '17', '-d', tmp, join(root, 'test/jit/DeoptProbe.java')], {stdio: 'inherit'});
        extraFiles.push('DeoptProbe.class');
        files.set('/DeoptProbe.class', readFileSync(join(tmp, 'DeoptProbe.class')));
        jitReference = execFileSync('java', ['-cp', tmp, 'DeoptProbe'], {encoding: 'utf8'}).trim().split(/\s+/).map(Number);
    }
    execFileSync('javac', ['--release', '17', '-d', tmp, join(here, 'BridgeProbe.java')], {stdio: 'inherit'});
    const bundle = await build({
        entryPoints: [join(here, 'bridge.js')],
        plugins: [{name: 'bovine-build', setup(context) {
            context.onResolve({filter: /bjvm_main$/}, () => ({path: join(output, 'bjvm_main.js')}));
        }}],
        bundle: true, format: 'esm', platform: 'browser', write: false
    });
    files.set('/bridge.js', bundle.outputFiles[0].contents);
    files.set('/BridgeProbe.class', readFileSync(join(tmp, 'BridgeProbe.class')));
    extraFiles.push('BridgeProbe$Broken.class');
    files.set('/BridgeProbe$Broken.class', readFileSync(join(tmp, 'BridgeProbe$Broken.class')));
    files.set('/bjvm_main.wasm', readFileSync(join(output, 'bjvm_main.wasm')));
    if (process.argv.includes('--modules')) {
        const src = join(root, 'test/modules');
        execFileSync('javac', ['--release', '17', '-d', join(tmp, 'payload'),
            join(src, 'provider/Target.java'), join(src, 'client/Access.java')], {stdio: 'inherit'});
        // Allow compilation of a forbidden reference. Neither runtime gets this export.
        execFileSync('javac', ['-source', '17', '-target', '17', '-Xlint:-options',
            '--add-exports', 'java.base/jdk.internal.loader=ALL-UNNAMED',
            '-d', tmp, join(src, 'ModuleProbe.java')], {stdio: 'inherit'});
        const expected = execFileSync('java', ['-cp', '.', 'ModuleProbe'], {cwd: tmp, encoding: 'utf8'});
        if (expected.trim() !== 'true') throw new Error('Reference JDK failed the module probe');
        for (const path of readdirSync(tmp, {recursive: true})) {
            if (!path.endsWith('.class') || !(path.startsWith('ModuleProbe') || path.startsWith('payload/'))) continue;
            files.set('/' + path, readFileSync(join(tmp, path)));
            extraFiles.push(path);
        }
    }
    const releases = [];
    if (jdk === 27 && !benchmark) {
        for (let release = 23; release <= jdk; release++) {
            const name = 'Release' + release;
            const source = join(tmp, name + '.java');
            writeFileSync(source, `public class ${name} {
                public static int sum() {
                    return java.util.List.of(${release}, 1).stream().mapToInt(i -> i).sum();
                }
            }`);
            execFileSync('javac', ['--release', String(release), '-proc:none', '-d', tmp, source], {stdio: 'inherit'});
            const bytes = readFileSync(join(tmp, name + '.class'));
            if (bytes.readUInt16BE(6) !== release + 44) throw new Error('Wrong class file version');
            files.set('/' + name + '.class', bytes);
            releases.push(release);
        }
    }
    const assets = [home + '.jar', home + '/lib/modules', home + '/conf/security/java.security'];
    if (jdk === 23) assets.push(home + '/lib/security/default.policy', home + '/conf/security/java.policy');
    for (const path of assets) {
        files.set('/' + path, readFileSync(join(runtime, path)));
    }
    const runtimeBytes = [...files.entries()].reduce((sum, [path, data]) =>
        sum + (path.startsWith('/' + home) || path.endsWith('.class') ? data.byteLength : 0), 0);
    server = createServer(({url}, res) => {
        if (!files.has(url)) return res.writeHead(404).end();
        const mime = url === '/' ? 'text/html' : url.endsWith('.js') ? 'text/javascript' :
            url.endsWith('.wasm') ? 'application/wasm' : 'application/octet-stream';
        if (url === '/BridgeProbe.class') {
            const gzip = gzipSync(files.get(url));
            res.writeHead(200, {'Content-Type': mime, 'Content-Length': gzip.length, 'Content-Encoding': 'gzip'});
            return res.end(gzip);
        }
        if (url === '/' + home + '.jar') {
            res.writeHead(200, {'Content-Type': mime, 'Transfer-Encoding': 'chunked'});
            return res.end(files.get(url));
        }
        res.writeHead(200, {'Content-Type': mime, 'Content-Length': files.get(url).byteLength});
        res.end(files.get(url));
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    browser = await chromium.launch({executablePath: process.env.BROWSER_EXECUTABLE});
    const page = await browser.newPage();
    page.on('console', message => console.error(message.text()));
    await page.goto('http://127.0.0.1:' + server.address().port);
    const result = await page.evaluate(options => new Promise((resolve, reject) => {
        const worker = new Worker('./bridge.js', {type: 'module'});
        worker.onmessage = e => resolve(e.data);
        worker.onerror = e => reject(new Error(e.message));
        setTimeout(() => reject(new Error('Bridge test timed out')), 60000);
        worker.postMessage(options);
    }), {benchmark, runtimeBytes, jdk, releases, extraFiles, jitReference});
    if (result.error) throw new Error(result.error);
    const revision = spawnSync('git', ['describe', '--always', '--dirty'], {cwd: root, encoding: 'utf8'});
    console.log(JSON.stringify({
        revision: revision.stdout?.trim() || 'local', date: new Date().toISOString(),
        browser: browser.version(), jdk, releases, platform: process.platform, arch: process.arch, ...result
    }));
} finally {
    await browser?.close();
    server?.close();
    rmSync(tmp, {recursive: true, force: true});
}

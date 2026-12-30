import assert from 'node:assert/strict';
import {createRequire} from 'node:module';
import {createServer} from 'node:http';
import {readFileSync, readdirSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
import {join} from 'node:path';
import {gzipSync} from 'node:zlib';

const {chromium} = createRequire(new URL('../test/package.json', import.meta.url))('playwright-core');
const root = fileURLToPath(new URL('./dist/', import.meta.url));
const version = readFileSync(join(root, 'jdk-version.txt'), 'utf8').trim();
assert.ok(['23', '27'].includes(version));
const files = new Set(readdirSync(root, {recursive: true, withFileTypes: true})
    .filter(entry => entry.isFile()).map(entry => join(entry.parentPath, entry.name)));
const prefix = '/preview/javac/';
const server = createServer(({url}, res) => {
    const file = join(root, url.slice(prefix.length) || 'index.html');
    if (!url.startsWith(prefix) || !files.has(file)) return res.writeHead(404).end();
    const body = readFileSync(file);
    const type = file.endsWith('.html') ? 'text/html' : file.endsWith('.js') ? 'text/javascript' :
        file.endsWith('.wasm') ? 'application/wasm' : 'application/octet-stream';
    if (file.endsWith('/bridge.jar')) {
        const gzip = gzipSync(body);
        res.writeHead(200, {'Content-Type': type, 'Content-Length': gzip.length, 'Content-Encoding': 'gzip'});
        return res.end(gzip);
    }
    if (file.endsWith(`/jdk${version}.jar`)) {
        res.writeHead(200, {'Content-Type': type, 'Transfer-Encoding': 'chunked'});
        return res.end(body);
    }
    res.writeHead(200, {'Content-Type': type, 'Content-Length': body.length});
    res.end(body);
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
let browser;
try {
    browser = await chromium.launch({executablePath: process.env.BROWSER_EXECUTABLE});
    const page = await browser.newPage();
    page.on('console', message => console.error(message.text()));
    page.on('pageerror', error => console.error(error));
    await page.goto('http://127.0.0.1:' + server.address().port + prefix);
    assert.ok((await page.textContent('footer')).includes(`OpenJDK ${version} `));
    async function check(source, expected, status = 'Finished') {
        if (source) await page.fill('#source', source);
        await page.click('#run');
        await page.locator('#run:enabled').waitFor({timeout: 65000});
        const text = await page.textContent('#output');
        assert.equal(await page.textContent('#status'), status, text);
        assert.match(text, expected);
    }
    await check(null, /5 squared = 25/);
    await check('public class Main { int x = ; }', /Main\.java:1: error/, 'Failed');
    await check(`import java.nio.file.*;
public class Main {
    public static void main(String[] args) throws Exception {
        System.out.println(Runtime.version().feature());
        System.out.println(Files.exists(Path.of("/no-such-file")));
        System.out.println(Path.of("/jdk${version}/lib/../lib/modules").toRealPath());
        System.out.println("Héllo 🐮");
    }
}`, new RegExp(String.raw`\b${version}\s+false\s+/jdk${version}/lib/modules\s+Héllo 🐮`));
    await page.click('#run');
    await page.click('#stop');
    assert.equal(await page.textContent('#status'), 'Stopped');
    await page.click('#reset');
    assert.match(await page.inputValue('#source'), /squared/);
    await page.selectOption('#mode', 'jshell');
    await check(null, /\n21\s*$/);
    await check('Runtime.version().feature()', new RegExp(String.raw`\n${version}\s*$`));
    await check('n * 2', /\n42\s*$/);
    await check('int broken = ;', /REJECTED/, 'Failed');
    await check('n + 4', /\n25\s*$/);
    await page.click('#reset');
    await check('n + 4', /REJECTED/, 'Failed');
    await page.selectOption('#mode', 'javac');
    assert.match(await page.inputValue('#source'), /squared/);
    console.log('Browser javac and JShell checks passed');
} finally {
    await browser?.close();
    server.close();
}

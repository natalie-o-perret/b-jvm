import {makeBovineOS} from './bjvm2.ts';

let session;
let written = 0;
const decoder = new TextDecoder();
self.onmessage = async ({data: {mode, source}}) => {
    try {
        written = 0;
        function print(bytes) {
            if (written >= 65536) return;
            const text = decoder.decode(bytes.subarray(0, 65536 - written), {stream: true});
            written += bytes.length;
            postMessage({text: written >= 65536 ? text + '\nOutput capped at 64 KiB.' : text});
        }
        if (mode === 'jshell' && session) {
            const ok = await session.eval(source);
            postMessage({done: true, ok, text: decoder.decode()});
            return;
        }
        const [os, index] = await Promise.all([
            makeBovineOS({
                runtimeUrl: '.', wasmLocation: './bjvm_main.wasm',
                additionalRuntimeFiles: [mode === 'jshell' ? 'ShellBridge.class' : 'bridge.jar', `jdk${__JDK_VERSION__}/lib/tzdb.dat`],
                stdout: print, stderr: print
            }),
            mode === 'jshell' ? null : fetch('./types.txt').then(response => {
                if (!response.ok) throw new Error('Java type index is missing');
                return response.text();
            })
        ]);
        const vm = os.makeVM({classpath: mode === 'jshell' ? '/' : '/bridge.jar', heapSize: 128 * 1024 * 1024});
        let ok;
        if (mode === 'jshell') {
            postMessage({status: 'Starting JShell'});
            session = vm.loadClass('ShellBridge');
            ok = await session.eval(source);
        } else {
            postMessage({status: 'Compiling and running'});
            ok = await vm.loadClass('CompilerBridge').run(source, index);
        }
        postMessage({done: true, ok, text: decoder.decode()});
    } catch (error) {
        postMessage({done: true, fatal: true, ok: false, text: error.message || 'The VM stopped unexpectedly.'});
    }
};

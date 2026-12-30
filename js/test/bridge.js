import {makeBovineOS, sync} from '../bjvm2.ts';

function equal(actual, expected) {
    if (!Object.is(actual, expected)) throw new Error(`Expected ${expected}, got ${actual}`);
}

function throws(call, pattern) {
    try { call(); }
    catch (error) {
        if (pattern.test(error.message)) return;
        throw error;
    }
    throw new Error(`Expected ${pattern}`);
}

async function check(vm, Probe) {
    // The failed initializer must reach JS once. No stale exception may
    // leak into the next call or masquerade as a successful class load.
    for (const kind of ['ExceptionInInitializerError', 'NoClassDefFoundError']) {
        let failed = false;
        try { vm.loadClass('BridgeProbe$Broken'); }
        catch (error) {
            equal(error.constructor.name, 'java/lang/' + kind);
            error.drop();
            failed = true;
        }
        equal(failed, true);
        equal(await Probe.plusOne(41), 42);
    }
    equal(await Probe.select(1), 'int');
    equal(await Probe.select(1n), 'long');
    equal(await Probe.select(2 ** 32), 'long');
    equal(await Probe.select(1.5), 'double');
    equal(await Probe.select(true), 'boolean');
    equal(await Probe.select('x'), 'string');
    equal(await Probe.select(1, 2), 'pair');
    equal(await Probe.select_$D(1), 'double');
    equal(await Probe.select_$Ljava_lang_String(null), 'string');
    throws(() => Probe.select(null), /Ambiguous.*select_\$L/);
    throws(() => Probe.select({}), /No matching/);
    throws(() => Probe.select(), /Invalid number/);
    const text = await Probe.text();
    equal(await Probe.match(text), 'sequence');
    equal(await Probe.match('text'), 'sequence');
    equal(await Probe.select(text), 'object');
    equal(await Probe.mixed(1, 0.5), 'left');
    equal(await Probe.mixed(0.5, 1), 'right');
    equal(await Probe.mixed_$D$I(1, 1), 'right');
    throws(() => Probe.mixed(1, 1), /Ambiguous/);
    text.drop();
    const first = await Probe['<init>'](2);
    const second = await Probe['<init>_$Ljava_lang_String']('text');
    equal(await first.label('s'), 'int:string');
    equal(await second.label(2), 'string:int');
    equal(await Probe.select(first), 'probe');
    equal(await Probe.echo('é\0😀'), 'é\0😀');
    equal(await Probe.echo_$C('λ'), 'λ');
    const ints = await Probe.ints();
    equal(await Probe.array(ints), 'ints');
    equal(ints.length, 2);
    equal(ints.get(1), 5);
    ints.drop();
    equal(await Probe.modules(), true);
    equal(await Probe.sumPrimesBelow(10), 17);
    // Keep a JS handle and enough queued references to grow the GC root vector.
    const queued = Array.from({length: 640}, (_, i) => 'pending-' + i);
    const collection = Probe.collect();
    const echoes = queued.map(value => Probe.echo(value));
    equal(await collection, 'ok');
    (await Promise.all(echoes)).forEach((value, i) => equal(value, queued[i]));
    equal(await first.label(1), 'int:int');
    first.drop();
    second.drop();

    const call = Probe.plusOne(2);
    equal(sync(call), 3);
    throws(() => sync(call), /already completed/);
    const before = Probe.plusOne(7);
    equal(sync(Probe.echo('hello')), 'hello');
    equal(await before, 8);
    const delayed = Probe.pause(40);
    const start = performance.now();
    let rejected = false;
    try { sync(delayed); }
    catch (error) {
        equal(error.constructor.name, 'java/lang/IllegalStateException');
        error.drop();
        rejected = true;
    }
    equal(rejected, true);
    equal(await delayed, 40);
    equal(performance.now() - start >= 30, true);

    const batch = await Promise.all(Array.from({length: 50}, (_, i) => Probe.plusOne(i)));
    batch.forEach((value, i) => equal(value, i + 1));

    // Sleeping on one Java thread must not delay newly submitted work on another.
    const other = vm.createThread();
    const order = [];
    const sleeping = Probe.pause(150).then(value => order.push(value));
    const joined = vm.getActiveThread().join().then(() => order.push('joined'));
    await new Promise(resolve => setTimeout(resolve, 10));
    vm.setActiveThread(other);
    await Probe.plusOne(6).then(value => order.push(value));
    vm.setActiveThread(null);
    await Promise.all([sleeping, joined]);
    equal(order[0], 7);
    equal(order.includes(150), true);
    equal(order.includes('joined'), true);
}

async function benchmark(Probe) {
    const samples = 15, iterations = 100, sieveLimit = 100_000;
    const cases = {
        sequential: async () => {
            for (let i = 0; i < iterations; ++i) equal(await Probe.plusOne(i), i + 1);
        },
        batched: async () => {
            const values = await Promise.all(Array.from({length: iterations}, (_, i) => Probe.plusOne(i)));
            values.forEach((n, i) => equal(n, i + 1));
        },
        overloaded: async () => {
            for (let i = 0; i < iterations; ++i) equal(await Probe.select(i), 'int');
        },
        sieve: async () => {
            equal(await Probe.sumPrimesBelow(sieveLimit), 454_396_537);
        }
    };
    const results = {};
    for (const [name, run] of Object.entries(cases)) {
        for (let i = 0; i < 3; ++i) await run();
        const ms = [];
        for (let i = 0; i < samples; ++i) {
            const start = performance.now();
            await run();
            ms.push(performance.now() - start);
        }
        const sorted = [...ms].sort((a, b) => a - b);
        results[name] = {medianMs: sorted[Math.floor(samples / 2)], p95Ms: sorted[Math.ceil(samples * .95) - 1], ms};
    }
    return {iterations, sieveLimit, samples, results};
}

async function checkDisposal(os, vm, Probe) {
    throws(() => os.makeVM({classpath: '/missing.jar'}), /missing\.jar/);
    throws(() => os.makeVM({classpath: '/x\0y'}), /NUL/);
    throws(() => os.makeVM({classpath: '/', heapSize: -1}), /heap size/);
    throws(() => os.makeVM({classpath: '/', heapSize: 1}), /Out of memory|java\/lang\/Class/);
    // A long prefix must not hide a missing JAR after a fixed path buffer.
    throws(() => os.makeVM({classpath: 'a'.repeat(1100) + '::/late.jar'}), /late\.jar/);
    const peer = os.makeVM({classpath: '/'});
    const Peer = peer.loadClass('BridgeProbe');
    equal(await Peer.plusOne(10), 11);
    const stale = await Probe.ints();
    const thread = vm.getActiveThread();

    // Dispose with an actual suspended frame and a queued call on the same thread.
    const sleeping = Probe.pause(10000);
    const queued = Probe.echo('queued');
    const pending = Promise.allSettled([sleeping, queued, thread.join()]);
    await new Promise(resolve => setTimeout(resolve, 20));
    vm.dispose();
    vm.dispose();
    for (const result of await pending) {
        equal(result.status, 'rejected');
        equal(/disposed/.test(result.reason.message), true);
    }
    throws(() => sync(queued), /disposed/);
    throws(() => thread.createString('x'), /disposed/);
    throws(() => vm.loadClass('BridgeProbe'), /disposed/);
    throws(() => vm.createThread(), /disposed/);
    throws(() => vm.setJitEnabled(true), /disposed/);
    throws(() => stale.get(0), /disposed/);
    throws(() => Probe.plusOne(7), /disposed/);
    stale.drop();

    equal(await Peer.plusOne(41), 42);
    // One completed result waiting for promise delivery, and one runnable
    // call with a pending scheduler microtask.
    const ready = Peer.ints();
    equal(sync(Peer.plusOne(8)), 9);
    const runnable = Peer.plusOne(21);
    peer.dispose();
    for (const result of await Promise.allSettled([ready, runnable])) {
        equal(result.status, 'rejected');
        equal(/disposed/.test(result.reason.message), true);
    }

    // A user callback can request disposal while a Wasm frame is active.
    // Releasing native frames must wait for that call to return.
    let printing;
    const stdout = os.options.stdout;
    os.options.stdout = bytes => {
        if (new TextDecoder().decode(bytes).includes('dispose-me')) printing.dispose();
    };
    printing = os.makeVM({classpath: '/'});
    os.options.stdout = stdout;
    const Report = printing.loadClass('BridgeProbe');
    const [printed] = await Promise.allSettled([Report.printMessage()]);
    equal(printed.status, 'rejected');
    equal(/disposed/.test(printed.reason.message), true);
    equal(printing.scheduler, 0);

    // Callback slots must be reusable across repeated create/dispose cycles.
    const length = os._module.wasmTable.length;
    for (const jit of [false, true, undefined]) {
        const next = os.makeVM({classpath: '/', jit});
        const Next = next.loadClass('BridgeProbe');
        next.setJitEnabled(!jit);
        equal(await Next.plusOne(7), 8);
        next.dispose();
        equal(os._module.wasmTable.length, length);
    }
}

async function checkJitPolicy(os, warmed, expected) {
    const module = os._module;
    for (const jit of [false, true]) {
        const peer = os.makeVM({classpath: '/', jit});
        try {
            const Probe = peer.loadClass('BridgeProbe');
            for (let i = 0; i < 20; ++i) equal(await Probe.plusOne(i), i + 1);
            // Both the original and a later thread must use this VM's policy.
            for (const thread of [peer.getActiveThread(), peer.createThread()]) {
                peer.setActiveThread(thread);
                const before = module._bjvm_jit_entries();
                equal(await Probe.plusOne(41), 42);
                equal(module._bjvm_jit_entries() - before, Number(jit));
            }
            // Disabling an already compiled method must bypass its cached entry.
            peer.setJitEnabled(false);
            const before = module._bjvm_jit_entries();
            equal(await Probe.plusOne(41), 42);
            equal(module._bjvm_jit_entries(), before);
            // A sibling created without the option must still use its compiled code.
            equal(await warmed.localHandler(), expected);
            equal(module._bjvm_jit_entries() - before, 1);
            peer.setJitEnabled(true);
            // A cold VM still needs warmup. A cached method can enter immediately.
            if (!jit) for (let i = 0; i < 20; ++i) equal(await Probe.plusOne(i), i + 1);
            const enabled = module._bjvm_jit_entries();
            equal(await Probe.plusOne(41), 42);
            equal(module._bjvm_jit_entries() - enabled, 1);
        } finally {
            peer.dispose();
        }
    }
    const loops = os.makeVM({classpath: '/', jit: false, jitLoopsOnly: true});
    try {
        const Probe = loops.loadClass('BridgeProbe');
        loops.setJitEnabled(true);
        for (let i = 0; i < 20; ++i) {
            equal(await Probe.plusOne(i), i + 1);
            equal(await Probe.sumPrimesBelow(10), 17);
        }
        const before = module._bjvm_jit_entries();
        equal(await Probe.plusOne(41), 42);
        equal(module._bjvm_jit_entries(), before);
        equal(await Probe.sumPrimesBelow(10), 17);
        equal(module._bjvm_jit_entries() - before, 1);
        loops.setJitEnabled(false);
        equal(await Probe.sumPrimesBelow(10), 17);
        equal(module._bjvm_jit_entries() - before, 1);
    } finally {
        loops.dispose();
    }
    console.log('Passed per-VM JIT settings across sibling VMs and threads');
}

async function checkDeopt(vm, os, reference) {
    const module = os._module;
    if (!module._bjvm_jit_entries) throw new Error('--jit needs -DBJVM_ENABLE_JIT=ON');
    const Deopt = vm.loadClass('DeoptProbe');
    await Deopt.warm();
    // A correct result alone could come from a purely interpreted execution.
    // Measure each individual call after warmup, including the exception path.
    equal(reference.length, 16);
    for (const [id, expected] of reference.entries()) {
        const before = module._bjvm_jit_entries();
        const resumes = module._bjvm_jit_resumes();
        const exceptions = module._bjvm_jit_exceptions();
        const value = id === 15 ? await Deopt.localHandler() : await Deopt.probe(id);
        const entered = module._bjvm_jit_entries() - before;
        const resumed = module._bjvm_jit_resumes() - resumes;
        const threw = module._bjvm_jit_exceptions() - exceptions;
        if (value !== expected || entered < 1 || resumed !== Number(id > 0 && id < 12) || threw !== Number(id >= 12))
            throw new Error(`DeoptProbe ${id}: got ${value}, expected ${expected}, entered ${entered}, resumed ${resumed}, threw ${threw}`);
    }
    const before = module._bjvm_jit_entries();
    const count = 12288;
    equal(await Deopt.stress(count), count);
    equal(module._bjvm_jit_entries() - before, count);
    console.log(`Passed ${reference.length} compiled frame checks against Java and ${count} JIT allocations`);
    await checkJitPolicy(os, Deopt, reference[15]);
}

self.onmessage = async ({data}) => {
    try {
        let received = 0;
        const os = await makeBovineOS({
            runtimeUrl: '.', wasmLocation: './bjvm_main.wasm',
            additionalRuntimeFiles: ['BridgeProbe.class', ...data.releases.map(n => 'Release' + n + '.class'), ...data.extraFiles],
            progress(bytes) {
                equal(bytes >= received, true);
                received = bytes;
            }
        });
        equal(received, data.runtimeBytes);
        // A syntactically valid but empty boot JAR must fail in this VM
        // only. Restore the image and start again in the very same worker.
        if (!data.benchmark) {
            const path = 'jdk' + data.jdk + '.jar';
            const original = os.FS.readFile(path);
            const emptyJar = new Uint8Array(22);
            emptyJar.set([80, 75, 5, 6]);
            os.FS.unlink(path);
            os.FS.writeFile(path, emptyJar);
            try {
                throws(() => os.makeVM({classpath: '/'}), /Cannot start VM at java\/lang\/Class/);
            } finally {
                os.FS.unlink(path);
                os.FS.writeFile(path, original);
            }
        }
        const vm = os.makeVM({classpath: '/'});
        const Probe = vm.loadClass('BridgeProbe');
        equal(await Probe.feature(), data.jdk);
        if (data.extraFiles.includes('ModuleProbe.class')) {
            equal(await vm.loadClass('ModuleProbe').run(), true);
            console.log('Passed module access and layer checks');
        }
        if (data.jitReference) await checkDeopt(vm, os, data.jitReference);
        for (const release of data.releases) {
            equal(await vm.loadClass('Release' + release).sum(), release + 1);
        }
        if (data.benchmark) {
            const result = await benchmark(Probe);
            vm.dispose();
            self.postMessage(result);
        }
        else {
            await check(vm, Probe);
            await checkDisposal(os, vm, Probe);
            self.postMessage({passed: true});
        }
    } catch (error) {
        self.postMessage({error: error.stack || String(error)});
    }
};

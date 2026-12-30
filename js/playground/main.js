const source = document.querySelector('#source');
const output = document.querySelector('#output');
const status = document.querySelector('#status');
const run = document.querySelector('#run');
const stop = document.querySelector('#stop');
const reset = document.querySelector('#reset');

const mode = document.querySelector('#mode');
const sample = {javac: source.defaultValue, jshell: 'int n = 21;'};
const drafts = {...sample};
let current = mode.value;
let worker, timer;
function finish(label, failed = false, keep = false) {
    clearTimeout(timer);
    if (!keep) {
        worker?.terminate();
        worker = undefined;
    }
    run.disabled = reset.disabled = mode.disabled = false;
    stop.disabled = true;
    output.dataset.state = status.dataset.state = failed ? 'error' : 'idle';
    status.textContent = label;
}
run.onclick = () => {
    if (run.disabled || !source.value.trim()) return;
    if (current === 'jshell') {
        if (!worker || output.textContent.length > 65536) output.textContent = '';
        output.append('jshell> ' + source.value + '\n');
    } else output.textContent = '';
    output.dataset.state = status.dataset.state = 'running';
    status.textContent = worker ? 'Evaluating' : 'Loading JVM';
    run.disabled = reset.disabled = mode.disabled = true;
    stop.disabled = false;
    try {
        worker ??= new Worker('./worker.js', {type: 'module'});
        const active = worker;
        worker.onmessage = ({data}) => {
            if (worker !== active) return;
            if (data.text) output.append(data.text);
            if (data.status) status.textContent = data.status;
            if (data.done) {
                finish(data.ok ? 'Finished' : 'Failed', !data.ok, current === 'jshell' && !data.fatal);
                output.scrollTop = output.scrollHeight;
                if (current === 'jshell') source.select();
            }
        };
        worker.onerror = event => {
            if (worker !== active) return;
            output.append(event.message || 'Could not load the JVM worker.');
            finish('Failed', true);
        };
        timer = setTimeout(() => finish('Timed out', true), 60000);
        worker.postMessage({mode: current, source: source.value});
    } catch (error) {
        output.append(error.message);
        finish('Failed', true);
    }
};
stop.onclick = () => finish('Stopped');
reset.onclick = () => {
    source.value = sample[current];
    output.textContent = '';
    finish('Ready');
    source.focus();
};
mode.onchange = () => {
    drafts[current] = source.value;
    current = mode.value;
    finish('Ready');
    source.value = drafts[current];
    document.querySelector('#filename').textContent = current === 'jshell' ? 'One snippet per run' : 'Main.java';
    output.textContent = current === 'jshell'
        ? 'Run the declaration, then try n * 2. Reset clears the session.'
        : 'Press Run to start javac in your browser.';
};
source.onkeydown = event => {
    if (event.key === 'Enter' && (event.ctrlKey || event.metaKey)) {
        event.preventDefault();
        run.click();
    }
};

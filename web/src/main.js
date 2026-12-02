/* The harness page.
 *
 * Two jobs, both of them about not guessing: run the wasm contract check in whatever engine is
 * looking at the page, and report what that engine actually offers the port (WebGPU adapter,
 * memory64 in the binary format, isolation/SharedArrayBuffer, audio, gamepads). The capability
 * table is the part Phase 4 will lean on, so it reports measured values rather than feature
 * guesses.
 */
'use strict';

const log = document.getElementById('log');
const verdict = document.getElementById('verdict');
const runButton = document.getElementById('run');
const clearButton = document.getElementById('clear');
const buildNote = document.getElementById('build');
const caps = document.getElementById('caps');

function append(line, isError) {
    const atBottom = log.scrollTop + log.clientHeight >= log.scrollHeight - 8;
    const span = document.createElement('span');
    if (isError) span.className = 'err';
    span.textContent = line + '\n';
    log.appendChild(span);
    if (atBottom) log.scrollTop = log.scrollHeight;
}

function setVerdict(text, kind) {
    verdict.textContent = text;
    verdict.className = 'verdict ' + kind;
}

async function runCheck() {
    runButton.disabled = true;
    setVerdict('running…', 'idle');
    log.textContent = '';
    if (typeof createRecompCheck !== 'function') {
        append('build/recomp_check.js did not load, so there is nothing to run.', true);
        append('Build it with ./web/build.sh, then serve this folder with ./web/build.sh --serve.', true);
        setVerdict('no module', 'fail');
        runButton.disabled = false;
        return;
    }
    const started = performance.now();
    let status = null;
    try {
        await createRecompCheck({
            print: (line) => append(line, false),
            printErr: (line) => append(line, true),
            onExit: (code) => { status = code; },
        });
    } catch (error) {
        append('the module failed to run: ' + error.message, true);
        status = 1;
    }
    const ms = Math.round(performance.now() - started);
    if (status === 0) setVerdict(`passed in ${ms} ms`, 'pass');
    else setVerdict(`failed (exit ${status})`, 'fail');
    runButton.disabled = false;
}

/* Free a row's value cell and put text in it, with a class for yes / no / caveat. */
function row(name, value, kind) {
    const tr = document.createElement('tr');
    const th = document.createElement('th');
    th.textContent = name;
    const td = document.createElement('td');
    td.textContent = value;
    if (kind) td.className = kind;
    tr.append(th, td);
    caps.appendChild(tr);
    return td;
}

/* A module whose memory section carries 64-bit limits (flags 0x04, min 1 page) and exports it.
 * Hand-assembled because the JS constructor does not make a memory64 memory in this engine: it
 * accepts the property and quietly returns a wasm32 memory, which is the trap §4 B documents. */
const MEMORY64_HEX = '0061736d01000000' + '0503010401' + '070701036d656d0200';

function wasmModule(hex) {
    const bytes = new Uint8Array(hex.match(/../g).map((h) => parseInt(h, 16)));
    return new WebAssembly.Instance(new WebAssembly.Module(bytes));
}

async function probe() {
    caps.textContent = '';
    row('engine', navigator.userAgent);
    row('hardware', `${navigator.hardwareConcurrency ?? '?'} logical cores`);
    row('cross-origin isolated', self.crossOriginIsolated ? 'yes' : 'no — serve with web/serve.py',
        self.crossOriginIsolated ? 'yes' : 'no');
    row('SharedArrayBuffer', typeof SharedArrayBuffer === 'function'
        ? (self.crossOriginIsolated ? 'present' : 'defined but unusable without isolation')
        : 'missing', typeof SharedArrayBuffer === 'function' && self.crossOriginIsolated ? 'yes' : 'no');

    let m64 = 'not supported';
    try {
        const memory = wasmModule(MEMORY64_HEX).exports.mem;
        m64 = 'binary format accepted, grow() ' + typeof memory.grow(1n) + ' (worth ' +
            (memory.buffer.byteLength / 65536) + ' pages)';
    } catch (error) { m64 = 'rejected: ' + error.message; }
    row('WebAssembly memory64', m64, m64.startsWith('binary') ? 'yes' : 'no');
    /* SIMD is not probed with a hand-assembled module: the check above is the probe. It is built
     * with -msimd128 and its NaN helpers are 16-byte vector compares, so a pass means this engine
     * ran wasm SIMD. */
    row('WebAssembly SIMD', 'see the check: it is built with -msimd128 and uses 16-byte vector compares');

    if (!navigator.gpu) {
        row('WebGPU', 'navigator.gpu is missing', 'no');
    } else {
        try {
            const adapter = await navigator.gpu.requestAdapter();
            if (!adapter) row('WebGPU', 'requestAdapter() returned null', 'no');
            else {
                const info = adapter.info || {};
                row('WebGPU adapter', [info.vendor, info.architecture].filter(Boolean).join(' / ') || 'present', 'yes');
                row('WebGPU limits', `maxBufferSize ${adapter.limits.maxBufferSize.toLocaleString()} B, ` +
                    `maxStorageBufferBindingSize ${adapter.limits.maxStorageBufferBindingSize.toLocaleString()} B`);
                const features = [...adapter.features].sort();
                row('WebGPU features', features.length ? features.join(', ') : 'none beyond core');
            }
        } catch (error) { row('WebGPU', 'adapter request failed: ' + error.message, 'no'); }
    }

    row('Web Audio', typeof AudioContext === 'function' ? 'AudioContext present' : 'missing',
        typeof AudioContext === 'function' ? 'yes' : 'no');
    row('Gamepad API', typeof navigator.getGamepads === 'function' ? 'present' : 'missing',
        typeof navigator.getGamepads === 'function' ? 'yes' : 'no');
    row('WebAssembly threads', typeof SharedArrayBuffer === 'function' && self.crossOriginIsolated
        ? 'in principle (isolation is on; needs a threaded build)' : 'not available here', 'maybe');
}

async function buildInfo() {
    try {
        const response = await fetch('build/build.json', { cache: 'no-store' });
        if (!response.ok) throw new Error('HTTP ' + response.status);
        const info = await response.json();
        buildNote.textContent = `module: ${info.emcc}, ${info.wasm_bytes.toLocaleString()} B wasm, built ${info.built}`;
    } catch (error) {
        buildNote.textContent = 'no build.json — run ./web/build.sh to produce the module.';
    }
}

runButton.addEventListener('click', runCheck);
clearButton.addEventListener('click', () => { log.textContent = ''; setVerdict('not run', 'idle'); });
buildInfo();
probe();

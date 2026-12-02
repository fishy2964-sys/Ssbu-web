#!/usr/bin/env node
/* Run the M2 thread test under Node.
 *
 *   node web/src/run-threads.js [build dir]
 *
 * The module is built with -pthread, so Emscripten runs it on a worker thread pool over a
 * SharedArrayBuffer; in Node those are worker_threads, and the exit status is the module's.
 */
'use strict';

const path = require('path');

const dir = process.argv[2] || path.join(__dirname, '..', 'build');
const mod = path.join(dir, 'threads.js');

let create;
try {
    create = require(mod);
} catch (error) {
    console.error(`run-threads: cannot load ${mod}: ${error.message}`);
    console.error('run-threads: build it first with ./web/build.sh --threads');
    process.exit(2);
}

Promise.resolve(create({
    print: (line) => process.stdout.write(line + '\n'),
    printErr: (line) => process.stderr.write(line + '\n'),
    onExit: (code) => { process.exitCode = code; },
})).catch((error) => {
    console.error(`run-threads: the module failed to run: ${error}`);
    process.exit(1);
});

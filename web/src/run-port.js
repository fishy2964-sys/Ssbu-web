#!/usr/bin/env node
/* Run the port module (the generated C compiled to wasm) under Node.
 *
 *   node web/src/run-port.js [build dir]
 *
 * The exit status is the module's: Emscripten's EXIT_RUNTIME calls process.exit with it, and a
 * failed instantiation or a rejected promise becomes 1 rather than 0.
 */
'use strict';

const path = require('path');

const dir = process.argv[2] || path.join(__dirname, '..', 'build');
const mod = path.join(dir, 'ssbu.js');

let create;
try {
    create = require(mod);
} catch (error) {
    console.error(`run-port: cannot load ${mod}: ${error.message}`);
    console.error('run-port: build it first with ./web/build.sh --generated web/src/fixture');
    process.exit(2);
}

Promise.resolve(create({
    print: (line) => process.stdout.write(line + '\n'),
    printErr: (line) => process.stderr.write(line + '\n'),
    onExit: (code) => { process.exitCode = code; },
})).catch((error) => {
    console.error(`run-port: the module failed to run: ${error}`);
    process.exit(1);
});

#!/usr/bin/env node
/* Run the contract check under Node: the same module the page loads, so a passing check here
 * and a passing check in the browser mean the same thing (the engine is the one thing that
 * differs, and both are V8 today - Safari's JavaScriptCore is the interesting other one).
 *
 *   node web/src/run-node.js [build dir]
 *
 * The exit status is the check's: Emscripten's EXIT_RUNTIME makes process.exit() be called with
 * it, and a failed instantiation or a rejected promise becomes 1 rather than 0.
 */
'use strict';

const path = require('path');

const dir = process.argv[2] || path.join(__dirname, '..', 'build');
const mod = path.join(dir, 'recomp_check.js');

let create;
try {
    create = require(mod);
} catch (error) {
    console.error(`run-node: cannot load ${mod}: ${error.message}`);
    console.error('run-node: build it first with ./web/build.sh');
    process.exit(2);
}

Promise.resolve(create({
    print: (line) => process.stdout.write(line + '\n'),
    printErr: (line) => process.stderr.write(line + '\n'),
    // The check's own exit status comes back here with EXIT_RUNTIME; asking for it explicitly
    // keeps this working if the build ever drops that flag.
    onExit: (code) => { process.exitCode = code; },
})).catch((error) => {
    console.error(`run-node: the module failed to run: ${error}`);
    process.exit(1);
});

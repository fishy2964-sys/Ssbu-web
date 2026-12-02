# The WebAssembly port

This folder is the browser build of OpenSmash — the recompiled game, the runtime and a WebGPU
renderer, compiled to WebAssembly. It holds **Phase 2 of the port** (the build system and the
harness) and **M1** (the relocated guest layout and its guard, in `runtime/web_layout.h`), with
no game code in them. Nothing is playable yet, and nothing here needs a game dump.

`docs/WEB_PORT_PLAN.md` is the plan this follows, with the evidence behind each decision: the
guest's address layout, the five blockers, the memory model choice, and the milestones.

| phase | state |
| --- | --- |
| 1. reconnaissance | done — `docs/WEB_PORT_PLAN.md` |
| 2. wasm build system | **this folder**; `build.sh --run` passes |
| 3. compile the recompiled game to wasm | pipeline done and proven with a stand-in module (`--generated`, `docs/WEB_PORT_PLAN.md` §12); the game itself needs a dump |
| 4. browser platform layer | not started — WebGPU, Web Audio, Gamepad, files |
| 5. milestones M1–M8 | M1 and M2 done — the relocated layout, the alias page table, and threads/atomics/events/fibres on wasm (`docs/WEB_PORT_PLAN.md` §10–§13); M3 next |

## What the check is

`web/src/recomp_check.c` takes the checks from `tests/test_recomp_helpers.py` — the program that
verifies `runtime/recomp.h` on the host — and builds them for wasm32. It needs no dump: the
recompilation contract is a header, and the oracles are independent of the game (Arm's
`frsqrte` loop from the architecture manual, the CRC-32 and CRC-32C check values for
`"123456789"`, the bitwise CRC definition, and the NaN tables the lifter's forms rely on).

It checks, in the engine that runs it:

- the contract compiles and runs (`sizeof(Cpu)` is 800 bytes on wasm32 too, and `RT_MEMBASE` is
  0 — which is why the guest has to move, see below);
- `rt_rsqrt_est` against the manual's loop for all 4096 distinct inputs;
- every `rt_crc32*` against the bitwise definition, over 200,000 random operands, and the two
  check values from every entry point;
- the 128-bit `ld128` / `lda128` / `cas128` helpers, which are not lock-free on wasm32 and lower
  to libatomic;
- the M1 layout: each of the guest's four windows translates into the one linear memory, first
  byte to last byte, with an exact inverse; all four are written through and read back, so the
  memory is really mapped; and six addresses outside every window trap instead of silently
  landing somewhere (`docs/WEB_PORT_PLAN.md` §10);
- the alias area as a page table (`docs/WEB_PORT_PLAN.md` §11): heap pages given a second name in
  the alias are the same bytes (write through either name, read the other), a second name for the
  same range aliases too, unmapping one 4 KiB page leaves its neighbour alone, and an unmapped
  alias page traps with its guest address;
- the saturating float→int conversions;
- Arm's NaN rules, 39 single, 11 double and 4 vector cases, which is where x86 and C differ;
- the exact NaN negation (`rt_fnegS` / `rt_fnegD`), because wasm does not promise a NaN result's
  sign and Chrome normalises the default NaN where Node does not. Two table cases therefore
  report `default-NaN signs normalised by this engine` instead of failing: that is the engine
  exercising its freedom, not the helpers being wrong, and `docs/WEB_PORT_PLAN.md` §9 has the
  evidence and what M1 must check about the emitted code.

A pass is `[wasm] ok` and exit status 0. The module runs with a fixed 3.5 GiB memory
(`-sINITIAL_MEMORY=3584MB`, no growth) so that the guest's windows below 4 GiB are really
mapped; Emscripten's own heap and stack sit outside them. `runtime/web_layout.h` is the layout
itself — the plan's §10 has the table and the reasoning.

## Setup

Emscripten, Node and Python 3, none of them needing root:

```sh
git clone --depth 1 https://github.com/emscripten-core/emsdk ~/emsdk
~/emsdk/emsdk install latest
~/emsdk/emsdk activate latest
source ~/emsdk/emsdk_env.sh
```

`build.sh` finds `emcc` on `PATH`, or through `EMSDK` / `EMCC`:

```sh
export EMCC=/path/to/emsdk/upstream/emscripten/emcc
```

Node 18 or newer runs the module; Node 24 is what was tested.

## Build and run

```sh
./web/build.sh            # build what needs no game data
./web/build.sh --run      # ... and run the check under Node, with its exit status
./web/build.sh --generated web/src/fixture --run   # the port: generated C -> wasm -> run
./web/build.sh --threads --run                     # threads, atomics, events, fibres (M2)
./web/build.sh --serve    # ... and serve this folder on http://localhost:8000/
./web/build.sh --clean    # remove web/build/
```

`--serve` runs `web/serve.py`, which sends the cross-origin isolation headers. Open the page and
press **Run the check**: the same module runs in the browser, and the table below it reports
what that browser offers the port (WebGPU adapter and limits, memory64 in the binary format,
isolation, audio, gamepads).

The build writes `web/build/recomp_check.{js,wasm}` and `web/build/build.json`. All of it is
ignored by Git: a full build later will be derived from the game, and `.gitignore` refuses the
whole folder rather than trusting a later commit not to add it.

## Game data

`./web/build.sh --dump <path>` is for the full build and is **not implemented**: it refuses with
exit status 3 and says what is missing (Phase 3). The missing step is `scripts/setup.py --dump
<path>`, which reads the dump and writes the recompiled C: ~60 GB of disk and 16 GB of RAM, so it
runs where the dump is, not in a small cloud VM — and this VM has 30 GB free, so even a dump it
could reach would not fit.

So the dump stays where you keep it, and the build runs there:

```sh
git clone --depth 1 https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate && cd OpenSmash-Ultimate
python ssbu-recomp/scripts/setup.py --dump /path/to/your/dump   # ~60 GB, 16 GB RAM; the recompiled C
./web/build.sh --generated ssbu-recomp/build/work/gen_eh_o2 --run
```

`setup.py` writes the lifted C to `<build>/work/gen_eh_o2` (`main`) and
`<build>/work/gen_nro_eh_o2/<module>` (the script modules), where `<build>` is `ssbu-recomp/build`
unless `build_location.txt` says otherwise. `--generated` takes one module's directory or a
directory of modules, so either tree works, and a partial build links what is there: the module
tables it does not get stay out (they are weak references).

A real tree gets a good deal further than the fixture and then traps at the first OS call the
runtime does not implement yet — the image loader and the kernel are the next phases, not a fault
in the build. Paste what it prints and I can work from that; compiler errors are not game data.

The guest layout it needs is in place (M1, §10). Your own dump is the only input this will ever
take: nothing in this folder downloads, mirrors or looks for game files, and no game-derived file
may be committed.

## Troubleshooting

**`build.sh: no emcc found`** — the SDK is not activated in this shell. `source
~/emsdk/emsdk_env.sh`, or set `EMCC` to the `emcc` binary.

**The page says `build/recomp_check.js did not load`** — build first. The page is served from
`web/`, so it needs `web/build/` to exist; a 404 on that path is the usual cause.

**`SharedArrayBuffer` is missing, or the capability table says not isolated** — the page was
served by something other than `web/serve.py` (a plain static server sends no COOP/COEP). Use
`./web/build.sh --serve`, or `python3 web/serve.py --port 8000`.

**A new guest thread costs ~100 ms** — Emscripten starts a worker and instantiates the module in
it. Eight at once take ~0.3 s in total, so threads belong at boot in a batch, not mid-frame
(`docs/WEB_PORT_PLAN.md` §13). A parked thread's wake is ~100 us; a fibre handoff between hot
threads is ~0.3 us.

**`pthread_create` fails or hangs at runtime** — the build's pool is 8 (`-sPTHREAD_POOL_SIZE=8`
in `build.sh`); Emscripten can grow past it by starting more workers, at the same ~100 ms each.
Nothing here can size that pool for the game yet, because the game's thread count is game data.

**The port's guest code grows the stack on a tail call** — `musttail` is not in wasm32's default
feature set: without `-mtail-call` clang drops it with a warning and every guest tail call
becomes a call. `build.sh --generated` passes the flag (measured: 3 `return_call` instructions
with it in the fixture, none without). The engine has to support the tail-call proposal too;
Chrome and Node do, Safari was not verified.

**An alias map that does nothing** — `rt_alias_map` returns 0, and the port must not ignore it:
misalignment, a range past the 64 GiB span, or the block arena being full (8 GiB of live alias
span, `RT_ALIAS_MAX_BLOCKS`). Nothing is installed on a refusal, so the failure is at the map
rather than at the next access.

**A trap on an address that looks like one of the console's** — the guard in
`runtime/web_layout.h` refusing an address no window covers (its fault handler is the port's to
write, so the wording is not fixed yet). That is
the intended failure: the region is bigger than its window (the alias is the one that will hit
this first, then a module that loads past the first 512 MiB), and `docs/WEB_PORT_PLAN.md` §10
says which budget to widen.

**`large atomic operation may incur significant performance penalty`** — expected, and part of
what the check is testing: wasm32 has 8-byte atomics, so `ld128`/`cas128` lower to libatomic.
It is correct, and slower than x86-64's `cmpxchg16b`; whether that matters is a Phase 5
measurement.

**`failed to asynchronously prepare wasm` / a compile error about 16-byte atomics** — a newer
Emscripten dropped libatomic's 16-byte path for wasm32. The check exists to catch that early;
report which version failed rather than working around it, because the game's `ldxp`/`stxp` need
those helpers.

**The verdict line mentions `default-NaN signs normalised by this engine`** — expected in
Chrome: its `f32.neg`/`f64.neg` return `0x7FC00000` for `0xFFC00000`, while Node flips it. wasm
leaves a NaN result's sign non-deterministic, so this is allowed; the check counts and prints it
rather than hiding it, and still fails on every other mismatch.

**WebGPU is missing from the table** — the browser has no adapter (no GPU, or a headless
profile). `web/src/main.js` reports `navigator.gpu` and `requestAdapter()` separately so the two
cases are distinguishable.

**A remote browser (a cloud or containerised one) cannot reach the page** — `serve.py` binds
`0.0.0.0` for exactly that, but the port has to be published or proxied by whatever hosts the
remote browser. `127.0.0.1` in a URL always means the browser's own machine, not this one.

## Files

```
web/build.sh          one command: build, --run, --generated, --serve, --clean
web/serve.py          dev server with COOP/COEP, binds 0.0.0.0
web/index.html        the harness page
web/src/main.js       runs the check in the browser, reports what it offers
web/src/recomp_check.c the contract, the M1 layout and the alias table, checked inside wasm
web/src/port.c        the port's runtime (rt_lookup, hook slots, traps) and its entry
web/src/fixture/      a stand-in generated module, in tools/lift.py's emitted shape
web/src/run-port.js   runs the port module under Node
web/src/thread_test.c M2's test: threads, atomics, events, fibres
web/src/run-threads.js runs the thread test under Node
web/src/run-node.js   runs the check module under Node
web/build/            output (ignored)

runtime/web_layout.h  the wasm windows and RT_HOST translation (M1)
runtime/alias.h       the alias page table's translation, inline in RT_HOST
runtime/alias.c       its tables and map/unmap (empty on a native build)
runtime/web/include/windows.h  <windows.h> for wasm32: threads, events, locks, fibres (M2)
runtime/web/win32_wasm.c       that header's implementation on Emscripten pthreads
```

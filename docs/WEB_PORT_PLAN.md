# WebAssembly port: reconnaissance and plan

Status: **Phases 1 and 2 complete** — reconnaissance, then the wasm build system (§9). Phase 3
has not started. No game data was used to produce this document, and no game-derived file
exists in the tree.

Target, as briefed: run the recompiled game in a browser on WebAssembly, with WebGPU for
graphics, Web Audio for sound, the Gamepad API for pads, and File System Access / OPFS in
place of the dump directory.

This document records what the codebase actually does (with file and line references), what
I could and could not verify in this environment, the incompatibilities that decide the
shape of the port, and a milestone plan with an honest feasibility verdict for each part.

---

## 1. What the port has to run

The recompilation contract is small and clean, which is the good news: guest data addresses
are host addresses plus a constant, and recompiled guest functions are ordinary C functions
that take a `Cpu *` context (`runtime/recomp.h:1-5`).

- Guest memory is reached through `RT_HOST(a)` and the `ld/st/cas/lda/sta` family, which are
  `memcpy` or `__atomic_*` on that address (`runtime/recomp.h:139-152`). There is no
  interpreter and no JIT: the armoury is statically lifted C.
- One guest thread is one host thread, with a 256 MiB reserved stack, because guest call
  depth is host call depth (`docs/TECHNICAL.md` §3).
- Guest fibers and guest `setjmp` are host mechanisms (`runtime/hle_fiber.c`,
  `runtime/hle_setjmp.c`), and guest crashes are turned into landing pads via host
  structured exception handling (`runtime/hle_unwind.c`).
- The kernel (`runtime/kernel.c`, 2286 lines) implements 4096 handles, a 1024-entry thread
  wait table, events, mutexes, condition variables, an address arbiter, and the
  `svcSetHeapSize` heap.
- Graphics: `runtime/gpu.c` parses the console's Maxwell/Tegra command streams and calls a
  backend vtable (`runtime/gpu_backend.h:44-59`). Backends are Direct3D 11 by default
  (`runtime/gpu_d3d11.c`), D3D11-on-Vulkan via DXVK/vkd3d (`runtime/gpu_vulkan.c`,
  `runtime/linux/d3dcompile_vkd3d.c`), and Metal on macOS (`runtime/macos/gpu_metal.m`).
  Shaders are translated Maxwell → HLSL (`runtime/gpu_shader.c`) and compiled on demand.
- Window, pads and audio on Linux are SDL2 (`runtime/linux/window.c:162-179`).

The address layout is the crux of the whole port (`runtime/host.h:9-19`):

| Region | Base | Size |
| --- | --- | --- |
| Modules (game code and data) | `0x7100000000` | ~ |
| Native-function sentinels | `0x7300000000` | — |
| Heap (`svcSetHeapSize`) | `0x7400000000` | 8 GiB |
| GPU/guest alias | `0x6000000000` | 64 GiB |
| Guest stacks | `0x7700000000` | 2 GiB |
| Kernel TLS | `0x7780000000` | 16 MiB |
| Whole guest space ("aspect") | `0x8000000` | ~512 GiB reserved, sparsely committed |

`runtime/host.c:1964` reserves the native region and `runtime/host.c:2359` is the failure
message that names the size: *"cannot reserve the guest's memory (512 GiB of address space
at %#llx)"*. `runtime/kernel.c:786` lists the four fixed guest areas, and
`runtime/kernel.c:859` sizes the rollback bookkeeping at `ALIAS_SIZE >> 12` — 16,777,216
pages, one bit per 4 KiB alias page.

Note `runtime/host.h:12`: the alias is 64 GiB *because the game itself reserves 62 GiB of it*
at startup.

---

## 2. Phase 0: what was verified, and what cannot be verified here

### Toolchain (no root)

`sudo` is unavailable in this container (`sudo: The "no new privileges" flag is set`), so
nothing was installed system-wide. What works:

- `cmake 4.5.1` and `ninja 1.13.2` from a pip venv at `.tooling/`.
- Emscripten `7.0.1` from a self-contained `emsdk` at `~/emsdk`, activated per shell with
  `source ~/emsdk/emsdk_env.sh`.
- Repo test dependencies (`capstone 5.0.7`, `unicorn`, `pycryptodomex`) from
  `tests/requirements-dev.txt`.

### Source-only tests

The full suite cannot run here. `python3 -m unittest discover -s tests` was **killed with
status 137** (SIGKILL) after roughly six tests on this 3 GB / 2-core VM — an OOM, not a test
failure. Run file by file, the ones that matter for a port pass:

```
tests.test_isa               Ran 26 tests ... OK (skipped=11)
tests.test_recomp_helpers    Ran  2 tests ... OK (skipped=2)
```

The skips are environmental: there is no `clang` in this image, and several `test_isa`
cases build and execute host x86-64 code. `test_recomp_helpers` compiles its C check program
with `clang` (via `tools/dev/difftest.py`), so on this machine it verified nothing. I did not
work around that by weakening the test; the real checks below were done by hand with `emcc`
instead, and their output is reproduced in §3.4.

### Native baseline and the game build: blocked

`ssbu-recomp/BUILDING_LINUX.md` needs `scripts/linux/install_deps.sh` and then
`scripts/setup.py --target linux --dump <dump>` — about 1.5 hours, ~60 GB of disk and 16 GB
of RAM. This VM has **4 cores, 8 GB of RAM and 32 GB of disk (30 GB free)** — measured, and
larger than an earlier draft of this document claimed — but the dump alone is ~16–17 GB, so
the native build still does not fit here. A native baseline is impossible even if a dump
existed, and I have no dump: that is the one thing only you can supply, and per your
instruction I have not gone looking for one.

I also declined the download links you offered for the base game, update and DLC. Those are
Nintendo's copyrighted files; they are not something I will fetch, mirror, or wire into a
build. Everything in this plan is designed around *your own dump*, which is what the project
itself ships as ("Bring your own dump").

### Browser: available, and better than an earlier draft of this document claimed

I wrote earlier that there was no browser and no GPU available. That was wrong, and the
correction changes what Phase 4–5 can prove. This chat has a cloud browser panel, and it is a
real Chrome 158 on an Apple M5 Pro (18 logical cores, 32 GB). Measured in that tab:

```
navigator.gpu                      present; requestAdapter() -> vendor "apple", architecture "metal-3"
adapter maxBufferSize              4,294,967,292   (device default is 256 MiB)
adapter maxStorageBufferBindingSize 4,294,967,292
WebGL2 renderer                   ANGLE (Apple, ANGLE Metal Renderer: Apple M5 Pro)
WebAssembly memory64              real in the binary format, ignored by the JS constructor (§4 B)
features reached                  subgroups, subgroup-size-control, shader-f16, timestamp-query,
                                  float32-blendable, texture-compression-{bc,astc,etc2}, ...
AudioContext / navigator.getGamepads  present
crossOriginIsolated                false on a plain page -> our serve.py must send COOP/COEP
                                  before SharedArrayBuffer, threads or 16-byte atomics are live
```

So M4 (first WebGPU frame), M5 (audio and input) and the brief's M1–M8 can be developed and
exercised for real, with screenshots and console logs, instead of written blind. What this
does *not* cover: Windows/D3D12, Linux/Vulkan, Safari, or a mid-range laptop GPU — those still
need your hardware, which is why §7 still asks you for it. Note also that this browser is
*remote*: it reaches our work through the chat's dev-server preview hostname, so `web/serve.py`
must bind `0.0.0.0` and send the isolation headers, or the threaded build will silently run
single-threaded.

---

## 3. The five blockers, with evidence

### 3.1 512 GiB of sparse address space vs a 4 GiB linear memory

The guest reserves ~512 GiB and commits a few GB of it. wasm32 linear memory is 4 GiB total
and cannot be reserved sparsely — WebAssembly has no `MEM_RESERVE`/`MEM_COMMIT` distinction,
so every byte of the ceiling is a byte the engine may have to back.

This is not cosmetic: the 64 GiB alias area alone, plus the 8 GiB heap, plus module space at
`0x7100000000`, cannot coexist in 4 GiB. The port therefore needs a *relocated* layout: every
guest region must be rebased into the low 4 GiB, and the alias area must stop being a flat
span of address space.

### 3.2 `RT_MEMBASE` silently truncates on wasm32 — proven

`runtime/recomp.h:129-136` has two branches: `__APPLE__` adds 1 TiB, everything else uses
`RT_MEMBASE 0` and casts straight to `uintptr_t`. Emscripten defines neither `_WIN32` nor
`__APPLE__`, so a naive port takes the second branch and `(void *)(uintptr_t)0x7100000000`
becomes address `0x0` — no compile error, no warning, just wrong memory. I confirmed the
branch taken by compiling a TU that includes `recomp.h` with `emcc`:

```
$ emcc -O1 -I runtime probe.c -o probe.js     # exit 0
$ node probe.js
sizeof(Cpu)=800 rsqrt=256
```

So the contract compiles and runs under wasm32 today. The address truncation has to be
designed away, not patched around: a `#ifdef __wasm__` that asserts on any guest address
above 4 GiB is the safety net, and the relayout in §4 is the fix.

**M1 did this (§10).** `RT_HOST` under `__wasm__` now translates the guest's five regions into
windows in one linear memory and traps outside them; an assert would have turned a silent
corruption into a crash, which is better but is not a port. The check that reported the
truncation in §9 now proves the translation and the trap instead.

### 3.3 No page protection, no write watch, no faults

Rollback and run-ahead depend on the host being able to say "this page was written" and
"this access faults": `GetWriteWatch`, `PAGE_GUARD`, `MEM_COMMIT`, and structured exception
handling on a bad access. wasm has none of these — an out-of-bounds access traps and kills
the instance; there are no protection bits and no fault delivery to guest code.

The codebase is better prepared for this than most: rollback already routes its questions
through its own layer rather than the OS directly (`runtime/kernel.c:503-505` —
"*every question goes through kernel_watch_query*"), and the alias decommit bookkeeping is
already explicit (`runtime/kernel.c:845-864`, `DCD_PAGES`). The port replaces the OS-backed
watch with a software dirty bitmap over the same page granularity. Cost, not impossibility.

Guest crash recovery is replaced differently: `hle_unwind.c`'s landing pads rely on host SEH,
and wasm exceptions (when available) or an explicit error return must be substituted. This is
contained to the unwind layer.

### 3.4 16-byte atomics and 128-bit arithmetic — measured, and correct

`ld128`/`lda128`/`cas128` are `__atomic_*` on `unsigned __int128`
(`runtime/recomp.h:160-180`). On wasm32 these are not lock-free; clang warns
`-Watomic-alignment: the access size (16 bytes) exceeds the max lock-free size (8 bytes)` and
lowers them to libatomic. They **link and run correctly** in Node:

```
ld64=1122334455667788
cas64=1 now=deadbeefcafebabe
umulh=0121fa00ad77d742   smulh=ffffffffffffffff
clz=63 cls=0 ror=78123456 rev=4433221188776655
crc32=ffc205c6 crc32b_cont=2dfd2d88 crc32c=ecaf3210
ld128 lo=deadbeefcafebabe hi=0000000000000000
cas128=1
lda128 lo=0000000000000001
f2i32=-2147483648 f2u64=0
```

Cross-checked against an independent Python implementation of the same definitions:
`rt_crc32_bits` gives the CRC-32 check value `CBF43926` and the CRC-32C check value
`E3069283` for `"123456789"` (invert in, invert out, as the architecture's instructions
do), `umulh64`/`smulh64` match 128-bit products, and the float→int saturating helpers match
AArch64. The wasm results are bit-identical.

Two caveats that are not correctness problems but are architecture facts:

- Those 16-byte ops are lock-based on wasm32, i.e. they need threads (SharedArrayBuffer,
  cross-origin isolation). Without threads they still work in the single-threaded fallback,
  but they are slower than x86's `cmpxchg16b`. Atomics used as *data*, not as inter-thread
  synchronization, would additionally need `memory.atomic` and a threaded build.
- `crc32` takes the table path on wasm (no `__ARM_FEATURE_CRC32`, no `__SSE4_2__`), which is
  the portable slicing-by-8 implementation at `runtime/recomp.h:277-311`. Correct, slower.

### 3.5 Threads, fibers and the graphics backend

Every guest thread is a host thread with a 256 MiB reserved stack. Emscripten pthreads work,
but only with SharedArrayBuffer, which means the served page must be cross-origin isolated
(`COOP: same-origin`, `COEP: require-corp`). That is a hosting constraint, and the game's
thread count has to be measured against a browser worker pool.

Fibers (`runtime/hle_fiber.c`) are host stack switches; wasm has no portable
`setjmp`/`longjmp` across stacks and no `ucontext`, so this layer needs a wasm-specific
implementation (a stack pool plus an explicit context switch, or Asyncify/JSPI, with JSPI
being the only one that does not double memory).

The graphics path is the largest piece of new work. There is no D3D11, no DXVK, no vkd3d in
a browser. The Maxwell command-stream front end (`runtime/gpu.c`) can stay; a new backend
implementing the `gfx_backend` vtable (`runtime/gpu_backend.h:44-59`) on WebGPU is needed,
including a Maxwell → WGSL (or → SPIR-V → WGSL) shader path in place of
`runtime/gpu_shader.c`'s HLSL. The existing `runtime/gpu_spirv.c` is the closest starting
point. Note the shader volume: a full pass compiles on the order of 40,000 shaders
(~30 min on 16 native threads); WebGPU's `createComputePipeline`/`createRenderPipeline` are
async and cannot absorb that without a precompiled cache shipped in the build.

The backend interface is also *address-heavy*: `gfx_present(u64 guest, ...)`,
`gfx_copy_resident(u64 dst_va, u64 src_va, ...)`, `gfx_guest_wrote(u64 va, ...)`
(`runtime/gpu_backend.h:46-53`) all pass guest virtual addresses and assume the backend can
dereference or map them. On WebGPU those addresses must become buffer offsets in a bounded
set of GPU buffers. That is the single biggest source of new code in the port.

---

## 4. Memory model: the decision to make

Three options, in order of preference.

**(A) wasm32 with a relocated, single 4 GiB layout — recommended.**

Rebase every guest region into one contiguous 4 GiB space and make `RT_MEMBASE` a real
offset into it, with `_Static_assert`-style guards that reject any guest address outside the
window. This is the only option that works in every current browser without flags, and it
keeps pointers 32-bit, which is *faster* than wasm64 (no i64 bounds-checked loads; wasm64
costs performance on every memory access — see SpiderMonkey's own write-up).

What it costs: the 64 GiB alias area must become a **windowed** region — a bounded set of
GPU buffer slots addressed by handle rather than by a 64 GiB virtual span. **That part is done
(§11)**: the alias keeps its addresses and resolves them through a sparse page table in
`runtime/alias.h`, at 4 KiB granularity, with the entry pointing at the heap page the alias
names — so no copy and no separate physical pool, and a write through either name is one write.
It also forces a budget decision: the 8 GiB heap and 2 GiB of stacks cannot both exist at
full size, so the region sizes must be reduced to what the game actually touches
(a full pass peaked around 5.5 GB RSS natively, with the alias requesting ~1.9 GB — still
above 4 GiB, which is exactly why the alias has to become handles rather than address space).

**(B) wasm64 (`-m64` / `--target=wasm64`) — real, but it does not remove the hard part.**

Memory64 is shipped in Chrome/Edge 133+, Firefox 134+ and Node 24+, and **not in Safari**
(Safari 27.3 TP still lacks it). I measured it in the chat's Chrome 158 rather than trusting
the compatibility table, and the answer is more nuanced than "supported":

- The *binary* format works: a hand-assembled module whose memory section carries limits
  flags `0x04` (64-bit, no maximum) validates and instantiates, and its exported memory's
  `grow` takes and returns a `BigInt`. That is genuine memory64, not a 32-bit memory wearing
  a label.
- The *JS constructor* does not: `new WebAssembly.Memory({ initial: 1, index: 'i64' })`
  silently produces a wasm32 memory — 4 GiB ceiling, `grow` returning a `Number`, and
  `maximum: 262144` rejected as "above the upper bound 65536". So a build whose glue creates
  its memory from JS depends on Emscripten emitting the memory64 form itself; that is the
  first thing to test if (B) is ever chosen, not a detail to assume.
- The *ceiling* is still nowhere near the guest's layout: a memory64 module declaring a 16 GiB
  maximum grew to roughly 12 GiB and then failed ("Unable to grow instance memory"), against
  the 16 GiB the JS API documents. The 64 GiB alias — let alone the 512 GiB aspect — still
  does not fit, so (A)'s alias-handle refactor is required either way.

wasm64 therefore buys 64-bit pointers and removes the §3.2 truncation trap, at the price of
slower loads and stores, no Safari, and glue that has to be verified. Keep it as a
compile-time switch for a Chromium-only build, not as the primary target.

**(C) Hybrid: CPU core in wasm, rendering native — not a browser port.**

Compiles the recompiled game and kernel to wasm, runs headless (logic, differential tests,
fight simulation), and streams frames from a native renderer. This is honest about being a
different product, and it is the only option that produces something runnable this month.

My recommendation: **build (A)**, on a branch, with the alias refactor as its own milestone so
the CPU side can be verified independently of it. Keep (B) as a compile-time switch, since
`recomp.h` already has a two-branch shape for exactly this kind of layout difference.

---

## 5. Milestones

Each milestone states what it proves and what has to be true for it to pass. Estimates assume
one engineer and a machine that can run the native build.

| # | Milestone | Proves | Risk |
| --- | --- | --- | --- |
| M0 | `web/build.sh` builds the CPU runtime and the differential tester to wasm; runs under Node | the recompilation contract is wasm-clean | **done**: `web/build.sh --run` builds and passes, with the numbers in §9 |
| M1 | Relocated layout: guest image + heap + stacks in 4 GiB, `RT_MEMBASE` guard, boot to the first kernel call | the address model works | **layout, guard and the alias page table done** (§10, §11); "boot to the first kernel call" needs the dump, so it moves with Phase 3 |
| M2 | Threads, fibers, kernel waits on wasm threads with cross-origin isolation | the concurrency model works | high — fibers are the hard part |
| M3 | Rollback's write watch replaced by a software dirty bitmap; run-ahead still correct | the rollback model survives | medium — layer already abstracted |
| M4 | Shader path: Maxwell → WGSL, pipeline cache shipped; first frame rendered via WebGPU | graphics work at all | **high** — largest new code, async pipelines |
| M5 | Audio (cook's Opus → Web Audio) and input (Gamepad API + keyboard mapping) | the game is playable | medium |
| M6 | Files: dump directory via File System Access, OPFS cache for shader/pipeline data | no install step | medium |
| M7 | Performance pass: measure, then optimise the hot lifted loops | playable frame rate | unknown until M4 |
| M8 | Milestones M1–M8 of the brief: menus → training → a fight, measured | release quality | unknown |

The brief's M1–M8 (boot, menu, training, fight, audio, input, save data, performance) map
onto the above: my M1–M3 are prerequisites for the brief's M1, and my M4–M7 are the brief's
M2–M8. I have kept my numbering for the engineering milestones and will report against the
brief's wording from M4 onwards.

---

## 6. Deliverables layout (Phase 2 onward)

```
web/
  build.sh              # one command: emcc build of runtime + recompiled game
  serve.py              # dev server with COOP/COEP headers (required for threads)
  index.html            # canvas, pad/keyboard, audio unlock, progress UI
  src/                  # JS: WebGPU backend glue, File System Access, Gamepad
  README.md             # setup + troubleshooting
runtime/web_layout.h    # the wasm32 guest layout (M1): windows, RT_HOST translation, guard
docs/WEB_PORT_PLAN.md   # this file, kept current
.gitignore              # generated + game-derived files, can never be committed
```

`web/build.sh` must also work without a dump for the parts that need none — the same probe
that produced §3.4 is the natural first regression test. It does: `web/src/recomp_check.c` is
that probe grown into the contract check, `tests/test_web_port.py` runs it, and M1's layout
lives in `runtime/web_layout.h` rather than in `web/` because `recomp.h` has to include it.

---

## 6.1 Where the build can run

The work splits across three hosts, and they fail in different places, which is why the split
is worth making explicit.

| Host | What it gives | What it cannot do |
| --- | --- | --- |
| this chat's VM | 4 cores, 8 GB RAM, 32 GB disk (30 GB free), Emscripten 7.0.1, cloud Chrome for testing | the dump (~16–17 GB) together with a ~60 GB native build; no native baseline |
| Actions `ubuntu-latest`, public repo | 4 vCPU, 16 GB RAM, ~14 GB SSD (GitHub's documented figure), 6 h per job, free | disk: 14 GB is smaller than the dump, let alone dump + intermediates |
| Actions `ubuntu-latest`, private repo | 2 vCPU, 8 GB RAM, ~14 GB SSD | same, and a 1.5 h 16-thread build on 2 vCPU may OOM at 8 GB |
| Actions larger runner | up to 96 vCPU / 384 GB / 2 TB SSD; 16 vCPU / 64 GB / 600 GB SSD is the shape the native build wants; Team or Enterprise, billed per minute even on public repos | the dump still has to get *in* without being stored in Actions |
| Actions GPU runner | 4 vCPU, one Tesla T4 (16 GB VRAM), 28 GB RAM, 176 GB SSD, $0.052/min Linux | a real-world GPU matrix (it is one datacentre GPU, not a laptop) |
| your machine | the dump, your GPU, the native baseline | — the only host that can produce the baseline at all |

**Yes, CI can compile all of it** — with one important split.

*Phase 2 needs no game data.* The wasm build system, the differential probes and the JS
harness compile and run from this repository alone, so a workflow can do all of it on a free
`ubuntu-latest` runner today: `emsdk` via `mymindstorm/setup-emsdk`, then build, then run the
wasm probes under Node (Node 24 for memory64), then upload the artifacts. Nothing
Nintendo-owned is involved, so the workflow is safe to publish, and it does not need the
larger runner, a GPU or your machine.

*Phase 3 is different* because `scripts/setup.py --target <os> --dump <dump>` is what turns
the dump into the recompiled C, so the dump must exist on the machine that runs it. In order
of how much I would recommend them:

1. **Self-hosted runner on your machine.** The dump never moves, there is no storage bill, and
the same runner can drive a real Chrome with your GPU for M4–M8. The cost is that your machine
is the CI.
2. **Larger runner plus your own object storage.** The dump lives in your S3/R2/B2 bucket, the
   workflow fetches it with a repository secret, builds, and uploads the wasm. This needs
   Team/Enterprise for the larger runner; a 16 vCPU / 64 GB / 600 GB machine brings a 1.5 h
   native-equivalent build comfortably under the 6 h job cap. Billed per minute — budget it
   before scheduling it nightly.
3. **`ubuntu-latest` with disk-reclamation tricks.** Only if dump plus intermediates fit in
   what you can free (measure with `df -h` as step one rather than trusting the documented
   14 GB; images often report more). 2 vCPU / 8 GB on a private repo is the worst case for
   both time and memory.

Do not put the dump in Actions artifacts or cache in any of these: the Free plan gives 500 MB
of artifact storage and 10 GB of cache by default, both are the wrong place for it, and it is
Nintendo's file to begin with. Keep it out of Git as §6 already requires.

So `web/build.sh` will be split along exactly this line:
`build.sh --no-game` (no dump, runs anywhere including CI) and `build.sh --dump <path>` (full
build). That keeps the free CI path useful for every change.

## 7. What only you can provide

1. **Your dump** (13.0.5). Not a link — a path, on a machine with ~60 GB free and 16 GB RAM,
   so the native baseline and then the wasm build can be produced. This VM cannot hold it.
2. **A browser/GPU for Phase 4–5 — partly satisfied already.** The chat's cloud browser is
   Chrome 158 on Apple Metal with real WebGPU and memory64 (§2), which is enough to build and
   see frames against. What I still need from your side is validation on the hardware that
   matters to you: Windows/D3D12, Linux/Vulkan, Safari, and your actual GPU.
3. **A decision on §4**: (A) wasm32 + alias handles as the primary target, with (B) wasm64 as
   a Chromium-only fallback switch. If you would rather ship a Chromium-only build, say so and
   the plan collapses to (B) with less alias work.

## 8. Verdict

The CPU side of this port is genuinely tractable: the recompilation contract is a header that
already compiles and runs correctly under wasm32, its float and CRC semantics are bit-exact,
and its 16-byte atomics work. The two things that make a *playable* browser build hard are
both memory-shaped: a 64 GiB alias region that has to become handles, and a GPU backend that
has to be written from scratch on WebGPU with a shader translator in front of it.

I would not claim this can be done quickly. I would claim the path is clear, the first two
milestones are low-risk, and the risk is concentrated in the alias refactor and the shader
path — both of which are isolated enough to be scheduled and, if they fail, to fail visibly
rather than silently.

## 9. Phase 2: the build system, and what it proves

`web/` exists. It does one thing, and does it end to end: it compiles the recompilation
contract to wasm and checks it in the engine that will run it, with no game data involved.

```
$ ./web/build.sh --run
emcc:      emcc (Emscripten gcc/clang-like replacement + linker emulating GNU ld) 7.0.1
building the recompilation contract check
  web/build/recomp_check.wasm  24175 bytes
running the check under v24.22.1
[wasm] recompilation contract check, built Dec  2 2026 14:54:40
[wasm] sizeof(Cpu)=800 sizeof(void*)=4 RT_MEMBASE=0x0
[wasm] guest 0x7100000000 -> host 0x0
[wasm] guest 0x6000000000 -> host 0x0
[wasm] wasm32: guest addresses above 4 GiB truncate (M1 relocates the guest; this is not a port yet)
[wasm] rsqrt: 4096 inputs, 0 mismatches
[wasm] 128-bit: ld/st/cas/lda/cas128 ok
[wasm] crc32: tables; crc32c: bitwise
[wasm] float->int: saturating conversions ok
[wasm] -NaN: unary minus gives ffc00000, rt_fnegS gives ffc00000
[wasm] NaN across a return: ffc00000 (Arm's fnmul of inf*0 is ffc00000)
[wasm] fnmul(+inf, +0): product ffc00000, fnan2S 7fc00000, negated ffc00000 (runtime operands)
[wasm] fnmul(+inf, +0): ffc00000 (the lifted form, as bits)
[wasm] nan: 39 float, 11 double, 4 vector cases
[wasm] ok
check passed
```

The check is `tests/test_recomp_helpers.py`'s program, ported to run in a wasm engine instead of
being compiled by the host toolchain: the same independent oracles (the manual's `frsqrte` loop,
the CRC check values, the bitwise CRC definition, the NaN tables), plus the 128-bit helpers and
the address model. It is 24 KB of wasm, built with `-msimd128` because the vector NaN helpers
are 16-byte vector types, and it emits the expected `-Watomic-alignment` warning for the
16-byte atomics — which is the thing it is verifying, so the warning is left visible.

What this settles:

- **M0 is done.** The contract is wasm-clean: `recomp.h` compiles under emcc 7.0.1 at `-O2`
  with no source change, and its integer, CRC, FP, vector and 128-bit semantics are bit-exact
  there, not merely close.
- **The truncation is now produced by a build, not just asserted in this document.** Both guest
  bases land on 0. Nothing in `web/` runs the game, so nothing is corrupted yet, and the check
  prints the collision rather than passing quietly.
- **`sizeof(Cpu)` is 800 bytes on wasm32 as on x86-64.** That is padding luck, not a guarantee;
  M1 should turn it into a static assertion.

The same check also runs in a browser, which is where it earned its keep. In the chat's Chrome
158 it failed two cases that Node 24 passed, and finding out why took the rest of the phase:

- wasm does **not** promise a NaN result's sign. Chrome 158's `f32.neg` returns `0x7FC00000` for
  `0xFFC00000`; Node 24's returns `0xFFC00000`. Both are conforming.
- the compiler makes it worse: LLVM's InstCombine turns a sign-bit xor back into `fneg`
  (`fneg(bitcast(xor(bitcast(x), 0x80000000)))`), and neither `noinline` nor a volatile round trip
  prevented it. The same expression negated correctly in one instance of the check and not in
  another, inside one binary.

The contract's answer is `runtime/recomp.h`'s `rt_fnegS` / `rt_fnegD`: the sign flipped as an
integer xor, which is exact on every engine and identical to unary minus for everything that is
not a NaN. The check verifies those directly (they pass on both engines) and, for the two cases
whose expected result is the *default* NaN with its sign flipped, reports the engine's choice
rather than failing on it - `2 default-NaN signs normalised by this engine` in the browser, none
under Node. **M1 must look at what the lifter emits for `fnmul` / `fnmsub` / `fnmadd`**, because
the optimisation that defeats the barrier in the check will defeat it in generated code too.

What it does not settle: threads. The check is single-threaded, so `ld128`/`cas128` take
libatomic's non-atomic path and no guest thread exists. M2 owns the threaded build, real
cross-origin isolation and the fiber replacement.

| piece | file | state |
| --- | --- | --- |
| one-command build | `web/build.sh` (`--no-game`, `--run`, `--serve`, `--clean`, `--dump`) | done |
| dev server with COOP/COEP | `web/serve.py` | done |
| harness page | `web/index.html`, `web/src/main.js` | done |
| the check | `web/src/recomp_check.c`, `web/src/run-node.js` | done |
| setup and troubleshooting | `web/README.md` | done |
| ignore rules | `.gitignore` (`/web/build/`, `/web/*.wasm`, …) | done |
| regression test | `tests/test_web_port.py` (skips without emcc) | done |

`--dump` is a refusal, not a stub: it names Phase 3 and exits 3, because the dump has to become
recompiled C first (§6.1) and the guest has to move (M1) before a wasm build could run it.

## 10. M1: the relocated layout, and the guard that makes a mistake loud

The decision, in one sentence: **the guest keeps the console's addresses, and `RT_HOST`
translates them.** Rewriting the guest's numbers (relinking every module to a new base) would
mean the lifted code disagrees with every pointer the game computes, compares and stores; a
translation at the single place an address becomes a pointer keeps both true at once.

`runtime/web_layout.h` (included by `recomp.h` under `__wasm__`) gives each guest region a
window in the one linear memory:

| region | guest | guest size | wasm window | wasm size |
| --- | --- | --- | --- | --- |
| modules | `0x7100000000` | 8 GiB (reserved) | `0x10000000` | 1280 MiB |
| heap | `0x7400000000` | 8 GiB | `0x60000000` | 1 GiB |
| stacks | `0x7700000000` | 2 GiB | `0xA0000000` | 768 MiB |
| thread-local | `0x7780000000` | 16 MiB | `0xD0000000` | 16 MiB |
| alias | `0x6000000000` | 64 GiB | — page table, §11 | — |

Emscripten's own memory is `[0, 0x08000000)` (static data, then its heap) and the 32 MiB above
the windows is its stack, which sits at the top of the memory. The module is built with
`-sINITIAL_MEMORY=3584MB` and **no growth**, so nothing Emscripten does can move a window.

Translation is five unsigned compares, hottest first (`modules`, `heap`, then `stacks`,
`alias`, `thread-local`), each one subtract and compare; an address in none of them calls
`rt_wasm_fault`, which the embedder defines — the port makes it `rt_trap`, the same place a
bad guest access ends up on the native build. `rt_wasm_untranslate` is the exact inverse, for
the host handing a pointer back (`host.h`'s `H2G`). Seven `_Static_assert`s in the header hold
the layout together at compile time: ordered, non-overlapping, above Emscripten's heap, below
its stack, under 4 GiB.

What `./web/build.sh --run` prints now (Node 24; the same module in Chrome 158 reports the same
lines):

```
[wasm] guest 0x7100000000 -> host 0x8000000
[wasm] guest 0x6000000000 -> host 0xa0000000
[wasm] wasm32: guest addresses translate into 5 windows below 4 GiB (M1; no truncation)
[wasm] modules   guest 7100000000..711fffffff -> wasm 08000000..27ffffff (512 MiB)
[wasm] heap      guest 7400000000..743fffffff -> wasm 28000000..67ffffff (1024 MiB)
[wasm] stacks    guest 7700000000..772fffffff -> wasm 68000000..97ffffff (768 MiB)
[wasm] threadlocal guest 7780000000..7780ffffff -> wasm 98000000..98ffffff (16 MiB)
[wasm] alias     guest 6000000000..603dffffff -> wasm a0000000..ddffffff (992 MiB)
[wasm] window: 3424 MiB of 3584 MiB, host 128 MiB below and 32 MiB above
[wasm] layout: 5 windows mapped and writable, one past each end traps
[wasm] guard: 6 of 6 out-of-window addresses trapped
```

Each window is checked end to end — first byte, last byte, the inverse translation of both,
and that one address past the end traps rather than wrapping into the next window. Then all
five windows are written through and read back: the memory is really there, not just arithmetic
(`layout` writes a word 0x500 bytes into each window's first page and reads it). The guard is
then exercised on six addresses that a broken port would reach by accident: 0, just below the
modules window, `NATIVE_BASE` (the end of the module reservation), the gap between the
thread-local area and the alias, one past the alias window, and all-ones.

The 128-bit tests moved into the modules window with it, so `ld128`/`cas128` are now exercised
through the translation rather than at a host address — the same code path the lifted game uses.

The `host.h` duplication is a real risk (the header cannot include `host.h`, which includes
`<windows.h>`, and `recomp.h` is the guest's contract), so `tests/test_web_port.py` parses both
files and fails if a base, a size or the total ever disagrees — including that the TLS window
is exactly `kernel.c`'s `TLR_AREA`.

What M1 does **not** settle, plainly:

- **No boot.** "Boot to the first kernel call" is the second half of this milestone and it needs
the recompiled game, so it moves with Phase 3. What is proven is the model, not the game
running on it.
- **The sizes are budgets, not measurements.** The heap window is 1 GiB of the guest's 8, and
the modules window 1536 MiB of the 8 GiB reservation. The heap will be sized from what the game
asks `svcSetHeapSize` for. Until then a guest access past a window traps — the guard's intended
failure. The alias is no longer a window at all: §11 made it a page table, which is what freed
the 992 MiB the modules window grew into.
- **The modules window is the one budget that may be too small.** The guest reserves 8 GiB for
  modules (`0x7100000000` to `NATIVE_BASE`), because every NRO — fighters included — has a fixed
  address in it from the dump's module table; the base game's own modules are tens of MB, so
  512 MiB is most likely plenty, but only the dump can say. Phase 3 must check the window against
  every NRO's `[base, base + image_size)`; a miss traps with the address, and widening it takes
  space from the alias, which the handle refactor frees.
- **Emscripten's heap is not bounded by the header.** `layout` checks `__heap_base` is below
the first window, but with no growth `sbrk` can still walk *up* into it; nothing in the C
prevents a large `malloc`. The port's own allocations must stay small (guest memory is
windows, not `malloc`), and Phase 3 should add a startup assertion on the current break
(`sbrk(0)`) and an allocation wrapper that refuses to cross the limit.
- **Single-threaded.** One stack window and one TLS window exist because M2 decides how guest
threads share them; nothing here races.
- **`host.h` is still native.** Its `P`/`G2H`/`H2G` macros assume `RT_MEMBASE`; they become
`rt_wasm_translate`/`rt_wasm_untranslate` when the host runtime is first built for wasm
(Phase 3), not before.

## 11. §4 A: the alias area, as a page table

The alias was the largest single obstacle in the memory model: the game reserves 62 GiB of it
(`svcMapMemory` gives a range of heap memory a second name so the GPU can see it), and 62 GiB
does not exist inside a 4 GiB wasm instance. The refactor keeps the *addresses* and drops the
*address space*.

`runtime/alias.h` (translation, inline) and `runtime/alias.c` (tables, map/unmap):

- the alias is still `0x6000000000 + offset`, 64 GiB of guest span;
- a sparse page table resolves it: blocks of 16 MiB, 4096 of them (the whole span), 4 KiB pages
  — `svcMapMemory`'s granularity, which `kernel.c` already rejects anything else for;
- a page's entry is **the host offset of the page it aliases** — the heap page — not a fresh
  allocation. That is what the alias means: `kernel.c` maps `src` (heap) to `dst` (alias), the
  same bytes. So there is no copy, no extra physical pool, and a write through either name is
  one write, which is exactly what the GPU path depends on;
- blocks are allocated on the first map in them from a fixed arena of 512 blocks — 8 GiB of live
  alias span in 8 MiB of tables — and returned to a free list when their last page unmaps;
- translation is two loads and an add; 0 means "not mapped", and 0 is never a valid guest page
  (offset 0 is Emscripten's own first page).

A map is checked *before* anything is installed, so a refusal (misaligned, out of range, arena
full) leaves nothing half-mapped. An unmapped access traps with the guest address, through the
same `rt_wasm_fault` the windows use — a null alias pointer now fails loudly instead of reading
Emscripten's data segment, which is what a naive 32-bit cast would have done.

What it frees: the 992 MiB alias window is gone, and it went to the modules — 512 MiB → 1536 MiB
(§10's budget problem, where the module reservation is 8 GiB). The whole layout is now 3344 MiB
of windows with 112 MiB left for Emscripten's stack and slack, against 3424 MiB before.

What `./web/build.sh --run` prints for it:

```
[wasm] guest 0x6000000000 -> alias page table, 4096 blocks of 16 MiB, 0 page(s) named before the game maps anything
[wasm] alias: 65536 MiB of guest span in a page table of 4096 blocks of 16 MiB, 0 block(s) in use
[wasm] alias: 4 pages under 2 blocks, 16 KiB of live span, 32 KiB of tables
[wasm] alias: unmap frees blocks, reset leaves 0 block(s) and 0 page(s)
```

and the tests behind those lines, in `web/src/recomp_check.c`'s `alias_area_checks()`:

| test | what it proves |
| --- | --- |
| two heap pages named in the alias, read through both names | the alias is the heap's bytes |
| write through the alias, read at the heap address (and back) | one write, not a copy |
| the same bytes under a second alias name | the game's "one buffer, two views" works |
| unmap one page of a two-page mapping | granularity is really 4 KiB; the neighbour survives |
| access an unmapped alias page | it traps with the guest address |
| misaligned map, map off the end | refused, nothing installed |
| unmap everything, then reset | blocks and pages return to zero |

What it does **not** do, plainly:

- **The kernel is not wired to it.** `svcMapMemory`/`UnmapMemory` are native Windows code
  (`kernel.c`); Phase 3 replaces their `VirtualAlloc`/`VirtualFree` with `rt_alias_map`/
  `rt_alias_unmap` and their page bookkeeping with the table. Nothing here calls the game yet.
- **8 GiB of live alias span is a cap**, one number (`RT_ALIAS_MAX_BLOCKS`). A title that maps
  more gets a refused map (0) — the port must log it rather than ignore the return value.
- **Two loads per alias access.** That is the price of not having address space; if M7 finds it
  hot, a one-entry translation cache ("last page") is the obvious next step, and the check's
  granularity tests already pin the semantics such a cache must keep.
- **The GPU address space is a different thing.** `nvmm` handles and the GPU's own addresses
  (`gpu.c`) are Phase 4's work; this milestone is only the CPU-visible alias area.
- **`H2G` of an aliased pointer answers the heap name.** A host offset under the alias has two
  guest names and the offset cannot say which; the heap name is always valid and is the same
  bytes, so that is the answer `rt_wasm_untranslate` gives.

## 12. Phase 3, as far as it goes without the game

Phase 3 is "compile the recompiled game to wasm". The game's own C needs the dump, but almost
nothing *else* does: whether the lifter's output compiles at all on wasm32, and whether it runs,
are questions this repository can answer today. They are answered, with a stand-in module written
in exactly the emitted shape (`web/src/fixture`, modelled on `tools/mac/boottest/main`).

```
$ ./web/build.sh --generated web/src/fixture --run
building the port with web/src/fixture
  web/build/ssbu.wasm  18408 bytes
running the port under v24.22.1
[port] f_7100000100 through a tail call: x0 = 0x2234, heap+0x1008 = 0x2234
[port] alias write: heap+0x4040 = 0xc0ffee
[port] hookable function via its slot: heap+0x1080 = 0x5eed, 1 slot(s) registered at start-up
[port] guest ok: 4 functions ran on wasm32, memory through the windows and the alias table
port run passed
```

That is lifted code -- `X(n)`, `SP`, `ld64`/`st64`, `TAIL`, `RT_HOOK`, `rt_target` and
`musttail`, the shapes `tools/lift.py` emits -- compiled by emcc and executed: a tail call through
the lookup cache into a function that reads and writes guest memory through the M1 windows, a
write through an alias address resolved by the §11 page table, and a hookable function reached
through its slot, which registered itself from a start-up constructor. The port's side is
`web/src/port.c`: `rt_lookup` over the module table, `rt_lookup_cached`, `rt_hook_add`, `rt_trap`,
`rt_fatal`, `rt_wasm_fault` and `rt_call`. It is deliberately not `host.c` -- the loader, kernel,
fibers and D3D11 in that file are the rest of Phase 3, and they come with the module image.

Three findings that only a compiler could produce, and that the real build depends on:

1. **`musttail` is not in wasm32's default feature set, and is dropped with a warning.** The
   fixture emits 3 `return_call` instructions with `-mtail-call` and 0 without it; without the
   flag every guest tail call becomes an ordinary call and the host stack grows on every dispatch
   (the guest's own loop and jump-table code is nearly all tail calls). `build.sh --generated`
   passes the flag. The engine must implement the tail-call proposal: Chrome 112+, Node 24 --
   **Safari was not verified**, and if it lacks it, the build still links but runs with a growing
   stack.
2. **Exception landing sites have a path, but not the Windows one.** The lifter emits MSVC
   `__try`/`__except`; `recomp.h` maps both to C++ `try`/`catch` for non-Windows builds (the
   Linux build compiles those files as C++ for the same reason), and that compiles for wasm32.
   The runtime half -- `rt_unwind_jumpto` and an `RtEhSignal` throw -- is `runtime/linux/eh.cpp`'s
   work, ported, and it is not done: a module with landing sites needs it before those functions
   can be entered. The check above only proves the *generated* half compiles.
3. **The emitted code is warning-clean apart from its own habits.** Every function declares
   `nf/zf/cf/vf` and `ex_a/ex_v` it may not use, and a hook slot's initializer lists two of its
   three members; the port build silences exactly those two warnings and nothing else.

What Phase 3 still needs, in the order it unblocks:

| piece | needs | why it is not here |
| --- | --- | --- |
| the generated tree | the dump, `scripts/setup.py` | ~60 GB and 16 GB RAM, §6.1 |
| the loader | the generated tree's `g_module.c` tables and image | it reads the images, applies relocations and binds imports (`host.c`'s `bind_module`) |
| the kernel | the loader | 2286 lines of Windows code: handles, threads, `svcMapMemory` (now `rt_alias_map`), fibers |
| exceptions | the kernel | `rt_unwind_jumpto` for wasm's exception handling |
| `--dump` | all of the above | today it refuses, with exit 3, naming `setup.py` |

`--dump` remains a refusal rather than a stub, and that is the honest state: the pipeline behind
it is built and tested, and the input is the one thing I cannot obtain - the dump has to be read
where it lives, on a machine with the ~60 GB of space, and the wasm build can run there too
(`./web/build.sh --generated ssbu-recomp/build/work/gen_eh_o2 --run`). `--generated` accepts either the build tree
(a directory per module, as `tools/recomp.py` writes it) or a single module's directory, and the
port's lookup covers `main`, `subsdk0` and `sdk` through weak references, so a partial build links
and runs what it has.

## 13. M2: threads, waits and fibres on wasm

M2 asks whether the concurrency model works: guest threads, kernel waits, fibres, and the
isolation that makes wasm threads legal. The runtime is written against Win32's threading API,
and each platform port supplies it (`runtime/linux/win32.c` on pthreads, `runtime/macos/` on
Mach). wasm now has its own: `runtime/web/include/windows.h` and `runtime/web/win32_wasm.c`,
with everything above them unchanged.

What the layer provides: `CreateThread`/`WaitForSingleObject`/`CloseHandle`, events, recursive
critical sections, condition variables on real pthread ones, `Sleep`, the clock, and the fibre
API (below). Built with `-pthread`, so the linear memory is a `SharedArrayBuffer`, a global is
shared by every thread, and atomics are real - including the 16-byte ones the CPU's `ldxp`/`stxp`
need, which wasm has no instruction for and libatomic does with a lock in that shared memory.

```
$ ./web/build.sh --threads --run
[threads] 4 threads, 200000 locked increments each: 800000
[threads] 4 threads, 200000 atomic increments each: 800000
[threads] 128-bit fetch_add on 4 threads: 80000
[threads] 8 threads created at once: the first ran after 191.0 ms, the last after 285.9 ms
[threads] thread: 74.3 ms to its first instruction, then the event woke it in 156.7 us
[threads] a second thread: 81.7 ms to park, then a 82.7 us wake
[threads] fibres: 100000 handoffs each way, 321 ns per switch (a stack switch is ~100 ns)
[threads] ok
```

Those numbers are Node 24 on this chat's 4-core VM; they are the shape of the model, not a
benchmark of the browser you will run it in.

**Threads are expensive to start and cheap to wake.** A new host thread takes 74-240 ms to reach
its first instruction - V8 creates an isolate and instantiates the module in it - and that cost
is mostly parallel: eight created at once all run 0.29 s later, not 8 x 0.24 s. A wake of a
parked thread is 80-160 us. So guest threads must be created at boot, in a batch, and not during
gameplay; a fighter loading its threads mid-match would hitch by about 100 ms per thread, which is
what `SSBU_THREAD_RECYCLING` exists for natively and what the port needs from the start.

**Fibres are the good news.** wasm cannot switch stacks from C, so `SwitchToFiber` here wakes the
target thread and blocks the caller: a fibre is a parked host thread. Between fibres that are
both hot, a handoff measured 0.2-0.3 us - about 3x the native `rt_fiber_switch`, and far below
anything that matters per frame. The catch is memory and worker slots: each fibre is a real
thread with its own stack (1 MB here), so the pool has to be sized for the game's thread count,
and the 240 ms start-up is paid per worker. The alternative, if a title needs hundreds of fibres,
is wasm's stack-switching or Asyncify; nothing in this milestone forecloses it, but the API above
would stay the same and only `win32_wasm.c` would change.

What M2 does **not** settle:

- **The kernel above this layer is not ported.** `runtime/kernel.c`'s thread objects, handles,
  waits and the fibre scheduler (`hle_fiber.c`) are Phase 3's, and they are what turns these
  primitives into guest threads.
- **The browser path is not wired.** `web/serve.py` sends COOP/COEP and the harness page reports
  `crossOriginIsolated: true`, so the isolation that wasm threads require is there; but the
  threaded module has only been built and run for Node (`-sENVIRONMENT=node`). A browser build
  needs `-sENVIRONMENT=web,worker`, the worker script served alongside, and a second run to prove
  it under the preview host.
- **Pool sizing for the real game is unknown.** The test uses a pool of 8; the game's thread
  count is not known without the dump, and Emscripten grows past the pool by spawning workers at
  runtime - at the same ~100 ms each.
- **The event number is a parked wake.** A handoff between running threads is ~0.3 us (the fibre
  line); 80-160 us is the cost of waking one the OS has parked, which is the case a frame's
  pacing should avoid depending on.

## Appendix: how the probes were run

```
source ~/emsdk/emsdk_env.sh
emcc -O1 -I ossu/runtime probe.c -o probe.js && node probe.js
```

with `probe.c` including `recomp.h` and calling `rt_rsqrt_est`, `ld/st/cas64`,
`ld/lda/cas128`, `umulh64`, `smulh64`, `clz64`, `cls32`, `ror32`, `rev32_64`,
`rt_crc32_bits`/`rt_crc32b` and the `f2i32`/`f2u64` helpers. Expected values were computed
independently in Python from the definitions in `runtime/recomp.h`.

The browser probes behind §2 and §4(B) were run in this chat's cloud browser (Chrome 158,
Apple M5 Pro) through the chat's browser tools, not from a build: `navigator.gpu` /
`requestAdapter()` / `adapter.limits`, the WebGL2 unmasked renderer string, and
hand-assembled one-section wasm modules for the memory64 checks (a memory section whose
limits flags are `0x04`/`0x05`, plus an export section so the memory could be grown from JS),
instantiated from hex literals. Nothing was added to the repository to produce them.

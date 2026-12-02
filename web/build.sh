#!/usr/bin/env bash
# One command for the WebAssembly port (docs/WEB_PORT_PLAN.md).
#
#   ./web/build.sh                 build what needs no game data, and check it
#   ./web/build.sh --run           ... then run the check under Node and return its status
#   ./web/build.sh --serve [PORT]  ... then serve web/ for a browser (COOP/COEP on), default 8000
#   ./web/build.sh --generated <dir> [--run]   the port: generated C -> wasm -> run (Phase 3)
#   ./web/build.sh --threads [--run]  threads, atomics, events and fibres on wasm (M2)
#   ./web/build.sh --dump <path>   a full build from a game dump (Phase 3: not implemented yet)
#   ./web/build.sh --clean         remove everything this script wrote
#
# --no-game is the default and is what CI can run: runtime/recomp.h's contract has no game data
# in it, so the check program builds from this checkout alone (see web/README.md).
#
# Environment: EMSDK (default ~/emsdk), EMCC, NODE, JOBS.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/.." && pwd)
out=$here/build
mode=no-game
dump=
gen=
run=0
serve=0
port=8000
clean=0

say() { printf '%s\n' "$*"; }
die() { printf 'build.sh: %s\n' "$*" >&2; exit 2; }

while [ $# -gt 0 ]; do
    case $1 in
        --no-game) mode=no-game ;;
        --dump) shift; [ $# -gt 0 ] || die "--dump needs a path"; mode=dump; dump=$1 ;;
        --generated) shift; [ $# -gt 0 ] || die "--generated needs a directory"; mode=generated; gen=$1 ;;
        --threads) mode=threads ;;
        --run) run=1 ;;
        --serve) serve=1; if [ $# -gt 1 ] && [ "${2#-}" = "$2" ]; then port=$2; shift; fi ;;
        --clean) clean=1 ;;
        -h|--help) sed -n '2,15p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) die "unknown option: $1 (try --help)" ;;
    esac
    shift
done

if [ "$clean" = 1 ]; then
    rm -rf "$out"
    say "removed $out"
    exit 0
fi

# ---- the game build (Phase 3) -----------------------------------------------------------
# Handled before the toolchain is looked for: this path must say what is missing whether or not
# emcc is installed, because the answer is about the dump and the generated C, not about emcc.
build_game() {
    [ -n "$dump" ] || die "--dump needs a path"
    [ -e "$dump" ] || die "no such dump: $dump"
    cat >&2 <<EOF
build.sh: --dump $dump

The game build is Phase 3 and is not in this phase yet (docs/WEB_PORT_PLAN.md §5). What is
missing is not the dump: scripts/setup.py turns the dump into the recompiled C, which has to
exist before anything can be compiled to wasm (§6.1 says where that can run - a self-hosted
runner on the machine holding the dump, or a larger runner with the dump fetched from storage).

Nothing was built, and nothing was written. The pipeline itself is ready and proven with a
stand-in module: ./web/build.sh --generated web/src/fixture --run.
EOF
    exit 3
}

if [ "$mode" = dump ]; then build_game; fi

# ---- the toolchain ---------------------------------------------------------------------
# emcc from PATH, or from an Emscripten SDK checkout (docs: web/README.md installs one without
# root). Nothing here installs anything.
find_emcc() {
    if [ -n "${EMCC:-}" ]; then printf '%s' "$EMCC"; return; fi
    if command -v emcc >/dev/null 2>&1; then command -v emcc; return; fi
    for sdk in "${EMSDK:-}" "${HOME:-}/emsdk" "${HOME:-}/.emsdk" /opt/emsdk; do
        [ -n "$sdk" ] || continue
        for c in "$sdk/upstream/emscripten/emcc" "$sdk/emscripten/emcc"; do
            [ -x "$c" ] && { printf '%s' "$c"; return; }
        done
    done
}
emcc=$(find_emcc)
if [ -z "$emcc" ]; then
    cat >&2 <<'EOF'
build.sh: no emcc found.

Install the Emscripten SDK (no root needed) and try again:

    git clone --depth 1 https://github.com/emscripten-core/emsdk ~/emsdk
    ~/emsdk/emsdk install latest && ~/emsdk/emsdk activate latest
    source ~/emsdk/emsdk_env.sh && ./web/build.sh

web/README.md has the details, including what to do when the SDK is somewhere else (set EMSDK
or EMCC).
EOF
    exit 2
fi

find_node() { command -v "${NODE:-node}" 2>/dev/null || true; }
node=$(find_node)

mkdir -p "$out"
jobs=${JOBS:-$( (nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4) )}

version=$("$emcc" --version 2>/dev/null | head -1 || echo 'emcc (unknown version)')
say "emcc:      $version"
say "output:    $out"

# ---- what needs no game data ------------------------------------------------------------
# The contract check: recomp.h's helpers against their definitions, compiled exactly as a port
# would compile them (wasm32, -O2, no Emscripten-specific defines), then run under Node.
build_check() {
    local src=$here/src/recomp_check.c cflags
    # -msimd128: recomp.h's rt_vnan* / rt_nan_any* work on 16-byte vector types, and every browser
    # that has WebGPU has wasm SIMD (the port needs both, docs/WEB_PORT_PLAN.md §3.5).
    cflags=(-O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter -msimd128)
    say ""
    say "building the recompilation contract check"
    # The memory is fixed at 3584 MB and may not grow: the guest's five windows are placed above
    # Emscripten's own heap and below its stack (runtime/web_layout.h), so growth would run into
    # them. COMMIT is virtual; the engine backs pages as they are touched, as the native build's
    # 512 GiB reservation was never resident either.
    "$emcc" "${cflags[@]}" -I "$root/runtime" \
        -sMODULARIZE=1 -sEXPORT_NAME=createRecompCheck -sENVIRONMENT=web,node \
        -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=3584MB -sSTACK_SIZE=1MB -sEXIT_RUNTIME=1 \
        -sFILESYSTEM=0 -o "$out/recomp_check.js" "$src" "$root/runtime/alias.c"
    local bytes
    bytes=$(wc -c < "$out/recomp_check.wasm" | tr -d ' ')
    say "  $out/recomp_check.wasm  $bytes bytes"
    cat > "$out/build.json" <<JSON
{
  "emcc": $(printf '%s' "$version" | sed 's/\\/\\\\/g; s/"/\\"/g' | sed 's/^/"/; s/$/"/'),
  "wasm_bytes": $bytes,
  "mode": "$mode",
  "built": "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
}
JSON
}

# ---- the port (Phase 3's pipeline) -------------------------------------------------------
# A generated module's C, as tools/recomp.py writes it, linked with the port's runtime and run.
# The directory holds the generated .c files and their module table (g_module.c);
# web/src/fixture is the stand-in used until a dump exists, in exactly the emitted shape.
build_port() {
    local cflags bytes srcs=()
    [ -d "$gen" ] || die "no such generated directory: $gen (web/src/fixture is the stand-in)"
    # Either one module's directory (the fixture, or a single generated module) or a build tree
    # with the modules one level down - tools/recomp.py writes build/main, build/subsdk0, build/sdk
    # and one g_module.c each, and they are linked together.
    shopt -s nullglob
    if [ -f "$gen/g_module.c" ]; then srcs=("$gen"/*.c); else srcs=("$gen"/*/*.c); fi
    shopt -u nullglob
    [ ${#srcs[@]} -gt 0 ] || die "no generated sources in $gen (expected g_module.c there or one level down)"
    say "  $((${#srcs[@]})) source(s) from $gen"
    # STACK_SIZE is 16 MB: lifted code runs on the host stack, one C frame per guest frame, and
    # the native build gives each guest thread 512 MB of it. It sits in RT_WEB_HOST_TOP, above
    # every window (runtime/web_layout.h).
    # -mtail-call: TAIL()/RT_TAIL use __attribute__((musttail)) on every guest tail call, and
    # without the wasm tail-call feature clang drops the attribute with a warning - the code then
    # grows the host stack on every dispatch instead of reusing the frame. Measured: the same
    # module emits return_call with this flag and none without it.
    cflags=(-O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable \
            -Wno-missing-field-initializers -msimd128 -mtail-call)
    say ""
    say "building the port with $gen"
    "$emcc" "${cflags[@]}" -I "$root/runtime" \
        -sMODULARIZE=1 -sEXPORT_NAME=createPort -sENVIRONMENT=node \
        -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=3584MB -sSTACK_SIZE=16MB -sEXIT_RUNTIME=1 \
        -sFILESYSTEM=0 -o "$out/ssbu.js" "${srcs[@]}" "$here/src/port.c" "$root/runtime/alias.c"
    bytes=$(wc -c < "$out/ssbu.wasm" | tr -d ' ')
    say "  $out/ssbu.wasm  $bytes bytes"
    cat > "$out/build.json" <<JSON
{
  "emcc": $(printf '%s' "$version" | sed 's/\\/\\\\/g; s/"/\\"/g' | sed 's/^/"/; s/$/"/'),
  "wasm_bytes": $bytes,
  "mode": "generated",
  "generated": $(printf '%s' "$gen" | sed 's/\\/\\\\/g; s/"/\\"/g' | sed 's/^/"/; s/$/"/'),
  "built": "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
}
JSON
}

# ---- M2: threads, atomics, events, fibres -------------------------------------------------
# Built with -pthread: the memory becomes a SharedArrayBuffer, the atomics become real, and
# Emscripten runs the program on a worker pool. runtime/web/win32_wasm.c is the runtime's Win32
# threading API implemented on those threads, which is what the kernel above it will call.
build_threads() {
    local cflags bytes
    cflags=(-O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter -msimd128 -mtail-call)
    say ""
    say "building the thread test (-pthread, a pool of 8)"
    "$emcc" "${cflags[@]}" -I "$root/runtime" -I "$root/runtime/web/include" -pthread \
        -sPTHREAD_POOL_SIZE=8 \
        -sMODULARIZE=1 -sEXPORT_NAME=createThreads -sENVIRONMENT=node \
        -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=3584MB -sSTACK_SIZE=8MB -sEXIT_RUNTIME=1 \
        -sFILESYSTEM=0 -o "$out/threads.js" "$here/src/thread_test.c" "$root/runtime/web/win32_wasm.c"
    bytes=$(wc -c < "$out/threads.wasm" | tr -d ' ')
    say "  $out/threads.wasm  $bytes bytes"
    cat > "$out/build.json" <<JSON
{
  "emcc": $(printf '%s' "$version" | sed 's/\\/\\\\/g; s/"/\\"/g' | sed 's/^/"/; s/$/"/'),
  "wasm_bytes": $bytes,
  "mode": "threads",
  "built": "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
}
JSON
}

case $mode in
    no-game) build_check ;;
    generated) build_port ;;
    threads) build_threads ;;
esac

# ---- run it ----------------------------------------------------------------------------
if [ "$run" = 1 ]; then
    if [ -z "$node" ]; then
        die "no node found (set NODE=/path/to/node): the check runs under Node 18 or newer"
    fi
    say ""
    if [ "$mode" = generated ]; then
        say "running the port under $("$node" --version 2>/dev/null || echo Node)"
        "$node" "$here/src/run-port.js" "$out"
        say "port run passed"
    elif [ "$mode" = threads ]; then
        say "running the thread test under $("$node" --version 2>/dev/null || echo Node)"
        "$node" "$here/src/run-threads.js" "$out"
        say "thread test passed"
    else
        say "running the check under $("$node" --version 2>/dev/null || echo Node)"
        "$node" "$here/src/run-node.js" "$out"
        say "check passed"
    fi
fi

# ---- serve it --------------------------------------------------------------------------
if [ "$serve" = 1 ]; then
    say ""
    exec "$(command -v python3 || command -v python)" "$here/serve.py" --port "$port"
fi

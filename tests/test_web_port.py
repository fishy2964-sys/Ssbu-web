"""The wasm build system (docs/WEB_PORT_PLAN.md Phase 2), checked without a game dump.

Four things the phase promises, and each has a test here rather than a claim in a document:

  - `web/build.sh --no-game` builds the recompilation-contract check and it passes under Node,
    and the check proves the M1 layout: guest addresses translate into windows that are really
    mapped, and an address outside every window traps instead of truncating (needs emcc and
    Node, so it skips where the Emscripten SDK is not installed — CI installs it, and the SDK's
    path is found through EMCC, EMSDK or ~/emsdk);
  - `runtime/web_layout.h` cannot include `host.h` (it includes `<windows.h>`), so it repeats the
    guest's constants: this fails if the two ever disagree, rather than the port silently using
    a stale base;
  - `--dump` refuses before anything else and names Phase 3, with no emcc needed;
  - `web/serve.py` sends the cross-origin isolation headers (and `--no-isolation` does not),
    because a threaded build without them silently runs single-threaded;
  - `.gitignore` refuses everything the build writes, so a full build's output cannot be
    committed by accident.
"""
from pathlib import Path
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
WEB = ROOT / 'web'


def emcc():
    """The Emscripten compiler: $EMCC, PATH, or an SDK checkout (what build.sh does)."""
    if os.environ.get('EMCC'):
        return os.environ['EMCC']
    found = shutil.which('emcc')
    if found:
        return found
    for sdk in filter(None, (os.environ.get('EMSDK'), os.path.expanduser('~/emsdk'), '/opt/emsdk')):
        for rel in ('upstream/emscripten/emcc', 'emscripten/emcc'):
            candidate = Path(sdk) / rel
            if candidate.is_file() and os.access(candidate, os.X_OK):
                return str(candidate)
    return None


def node():
    return os.environ.get('NODE') or shutil.which('node')


def serve_module():
    spec = importlib.util.spec_from_file_location('web_serve', WEB / 'serve.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(*args, timeout=600):
    return subprocess.run(['bash', str(WEB / 'build.sh'), *args], cwd=ROOT, capture_output=True,
                          text=True, timeout=timeout)


class Files(unittest.TestCase):
    def test_the_build_script_documents_its_options(self):
        r = build('--help')
        self.assertEqual(r.returncode, 0, r.stderr)
        for option in ('--no-game', '--run', '--serve', '--dump', '--clean'):
            self.assertIn(option, r.stdout)

    @unittest.skipUnless(shutil.which('git'), 'needs git')
    def test_gitignore_refuses_everything_a_build_writes(self):
        """A full build is derived from the game: the whole output folder is ignored, not just
        the extensions, so nothing generated can be committed by naming it something new."""
        for path in ('web/build/recomp_check.js', 'web/build/recomp_check.wasm', 'web/build/build.json',
                     'web/build/ssbu.wasm', 'web/build/obj/main/g0000.o', 'web/dist/anything',
                     'dump/main.nso', 'build-linux/ssbu'):
            with self.subTest(path=path):
                r = subprocess.run(['git', 'check-ignore', '-q', '--no-index', path], cwd=ROOT,
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, f'{path} is not ignored: a build could commit it')

    @unittest.skipUnless(emcc(), 'needs the Emscripten SDK')
    def test_a_generated_directory_that_is_not_there_is_said_so(self):
        r = build('--generated', str(ROOT / 'no-such-generated'))
        self.assertEqual(r.returncode, 2)
        self.assertIn('no such generated directory', r.stderr)

    def test_a_dump_build_refuses_before_phases_it_needs(self):
        r = build('--dump', str(ROOT))
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertIn('Phase 3', r.stderr)
        self.assertIn('Nothing was built', r.stderr)

    def test_a_dump_path_that_is_not_there_is_said_so(self):
        r = build('--dump', str(ROOT / 'no-such-dump'))
        self.assertEqual(r.returncode, 2)
        self.assertIn('no such dump', r.stderr)


class Layout(unittest.TestCase):
    """runtime/web_layout.h's windows against the guest layout it mirrors (M1, plan §10).

    The header repeats runtime/host.h's and runtime/kernel.c's constants because it cannot include
    host.h (it includes <windows.h>) and recomp.h is part of the guest's contract. A base that
    drifts there is a guest address translated into the wrong window, which is the class of bug
    M1 exists to make impossible - so the duplication is checked, not trusted.
    """

    def define(self, text, name):
        m = re.search(rf'^#define {name}\s+(0x[0-9a-fA-F]+|\d+)[uUlL]*\b', text, re.M)
        self.assertIsNotNone(m, f'{name} is not defined')
        return int(m.group(1), 0)

    def headers(self):
        return (ROOT / 'runtime' / 'alias.h').read_text() + (ROOT / 'runtime' / 'web_layout.h').read_text()

    def test_the_windows_mirror_the_guest_layout(self):
        host = (ROOT / 'runtime' / 'host.h').read_text()
        kernel = (ROOT / 'runtime' / 'kernel.c').read_text()
        web = self.headers()
        # the guest bases are the guest's own
        self.assertEqual(self.define(web, 'RT_WEB_MODULES_GUEST'), 0x7100000000)
        # ... and the modules window is a budget inside the guest's reservation (0x7100000000 ->
        # NATIVE_BASE is 8 GiB: every NRO has a fixed address in it), never outside it
        reservation = self.define(host, 'NATIVE_BASE') - self.define(web, 'RT_WEB_MODULES_GUEST')
        self.assertEqual(reservation, 0x200000000)
        self.assertLessEqual(self.define(web, 'RT_WEB_MODULES_GUEST') + self.define(web, 'RT_WEB_MODULES_SIZE'),
                             self.define(host, 'NATIVE_BASE'))
        self.assertEqual(self.define(web, 'RT_WEB_HEAP_GUEST'), self.define(host, 'HEAP_BASE'))
        self.assertEqual(self.define(web, 'RT_WEB_STACK_GUEST'), self.define(host, 'STACK_BASE'))
        self.assertEqual(self.define(web, 'RT_WEB_TLS_GUEST'), self.define(host, 'KERNEL_BASE'))
        self.assertEqual(self.define(web, 'RT_WEB_TLS_SIZE'), self.define(kernel, 'TLR_AREA'))
        # (the alias is a page table now, not a window: runtime/alias.h carries its guest base)
        self.assertEqual(self.define(web, 'RT_ALIAS_GUEST'), self.define(host, 'ALIAS_BASE'))
        self.assertEqual(self.define(web, 'RT_ALIAS_SIZE'), self.define(host, 'ALIAS_SIZE'))

    def test_no_window_is_larger_than_the_guest_region_it_stands_for(self):
        host = (ROOT / 'runtime' / 'host.h').read_text()
        web = self.headers()
        self.assertLessEqual(self.define(web, 'RT_WEB_MODULES_SIZE'),
                             self.define(host, 'NATIVE_BASE') - self.define(web, 'RT_WEB_MODULES_GUEST'))
        self.assertLessEqual(self.define(web, 'RT_WEB_HEAP_SIZE'), self.define(host, 'HEAP_LIMIT'))
        self.assertLessEqual(self.define(web, 'RT_WEB_STACK_SIZE'), self.define(host, 'STACK_SIZE'))

    def test_the_windows_fit_in_one_wasm32_memory(self):
        web = self.headers()
        end = self.define(web, 'RT_WEB_TLS_OFF') + self.define(web, 'RT_WEB_TLS_SIZE')   # RT_WEB_WINDOW_END
        self.assertLessEqual(end + self.define(web, 'RT_WEB_HOST_TOP'), self.define(web, 'RT_WEB_MEMORY_BYTES'))
        self.assertLessEqual(self.define(web, 'RT_WEB_MEMORY_BYTES'), 1 << 32)

    def test_the_alias_table_covers_the_guest_alias_with_pages_the_kernel_maps(self):
        """The table's block size must divide the alias, its pages must be svcMapMemory's 4 KiB,
        and its arena must cover a useful span - those are the three numbers the translation
        (alias.h's rt_alias_translate) assumes."""
        web = self.headers()
        kernel = (ROOT / 'runtime' / 'kernel.c').read_text()
        self.assertEqual(self.define(web, 'RT_ALIAS_PAGE'), 0x1000)
        self.assertEqual(self.define(web, 'RT_ALIAS_SIZE') % (1 << self.define(web, 'RT_ALIAS_BLOCK_BITS')), 0)
        self.assertGreaterEqual(self.define(web, 'RT_ALIAS_MAX_BLOCKS') * (1 << self.define(web, 'RT_ALIAS_BLOCK_BITS')),
                                2 << 30, 'the arena must hold at least 2 GiB of live alias span')
        # (kernel.c refuses a map that is not 4 KiB aligned, which is the granularity chosen here)
        self.assertIn('(at & 0xFFF)', kernel)


class Isolated(unittest.TestCase):
    """web/serve.py's headers, against a real server on an ephemeral port."""

    def setUp(self):
        self.serve = serve_module()
        self.addCleanup(self.stop)

    def start(self, isolation=True):
        self.server = self.serve.make_server(0, '127.0.0.1', isolation)
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.addCleanup(self.stop)
        return f'http://127.0.0.1:{self.port}/'

    def stop(self):
        server = getattr(self, 'server', None)
        if server is not None:
            server.shutdown()
            server.server_close()
            self.thread.join(timeout=10)
            self.server = None

    def get(self, path, isolation=True):
        url = self.start(isolation)
        with urllib.request.urlopen(url + path, timeout=20) as r:
            # (lower-cased: http.server writes "Content-type" for the file type and our own
            # headers in their usual spelling, and the header names are case-insensitive)
            status, headers, body = r.status, {k.lower(): v for k, v in r.headers.items()}, r.read()
        self.stop()
        return status, headers, body

    def test_the_page_is_cross_origin_isolated(self):
        status, headers, body = self.get('index.html')
        self.assertEqual(status, 200)
        self.assertEqual(headers.get('cross-origin-opener-policy'), 'same-origin')
        self.assertEqual(headers.get('cross-origin-embedder-policy'), 'require-corp')
        self.assertEqual(headers.get('cross-origin-resource-policy'), 'same-origin')
        self.assertIn(b'WebAssembly port harness', body)

    def test_the_wasm_module_is_served_as_wasm(self):
        if not (WEB / 'build' / 'recomp_check.wasm').is_file():
            self.skipTest('not built yet: run ./web/build.sh')
        status, headers, body = self.get('build/recomp_check.wasm')
        self.assertEqual(status, 200)
        self.assertEqual(headers.get('content-type'), 'application/wasm')
        self.assertEqual(body[:4], b'\0asm')

    def test_no_isolation_leaves_the_headers_out(self):
        _status, headers, _body = self.get('index.html', isolation=False)
        self.assertNotIn('cross-origin-opener-policy', headers)
        self.assertNotIn('cross-origin-embedder-policy', headers)


@unittest.skipUnless(emcc(), 'needs the Emscripten SDK (EMCC, EMSDK or ~/emsdk)')
class Port(unittest.TestCase):
    """Phase 3's pipeline: generated C in, wasm out, run (docs/WEB_PORT_PLAN.md §12).

    The generated tree is web/src/fixture, written in tools/lift.py's emitted shape, because the
    game's own output needs a dump. What is tested is the pipeline and the ABI, not the game.
    """

    def compile(self, src, *flags):
        return subprocess.run([emcc(), '-O2', '-std=gnu11', '-I', str(ROOT / 'runtime'), '-c', str(src),
                               '-o', os.devnull, *flags], capture_output=True, text=True, timeout=300)

    def test_the_port_builds_a_generated_module_and_runs_it(self):
        if not node():
            self.skipTest('needs Node to run the module')
        r = build('--generated', str(WEB / 'src' / 'fixture'), '--run')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('[port] guest ok', r.stdout)
        # lifted code actually executed: a tail call through rt_target, a heap read/write, a
        # write through the alias page table, and a hook slot registered at start-up
        self.assertIn('x0 = 0x2234, heap+0x1008 = 0x2234', r.stdout)
        self.assertIn('heap+0x4040 = 0xc0ffee', r.stdout)
        self.assertIn('1 slot(s) registered at start-up', r.stdout)

    def test_the_emitted_shape_needs_the_wasm_tail_call_feature(self):
        """TAIL()/musttail is dropped with a warning without -mtail-call, which turns every guest
        tail call into a call that grows the host stack. The build passes the flag; this is what
        says so if it ever stops."""
        src = WEB / 'src' / 'fixture' / 'g0000.c'
        without = self.compile(src)
        self.assertIn("unknown attribute 'musttail'", without.stderr)
        with_flag = self.compile(src, '-mtail-call')
        self.assertEqual(with_flag.returncode, 0, with_flag.stderr)
        self.assertNotIn('musttail', with_flag.stderr)

    def test_the_thread_layer_builds_and_runs(self):
        """M2's mechanism (plan §13): the runtime's Win32 threading API on wasm threads, with
        shared memory, real atomics, an event wait and fibres."""
        if not node():
            self.skipTest('needs Node to run the module')
        r = build('--threads', '--run')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('[threads] ok', r.stdout)
        # a global in linear memory, incremented by four threads under a lock and by atomics
        self.assertIn('locked increments each: 800000', r.stdout)
        self.assertIn('atomic increments each: 800000', r.stdout)
        # the 16-byte read-modify-write ldxp/stxp needs: libatomic's lock, in shared memory
        self.assertIn('128-bit fetch_add on 4 threads: 80000', r.stdout)
        # the fibre mapping, whose whole point is that it is cheap
        self.assertIn('handoffs each way', r.stdout)
        self.assertIn('[threads] fibres:', r.stdout)

    def test_a_build_tree_is_found_one_level_down(self):
        """The real output is a directory per module (build/main, build/subsdk0, ...), each with
        its own g_module.c. The fixture is the same shape, so the tree form can be tested with it."""
        if not node():
            self.skipTest('needs Node to run the module')
        with tempfile.TemporaryDirectory() as tmp:
            main = Path(tmp) / 'main'
            main.mkdir()
            for f in (WEB / 'src' / 'fixture').glob('*.c'):
                shutil.copy(f, main / f.name)
            (Path(tmp) / 'subsdk0').mkdir()
            r = build('--generated', tmp, '--run')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('module tables: 1 loaded, 4 functions', r.stdout)
        self.assertIn('[port] guest ok', r.stdout)

    def test_exception_landing_sites_compile_as_cpp_for_wasm(self):
        """tools/lift.py emits MSVC __try/__except; recomp.h maps them to C++ try/catch off
        Windows, and that compiles for wasm32 - so the game's landing sites have a path, though
        the runtime side of it (rt_unwind_jumpto) is not ported yet."""
        snippet = ('#include "recomp.h"\n'
                   'extern "C" void f(Cpu *c) { u64 sp_ = c->sp; int lp_ = 0; __try { c->x[0] = 1; }\n'
                   '  __except (rt_eh_filter(0, sp_, 0)) { lp_ = 1; } (void)lp_; }\n')
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'landing.cpp'
            src.write_text(snippet)
            r = subprocess.run([emcc(), '-O2', '-fms-extensions', '-I', str(ROOT / 'runtime'),
                                '-x', 'c++', '-c', str(src), '-o', os.devnull],
                               capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr)


@unittest.skipUnless(emcc(), 'needs the Emscripten SDK (EMCC, EMSDK or ~/emsdk)')
class Build(unittest.TestCase):
    def test_the_contract_check_builds_and_passes(self):
        if not node():
            self.skipTest('needs Node to run the module')
        r = build('--run')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('[wasm] ok', r.stdout)
        # the numbers the check is there to produce, so a regression is a diff rather than a feeling
        self.assertIn('rsqrt: 4096 inputs, 0 mismatches', r.stdout)
        self.assertIn('crc32: tables; crc32c: bitwise', r.stdout)
        self.assertIn('128-bit: ld/st/cas/lda/cas128 ok', r.stdout)
        self.assertIn('nan: 39 float, 11 double, 4 vector cases', r.stdout)
        # the negation the port must use instead of unary minus, and why (plan §9, recomp.h)
        self.assertIn('rt_fnegS gives ffc00000', r.stdout)
        # M1: the guest's own addresses are windows in one memory, and the guard fires outside
        # them - the truncation the Phase 2 check reported is gone (plan §10)
        self.assertIn('4 windows below 4 GiB, the alias as a page table', r.stdout)
        self.assertIn('layout: 4 windows mapped and writable, one past each end traps', r.stdout)
        self.assertIn('guard: 6 of 6 out-of-window addresses trapped', r.stdout)
        self.assertNotIn('truncate', r.stdout)
        # §4 A: the alias is a page table, and both names for one range are one range of bytes
        self.assertIn('alias: 4 pages under 2 blocks', r.stdout)
        self.assertIn('alias: unmap frees blocks, reset leaves 0 block(s) and 0 page(s)', r.stdout)

    def test_the_build_describes_what_it_made(self):
        build()
        info = json.loads((WEB / 'build' / 'build.json').read_text())
        self.assertGreater(info['wasm_bytes'], 1024)
        self.assertEqual(info['mode'], 'no-game')
        self.assertIn('emcc', info)


if __name__ == '__main__':
    unittest.main()

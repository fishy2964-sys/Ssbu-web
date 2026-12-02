#!/usr/bin/env python3
"""The dev server for the WebAssembly port.

Serves web/ with the three headers a threaded wasm build needs:

    Cross-Origin-Opener-Policy: same-origin
    Cross-Origin-Embedder-Policy: require-corp
    Cross-Origin-Resource-Policy: same-origin

Without them the page is not cross-origin isolated, SharedArrayBuffer is missing, and Emscripten
threads (and the 16-byte atomics that lower to them, docs/WEB_PORT_PLAN.md §3.4) silently fall
back or fail - the failure mode is a build that runs single-threaded, which looks fine until it
is not. Serving through this script is therefore part of the setup, not a convenience.

It binds 0.0.0.0 so a browser outside this machine can reach it: the chat's cloud browser is a
different host from the shell, and 127.0.0.1 would only serve the shell's own loopback.

    ./web/serve.py                 # http://localhost:8000/
    ./web/serve.py --port 9000
    ./web/serve.py --no-isolation  # older browsers, or to compare against the unisolated path

This is a development server: no TLS, no auth, no caching. Do not expose it beyond your network.
"""
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import argparse
import functools
import sys

WEB = Path(__file__).resolve().parent

ISOLATION = {
    "Cross-Origin-Opener-Policy": "same-origin",
    "Cross-Origin-Embedder-Policy": "require-corp",
    "Cross-Origin-Resource-Policy": "same-origin",
}

# Python's mimetypes table has no .wasm on every platform, and the wrong type makes the browser
# refuse instantiateStreaming (the page then re-fetches it as an ArrayBuffer, with console noise
# that looks like a server bug).
TYPES = {
    ".wasm": "application/wasm",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".json": "application/json",
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
}


def isolation_headers(isolation=True):
    """The isolation headers every response carries (also what tests/test_web_port.py checks)."""
    return dict(ISOLATION) if isolation else {}


class Handler(SimpleHTTPRequestHandler):
    isolation = True
    extensions_map = {**SimpleHTTPRequestHandler.extensions_map, **TYPES}

    def end_headers(self):
        for name, value in isolation_headers(self.isolation).items():
            self.send_header(name, value)
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def guess_type(self, path):
        return TYPES.get(Path(str(path)).suffix.lower()) or super().guess_type(path)

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (self.address_string(), fmt % args))


def make_server(port, host="0.0.0.0", isolation=True):
    class Bound(Handler):
        pass
    Bound.isolation = isolation
    return ThreadingHTTPServer((host, port), functools.partial(Bound, directory=str(WEB)))


def main(argv=None):
    parser = argparse.ArgumentParser(description="Serve web/ with the headers a threaded wasm build needs.")
    parser.add_argument("--port", type=int, default=8000, help="port to listen on (default 8000)")
    parser.add_argument("--host", default="0.0.0.0", help="address to bind (default 0.0.0.0)")
    parser.add_argument("--no-isolation", action="store_true", help="omit COOP/COEP (no SharedArrayBuffer)")
    args = parser.parse_args(argv)
    server = make_server(args.port, args.host, not args.no_isolation)
    host, port = server.server_address[:2]
    print(f"serving {WEB} on http://{host}:{port}/", file=sys.stderr)
    if args.no_isolation:
        print("cross-origin isolation is off: threads and SharedArrayBuffer will not be available", file=sys.stderr)
    else:
        print("cross-origin isolation on (COOP same-origin, COEP require-corp)", file=sys.stderr)
    print("open the page in a browser, or press Ctrl-C to stop", file=sys.stderr)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("", file=sys.stderr)
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())

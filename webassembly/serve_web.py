#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Local HTTP server for Hitman 2: Silent Assassin Recomp (WebAssembly + pthreads + OffscreenCanvas).
Serves ./web with Cross-Origin-Opener-Policy and Cross-Origin-Embedder-Policy headers
required by SharedArrayBuffer / WebAssembly pthreads in Chrome and Firefox.
"""
import argparse
import functools
import http.server
import json
import os
import socketserver
import sys
import urllib.parse

WEB_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "web")
DEV_GAME_DIR = None


class CoopCoepHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".wasm": "application/wasm",
        ".js":   "application/javascript; charset=utf-8",
        ".mjs":  "application/javascript; charset=utf-8",
        ".json": "application/json; charset=utf-8",
    }

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        if DEV_GAME_DIR:
            parsed = urllib.parse.urlsplit(self.path)
            if parsed.path == "/__dev_manifest.json":
                files = []
                for root, _, fnames in os.walk(DEV_GAME_DIR):
                    for fn in fnames:
                        low = fn.lower()
                        if low.endswith((".pdb", ".dmp", ".bak")) or low in ("thumbs.db", ".ds_store"):
                            continue
                        full = os.path.join(root, fn)
                        rel = os.path.relpath(full, DEV_GAME_DIR).replace("\\", "/")
                        files.append(rel)
                body = json.dumps(files).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if parsed.path.startswith("/__dev_files/"):
                rel = urllib.parse.unquote(parsed.path[len("/__dev_files/"):]).lstrip("/")
                full = os.path.abspath(os.path.join(DEV_GAME_DIR, rel))
                base = os.path.abspath(DEV_GAME_DIR)
                if not full.startswith(base) or not os.path.isfile(full):
                    self.send_error(404)
                    return
                with open(full, "rb") as fp:
                    data = fp.read()
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
        super().do_GET()


class ReusableThreadingTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("port", nargs="?", type=int, default=8080)
    ap.add_argument("--dev-game-dir", default=None, help="Optional read-only local game_files dir for automated testing")
    ns = ap.parse_args()
    DEV_GAME_DIR = ns.dev_game_dir
    handler = functools.partial(CoopCoepHandler, directory=WEB_DIR)
    with ReusableThreadingTCPServer(("127.0.0.1", ns.port), handler) as httpd:
        print(f"[HM2] Serving {WEB_DIR} on http://localhost:{ns.port} (COOP/COEP enabled)", flush=True)
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\n[HM2] Server stopped.")

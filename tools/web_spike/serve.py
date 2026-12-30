"""serve.py <build folder> [port] [plain]: the page and the build with the headers that SharedArrayBuffer needs, or without."""
import functools
import http.server
import pathlib
import sys

BUILD = pathlib.Path(sys.argv[1])
PAGE = pathlib.Path(__file__).parent


class Handler(http.server.SimpleHTTPRequestHandler):
    def translate_path(self, path):
        name = path.split("?")[0].lstrip("/") or "index.html"
        return str(PAGE / name if name == "index.html" else BUILD / name)

    def end_headers(self):
        if "plain" not in sys.argv:
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        super().end_headers()

    def log_message(self, *_):
        pass


http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[2]) if len(sys.argv) > 2 else 8123), Handler).serve_forever()

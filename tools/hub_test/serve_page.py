# Отдаёт страницу ModHub по http для просмотра в обычном браузере (в игре она открывается с диска, file://).
#
#   python tools/hub_test/serve_page.py [порт]
#   открыть  http://127.0.0.1:<порт>/hub.html?mock      (mock.js подставляет мост и данные)
#
# CSP страницы разрешает скрипты только из file:, поэтому при отдаче 'file:' заменяется на 'self' —
# больше никаких изменений в странице нет.
import http.server
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "builtin", "modhub", "web")


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=ROOT, **kw)

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        path = self.translate_path(self.path.split("?")[0])
        if path.endswith("hub.html") and os.path.isfile(path):
            text = open(path, encoding="utf-8").read().replace("script-src file:", "script-src 'self'") \
                .replace("style-src file:", "style-src 'self'").replace("font-src file:", "font-src 'self'") \
                .replace("img-src file:", "img-src 'self'")
            data = text.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        super().do_GET()

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler).serve_forever()

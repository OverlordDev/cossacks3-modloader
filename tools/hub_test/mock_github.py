# Подставной «GitHub» для проверок ModHub (tools/hub_test): API, raw, скачивание релизов, codeload.
#
#   python mock_github.py <порт>
#
# Один процесс, стандартная библиотека. Готовит набор модов — хороших и заведомо плохих архивов —
# и отвечает так же, как отвечал бы GitHub (коды, ETag, X-RateLimit-*, редиректы). Пути:
#   /raw/<owner>/<repo>/<branch>/index.json     индекс verified-модов
#   /api/...                                    поиск, репозитории, релизы, readme, zipball
#   /dl/<owner>/<repo>/releases/download/<tag>/<asset>
#   /codeload/<owner>/<repo>/zip/refs/heads/<branch>
#   /_ctl/publish?mod=good_mod&version=1.1.0    выпустить новую версию (индекс и релизы обновятся)
#   /_ctl/log                                   JSON-журнал запросов (путь + был ли заголовок Authorization)
import hashlib
import io
import json
import sys
import threading
import time
import urllib.parse
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

FIXED = (2026, 1, 1, 0, 0, 0)


def manifest(mod_id, version, extra="", name=None, client="client.lua", files="", requires=""):
    return (
        "return {\n"
        '    id = "%s",\n    name = "%s",\n    version = "%s",\n    author = "Acme",\n'
        '    description = "Test mod %s",\n    client = "%s",\n%s%s%s    multiplayer = "optional",\n}\n'
        % (mod_id, name or mod_id, version, mod_id, client, files, requires, extra)
    )


def build_zip(files, root=None, extra=None):
    """files: {путь: bytes|str}. extra(zf) — добавить особые записи. Возвращает bytes."""
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        for path, data in files.items():
            info = zipfile.ZipInfo((root + "/" if root else "") + path, FIXED)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            zf.writestr(info, data if isinstance(data, bytes) else data.encode("utf-8"))
        if extra:
            extra(zf)
    return buf.getvalue()


def good_files(mod_id, version, **kw):
    return {
        "manifest.lua": manifest(mod_id, version, **kw),
        "client.lua": '-- %s %s\nlog.info("hello from %s")\n' % (mod_id, version, mod_id),
        "README.md": "# %s\n\nA test mod.\n" % mod_id,
    }


# ---------------------------------------------------------------- состояние
class State:
    def __init__(self):
        self.lock = threading.Lock()
        self.versions = {"good_mod": ["1.0.0"], "needs_dep": ["1.0.0"], "old_ml": ["1.0.0"],
                         "tampered_mod": ["1.0.0"], "idmismatch": ["1.0.0"], "community_mod": ["0.5.0"]}
        self.log = []
        self.index_etag_n = 1

    def mod_zip(self, mod_id, version, root=True):
        # детерминированный архив: один и тот же вход — те же байты (sha256 стабилен)
        if mod_id == "good_mod":
            files = good_files("good_mod", version, extra='    modloader = ">=0.1",\n')
            files["audio/readme.txt"] = "data\n"
        elif mod_id == "needs_dep":
            files = good_files("needs_dep", version, requires='    requires = { "good_mod" },\n')
        elif mod_id == "old_ml":
            files = good_files("old_ml", version, extra='    modloader = ">=9.0",\n')
        elif mod_id == "tampered_mod":
            files = good_files("tampered_mod", version)
        elif mod_id == "idmismatch":
            files = good_files("some_other_id", version)
        elif mod_id == "community_mod":
            files = good_files("community_mod", version, extra='    tags = { "demo" },\n')
            files["web/page.html"] = "<html><body>hi</body></html>\n"
        elif mod_id == "norelease":
            files = good_files("norelease", "0.1.0")
        elif mod_id == "noasset":
            files = good_files("noasset", "2.0.0")
        else:
            return None
        return build_zip(files, root=("%s-%s" % (mod_id, version)) if root else None)


STATE = State()


def bad_zip(kind):
    base = good_files("bad_mod", "1.0.0")
    if kind == "bad_slip":
        return build_zip({**base, "../evil.lua": "x = 1"})
    if kind == "bad_slip2":
        return build_zip({**base, "sub/../../evil.lua": "x = 1"})
    if kind == "bad_abs":
        return build_zip({**base, "/etc/evil.lua": "x"})
    if kind == "bad_drive":
        return build_zip({**base, "C:/evil.lua": "x"})
    if kind == "bad_ads":
        return build_zip({**base, "client.lua:stream": "x"})
    if kind == "bad_exe":
        return build_zip({**base, "tools/helper.exe": b"MZ\x90\x00"})
    if kind == "bad_dll":
        return build_zip({**base, "native/hook.DLL": b"MZ\x90\x00"})
    if kind == "bad_con":
        return build_zip({**base, "CON.txt": "x"})
    if kind == "bad_dup":
        return build_zip({**base, "Client.lua": "-- dup"})
    if kind == "bad_symlink":
        def add_link(zf):
            info = zipfile.ZipInfo("link.lua", FIXED)
            info.create_system = 3
            info.external_attr = 0o120777 << 16
            zf.writestr(info, "client.lua")
        return build_zip(base, extra=add_link)
    if kind == "bad_bomb":
        return build_zip({**base, "data/zeros.bin": b"\0" * (100 << 20)})
    if kind == "bad_nomanifest":
        return build_zip({"client.lua": "x = 1"})
    if kind == "bad_lua":
        return build_zip({**base, "client.lua": "this is not lua ("})
    if kind == "bad_missingfile":
        return build_zip({"manifest.lua": manifest("bad_mod", "1.0.0", files='    files = { "lib/none.lua" },\n'),
                          "client.lua": "x = 1"})
    if kind == "bad_manifest_code":
        return build_zip({"manifest.lua": 'return { id = ("x"):rep(3), client = "client.lua" }', "client.lua": "x = 1"})
    if kind == "bad_manifest_loop":
        return build_zip({"manifest.lua": 'while true do end', "client.lua": "x = 1"})
    if kind == "bad_manifest_id":
        return build_zip({"manifest.lua": manifest("bad id!", "1.0.0"), "client.lua": "x = 1"})
    if kind == "bad_multi":
        return build_zip({"a/manifest.lua": manifest("mod_a", "1.0.0"), "a/client.lua": "x = 1",
                          "b/manifest.lua": manifest("mod_b", "1.0.0"), "b/client.lua": "x = 1"}, root="repo")
    if kind == "bad_notzip":
        return b"this is definitely not a zip archive"
    if kind == "bad_collide":
        return build_zip({**good_files("devtools", "1.0.0")})
    return None


BAD = ["bad_slip", "bad_slip2", "bad_abs", "bad_drive", "bad_ads", "bad_exe", "bad_dll", "bad_con", "bad_dup",
       "bad_symlink", "bad_bomb", "bad_nomanifest", "bad_lua", "bad_missingfile", "bad_manifest_code",
       "bad_manifest_loop", "bad_manifest_id", "bad_multi", "bad_notzip", "bad_collide"]


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def index_json():
    mods = []
    with STATE.lock:
        versions = {k: list(v) for k, v in STATE.versions.items()}
    for mod_id in ("good_mod", "needs_dep", "old_ml", "tampered_mod", "idmismatch"):
        vs = []
        for v in sorted(versions[mod_id], key=lambda s: [int(x) for x in s.split(".")], reverse=True):
            z = STATE.mod_zip(mod_id, v)
            digest = sha256(z)
            if mod_id == "tampered_mod":
                digest = "0" * 64
            vs.append({"version": v, "tag": "v" + v, "asset": "%s-%s.zip" % (mod_id, v), "sha256": digest,
                       "size": len(z), "commit": "abc123", "modloader": ">=9.0" if mod_id == "old_ml" else ""})
        entry = {"id": mod_id, "name": mod_id.replace("_", " ").title(), "description": "Mod " + mod_id,
                 "author": "Acme", "repo": "acme/" + mod_id, "tags": ["demo", "test"], "versions": vs}
        if mod_id == "needs_dep":
            entry["requires"] = ["good_mod"]
        mods.append(entry)
    return json.dumps({"schema": 1, "mods": mods}).encode()


def release_json(base, repo, version, assets):
    tag = "v" + version
    return {
        "tag_name": tag, "name": "Release " + version, "body": "Changes in " + version, "draft": False,
        "prerelease": False, "published_at": "2026-01-01T00:00:00Z",
        "zipball_url": base + "/api/repos/%s/zipball/%s" % (repo, tag),
        "assets": [{"name": n, "size": len(b), "download_count": 7,
                    "browser_download_url": base + "/dl/%s/releases/download/%s/%s" % (repo, tag, n)}
                   for n, b in assets],
    }


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _send(self, code, body=b"", ctype="application/json", headers=None):
        if isinstance(body, (dict, list)):
            body = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("X-RateLimit-Remaining", "55")
        self.send_header("X-RateLimit-Reset", "1900000000")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        path = urllib.parse.unquote(url.path)
        q = urllib.parse.parse_qs(url.query)
        base = "http://127.0.0.1:%d" % self.server.server_address[1]
        with STATE.lock:
            STATE.log.append({"path": path + ("?" + url.query if url.query else ""),
                              "auth": self.headers.get("Authorization") is not None,
                              "ua": self.headers.get("User-Agent", "")})

        if path == "/_ctl/log":
            with STATE.lock:
                return self._send(200, list(STATE.log))
        if path == "/_ctl/clear":
            with STATE.lock:
                STATE.log.clear()
            return self._send(200, {"ok": True})
        if path == "/_ctl/publish":
            mod, ver = q["mod"][0], q["version"][0]
            with STATE.lock:
                STATE.versions.setdefault(mod, []).append(ver)
                STATE.index_etag_n += 1
            return self._send(200, {"ok": True})

        parts = [p for p in path.split("/") if p]

        # ---- raw: индекс ----
        if len(parts) >= 5 and parts[0] == "raw" and parts[-1] == "index.json":
            if parts[1] == "acme" and parts[2] == "index":
                body = index_json()
                with STATE.lock:
                    etag = '"idx%d"' % STATE.index_etag_n
                if self.headers.get("If-None-Match") == etag:
                    return self._send(304, b"", headers={"ETag": etag})
                return self._send(200, body, headers={"ETag": etag})
            return self._send(404, {"message": "Not Found"})

        # ---- API ----
        if parts and parts[0] == "api":
            return self.api(parts[1:], q, base)

        # ---- скачивание релизов ----
        if parts and parts[0] == "dl":
            return self.download(parts[1:], base)

        # ---- codeload ----
        if parts and parts[0] == "codeload":
            owner, repo = parts[1], parts[2]
            z = self.zip_for(repo, branch=True)
            if z is None:
                return self._send(404, b"not found", "text/plain")
            return self._send(200, z, "application/zip")

        return self._send(404, {"message": "Not Found"})

    def zip_for(self, repo, branch=False, version=None):
        if repo in BAD:
            return bad_zip(repo)
        if repo in ("norelease", "noasset"):
            return STATE.mod_zip(repo, "1.0.0")
        with STATE.lock:
            vs = STATE.versions.get(repo)
        if vs:
            if version and version not in vs:
                return None  # такого тега нет — как у GitHub, 404
            return STATE.mod_zip(repo, version or vs[-1])
        return None

    def download(self, parts, base):
        # /dl/<o>/<r>/releases/download/<tag>/<asset>  |  /dl/redirect_ok/... | /dl/redirect_evil/...
        if parts and parts[0] == "redirect_ok":
            return self._send(302, b"", headers={"Location": "/dl/" + "/".join(parts[1:])})
        if parts and parts[0] == "redirect_evil":
            return self._send(302, b"", headers={"Location": "http://evil.example.com/steal.zip"})
        if parts and parts[0] == "redirect_loop":
            return self._send(302, b"", headers={"Location": "/dl/redirect_loop"})
        if len(parts) < 6:
            return self._send(404, b"x", "text/plain")
        owner, repo, tag, asset = parts[0], parts[1], parts[4], parts[5]
        if repo == "slow":
            total = 40 << 20
            self.send_response(200)
            self.send_header("Content-Type", "application/zip")
            self.send_header("Content-Length", str(total))
            self.end_headers()
            try:
                sent = 0
                while sent < total:
                    self.wfile.write(b"\0" * 65536)
                    sent += 65536
                    time.sleep(0.02)
            except Exception:
                pass
            return
        z = self.zip_for(repo, version=tag[1:] if tag.startswith("v") else tag)
        if z is None:
            return self._send(404, b"not found", "text/plain")
        return self._send(200, z, "application/zip")

    def api(self, parts, q, base):
        if parts[:2] == ["search", "repositories"]:
            items = [{"full_name": "acme/community_mod", "description": "A community mod", "stargazers_count": 42,
                      "pushed_at": "2026-02-01T00:00:00Z", "owner": {"login": "acme"}, "topics": ["cossacks3-mod", "demo"]},
                     {"full_name": "acme/good_mod", "description": "Same as verified", "stargazers_count": 7,
                      "pushed_at": "2026-02-02T00:00:00Z", "owner": {"login": "acme"}, "topics": ["cossacks3-mod"]},
                     {"full_name": "bad name/with space", "description": "garbage", "stargazers_count": 1},
                     {"full_name": "acme/norelease", "description": "No releases", "stargazers_count": 3,
                      "owner": {"login": "acme"}, "topics": ["cossacks3-mod"]}]
            return self._send(200, {"total_count": len(items), "items": items})
        if parts[0] == "repos" and len(parts) >= 3:
            owner, repo = parts[1], parts[2]
            rest = parts[3:]
            full = owner + "/" + repo
            if repo == "limited":
                return self._send(403, {"message": "API rate limit exceeded"},
                                  headers={"X-RateLimit-Remaining": "0"})
            known = repo in BAD or repo in ("norelease", "noasset", "slow") or repo in STATE.versions
            if not known:
                return self._send(404, {"message": "Not Found"})
            if not rest:
                return self._send(200, {"full_name": full, "default_branch": "dev" if repo == "norelease" else "main",
                                        "description": "repo " + repo, "owner": {"login": owner}})
            if rest[0] == "readme":
                return self._send(200, ("# %s\n\nHello **world**.\n" % repo).encode(), "text/plain")
            if rest[0] == "releases":
                if repo == "norelease":
                    return self._send(404, {"message": "Not Found"}) if len(rest) > 1 else self._send(200, [])
                if repo == "noasset":
                    rel = release_json(base, full, "2.0.0", [])
                    return self._send(200, rel if len(rest) > 1 else [rel])
                if repo in BAD or repo == "slow":
                    asset_name = "%s-1.0.0.zip" % repo
                    rel = release_json(base, full, "1.0.0", [(asset_name, b"x")])
                    return self._send(200, rel if len(rest) > 1 else [rel])
                with STATE.lock:
                    vs = list(STATE.versions.get(repo, []))
                if len(rest) >= 2 and rest[1] == "latest":
                    v = vs[-1]
                    return self._send(200, release_json(base, full, v, [
                        ("source.zip", b"x"), ("%s-%s.zip" % (repo, v), STATE.mod_zip(repo, v))]))
                if len(rest) >= 3 and rest[1] == "tags":
                    tag = rest[2]
                    v = tag[1:] if tag.startswith("v") else tag
                    if v not in vs:
                        return self._send(404, {"message": "Not Found"})
                    return self._send(200, release_json(base, full, v, [("%s-%s.zip" % (repo, v), STATE.mod_zip(repo, v))]))
                return self._send(200, [release_json(base, full, v, [("%s-%s.zip" % (repo, v), STATE.mod_zip(repo, v))])
                                        for v in reversed(vs)])
            if rest[0] == "zipball":
                z = self.zip_for(repo)
                return self._send(200, z, "application/zip") if z else self._send(404, {"message": "Not Found"})
        return self._send(404, {"message": "Not Found"})


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 0
    srv = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    srv.daemon_threads = True
    print("mock github on %d" % srv.server_address[1], flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()

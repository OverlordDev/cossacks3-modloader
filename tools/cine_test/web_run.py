# Проверки страницы Cine Studio в jsdom (Node.js): python tools/cine_test/web_run.py
# Нужны node и npm; jsdom ставится один раз в папку TEMP (в репозиторий ничего не пишется).
import os
import subprocess
import sys
import tempfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    prefix = os.path.join(tempfile.gettempdir(), "hub_web_test")
    os.makedirs(prefix, exist_ok=True)
    modules = os.path.join(prefix, "node_modules")
    npm = "npm.cmd" if os.name == "nt" else "npm"
    if not os.path.isdir(os.path.join(modules, "jsdom")):
        print("ставлю jsdom в", prefix)
        r = subprocess.run([npm, "install", "jsdom@24", "--prefix", prefix, "--no-audit", "--no-fund", "--silent"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode:
            print(r.stdout, r.stderr)
            return r.returncode
    env = dict(os.environ, NODE_PATH=modules)
    r = subprocess.run(["node", os.path.join(HERE, "web_test.js")], env=env, capture_output=True, text=True,
                       encoding="utf-8", errors="replace", timeout=300)
    print((r.stdout or "").strip())
    if r.stderr.strip():
        print(r.stderr.strip())
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())

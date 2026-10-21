# Согласованность модулей api/*.lua между собой и со стендами.
#
#   python tools/check_api_modules.py             # проверить
#   python tools/check_api_modules.py --selftest  # убедиться, что проверка ловит
#
# Модлоадер грузит api/*.lua по порядку имён. Отсюда правила:
#   1. имя файла — NN_имя.lua, номер NN не повторяется (иначе порядок «как повезёт»);
#   2. список модулей в tools/api_test/run.lua идёт по возрастанию и состоит из
#      существующих файлов (удалили или переименовали модуль — стенд тихо грузит
#      призрак или не грузит ничего);
#   3. каждый модуль упомянут хотя бы в одном стенде (tools/api_test/**, tools/*_test.py):
#      модуль, который ни один стенд не поднимает, ломается незамеченным;
#   4. два модуля не создают одну и ту же глобальную таблицу / функцию — второй
#      молча затирает первого.
# Игра не нужна.
import os
import re
import sys

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
API = os.path.join(ROOT, "api")
T = os.path.join(ROOT, "tools", "api_test")

NAME_RE = re.compile(r"^(\d{2})_[a-z0-9_]+\.lua$")


def strip_lua_comments(text):
    text = re.sub(r"--\[(=*)\[.*?\]\1\]", "", text, flags=re.S)
    return re.sub(r"--[^\n]*", "", text)


def run_lua_list(run_lua_text):
    # Первый список имён «"NN_имя", ...» внутри ipairs({ ... }) — это порядок загрузки стенда.
    m = re.search(r"ipairs\(\{(.*?)\}\)\s*do", run_lua_text, re.S)
    if not m:
        return None
    return re.findall(r'"(\d{2}_[a-z0-9_]+)"', m.group(1))


def analyze(names, texts, run_lua_text, test_texts):
    """names — имена файлов api; texts — {имя: текст}; test_texts — тексты стендов."""
    problems = []

    # 1. имена и номера
    seen = {}
    for n in names:
        m = NAME_RE.match(n)
        if not m:
            problems.append("имя '%s' не вида NN_имя.lua" % n)
            continue
        if m.group(1) in seen:
            problems.append("номер %s у двух модулей: %s и %s — порядок загрузки неоднозначен"
                            % (m.group(1), seen[m.group(1)], n))
        else:
            seen[m.group(1)] = n

    # 2. список стенда run.lua
    listed = run_lua_list(run_lua_text)
    if listed is None:
        problems.append("в run.lua не нашёл список модулей ipairs({ ... }) — проверка потеряла опору")
    else:
        stems = {n[:-4] for n in names}
        for s in listed:
            if s not in stems:
                problems.append("run.lua грузит '%s', а файла api/%s.lua нет" % (s, s))
        if listed != sorted(listed):
            problems.append("список модулей в run.lua не по возрастанию: модлоадер грузит по порядку имён")
        if len(set(listed)) != len(listed):
            problems.append("в списке run.lua есть повторы")

    # 3. покрытие стендами
    blob = "\n".join(test_texts)
    for n in names:
        stem = n[:-4]
        if NAME_RE.match(n) and stem not in blob:
            problems.append("модуль %s не упомянут ни в одном стенде — его поломку никто не заметит" % n)

    # 4. глобальные имена
    tables, funcs = {}, {}
    for n in names:
        code = strip_lua_comments(texts.get(n, ""))
        for m in re.finditer(r"^([A-Za-z_]\w*)\s*=\s*\{", code, re.M):
            tables.setdefault(m.group(1), []).append(n)
        for m in re.finditer(r"^function\s+([A-Za-z_]\w*)\s*\(", code, re.M):
            funcs.setdefault(m.group(1), []).append(n)
        methods = {}
        for m in re.finditer(r"^function\s+([A-Za-z_]\w*[.:][A-Za-z_]\w*)\s*\(", code, re.M):
            methods[m.group(1)] = methods.get(m.group(1), 0) + 1
        for name, count in methods.items():
            if count > 1:
                problems.append("%s: функция %s определена %d раза — последняя молча затирает остальные"
                                % (n, name, count))
    for kind, table in (("таблицу", tables), ("функцию", funcs)):
        for name, where in table.items():
            if len(where) > 1:
                problems.append("глобальную %s '%s' создают сразу %s — второй затирает первого"
                                % (kind, name, ", ".join(where)))
    return problems


REF_RE = re.compile(r"\bapi/(\d{2}_[a-z0-9_]+)\.lua")


def stale_refs(names, sources):
    """Ссылки вида api/NN_имя.lua в коде и комментариях на модуль, которого нет.
    sources — {путь: текст}. Это предупреждение, не провал: комментарий не ломает игру,
    но уводит читателя к призраку (так WebUi.cpp ссылался на 79_uirpc вместо 83_uirpc)."""
    stems = {n[:-4] for n in names}
    out = []
    for where, text in sorted(sources.items()):
        for m in REF_RE.finditer(text):
            if m.group(1) not in stems:
                line = text.count("\n", 0, m.start()) + 1
                out.append("%s:%d ссылается на api/%s.lua, а такого модуля нет" % (where, line, m.group(1)))
    return out


def gather_sources():
    src = {}
    for base, exts in ((os.path.join(ROOT, "Modloader For Cossacks 3", "core"), (".cpp", ".h")),
                       (API, (".lua",)), (os.path.join(ROOT, "builtin"), (".lua", ".js", ".html"))):
        for dirpath, _d, files in os.walk(base):
            for f in files:
                if f.endswith(exts) and f != "57_native_catalog.lua":
                    p = os.path.join(dirpath, f)
                    with open(p, encoding="utf-8", errors="replace") as fh:
                        src[os.path.relpath(p, ROOT)] = fh.read()
    return src


def gather():
    names = sorted(n for n in os.listdir(API) if n.endswith(".lua"))
    texts = {}
    for n in names:
        with open(os.path.join(API, n), encoding="utf-8", errors="replace") as fh:
            texts[n] = fh.read()
    with open(os.path.join(T, "run.lua"), encoding="utf-8", errors="replace") as fh:
        run_lua_text = fh.read()
    tests = []
    for base in (T, os.path.join(ROOT, "tools")):
        for dirpath, dirs, files in os.walk(base):
            dirs[:] = [d for d in dirs if d not in ("__pycache__", "broken_mod")]
            for f in files:
                if f.endswith(".lua") or (f.endswith(".py") and f.endswith("_test.py")) or f == "run.py":
                    p = os.path.join(dirpath, f)
                    # сам список модулей в run.lua не считается «стендом» модуля 59 и т.п.:
                    # но он и есть стенд для тех, кого перечисляет — берём его целиком.
                    with open(p, encoding="utf-8", errors="replace") as fh:
                        tests.append(fh.read())
            if base == os.path.join(ROOT, "tools"):
                break  # в tools/ — только верхний уровень, api_test уже обошли
    return names, texts, run_lua_text, tests


GOOD_RUN = 'for _, name in ipairs({ "00_a", "01_b", "90_call" }) do\n  load(name)\nend\n'


def selftest():
    names = ["00_a.lua", "01_b.lua", "90_call.lua"]
    texts = {"00_a.lua": "a = {}\nfunction a.f() end\n",
             "01_b.lua": "b = {}\nfunction b.f() end\nfunction helper() end\n",
             "90_call.lua": "function api_call() end\n"}
    tests = ["00_a 01_b 90_call"]
    cases = []

    def case(title, names_=None, texts_=None, run_=None, tests_=None, expect_clean=False):
        cases.append((title, names_ or names, texts_ or texts, run_ or GOOD_RUN,
                      tests_ if tests_ is not None else tests, expect_clean))

    case("целый набор — чисто", expect_clean=True)
    case("плохое имя файла", names_=names + ["Bad.lua"])
    case("повтор номера", names_=names + ["01_dup.lua"], texts_={**texts, "01_dup.lua": ""},
         tests_=tests + ["01_dup"])
    case("run.lua грузит несуществующий", run_=GOOD_RUN.replace('"90_call"', '"90_call", "91_ghost"'))
    case("run.lua не по возрастанию", run_=GOOD_RUN.replace('"00_a", "01_b"', '"01_b", "00_a"'))
    case("run.lua без списка", run_="print('нет списка')\n")
    case("модуль без стенда", tests_=["00_a 90_call"])
    case("общая таблица", texts_={**texts, "01_b.lua": "a = {}\n"})
    case("общая глобальная функция", texts_={**texts, "00_a.lua": "a = {}\nfunction helper() end\n"})
    case("метод определён дважды", texts_={**texts, "01_b.lua": "b = {}\nfunction b.f() end\nfunction b.f() end\n"})

    failed = 0
    for title, n, t, run_, tt, clean in cases:
        got = analyze(n, t, run_, tt)
        ok = (not got) if clean else bool(got)
        print("%s %s" % ("ok  " if ok else "ПРОВАЛ", title))
        if not ok:
            failed += 1
            for p in got:
                print("   ", p)
    # то, что в комментариях, не считается определением
    commented = {**texts, "01_b.lua": "-- a = {}\n--[[ function helper() end ]]\nb = {}\n"}
    if analyze(names, commented, GOOD_RUN, tests):
        print("ПРОВАЛ: комментарии засчитаны как определения")
        failed += 1
    else:
        print("ok   комментарии не считаются")
    # ссылки на несуществующие модули
    refs = stale_refs(names, {"core/X.cpp": "// см. api/79_uirpc.lua\n// и api/01_b.lua\n"})
    if len(refs) == 1 and "79_uirpc" in refs[0] and "core/X.cpp:1" in refs[0]:
        print("ok   ловит ссылку на несуществующий модуль")
    else:
        print("ПРОВАЛ: ссылки на несуществующие модули", refs)
        failed += 1
    if failed:
        print("проверяльщик модулей api разучился ловить: %d" % failed)
        return 1
    print("проверяльщик модулей api ловит заложенные ошибки")
    return 0


def main():
    if "--selftest" in sys.argv:
        return selftest()
    strict = "--strict" in sys.argv or os.environ.get("C3_STRICT") == "1"
    names, texts, run_lua_text, tests = gather()
    if not names:
        print("api/*.lua не найдены — проверять нечего")
        return 1
    problems = analyze(names, texts, run_lua_text, tests)
    warnings = stale_refs(names, gather_sources())
    if strict:
        problems += ["(строгий режим) " + w for w in warnings]
        warnings = []
    for p in problems:
        print("ПРОБЛЕМА:", p)
    for w in warnings:
        print("ПРЕДУПРЕЖДЕНИЕ:", w)
    if problems:
        print("\nпроблем в модулях api: %d" % len(problems))
        return 1
    print("модули api: %d файлов, номера, список стенда, покрытие и глобальные имена в порядке%s"
          % (len(names), "; предупреждений: %d (см. выше)" % len(warnings) if warnings else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())

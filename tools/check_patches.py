# Патчи скриптов игры: форма блоков и (когда есть файлы игры) якоря.
#
#   python tools/check_patches.py             # проверить
#   python tools/check_patches.py --selftest  # убедиться, что проверка ловит
#
# ЗАЧЕМ. Патч, у которого не нашёлся якорь, ScriptPatch::Apply пропускает с
# LOG_ERROR — а в игре мод просто тихо не работает. Часть таких поломок видна
# без игры, и её ловим здесь:
#   * опечатка в команде (@fnid), @with без @find, пустой @find, пустая вставка,
#     @replace, чей текст объявляет другую функцию, чем названа в команде;
#   * то же во встроенных правках из core/ScriptPatch.cpp (Builtin) и в строках
#     патчей, которые Content.cpp собирает из content.lua.
# Что без игры НЕ проверить: лежат ли якорные строки в её скриптах. Скрипты ищутся
# в C3_SCRIPTS_DIR (папка, где лежит data/scripts), в C3_GAME_DIR и в папках Steam
# (в т.ч. из libraryfolders.vdf); у каждой игровой папки смотрим сначала саму игру,
# потом modloader/cache (там скрипты уже С НАШИМИ правками — сверка по нему менее
# надёжна, и её провалы идут предупреждением, а не ошибкой).
# Если скриптов нет, это громкое «ПРЕДУПРЕЖДЕНИЕ:» — run_tests.py вынесет его в итог
# гейта, а с --strict (или C3_STRICT=1) такой гейт краснеет.
#
# Разбор и применение повторяют core/ScriptPatch.cpp. Менять их надо вместе.
import os
import re
import sys

WARN = "ПРЕДУПРЕЖДЕНИЕ:"          # строгий режим превращает в провал
OPEN = "НЕ ПРОВЕРЕНО В ИГРЕ:"     # известный открытый вопрос: виден в итоге, строгий режим не краснит

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORE = os.path.join(ROOT, "Modloader For Cossacks 3", "core")

FUNC_CMDS = ("replace", "begin", "end", "before", "after")
KNOWN = FUNC_CMDS + ("append", "find", "with")
STR = r'"(?:[^"\\\n]|\\.)*"'


# ---------- разбор патча (как ScriptPatch.cpp: ParseBlocks) ----------

def split_lines(text):
    lines = text.replace("\r\n", "\n").split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    return lines


def parse_blocks(patch_text):
    blocks, in_with = [], False
    for i, l in enumerate(split_lines(patch_text)):
        if l.startswith("@@"):
            continue
        if l.startswith("@"):
            head = l[1:].rstrip(" \t")
            parts = head.split(" ", 1)
            cmd = parts[0].lower()
            arg = parts[1].lstrip(" ") if len(parts) > 1 else ""
            if cmd == "with" and blocks and blocks[-1]["cmd"] == "find":
                in_with = True
                continue
            blocks.append({"cmd": cmd, "arg": arg, "body": [], "with": [], "line": i + 1})
            in_with = False
            continue
        if not blocks:
            continue
        blocks[-1]["with" if in_with else "body"].append(l)
    for b in blocks:
        for k in ("body", "with"):
            while b[k] and not b[k][-1].strip():
                b[k].pop()
    return blocks


def validate_blocks(blocks):
    """Список жалоб на форму патча (то, что видно без текста игры)."""
    out = []
    for b in blocks:
        where = "строка %d: @%s %s" % (b["line"], b["cmd"], b["arg"])
        if b["cmd"] not in KNOWN:
            out.append("%s — неизвестная команда" % where)
        elif b["cmd"] == "with":
            out.append("%s — @with без @find прямо перед ним" % where)
        elif b["cmd"] in FUNC_CMDS and not b["arg"]:
            out.append("%s — не указано имя функции" % where)
        elif b["cmd"] == "find" and not b["body"]:
            out.append("%s — пустой @find" % where)
        elif b["cmd"] == "find" and not b["with"]:
            out.append("%s — @find без @with молча УДАЛИТ найденный текст" % where)
        elif b["cmd"] in ("begin", "end", "before", "after", "append", "replace") and not b["body"]:
            out.append("%s — пустая вставка" % where)
        elif b["cmd"] == "replace":
            first = next((x for x in b["body"] if x.strip()), "")
            m = re.match(r"\s*(?:function|procedure)\s+(\w+)", first, re.I)
            if not m or m.group(1).lower() != b["arg"].lower():
                out.append("%s — текст @replace объявляет не '%s'" % (where, b["arg"]))
    return out


# ---------- применение (как ScriptPatch::Apply) ----------

def is_decl(line, low_name):
    low = line.lower()
    for kw in ("function ", "procedure "):
        if not low.startswith(kw):
            continue
        rest = low[len(kw):].lstrip(" ")
        if not rest.startswith(low_name):
            continue
        after = rest[len(low_name):]
        return not after or not (after[0].isalnum() or after[0] == "_")
    return False


def is_top_decl(line):
    low = line.lower()
    return low.startswith("function ") or low.startswith("procedure ")


def find_function(lines, name):
    low_name = name.lower()
    decl = -1
    for i, l in enumerate(lines):
        if is_decl(l, low_name) and "forward;" not in l.lower():
            decl = i
            break
    if decl < 0:
        return None
    begin = end = -1
    for i in range(decl + 1, len(lines)):
        t = lines[i].rstrip(" \t").lower()
        if i > decl + 1 and is_top_decl(lines[i]):
            break
        if begin < 0 and t == "begin":
            begin = i
        elif begin >= 0 and t == "end;":
            end = i
            break
    if begin < 0 or end < 0:
        return None
    return decl, begin, end


def apply_patch(text, patch_text):
    """Вернёт (новый текст, число применённых блоков, [почему не легли])."""
    lines = split_lines(text)
    failures, applied = [], 0
    for b in parse_blocks(patch_text):
        tag = "@%s %s" % (b["cmd"], b["arg"])
        if b["cmd"] == "append":
            lines.extend(b["body"])
            applied += 1
        elif b["cmd"] == "find":
            if not b["body"]:
                failures.append("%s: пустой @find" % tag)
                continue
            joined = "\n".join(lines) + "\n"
            frm = "\n".join(b["body"])
            to = "\n".join(b["with"])
            if frm not in joined:
                failures.append("%s: текст не найден: %r" % (tag, b["body"][0].strip()))
                continue
            joined = joined.replace(frm, to)
            lines = split_lines(joined)
            applied += 1
        elif b["cmd"] in FUNC_CMDS:
            r = find_function(lines, b["arg"])
            if r is None:
                failures.append("%s: функция не найдена" % tag)
                continue
            decl, begin, end = r
            if b["cmd"] == "replace":
                lines[decl:end + 1] = b["body"]
            elif b["cmd"] == "begin":
                lines[begin + 1:begin + 1] = b["body"]
            elif b["cmd"] == "end":
                lines[end:end] = b["body"]
            elif b["cmd"] == "before":
                i = decl
                while i > 0 and lines[i - 1].rstrip(" \t").startswith("//"):
                    i -= 1
                lines[i:i] = b["body"]
            else:
                lines[end + 1:end + 1] = b["body"]
            applied += 1
        else:
            failures.append("%s: неизвестная команда" % tag)
    return "\n".join(lines) + "\n", applied, failures


# ---------- патчи из C++ ----------

def strip_cpp_comments(code):
    def keep(m):
        s = m.group(0)
        return s if s.startswith('"') else " "
    return re.sub(STR + r"|//[^\n]*|/\*.*?\*/", keep, code, flags=re.S)


def unescape(lit):
    table = {"n": "\n", "r": "\r", "t": "\t"}
    return re.sub(r"\\(.)", lambda m: table.get(m.group(1), m.group(1)), lit[1:-1])


def joined_literals(chunk):
    return "".join(unescape(s) for s in re.findall(STR, chunk))


def builtin_patches(cpp_text):
    """{ключ файла игры: текст патча} из ScriptPatch::Builtin."""
    code = strip_cpp_comments(cpp_text)
    start = code.find("ScriptPatch::Builtin(")
    if start < 0:
        return None
    body = code[start:]
    out = {}
    for m in re.finditer(r"if\s*\(\s*key\s*==\s*(" + STR + r")\s*\)\s*return\s*((?:" + STR + r"\s*)+);", body):
        out[unescape(m.group(1))] = joined_literals(m.group(2))
    return out


def literal_command_problems(cpp_text, who):
    """Строка литерала C++, начинающаяся с '@' и буквы, — команда патча.
    Голое "@" (склейка "@" + имя) и "@@" (комментарий патча) командами не считаются."""
    out = []
    for lit in re.findall(STR, strip_cpp_comments(cpp_text)):
        for line in unescape(lit).replace("\r", "").split("\n"):
            if re.match(r"@[A-Za-z]", line):
                cmd = line[1:].split(" ", 1)[0].lower()
                if cmd not in KNOWN:
                    out.append("%s: неизвестная команда патча в строке %r" % (who, line[:40]))
    return out


# Куски ScriptPatch.cpp, на которых держится порт apply_patch. Если C++ их поменял,
# порт мог разойтись с ним молча — тогда проверка якорей врёт в обе стороны.
TRIPWIRE = (
    ('find("forward;")', "forward-объявления пропускаются"),
    ('t == "begin"', "begin только в нулевой колонке"),
    ('t == "end;"', "end; только в нулевой колонке"),
    ('{ "function ", "procedure " }', "что считается объявлением"),
    ('b.cmd == "replace" || b.cmd == "begin" || b.cmd == "end" || b.cmd == "before" || b.cmd == "after"',
     "список команд над функциями"),
    ('rfind("//", 0) == 0', "@before поднимается выше комментариев"),
)


def tripwire(cpp_text):
    flat = re.sub(r"\s+", " ", strip_cpp_comments(cpp_text))
    return ["ScriptPatch.cpp изменился: нет фрагмента %r (%s) — сверь порт apply_patch в check_patches.py с C++"
            % (frag, why) for frag, why in TRIPWIRE if frag not in flat]


# ---------- сбор ----------

def patch_files():
    found = []
    for base in (os.path.join(ROOT, "builtin"),):
        for dirpath, _dirs, files in os.walk(base):
            for f in files:
                if f.endswith(".patch"):
                    found.append(os.path.join(dirpath, f))
    return sorted(found)


def steam_libraries():
    """Папки Steam: стандартные + пути из libraryfolders.vdf."""
    roots = []
    for pf in ("C:\\Program Files (x86)", "C:\\Program Files"):
        roots.append(os.path.join(pf, "Steam"))
    libs = list(roots)
    for r in roots:
        vdf = os.path.join(r, "steamapps", "libraryfolders.vdf")
        if os.path.isfile(vdf):
            for m in re.finditer(r'"path"\s+"([^"]+)"', read(vdf)):
                libs.append(m.group(1).replace("\\\\", "\\"))
    return libs


def script_bases():
    """[(метка, папка с data/scripts, это_кэш)] в порядке доверия."""
    bases, seen = [], set()

    def add(label, base, cache):
        key = os.path.normcase(os.path.abspath(base))
        if key not in seen and os.path.isdir(os.path.join(base, "data", "scripts")):
            seen.add(key)
            bases.append((label, base, cache))

    env = os.environ.get("C3_SCRIPTS_DIR", "")
    if env:
        add("C3_SCRIPTS_DIR", env, False)
    games = [os.environ.get("C3_GAME_DIR", "")]
    for lib in steam_libraries():
        games.append(os.path.join(lib, "steamapps", "common", "Cossacks 3"))
    for g in games:
        if g:
            add(g, g, False)
    for g in games:
        if g:
            add(os.path.join(g, "modloader", "cache"), os.path.join(g, "modloader", "cache"), True)
    return bases


def read(path):
    with open(path, encoding="utf-8", errors="replace") as fh:
        return fh.read()


def check_all():
    problems, warnings, notes, opens = [], [], [], []

    cpp = os.path.join(CORE, "ScriptPatch.cpp")
    builtin = builtin_patches(read(cpp)) if os.path.isfile(cpp) else None
    if not builtin:
        problems.append("не разобрал ScriptPatch::Builtin в %s — проверка потеряла опору" % cpp)
        builtin = {}
    for key, text in sorted(builtin.items()):
        for p in validate_blocks(parse_blocks(text)):
            problems.append("встроенная правка %s: %s" % (key, p))
    problems += literal_command_problems(read(cpp), "ScriptPatch.cpp") if os.path.isfile(cpp) else []

    content = os.path.join(CORE, "Content.cpp")
    if os.path.isfile(content):
        problems += literal_command_problems(read(content), "Content.cpp")

    files = patch_files()
    for pf in files:
        rel = os.path.relpath(pf, ROOT)
        for p in validate_blocks(parse_blocks(read(pf))):
            problems.append("%s: %s" % (rel, p))

    problems += tripwire(read(cpp)) if os.path.isfile(cpp) else []

    bases = script_bases()
    unverified = []
    for key, text in sorted(builtin.items()):
        verdict = None
        for label, base, is_cache in bases:
            target = os.path.join(base, key.replace("\\", os.sep))
            if not os.path.isfile(target):
                continue
            _t, _n, failures = apply_patch(read(target), text)
            for f in failures:
                if is_cache:
                    warnings.append("якорь не лёг в %s по КЭШУ модлоадера (%s; там скрипты уже с нашими правками): %s"
                                    % (key, label, f))
                else:
                    problems.append("якорь не лёг в %s (%s): %s" % (key, label, f))
            verdict = label
            break
        if verdict is None:
            unverified.append(key)
    if unverified:
        warnings.append("якоря НЕ сверены с игрой (%s): нет data/scripts ни в папке игры, ни в modloader/cache "
                        "— задайте C3_GAME_DIR или C3_SCRIPTS_DIR. Не сверено: %s"
                        % ("все %d" % len(builtin) if len(unverified) == len(builtin)
                           else "%d из %d" % (len(unverified), len(builtin)), ", ".join(unverified)))
    elif builtin:
        notes.append("якоря сверены: " + ", ".join(sorted({b[0] for b in bases})[:3]))

    # Контрольная сумма лобби вычёркивает только строки с 'ML: (Checksum.cpp). Вставка без метки
    # меняет хеш скрипта, если файл в сумму входит; входит ли — в игре не проверено (HANDOFF).
    for key, text in sorted(builtin.items()):
        bare = [b for b in parse_blocks(text) if (b["with"] or b["body"]) and
                not any("'ML:" in l for l in (b["with"] or b["body"]))]
        if bare:
            opens.append("встроенная правка %s вставляет строки без 'ML: — контрольная сумма лобби их "
                         "не вычёркивает; входит ли файл в сумму, неизвестно" % key)

    return problems, warnings, opens, notes, len(builtin), len(files)




# ---------- самопроверка ----------

SCRIPT = """\
// _unit_AddOrder
function _unit_AddOrder(a : Integer) : Pointer;
begin
   Result := nil;
end;

function _other : Integer;
begin
   Result := 1;
end;
"""

GOOD_PATCH = """\
@begin _unit_AddOrder
Log('x');

@find
   Result := 1;
@with
   Result := 2;

@append
// конец
"""


def selftest():
    failed = 0

    def expect(title, cond):
        nonlocal failed
        print("%s %s" % ("ok  " if cond else "ПРОВАЛ", title))
        if not cond:
            failed += 1

    # форма
    expect("целый патч — без жалоб", not validate_blocks(parse_blocks(GOOD_PATCH)))
    bad = {
        "опечатка в команде": "@fnid _unit_AddOrder\nx\n",
        "@with без @find": "@with\nx\n",
        "пустой @find": "@find\n@with\nx\n",
        "функция без имени": "@begin\nx\n",
        "пустая вставка": "@begin _unit_AddOrder\n",
        "@find без @with (удаление)": "@find\n   Result := 1;\n",
        "@replace не той функции": "@replace _unit_AddOrder\nfunction _other : Integer;\nbegin\nend;\n",
    }
    for title, patch in bad.items():
        expect("ловит: " + title, bool(validate_blocks(parse_blocks(patch))))

    # применение
    text, n, fails = apply_patch(SCRIPT, GOOD_PATCH)
    expect("целый патч ложится целиком (3 блока)", n == 3 and not fails)
    expect("вставка после begin на месте", "begin\nLog('x');\n   Result := nil;" in text)
    expect("@find заменил текст", "Result := 2;" in text and "Result := 1;" not in text)
    for title, patch in {
        "функции нет": "@begin _no_such\nx\n",
        "якоря нет": "@find\nнет такой строки\n@with\nx\n",
    }.items():
        _t, n2, f2 = apply_patch(SCRIPT, patch)
        expect("ловит при применении: " + title, n2 == 0 and len(f2) == 1)

    # извлечение из C++
    cpp = ('std::string ScriptPatch::Builtin(const std::string& key)\n{\n'
           '    // комментарий "if (key == \\"x\\") return \\"y\\";"\n'
           '    if (key == "data\\\\scripts\\\\a.script")\n'
           '        return "@begin f\\r\\n"\n'
           '               "x;\\r\\n";\n'
           '    return {};\n}\n')
    got = builtin_patches(cpp)
    expect("извлёк встроенную правку", got == {"data\\scripts\\a.script": "@begin f\r\nx;\r\n"})
    expect("опечатку в литерале C++ видно",
           bool(literal_command_problems('auto s = "@fnid x\\r\\n";', "t.cpp")))
    expect("верный литерал C++ не ругается",
           not literal_command_problems('auto s = "@find\\r\\n" + a + "\\r\\n@with\\r\\n";', "t.cpp"))

    # хитрые случаи Apply: порт обязан вести себя как C++
    quirky = ("function _f : Integer; forward;\n"
              "function _f : Integer;\n"
              "begin\n"
              "  if x then\n"
              "  begin\n"
              "  end;\n"
              "  Result := 1;\n"
              "end;\n")
    t2, n3, f3 = apply_patch(quirky, "@end _f\nMARK;\n")
    expect("@end берёт настоящий end; (не вложенный и не forward)",
           n3 == 1 and t2.index("MARK;") > t2.index("Result := 1;"))

    # трипвайр: исчезнувший из C++ фрагмент должен быть замечен
    good_cpp = " ".join(frag for frag, _ in TRIPWIRE)
    expect("трипвайр молчит на целом C++", not tripwire(good_cpp))
    expect("трипвайр кричит, когда C++ поменялся",
           len(tripwire(good_cpp.replace('t == "end;"', 't == "fin;"'))) == 1)

    # поиск скриптов: без игры и без переменных баз нет, и это должно стать предупреждением
    saved = {k: os.environ.pop(k, None) for k in ("C3_SCRIPTS_DIR", "C3_GAME_DIR")}
    try:
        with __import__("tempfile").TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "data", "scripts"))
            os.environ["C3_SCRIPTS_DIR"] = d
            expect("C3_SCRIPTS_DIR находится", any(b[0] == "C3_SCRIPTS_DIR" for b in script_bases()))
            os.environ["C3_GAME_DIR"] = d + "_нет_такой"
            expect("несуществующая папка игры не считается", all(not b[1].startswith(d + "_нет") for b in script_bases()))
    finally:
        for k in ("C3_SCRIPTS_DIR", "C3_GAME_DIR"):
            os.environ.pop(k, None)
            if saved[k] is not None:
                os.environ[k] = saved[k]

    if failed:
        print("проверяльщик патчей разучился ловить: %d" % failed)
        return 1
    print("проверяльщик патчей ловит заложенные ошибки")
    return 0


def main():
    if "--selftest" in sys.argv:
        return selftest()
    strict = "--strict" in sys.argv or os.environ.get("C3_STRICT") == "1"
    problems, warnings, opens, notes, n_builtin, n_files = check_all()
    if strict:
        problems += ["(строгий режим) " + w for w in warnings]
        warnings = []
    for p in problems:
        print("ПРОБЛЕМА:", p)
    for n in notes:
        print("примечание:", n)
    for w in warnings:
        print(WARN, w)
    for o in opens:
        print(OPEN, o)
    if problems:
        print("\nпроблем в патчах: %d" % len(problems))
        return 1
    print("патчи: встроенных %d, файлов .patch %d — форма в порядке%s"
          % (n_builtin, n_files, "; предупреждений: %d, не проверено в игре: %d (см. выше)" % (len(warnings), len(opens))
             if warnings or opens else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())

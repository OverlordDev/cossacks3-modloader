#include "pch.h"
#include "ScriptPatch.h"
#include "Console.h"
#include "Text.h"

#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <vector>

namespace
{
    std::vector<std::string> SplitLines(const std::string& text)
    {
        std::vector<std::string> lines;
        size_t from = 0;
        while (from <= text.size())
        {
            size_t nl = text.find('\n', from);
            std::string line = text.substr(from, nl == std::string::npos ? std::string::npos : nl - from);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            lines.push_back(line);
            if (nl == std::string::npos)
                break;
            from = nl + 1;
        }
        if (!lines.empty() && lines.back().empty())
            lines.pop_back(); // текст кончался переводом строки
        return lines;
    }

    std::string JoinLines(const std::vector<std::string>& lines)
    {
        std::string out;
        for (const std::string& l : lines)
            out += l + "\r\n";
        return out;
    }

    std::string Lower(std::string s)
    {
        for (char& c : s)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return s;
    }

    std::string TrimRight(std::string s)
    {
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
            s.pop_back();
        return s;
    }

    bool IsIdent(char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_'; }

    // Объявление функции в начале строки: "function Имя" / "procedure Имя" + не буква после имени.
    bool IsDecl(const std::string& line, const std::string& lowName)
    {
        std::string low = Lower(line);
        for (const char* kw : { "function ", "procedure " })
        {
            size_t n = strlen(kw);
            if (low.compare(0, n, kw) != 0)
                continue;
            size_t p = low.find_first_not_of(' ', n);
            if (p == std::string::npos || low.compare(p, lowName.size(), lowName) != 0)
                continue;
            size_t after = p + lowName.size();
            return after >= low.size() || !IsIdent(low[after]);
        }
        return false;
    }

    bool IsTopDecl(const std::string& line)
    {
        std::string low = Lower(line);
        return low.rfind("function ", 0) == 0 || low.rfind("procedure ", 0) == 0;
    }

    // Границы функции: объявление, её begin и end; — все с начала строки (так оформлены lib/*.script).
    struct Range { int decl = -1, begin = -1, end = -1; };

    Range FindFunction(const std::vector<std::string>& lines, const std::string& name)
    {
        Range r;
        std::string lowName = Lower(name);
        for (int i = 0; i < static_cast<int>(lines.size()); ++i)
            if (IsDecl(lines[i], lowName))
            {
                // forward-объявление ("...; forward;") — пропускаем, ищем настоящее
                if (Lower(lines[i]).find("forward;") != std::string::npos)
                    continue;
                r.decl = i;
                break;
            }
        if (r.decl < 0)
            return r;
        for (int i = r.decl + 1; i < static_cast<int>(lines.size()); ++i)
        {
            std::string t = Lower(TrimRight(lines[i]));
            if (i > r.decl + 1 && IsTopDecl(lines[i]))
                break; // дошли до следующей функции — формат не тот
            if (r.begin < 0 && t == "begin")
                r.begin = i;
            else if (r.begin >= 0 && t == "end;")
            {
                r.end = i;
                break;
            }
        }
        if (r.begin < 0 || r.end < 0)
            r.decl = -1;
        return r;
    }

    struct Block
    {
        std::string cmd, arg;
        std::vector<std::string> body, with;
        int line = 0;
    };

    std::vector<Block> ParseBlocks(const std::vector<std::string>& lines)
    {
        std::vector<Block> blocks;
        bool inWith = false;
        for (int i = 0; i < static_cast<int>(lines.size()); ++i)
        {
            const std::string& l = lines[i];
            if (l.rfind("@@", 0) == 0)
                continue;
            if (!l.empty() && l[0] == '@')
            {
                std::string head = TrimRight(l.substr(1));
                size_t sp = head.find(' ');
                std::string cmd = Lower(head.substr(0, sp));
                std::string arg = sp == std::string::npos ? "" : head.substr(head.find_first_not_of(' ', sp));
                if (cmd == "with" && !blocks.empty() && blocks.back().cmd == "find")
                {
                    inWith = true;
                    continue;
                }
                blocks.push_back({ cmd, arg, {}, {}, i + 1 });
                inWith = false;
                continue;
            }
            if (blocks.empty())
                continue; // текст до первой команды — описание патча
            (inWith ? blocks.back().with : blocks.back().body).push_back(l);
        }
        // пустые строки в конце блока — разделители между блоками, не часть вставки
        for (Block& b : blocks)
            for (auto* v : { &b.body, &b.with })
                while (!v->empty() && TrimRight(v->back()).empty())
                    v->pop_back();
        return blocks;
    }

    // Патч может быть в UTF-8 (так сохраняют редакторы) — игре нужен ANSI.
    std::string ToGameEncoding(std::string s)
    {
        if (s.rfind("\xEF\xBB\xBF", 0) == 0)
            return Text::Utf8ToAnsi(s.substr(3));
        bool high = false;
        for (unsigned char c : s)
            if (c >= 0x80) { high = true; break; }
        if (high && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0)
            return Text::Utf8ToAnsi(s);
        return s;
    }
}


namespace
{
    std::mutex g_failMutex;
    std::vector<ScriptPatch::Failure> g_failures;
    std::set<std::string> g_failKeys;      // чтобы перечитывание кеша не плодило копии
    thread_local int g_threadFailed = 0, g_threadBuiltinFailed = 0;
    std::set<std::string> g_notedKeys;     // файлы, для которых уже сказано про версию игры
    std::string g_gameVersion;

    std::string Shorten(std::string s, size_t max)
    {
        s.erase(0, s.find_first_not_of(" \t"));
        for (char& c : s)
            if (c == '\r' || c == '\n' || c == '\t')
                c = ' ';
        if (s.size() > max)
            s = s.substr(0, max) + "...";
        return s;
    }

    // Что перестанет работать, если не лёг встроенный патч файла key (то, что вставляет Builtin).
    std::string BuiltinEffect(const std::string& key)
    {
        if (key == "data\\scripts\\lib\\unit.script")
            return "events unit.order / orders hook (and everything built on them) will not work";
        if (key == "data\\scripts\\lib\\miscext2.script")
            return "event unit.damage will not work";
        if (key == "data\\scripts\\dmscript.global" || key == "data\\scripts\\dmscript.source")
            return "savedata (mod data in saves) will not work";
        return "modloader events may not work";
    }

    std::wstring StatePath()
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring path = exe;
        path.resize(path.find_last_of(L"\\/") + 1);
        return path + L"modloader\\patch_state.txt";
    }

    // Сборка игры, на которой встроенные патчи файла в последний раз легли чисто: "clean=<файл>|<сборка>".
    // Файл ведётся по каждому патчируемому файлу отдельно: чистая сборка одного не значит чистую другого.
    std::mutex g_cleanMutex;
    std::map<std::string, std::string> g_clean; // под g_cleanMutex
    bool g_cleanLoaded = false;

    void LoadClean()
    {
        if (g_cleanLoaded)
            return;
        g_cleanLoaded = true;
        std::ifstream in(StatePath());
        std::string line;
        while (std::getline(in, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            size_t bar = line.find('|');
            if (line.rfind("clean=", 0) == 0 && bar != std::string::npos)
                g_clean[line.substr(6, bar - 6)] = line.substr(bar + 1);
        }
    }

    std::string LoadCleanId(const std::string& key)
    {
        std::lock_guard lock(g_cleanMutex);
        LoadClean();
        auto it = g_clean.find(key);
        return it == g_clean.end() ? std::string() : it->second;
    }

    void SaveCleanId(const std::string& key, const std::string& id)
    {
        std::lock_guard lock(g_cleanMutex);
        LoadClean();
        g_clean[key] = id;
        std::ofstream out(StatePath(), std::ios::trunc);
        if (!out)
            return;
        out << "# game build on which the built-in script patches of each file last applied cleanly\n";
        for (const auto& [k, v] : g_clean)
            out << "clean=" << k << "|" << v << "\n";
    }
}

std::string ScriptPatch::GameBuildId()
{
    static const std::string id = [] {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        WIN32_FILE_ATTRIBUTE_DATA data;
        if (!GetFileAttributesExW(exe, GetFileExInfoStandard, &data))
            return std::string("unknown");
        SYSTEMTIME t;
        FileTimeToSystemTime(&data.ftLastWriteTime, &t);
        char buf[96];
        snprintf(buf, sizeof(buf), "exe %lu bytes, modified %04d-%02d-%02d %02d:%02d", data.nFileSizeLow, t.wYear, t.wMonth,
                 t.wDay, t.wHour, t.wMinute);
        return std::string(buf);
    }();
    return id;
}

void ScriptPatch::NoteGameVersion(const std::string& version)
{
    std::lock_guard lock(g_failMutex);
    g_gameVersion = version;
}

std::vector<ScriptPatch::Failure> ScriptPatch::Failures()
{
    std::lock_guard lock(g_failMutex);
    return g_failures;
}

int ScriptPatch::FailedBlocks(bool builtinOnly)
{
    return builtinOnly ? g_threadBuiltinFailed : g_threadFailed;
}

void ScriptPatch::OnFileBuilt(const std::string& key, bool hadBuiltin, int failedHere, int builtinFailed)
{
    if (builtinFailed == 0 && hadBuiltin && LoadCleanId(key) != GameBuildId())
        SaveCleanId(key, GameBuildId()); // встроенные патчи файла легли — запоминаем сборку игры
    if (failedHere == 0)
        return;

    {
        std::lock_guard lock(g_failMutex);
        if (!g_notedKeys.insert(key).second)
            return; // про этот файл уже сказано (кеш пересобирается)
    }
    if (builtinFailed > 0)
    {
        std::string saved = LoadCleanId(key);
        if (saved.empty())
            LOG_ERROR("[patch] %s: game build [%s]; no record of a build on which the built-in patches of this file matched",
                      key.c_str(), GameBuildId().c_str());
        else if (saved != GameBuildId())
            LOG_ERROR("[patch] %s: the game was updated — built-in patches last matched on [%s], now it is [%s]; "
                      "anchors in core/ScriptPatch.cpp (Builtin) must be rechecked", key.c_str(), saved.c_str(),
                      GameBuildId().c_str());
        else
            LOG_ERROR("[patch] %s: game build is the same [%s] as when the built-in patches matched — "
                      "another mod's patch probably changed the anchor", key.c_str(), saved.c_str());
    }
    else
        LOG_ERROR("[patch] %s: %d block(s) above belong to mods (patches/ or content.lua)%s; check their anchors against "
                  "the game's script on build [%s]", key.c_str(), failedHere,
                  hadBuiltin ? ", the built-in patches of this file matched" : "", GameBuildId().c_str());
}

void ScriptPatch::PrintReport()
{
    std::vector<Failure> list = Failures();
    std::string version;
    {
        std::lock_guard lock(g_failMutex);
        version = g_gameVersion;
    }
    Console::Print("game build: %s%s%s", GameBuildId().c_str(), version.empty() ? "" : ", GetBuildVersion = ", version.c_str());
    {
        std::lock_guard lock(g_cleanMutex);
        LoadClean();
        for (const auto& [k, v] : g_clean)
            Console::Print("built-in patches of %s last matched on: %s", k.c_str(), v.c_str());
    }
    if (list.empty())
    {
        Console::Print("patches: every block applied");
        return;
    }
    Console::Print("patches: %zu block(s) did not apply", list.size());
    for (const Failure& f : list)
        Console::Print("  %s%s:%d @%s %s — %s%s%s", f.builtin ? "[built-in] " : f.generated ? "[content.lua] " : "", f.who.c_str(),
                       f.line, f.cmd.c_str(), f.arg.c_str(), f.why.c_str(), f.effect.empty() ? "" : " => ",
                       f.effect.c_str());
}

int ScriptPatch::Apply(std::string& text, const std::string& patchText, const std::string& who)
{
    std::vector<std::string> lines = SplitLines(text);
    std::vector<Block> blocks = ParseBlocks(SplitLines(ToGameEncoding(patchText)));
    int applied = 0;
    const bool generated = patchText.find("generated from content.lua") != std::string::npos;

    for (const Block& b : blocks)
    {
        auto fail = [&](const char* why) {
            // Ошибка, а не предупреждение: не легший блок — это мод (или нация из content.lua), который
            // тихо работает не так, обычно после обновления игры, когда строка-якорь поменялась.
            Failure f;
            f.who = who;
            f.line = b.line;
            f.cmd = b.cmd;
            f.arg = b.cmd == "find" && !b.body.empty() ? "'" + Shorten(b.body[0], 70) + "'" : b.arg;
            f.why = why;
            f.builtin = who.rfind("modloader/", 0) == 0;
            f.generated = generated;
            if (f.builtin)
                f.effect = BuiltinEffect(who.substr(10));
            ++g_threadFailed;
            g_threadBuiltinFailed += f.builtin ? 1 : 0;
            if (f.builtin)
                LOG_ERROR("[patch] BUILT-IN patch did not apply: %s:%d @%s %s — %s. %s. The game was probably updated; "
                          "the anchor in core/ScriptPatch.cpp needs fixing", who.c_str(), b.line, b.cmd.c_str(), f.arg.c_str(),
                          why, f.effect.c_str());
            else
                LOG_ERROR("[patch] %s:%d @%s %s — %s, block skipped%s", who.c_str(), b.line, b.cmd.c_str(), f.arg.c_str(), why,
                          generated ? " (generated from this mod's content.lua: the game script no longer has the text it expects)"
                                    : " (game updated? the mod's patch needs fixing)");
            std::lock_guard lock(g_failMutex);
            if (g_failKeys.insert(f.who + "|" + std::to_string(f.line) + "|" + f.cmd + "|" + f.arg).second)
                g_failures.push_back(std::move(f));
        };

        if (b.cmd == "append")
        {
            lines.insert(lines.end(), b.body.begin(), b.body.end());
            ++applied;
            continue;
        }
        if (b.cmd == "find")
        {
            if (b.body.empty())
            {
                fail("empty @find");
                continue;
            }
            std::string joined = JoinLines(lines);
            std::string from = JoinLines(b.body), to = JoinLines(b.with);
            from.resize(from.size() - 2); // без последнего перевода строки: ищем и внутри строки
            if (!to.empty())
                to.resize(to.size() - 2);
            int n = 0;
            for (size_t p = 0; (p = joined.find(from, p)) != std::string::npos; p += to.size(), ++n)
                joined.replace(p, from.size(), to);
            if (!n)
            {
                fail("text not found");
                continue;
            }
            lines = SplitLines(joined);
            ++applied;
            continue;
        }

        bool known = b.cmd == "replace" || b.cmd == "begin" || b.cmd == "end" || b.cmd == "before" || b.cmd == "after";
        if (!known)
        {
            fail("unknown command");
            continue;
        }
        Range r = FindFunction(lines, b.arg);
        if (r.decl < 0)
        {
            fail("function not found");
            continue;
        }
        auto at = [&](int index) { return lines.begin() + index; };
        if (b.cmd == "replace")
        {
            lines.erase(at(r.decl), at(r.end + 1));
            lines.insert(at(r.decl), b.body.begin(), b.body.end());
        }
        else if (b.cmd == "begin")
            lines.insert(at(r.begin + 1), b.body.begin(), b.body.end());
        else if (b.cmd == "end")
            lines.insert(at(r.end), b.body.begin(), b.body.end());
        else if (b.cmd == "before")
        {
            // над объявлением обычно стоят комментарии "// _имя" — вставляем выше них
            int i = r.decl;
            while (i > 0 && TrimRight(lines[i - 1]).rfind("//", 0) == 0)
                --i;
            lines.insert(at(i), b.body.begin(), b.body.end());
        }
        else
            lines.insert(at(r.end + 1), b.body.begin(), b.body.end());
        ++applied;
    }
    text = JoinLines(lines);
    return applied;
}

std::string ScriptPatch::Builtin(const std::string& key)
{
    // unit.order: любой приказ любому юниту — игрока, ИИ, из сети, из скриптов. Через одну функцию
    // игры проходят все приказы. Обработчик может вернуть true — приказ не добавится (Result = nil).
    //
    // Сначала явно обнуляем Result, затем используем обычный exit: вариант exit(nil)
    // этот Pascal-парсер не поддерживает. Из-за этого ЛЮБОЙ вызов _unit_AddOrder
    // из game.exec падал с "Compile script error: ModLoader.Call.N" — то есть весь api/38_orders
    // (orders.move/attack/patrol/..., group.move, formation.set, net.order.capture) был мёртв.
    // Проверено 2026-09-27, см. CPP_FIX_REPORT.md §2 (план A2).
    // В текущем скрипте игры itype объявлен как Integer с enum-комментарием
    // ({uid, next,}), поэтому IntToStr(itype) здесь допустим. Если другой билд
    // реально объявит его enum-типом, это будет отдельная несовместимость сигнатуры.
    if (key == "data\\scripts\\lib\\unit.script")
        return "@begin _unit_AddOrder\r\n"
               "DScriptSetgDbgString0('ML:unit.order|'+IntToStr(goHnd)+'|'+IntToStr(itype)+'|'+IntToStr(itrghnd)+'|'+"
               "FloatToStr(ix)+'|'+FloatToStr(iy)); if (DScriptGetgDbgString0='ML:block') then begin Result := nil; exit; end;\r\n";
    // unit.damage: весь урон — ближний бой, выстрелы, картечь, взрывы, по площади — идёт через _misc_DoDamage.
    // Строка та же ('ML:' — вычёркивается из контрольной суммы лобби), но после неё стоит проверка отмены, как у
    // unit.order: страж (событие unit.damage.guard, подписчики только по просьбе мода) может ответить ML:block, и функция
    // выходит до применения урона. Процедура без результата, поэтому exit без значения. В игре НЕ проверено.
    if (key == "data\\scripts\\lib\\miscext2.script")
        return "@begin _misc_DoDamage\r\n"
               "DScriptSetgDbgString0('ML:unit.damage|'+IntToStr(goHnd)+'|'+IntToStr(trgHnd)+'|'+IntToStr(indamage)); "
               "if (DScriptGetgDbgString0='ML:block') then exit;\r\n";
    // savedata: строковая глобальная переменная для данных модов — движок сам пишет её в сейв и читает
    // при загрузке (список serialized в dmscript.source).
    if (key == "data\\scripts\\dmscript.global")
        return "@find\r\n   gpointer_register0 = Pointer\r\n@with\r\n   gstring_modloader_save = String\r\n   gpointer_register0 = Pointer\r\n";
    if (key == "data\\scripts\\dmscript.source")
        return "@find\r\n      [*] = gbool_recordwascleared\r\n@with\r\n      [*] = gbool_recordwascleared\r\n      [*] = gstring_modloader_save\r\n";
    return {};
}

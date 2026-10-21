import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))

# ---------------- ScriptPatch.h ----------------
patch('ScriptPatch.h', '''    std::string Builtin(const std::string& key);
}''', '''    std::string Builtin(const std::string& key);

    // Блок патча, который не лёг (нет функции, нет текста-якоря, неизвестная команда). Копится за всё время
    // работы: консоль (.patches) и Lua (game.patchFailures) показывают список, лог — по одной строке на блок.
    struct Failure
    {
        std::string who;        // "мод/путь файла"; "modloader/..." — встроенный патч
        int line = 0;           // строка блока в файле патча
        std::string cmd, arg;   // @команда и её аргумент (для @find — начало искомого текста)
        std::string why;
        bool builtin = false;   // патч самого модлоадера (события, сохранения)
        bool generated = false; // сгенерирован из content.lua мода
        std::string effect;     // что перестанет работать (только для встроенных)
    };
    std::vector<Failure> Failures();

    // Сколько блоков не легло в ЭТОМ потоке за всё время — Assets::Build берёт разность до/после файла.
    int FailedBlocks();

    // Файл key собран: failedHere блоков не легло, hadBuiltin — среди патчей были встроенные. Сравнивает
    // сборку игры с той, на которой встроенные патчи в последний раз ложились чисто (modloader/patch_state.txt).
    void OnFileBuilt(const std::string& key, bool hadBuiltin, int failedHere);

    // Идентификатор сборки игры: размер и время изменения cossacks.exe (версия игры для нативов в момент
    // сборки кеша ещё недоступна — скриптовый движок не создан).
    std::string GameBuildId();
    // Версия игры из GetBuildVersion — когда станет известна (для отчёта).
    void NoteGameVersion(const std::string& version);

    void PrintReport(); // в консоль (.patches)
}''')
patch('ScriptPatch.h', '#include <string>\n', '#include <string>\n#include <vector>\n')

# ---------------- ScriptPatch.cpp ----------------
patch('ScriptPatch.cpp', '#include <vector>\n', '#include <fstream>\n#include <mutex>\n#include <set>\n#include <vector>\n')

helpers = r'''
namespace
{
    std::mutex g_failMutex;
    std::vector<ScriptPatch::Failure> g_failures;
    std::set<std::string> g_failKeys;      // чтобы перечитывание кеша не плодило копии
    thread_local int g_threadFailed = 0;
    bool g_builtinFailed = false, g_builtinClean = false, g_versionNoted = false;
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
            while (!line.empty() && (line.back() == '
' || line.back() == ' '))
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
        out << "# game build on which the built-in script patches of each file last applied cleanly
";
        for (const auto& [k, v] : g_clean)
            out << "clean=" << k << "|" << v << "
";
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

int ScriptPatch::FailedBlocks()
{
    return g_threadFailed;
}

void ScriptPatch::OnFileBuilt(const std::string& key, bool hadBuiltin, int failedHere)
{
    std::string saved;
    {
        std::lock_guard lock(g_failMutex);
        if (failedHere == 0)
        {
            if (!hadBuiltin)
                return;
            g_builtinClean = true;
        }
        else if (g_versionNoted)
            return;
        else
            g_versionNoted = true;
    }

    if (failedHere == 0)
    {
        // Встроенные патчи этого файла легли — запоминаем сборку игры (если ещё не запомнена).
        if (LoadCleanId(key) != GameBuildId())
            SaveCleanId(key, GameBuildId());
        return;
    }

    // Первый не лёгший блок за запуск: сказать, обновлялась ли игра.
    saved = LoadCleanId(key);
    if (g_builtinFailed)
    {
        if (saved.empty())
            LOG_ERROR("[patch] game build: %s; no record of a build on which the built-in patches matched", GameBuildId().c_str());
        else if (saved != GameBuildId())
            LOG_ERROR("[patch] the game was updated: built-in patches last matched on [%s], now it is [%s] — "
                      "anchors in core/ScriptPatch.cpp (Builtin) must be rechecked", saved.c_str(), GameBuildId().c_str());
        else
            LOG_ERROR("[patch] game build is the same [%s] as when the built-in patches matched — "
                      "another mod's patch probably changed the anchor", saved.c_str());
    }
    else
        LOG_ERROR("[patch] built-in patches matched on this game build [%s]; the blocks above belong to mods "
                  "(patches/ or content.lua), check their anchors against the game's scripts", GameBuildId().c_str());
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
'''
patch('ScriptPatch.cpp', '''int ScriptPatch::Apply(std::string& text, const std::string& patchText, const std::string& who)
{''', helpers + '''
int ScriptPatch::Apply(std::string& text, const std::string& patchText, const std::string& who)
{''')

patch('ScriptPatch.cpp', '''    int applied = 0;

    for (const Block& b : blocks)
    {
        auto fail = [&](const char* why) {
            // Ошибка, а не предупреждение: не легший блок — это мод (или нация из content.lua), который
            // тихо работает не так, обычно после обновления игры, когда строка-якорь поменялась.
            LOG_ERROR("[patch] %s:%d: @%s %s — %s, block skipped (game updated? the mod needs fixing)", who.c_str(),
                      b.line, b.cmd.c_str(), b.arg.c_str(), why);
        };
''', '''    int applied = 0;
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
            if (f.builtin)
                LOG_ERROR("[patch] BUILT-IN patch did not apply: %s:%d @%s %s — %s. %s. The game was probably updated; "
                          "the anchor in core/ScriptPatch.cpp needs fixing", who.c_str(), b.line, b.cmd.c_str(), f.arg.c_str(),
                          why, f.effect.c_str());
            else
                LOG_ERROR("[patch] %s:%d @%s %s — %s, block skipped%s", who.c_str(), b.line, b.cmd.c_str(), f.arg.c_str(), why,
                          generated ? " (generated from this mod's content.lua: the game script no longer has the text it expects)"
                                    : " (game updated? the mod's patch needs fixing)");
            std::lock_guard lock(g_failMutex);
            if (f.builtin)
                g_builtinFailed = true;
            if (g_failKeys.insert(f.who + "|" + std::to_string(f.line) + "|" + f.cmd + "|" + f.arg).second)
                g_failures.push_back(std::move(f));
        };
''')

# ---------------- Assets.cpp ----------------
patch('Assets.cpp', '''        int blocks = 0;
        std::string builtin = ScriptPatch::Builtin(key);
        if (!builtin.empty())
            ScriptPatch::Apply(text, builtin, "modloader/" + key);''', '''        int blocks = 0;
        const int failedBefore = ScriptPatch::FailedBlocks();
        std::string builtin = ScriptPatch::Builtin(key);
        if (!builtin.empty())
            ScriptPatch::Apply(text, builtin, "modloader/" + key);''')
patch('Assets.cpp', '''            LOG_INFO("[patch] %s: %d block(s) from %s", key.c_str(), n, p.mod.c_str());
        }
''', '''            LOG_INFO("[patch] %s: %d block(s) from %s", key.c_str(), n, p.mod.c_str());
        }
        ScriptPatch::OnFileBuilt(key, !builtin.empty(), ScriptPatch::FailedBlocks() - failedBefore);
''')

# ---------------- DevConsole ----------------
patch('DevConsole.cpp', '''            else if (cmd == "scripts")
                ScriptRunner::PrintStats();''', '''            else if (cmd == "scripts")
                ScriptRunner::PrintStats();
            else if (cmd == "patches")
                ScriptPatch::PrintReport();''')
p = 'DevConsole.cpp'
raw = open(p, 'rb').read().decode('utf-8')
lines = raw.split('\r\n')
idx = [i for i, l in enumerate(lines) if l.lstrip().startswith('"  .scripts ')]
assert len(idx) == 1
lines.insert(idx[0] + 1, '            "  .patches            патчи скриптов игры, которые не легли (якорь не найден), сборка игры и когда патчи ложились в последний раз\\n"')
open(p, 'wb').write('\r\n'.join(lines).encode('utf-8'))
print('ok')

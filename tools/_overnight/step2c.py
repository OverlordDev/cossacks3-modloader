import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))

# --- заголовок ---
patch('ScriptPatch.h', '''    // Сколько блоков не легло в ЭТОМ потоке за всё время — Assets::Build берёт разность до/после файла.
    int FailedBlocks();

    // Файл key собран: failedHere блоков не легло, hadBuiltin — среди патчей были встроенные. Сравнивает
    // сборку игры с той, на которой встроенные патчи в последний раз ложились чисто (modloader/patch_state.txt).
    void OnFileBuilt(const std::string& key, bool hadBuiltin, int failedHere);''',
'''    // Сколько блоков не легло в ЭТОМ потоке за всё время (builtinOnly — только встроенных) — Assets::Build
    // берёт разность до/после файла.
    int FailedBlocks(bool builtinOnly = false);

    // Файл key собран: failedHere блоков не легло, из них builtinFailed встроенных; hadBuiltin — среди патчей
    // были встроенные. Сравнивает сборку игры с той, на которой встроенные патчи файла в последний раз ложились
    // чисто (modloader/patch_state.txt), и пишет в лог, обновлялась ли игра.
    void OnFileBuilt(const std::string& key, bool hadBuiltin, int failedHere, int builtinFailed);''')

# --- реализация ---
patch('ScriptPatch.cpp', '    thread_local int g_threadFailed = 0;\n    bool g_builtinFailed = false, g_builtinClean = false, g_versionNoted = false;\n',
      '    thread_local int g_threadFailed = 0, g_threadBuiltinFailed = 0;\n    std::set<std::string> g_notedKeys;     // файлы, для которых уже сказано про версию игры\n')
patch('ScriptPatch.cpp', '''int ScriptPatch::FailedBlocks()
{
    return g_threadFailed;
}''', '''int ScriptPatch::FailedBlocks(bool builtinOnly)
{
    return builtinOnly ? g_threadBuiltinFailed : g_threadFailed;
}''')
patch('ScriptPatch.cpp', '            ++g_threadFailed;\n', '            ++g_threadFailed;\n            g_threadBuiltinFailed += f.builtin ? 1 : 0;\n')
patch('ScriptPatch.cpp', '''            std::lock_guard lock(g_failMutex);
            if (f.builtin)
                g_builtinFailed = true;
            if (g_failKeys''', '''            std::lock_guard lock(g_failMutex);
            if (g_failKeys''')

s = open('ScriptPatch.cpp', 'rb').read().decode('utf-8').replace('\r\n', '\n')
a = s.index('void ScriptPatch::OnFileBuilt(')
b = s.index('void ScriptPatch::PrintReport()')
new = '''void ScriptPatch::OnFileBuilt(const std::string& key, bool hadBuiltin, int failedHere, int builtinFailed)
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

'''
s = s[:a] + new + s[b:]
open('ScriptPatch.cpp', 'wb').write(s.replace('\n', '\r\n').encode('utf-8'))

patch('Assets.cpp', '''        const int failedBefore = ScriptPatch::FailedBlocks();''', '''        const int failedBefore = ScriptPatch::FailedBlocks(), builtinFailedBefore = ScriptPatch::FailedBlocks(true);''')
patch('Assets.cpp', '''        ScriptPatch::OnFileBuilt(key, !builtin.empty(), ScriptPatch::FailedBlocks() - failedBefore);''',
      '''        ScriptPatch::OnFileBuilt(key, !builtin.empty(), ScriptPatch::FailedBlocks() - failedBefore,
                                 ScriptPatch::FailedBlocks(true) - builtinFailedBefore);''')
print('ok')

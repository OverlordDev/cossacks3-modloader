import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3'))

patch('core/ScriptRunner.h', 'bool OnEngineMessage(const char* msg);', 'bool OnEngineMessage(const char* msg, bool isError);')
patch('core/ScriptRunner.cpp', 'bool ScriptRunner::OnEngineMessage(const char* msg)', 'bool ScriptRunner::OnEngineMessage(const char* msg, bool isError)')
patch('core/ScriptRunner.cpp', 'if (g_capturing && g_captured.size() < 16)', 'if (isError && g_capturing && g_captured.size() < 16)')

patch('mods/ScriptLog.cpp', '#include "../core/Hooks.h"\n', '#include "../core/Hooks.h"\n#include "../core/ScriptRunner.h"\n')
patch('mods/ScriptLog.cpp', '''        bool isError = (level == Level::Err || level == Level::Error);
''', '''        bool isError = (level == Level::Err || level == Level::Error);

        // Во время Call/исполнения копим сообщения об ошибках для отчёта; при поиске строки с ошибкой — глотаем.
        if (ScriptRunner::OnEngineMessage(msg, isError))
            return;
''')

# консоль
patch('core/DevConsole.cpp', '''            else if (cmd == "events")
                Events::PrintStats();''', '''            else if (cmd == "events")
                Events::PrintStats();
            else if (cmd == "scripts")
                ScriptRunner::PrintStats();''')
patch('core/DevConsole.cpp', '''            "  .events             счётчики событий\n"''', '''            "  .events             счётчики событий\n"
            "  .scripts            состояния game.exec: сколько state machine и состояний заведено, какие тексты не компилируются\n"''')

# Lua-ошибки несут причину
patch('core/LuaHost.cpp', '''            return luaL_error(L, "game script failed (see [engine] messages above)");''',
 '''            return luaL_error(L, "game script failed: %s", ScriptFailure().c_str());''')
patch('core/LuaHost.cpp', '''            return luaL_error(L, "cannot evaluate '%s' (see [engine] messages above)", expr.c_str());''',
 '''            return luaL_error(L, "cannot evaluate '%s': %s", expr.c_str(), ScriptFailure().c_str());''')
patch('core/LuaHost.cpp', '''    // Синхронный вызов скрипта; результат ML_RET(...) — строкой (или nil).
    bool ScriptCall(''', '''    // Почему последний ScriptCall не удался (для сообщения в Lua): состояние, строка кода, слова движка.
    std::string ScriptFailure()
    {
        const std::string& why = ScriptRunner::LastError();
        return why.empty() ? "see the [engine]/Pascal messages above" : Text::AnsiToUtf8(why);
    }

    // Синхронный вызов скрипта; результат ML_RET(...) — строкой (или nil).
    bool ScriptCall(''')
print('ok')

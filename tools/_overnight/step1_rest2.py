import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3'))

# справка консоли: вставляем после строки ".events"
p = 'core/DevConsole.cpp'
raw = open(p, 'rb').read().decode('utf-8')
lines = raw.split('\r\n')
idx = [i for i, l in enumerate(lines) if l.lstrip().startswith('"  .events ')]
assert len(idx) == 1, idx
lines.insert(idx[0] + 1, '            "  .scripts            состояния game.exec: сколько state machine и состояний заведено, какие тексты не компилируются\\n"')
open(p, 'wb').write('\r\n'.join(lines).encode('utf-8'))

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

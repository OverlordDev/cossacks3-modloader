import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))

for f in ('LuaHost.cpp', 'DevConsole.cpp', 'HubApi.cpp'):
    patch(f, '#include "ScriptRunner.h"\n', '#include "ScriptPatch.h"\n#include "ScriptRunner.h"\n')

patch('HubApi.cpp', '''            g_gameVersion = Text::AnsiToUtf8(r.s);
        }''', '''            g_gameVersion = Text::AnsiToUtf8(r.s);
            ScriptPatch::NoteGameVersion(g_gameVersion);
        }''')

patch('LuaHost.cpp', '''    int l_gameIsAuthority(lua_State* L)''', '''    // game.patchFailures() -> { {who, line, cmd, arg, why, builtin, generated, effect}, ... }
    // Блоки патчей скриптов игры, которые не легли (якорь не найден: игра обновилась или мод ошибся).
    // Пустая таблица — все легли. Встроенные (builtin = true) убивают события/сохранения модлоадера.
    int l_gamePatchFailures(lua_State* L)
    {
        std::vector<ScriptPatch::Failure> list = ScriptPatch::Failures();
        lua_createtable(L, static_cast<int>(list.size()), 0);
        int index = 0;
        for (const ScriptPatch::Failure& f : list)
        {
            lua_createtable(L, 0, 8);
            auto str = [&](const char* key, const std::string& v) {
                lua_pushstring(L, Text::AnsiToUtf8(v).c_str());
                lua_setfield(L, -2, key);
            };
            str("who", f.who);
            str("cmd", f.cmd);
            str("arg", f.arg);
            str("why", f.why);
            str("effect", f.effect);
            lua_pushinteger(L, f.line);
            lua_setfield(L, -2, "line");
            lua_pushboolean(L, f.builtin);
            lua_setfield(L, -2, "builtin");
            lua_pushboolean(L, f.generated);
            lua_setfield(L, -2, "generated");
            lua_rawseti(L, -2, ++index);
        }
        return 1;
    }

    int l_gameIsAuthority(lua_State* L)''')
patch('LuaHost.cpp', '''        SetPlain("isAuthority", l_gameIsAuthority);
        if (side == Server)''', '''        SetPlain("isAuthority", l_gameIsAuthority);
        SetPlain("patchFailures", l_gamePatchFailures);
        if (side == Server)''')
print('ok')

import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
root = os.path.join(os.path.dirname(__file__), '..', '..')
os.chdir(os.path.join(root, 'Modloader For Cossacks 3'))

# vcxproj
patch('Modloader For Cossacks 3.vcxproj', '    <ClInclude Include="core/ModCheck.h" />\n',
      '    <ClInclude Include="core/ModCheck.h" />\n    <ClInclude Include="core/ModFile.h" />\n    <ClInclude Include="core/SafeRun.h" />\n')
patch('Modloader For Cossacks 3.vcxproj', '    <ClCompile Include="core/ModCheck.cpp" />\n',
      '    <ClCompile Include="core/ModCheck.cpp" />\n    <ClCompile Include="core/ModFile.cpp" />\n')

f = 'core/LuaHost.cpp'
patch(f, '#include "NativeCall.h"\n', '#include "ModFile.h"\n#include "NativeCall.h"\n')

# mod.files: ведущий слэш делал путь «корневым» (dir / "\\Windows" заменяет dir) - перечисление чужих папок
patch(f, '''        if (sub.find("..") != std::string::npos || sub.find(':') != std::string::npos)
            return luaL_error(L, "mod.files: only folders inside the mod are allowed");
''', '''        if (sub.find("..") != std::string::npos || sub.find(':') != std::string::npos ||
            (!sub.empty() && (sub[0] == '/' || sub[0] == '\\\\')))
            return luaL_error(L, "mod.files: only folders inside the mod are allowed");
''')

patch(f, '''    // ---------- API: web ----------
''', '''    // mod.read("locale/ru.json") -> текст файла или nil, "причина". Файл строго внутри папки мода и до 1 МБ
    // (core/ModFile.cpp: без "..", дисков и абсолютных путей; symlink/junction наружу не пускают — проверяется итоговый
    // путь открытого файла). Нужен api/86_locale.lua; заодно годится для любых данных мода (таблицы, JSON).
    // Содержимое — сырые байты: разбор и кодировка на стороне мода. Любая сторона (client/server/shared).
    int l_modRead(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string rel = luaL_checkstring(L, 1);
        std::string data, error;
        if (!ModFile::Read(mod->dir, rel, &data, &error))
        {
            lua_pushnil(L);
            lua_pushfstring(L, "mod.read: %s", error.c_str());
            return 2;
        }
        lua_pushlstring(L, data.data(), data.size());
        return 1;
    }

    // ---------- API: web ----------
''')

patch(f, '''        SetFunc("path", l_modPath, modIndex, side);
''', '''        SetFunc("path", l_modPath, modIndex, side);
        SetFunc("read", l_modRead, modIndex, side);
''')
print('ok')

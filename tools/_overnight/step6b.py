import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))
f = 'WebUi.cpp'

patch(f, '''    //   Remote  — не file://: ничего, кроме log/close/keyboard;
    //   Mod     — страница мода с диска: tag/exec/files, rpc (api/83_uirpc.lua) и api-функции из kPageApi;
    //   Builtin — страница из modloader/builtin или modloader/web: то же + hub.*; а в режиме разработчика
    //             (dev.txt) ещё и любые api-функции и произвольный Lua (консоль инспектора).''',
      '''    //   Remote  — всё, что не лежит в modloader/builtin, modloader/web или modloader/mods (сеть, чужие папки диска,
    //             about:blank): ничего, кроме log/close/keyboard. Раньше доверялся любой file:// — страница из
    //             Загрузок или с рабочего стола получала те же права, что установленный мод;
    //   Mod     — страница установленного мода (modloader/mods): tag/exec/files, rpc (api/83_uirpc.lua) и
    //             api-функции из kPageApi;
    //   Builtin — страница из modloader/builtin или modloader/web: то же + kBuiltinApi и hub.*; а в режиме
    //             разработчика (dev.txt) ещё и любые api-функции и произвольный Lua (консоль инспектора).''')

patch(f, '''        if (UnderDir(low, ModloaderDir() / L"builtin") || UnderDir(low, ModloaderDir() / L"web"))
            return Trust::Builtin;
        return Trust::Mod;''', '''        if (UnderDir(low, ModloaderDir() / L"builtin") || UnderDir(low, ModloaderDir() / L"web"))
            return Trust::Builtin;
        if (UnderDir(low, ModloaderDir() / L"mods"))
            return Trust::Mod;
        return Trust::Remote; // файл на диске вне папок модлоадера — такой же чужой код, как сайт''')

patch(f, '''        "saves.list", "saves.load", "saves.delete", "saves.replays.list", "saves.replays.load",''',
      '''        "saves.list", "saves.load", "saves.replays.list", "saves.replays.load",''')

patch(f, '''    // Имя api-функции: идентификаторы через точку.''', '''    // Необратимое для игрока (стирает его файлы) — только встроенным страницам, где такую кнопку делает сам модлоадер.
    // Страница мода получает удаление сохранений через ui.rpc: мод сам решает, что и после какого подтверждения удалять.
    const char* const kBuiltinApi[] = { "saves.delete" };

    // Имя api-функции: идентификаторы через точку.''')
patch(f, '''        if (trust == Trust::Builtin)
        {
            if (name.rfind("hub.", 0) == 0) // ModHub
                return true;''', '''        if (trust == Trust::Builtin)
        {
            for (const char* allowed : kBuiltinApi)
                if (name == allowed)
                    return true;
            if (name.rfind("hub.", 0) == 0) // ModHub
                return true;''')

patch(f, '''bool WebUi::PushRpc(const std::string& json)
{
    if (!IsOpen())
        return false;
    RequestEval("window.game&&window.game._rpc&&window.game._rpc(" + json + ");");
    return true;
}''', '''bool WebUi::PushRpc(const std::string& json)
{
    if (!IsOpen())
        return false;
    // Данные Lua получает только доверенная страница. Отправка встаёт в очередь и выполняется позже, а за это время
    // страница может смениться (навигация на чужой адрес), поэтому условие едет в самом скрипте: он сверяет адрес
    // страницы (без ?query и #hash) с тем, для которого сообщение предназначалось.
    const std::string url = CurrentUrl();
    if (url.empty() || TrustOf(url) == Trust::Remote)
        return false;
    JsonLua::Json expected = url.substr(0, url.find_first_of("?#"));
    RequestEval("if(location.href.split(/[?#]/)[0]===" + expected.dump(-1, ' ', true) +
                "&&window.game&&window.game._rpc)window.game._rpc(" + json + ");");
    return true;
}''')
print('ok')

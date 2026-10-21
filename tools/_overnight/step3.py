import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))

# ---------------- LuaHost.h / LuaHost.cpp: вызов api по имени с JSON-аргументами ----------------
patch('LuaHost.h', '''    std::string EvalJson(const std::string& code, bool* ok);
''', '''    std::string EvalJson(const std::string& code, bool* ok);

    // Вызов функции api по имени (api_call из api/90_call.lua) с аргументами из JSON-массива — вход для
    // страниц CEF (game.api): исполнять присланный текст как Lua не нужно. Имя уже проверено WebUi по белому
    // списку. Результат — JSON первого значения. Только из главного потока игры; ok = false — ошибка (в out текст).
    std::string CallApiJson(const std::string& name, const std::string& argsJson, bool* ok);
''')

patch('LuaHost.cpp', '#include "GfxApi.h"\n', '#include "GfxApi.h"\n#include "JsonLua.h"\n')

patch('LuaHost.cpp', '''void LuaHost::RunConsole(const std::string& code)
{''', '''std::string LuaHost::CallApiJson(const std::string& name, const std::string& argsJson, bool* ok)
{
    if (ok)
        *ok = false;
    if (!L)
        return "lua is not started";

    JsonLua::Json args;
    try
    {
        args = JsonLua::Json::parse(argsJson.empty() ? "[]" : argsJson);
    }
    catch (const std::exception&)
    {
        return "arguments are not valid JSON";
    }
    constexpr size_t kMaxArgs = 32;
    if (!args.is_array() || args.size() > kMaxArgs)
        return "arguments must be a JSON array of at most 32 values";

    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, g_console.env[Server].envRef);
    lua_getfield(L, -1, "api_call"); // api/90_call.lua
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1))
    {
        lua_settop(L, top);
        return "api_call is not available";
    }
    lua_pushlstring(L, name.data(), name.size());
    for (const JsonLua::Json& a : args)
        JsonLua::ToLua(L, a);
    if (!Call(1 + static_cast<int>(args.size()), 1, "web"))
    {
        lua_settop(L, top);
        return "error while running the api call, see the log";
    }
    std::string json;
    ToJson(L, -1, json, 0);
    lua_settop(L, top);
    if (ok)
        *ok = true;
    return json;
}

void LuaHost::RunConsole(const std::string& code)
{''')

# ---------------- WebUi.cpp ----------------
# 1. JS-мост: api идёт JSON-ом, toLua остаётся помощником для кода, который пишет сам разработчик.
patch('WebUi.cpp', '''  // Выполнить код мода: game.lua('print(gfx.presets())')
  lua(code) { return this.send('lua ' + code); },
  log(text) { return this.send('log ' + text); },
  // Библиотека api модлоадера: game.api('saves.list'), game.api('profile.set', 'sndmaster', 0.5).
  // Аргументы уходят в Lua как есть, ответ возвращается объектом.
  async api(name, ...args) {
    const text = await this.lua('api_call(' + [name, ...args].map(toLua).join(', ') + ')');
    return JSON.parse(text);
  },''', '''  // Произвольный Lua: game.lua('print(gfx.presets())'). РАЗРЕШЁН ТОЛЬКО встроенным страницам модлоадера
  // (modloader/builtin) в режиме разработчика (dev.txt) — это консоль инспектора. Остальным модлоадер
  // отвечает отказом. Мод, которому нужна логика в Lua, регистрирует метод через ui.rpc (api/79_uirpc.lua).
  lua(code) { return this.send('lua ' + code); },
  // Литерал Lua из значения JS — помощник для game.lua в режиме разработчика.
  toLua,
  log(text) { return this.send('log ' + text); },
  // Библиотека api модлоадера: game.api('saves.list'), game.api('profile.set', 'sndmaster', 0.5).
  // Аргументы уходят JSON-ом (не кодом), вызываются только функции из белого списка (core/WebUi.cpp,
  // kPageApi), ответ возвращается объектом.
  async api(name, ...args) {
    const text = await this.send('api ' + JSON.stringify({ n: String(name), a: args }));
    return JSON.parse(text);
  },''')

# 2. Доверие к странице и белый список
guard = r'''
    // ---------- кому что можно ----------
    //
    // Страница CEF — это чужой код (HTML мода, а то и страница из сети) рядом с игрой. Раньше любая страница с
    // диска могла отправить команду "lua <код>" и исполнить произвольный Lua с полными правами консоли
    // (game.exec, native.*, mem.*, os...). Теперь у страницы есть только то, что ей явно выдано:
    //
    //   Remote  — не file://: ничего, кроме log/close/keyboard;
    //   Mod     — страница мода с диска: tag/exec/files, rpc (api/79_uirpc.lua) и api-функции из kPageApi;
    //   Builtin — страница из modloader/builtin или modloader/web: то же + hub.*; а в режиме разработчика
    //             (dev.txt) ещё и любые api-функции и произвольный Lua (консоль инспектора).
    //
    // Доверие считается по адресу КАДРА, приславшего запрос, а не по главной странице: iframe с чужого
    // адреса внутри локальной страницы получает Remote.
    enum class Trust { Remote, Mod, Builtin };

    std::string PercentDecode(const std::string& s)
    {
        std::string out;
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == '%' && i + 2 < s.size())
            {
                out += static_cast<char>(strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
                i += 2;
            }
            else
                out += s[i];
        }
        return out;
    }

    std::string LowerPath(std::string s)
    {
        for (char& c : s)
        {
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            if (c == '/')
                c = '\\';
        }
        return s;
    }

    bool UnderDir(const std::string& lowPath, const fs::path& dir)
    {
        std::error_code ec;
        std::string root = LowerPath(fs::weakly_canonical(dir, ec).string());
        if (root.empty())
            return false;
        if (root.back() != '\\')
            root += '\\';
        return lowPath.rfind(root, 0) == 0;
    }

    Trust TrustOf(const std::string& url)
    {
        static const std::string prefix = "file:///";
        if (url.rfind(prefix, 0) != 0)
            return Trust::Remote;
        std::string path = url.substr(prefix.size());
        path = path.substr(0, path.find_first_of("?#"));
        std::error_code ec;
        std::string low = LowerPath(fs::weakly_canonical(fs::path(PercentDecode(path)), ec).string());
        if (low.empty())
            return Trust::Remote;
        if (UnderDir(low, ModloaderDir() / L"builtin") || UnderDir(low, ModloaderDir() / L"web"))
            return Trust::Builtin;
        return Trust::Mod;
    }

    // api-функции, которые может звать любая локальная страница: чтение состояния, камера, сохранения,
    // настройки профиля. Ничего, что исполняет код или меняет правила партии (game.*, native.*, mem.*, world.spawn,
    // orders.*, buildings.produce...) — такое мод делает в своём Lua, а странице отдаёт через ui.rpc.
    const char* const kPageApi[] = {
        "profile.get", "profile.all", "profile.set", "profile.save", "options.get", "options.set",
        "saves.list", "saves.load", "saves.delete", "saves.replays.list", "saves.replays.load",
        "players.list", "players.me", "players.resources", "map.info", "map.settings",
        "buildings.list", "buildings.selected", "buildings.info", "buildings.canPlace",
        "camera.pos", "camera.gamePos", "camera.target", "camera.position", "camera.moveTo", "camera.stop",
        "camera.follow", "camera.followed", "camera.limits", "camera.getLimits", "camera.height",
        "world.cursor", "world.pos",
        "minimap.isVisible", "minimap.textureSize", "minimap.pos", "minimap.zoom", "minimap.getZoom", "minimap.frustum",
        "minimap.count",
        "bridge.post", // канал страница -> client.lua мода (bridge.poll на стороне Lua)
    };

    // Имя api-функции: идентификаторы через точку. Всё остальное (пробелы, скобки, "..", "[") — отказ.
    bool IsApiName(const std::string& name)
    {
        if (name.empty() || name.size() > 96)
            return false;
        bool segmentStart = true;
        for (char c : name)
        {
            if (c == '.')
            {
                if (segmentStart)
                    return false;
                segmentStart = true;
                continue;
            }
            bool ok = isalnum(static_cast<unsigned char>(c)) || c == '_';
            if (!ok || (segmentStart && isdigit(static_cast<unsigned char>(c))))
                return false;
            segmentStart = false;
        }
        return !segmentStart;
    }

    bool ApiAllowed(const std::string& name, Trust trust)
    {
        if (trust == Trust::Remote || !IsApiName(name))
            return false;
        for (const char* allowed : kPageApi)
            if (name == allowed)
                return true;
        if (trust == Trust::Builtin)
        {
            if (name.rfind("hub.", 0) == 0) // ModHub
                return true;
            if (Console::Dev()) // инспектор: «модуль.функция» любого модуля api
                return true;
        }
        return false;
    }

    // Отказ пишем в лог один раз на (страница, команда): страница в цикле не должна забить журнал.
    void LogDenied(const std::string& url, const std::string& what)
    {
        static std::mutex mutex;
        static std::set<std::string> seen;
        std::lock_guard lock(mutex);
        if (seen.insert(url + "|" + what).second)
            LOG_WARN("[web] denied for page %s: %s (pages get a fixed list of calls — see core/WebUi.cpp; "
                     "for your own logic use ui.rpc)", url.c_str(), what.c_str());
    }
'''
patch('WebUi.cpp', '''    // "tag EventMainMenu 101" -> ("tag", "EventMainMenu 101")''', guard + '''
    // "tag EventMainMenu 101" -> ("tag", "EventMainMenu 101")''')
patch('WebUi.cpp', '#include <mutex>\n#include <vector>\n', '#include <mutex>\n#include <set>\n#include <vector>\n')

# 3. Bridge::OnQuery
patch('WebUi.cpp', '''            auto [cmd, arg] = SplitCommand(request.ToString());

            // Состояния игры трогаем в её потоке, а не в потоке браузера.
            if (cmd == "tag")
            {''', '''            auto [cmd, arg] = SplitCommand(request.ToString());
            const std::string frameUrl = frame->GetURL().ToString();
            const Trust trust = TrustOf(frameUrl);

            // Страница из сети (или iframe с чужого адреса) управлять игрой не может.
            if (trust == Trust::Remote && cmd != "log" && cmd != "close" && cmd != "keyboard")
            {
                LogDenied(frameUrl, cmd);
                return callback->Failure(2, cmd + " is only allowed for local pages"), true;
            }

            // Состояния игры трогаем в её потоке, а не в потоке браузера.
            if (cmd == "tag")
            {''')

patch('WebUi.cpp', '''            else if (cmd == "lua")
            {
                // Код мода — только со страниц с диска: у Lua полные права, и пускать туда
                // произвольный сайт нельзя.
                if (!g_localPage)
                    return callback->Failure(2, "lua is only allowed for local pages"), true;
                std::string code = arg;''', '''            else if (cmd == "api")
            {
                // game.api(name, ...args): имя из белого списка, аргументы — JSON, а не код.
                JsonLua::Json req = JsonLua::Json::parse(arg, nullptr, false);
                if (!req.is_object() || !req.contains("n") || !req["n"].is_string() || !req.contains("a"))
                    return callback->Failure(1, "expected: api {\\"n\\": name, \\"a\\": [args]}"), true;
                std::string name = req["n"].get<std::string>();
                if (!ApiAllowed(name, trust))
                {
                    LogDenied(frameUrl, "api " + name.substr(0, 60));
                    return callback->Failure(2, "api '" + name.substr(0, 60) + "' is not allowed for this page"), true;
                }
                std::string args = req["a"].dump();
                ScriptRunner::RunOnGameThread([name, args, callback] {
                    bool ok = false;
                    std::string value = LuaHost::CallApiJson(name, args, &ok);
                    std::lock_guard lock(g_answerMutex);
                    g_answers.push_back({ callback, value, ok });
                });
                return true; // ответим, когда игра посчитает
            }
            else if (cmd == "lua")
            {
                // Произвольный Lua — только встроенным страницам модлоадера и только в режиме разработчика
                // (консоль инспектора). Страницы модов этого не получают: у Lua полные права, и текст, который
                // страница показывает (чат, описание мода, ответ сервера), не должен превращаться в код.
                if (trust != Trust::Builtin || !Console::Dev())
                {
                    LogDenied(frameUrl, "lua " + arg.substr(0, 60));
                    return callback->Failure(2, "arbitrary Lua is not allowed for pages (use game.api with an allowed name, "
                                                "or register a method with ui.rpc)"), true;
                }
                std::string code = arg;''')

patch('WebUi.cpp', '#include "LuaHost.h"\n', '#include "JsonLua.h"\n#include "LuaHost.h"\n')
print('ok')

patch('WebUi.cpp', '''    bool g_localPage = true; // страница загружена с диска — ей можно доверять Lua
''', '')
patch('WebUi.cpp', '''            g_localPage = url.rfind("file://", 0) == 0;
''', '')
print('ok2')

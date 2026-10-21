#include "pch.h"
#include "Assets.h"
#include "AudioApi.h"
#include "HubApi.h"
#include "LobbyApi.h"
#include "StoreApi.h"
#include "CrashHandler.h"
#include "FrameStats.h"
#include "LuaHost.h"
#include "Overlay.h"
#include "Console.h"
#include "Events.h"
#include "Game.h"
#include "GfxApi.h"
#include "JsonLua.h"
#include "ModFile.h"
#include "NativeCall.h"
#include "Net.h"
#include "PostFx.h"
#include "EnvColors.h"
#include "LightProbe.h"
#include "Lights.h"
#include "Gizmo.h"
#include "ScriptPatch.h"
#include "ScriptRunner.h"
#include "SteamPresence.h"
#include "Text.h"
#include "Ui.h"
#include "WebUi.h"

// Lua собран как C++ (исключения вместо longjmp) — заголовки подключаются без extern "C".
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include <algorithm>
#include <functional>
#include <type_traits>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
    enum Side { Client = 0, Server = 1 };
    const char* SideName(int side) { return side == Server ? "server" : "client"; }

    struct Env
    {
        int envRef = LUA_NOREF;
        int loadedRef = LUA_NOREF; // кэш require этой стороны
    };

    struct Bind
    {
        std::string key;
        int vk = 0;
        bool ctrl = false, shift = false, alt = false;
        int ref = LUA_NOREF;
        bool wasDown = false;
    };

    struct Mod
    {
        fs::path dir;
        std::string folder; // имя папки
        std::string id, name, version, author, description;
        std::string entry[2];            // client / server
        // Код из shared = "..." грузится в серверное окружение, но работает и у клиента: в сетевой
        // игре обе стороны считают партию сами, и всё, что меняет мир (создание объектов, их
        // перемещение), должно произойти одинаково у всех, иначе расходятся номера объектов.
        bool shared = false;
        bool data = false;   // есть assets/ или patches/ — меняет файлы игры
        int priority = 0;    // порядок загрузки: больше — позже (и главнее в файлах и патчах)
        std::vector<std::string> dependencies; // id модов, без которых этот не работает
        std::string multiplayer = "required";
        std::map<std::string, bool> permissions; // manifest: permissions = { world_spawn = true, ... }
        std::map<std::string, fs::path> files; // имя модуля ("utils", "lib/math") -> путь
        bool enabled = true;
        bool builtin = false; // часть модлоадера (modloader/builtin): грузится всегда, не выключается
        bool loaded = false;
        std::string error;
        Env env[2];
        std::vector<int> subscriptions;                        // Events ids
        std::map<std::string, std::vector<int>> netHandlers[2]; // event -> refs функций
        std::vector<Bind> binds;                                // client
        std::map<int, int> clickHandlers;                       // client: элемент интерфейса -> ref функции
    };

    lua_State* L = nullptr;
    std::vector<Mod> g_mods;
    // Поколение таблицы модов: растёт в Close() (reload/unload). Любой обход g_mods,
    // переживающий Call() в Lua (там может случиться reload и g_mods.clear()),
    // обязан свериться с ним сразу после Call и остановиться при несовпадении —
    // иначе ссылки Mod&/Bind& висят на освобождённой памяти.
    uint64_t g_generation = 0;
    std::vector<int> g_baseSubs; // подписки api-модулей (таймеры): снимаются в Close()
    Mod g_console; // псевдо-мод для строк из консоли (права server)
    int g_baseEnvRef[2] = { LUA_NOREF, LUA_NOREF };

    // ---------- утилиты ----------

    fs::path ModsDir()
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        return fs::path(exe).parent_path() / L"modloader" / L"mods";
    }

    // modloader/modstate.txt: строки "id=1" / "id=0" — переопределяют enabled из манифеста.
    fs::path StateFile()
    {
        return ModsDir().parent_path() / L"modstate.txt";
    }

    std::map<std::string, bool> LoadModState()
    {
        std::map<std::string, bool> state;
        std::ifstream in(StateFile());
        std::string line;
        while (std::getline(in, line))
        {
            size_t eq = line.find('=');
            if (eq != std::string::npos && eq > 0 && line[0] != '#')
                state[line.substr(0, eq)] = line.compare(eq + 1, 1, "1") == 0;
        }
        return state;
    }

    // modloader/modorder.txt: строки "id=priority" — порядок загрузки, выбранный игроком в ModHub (вкладка «Установленные»).
    // Перекрывает priority из manifest.lua у модов из mods/; тот же файл читает Assets для замены файлов и патчей.
    std::map<std::string, int> LoadOrderOverrides()
    {
        std::map<std::string, int> ov;
        std::ifstream in(ModsDir().parent_path() / L"modorder.txt");
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            size_t eq = line.find('=');
            if (!line.empty() && line[0] != '#' && eq != std::string::npos && eq > 0)
                ov[line.substr(0, eq)] = atoi(line.c_str() + eq + 1);
        }
        return ov;
    }

    void SaveModState(const std::map<std::string, bool>& state)
    {
        std::ofstream out(StateFile(), std::ios::trunc);
        out << "# Cossacks 3 Modloader: mod on/off overrides (id=1 / id=0). Managed by the in-game menu.\n";
        for (const auto& [id, on] : state)
            out << id << '=' << (on ? 1 : 0) << '\n';
    }

    bool ReadFile(const fs::path& path, std::string* out)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        *out = ss.str();
        if (out->size() >= 3 && static_cast<unsigned char>((*out)[0]) == 0xEF) // UTF-8 BOM
            out->erase(0, 3);
        return true;
    }

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
        return s;
    }

    fs::path FromUtf8(const std::string& s)
    {
        return fs::path(std::u8string(s.begin(), s.end()));
    }

    std::string ToUtf8(const fs::path& p)
    {
        std::u8string u = p.u8string();
        return std::string(u.begin(), u.end());
    }

    // Путь из манифеста: только относительный, внутри папки мода, только .lua.
    bool ValidRelativePath(const std::string& p, std::string* why)
    {
        if (p.empty() || p.find(':') != std::string::npos || p[0] == '/' || p[0] == '\\')
            return *why = "must be a relative path", false;
        if (p.find("..") != std::string::npos)
            return *why = "'..' is not allowed", false;
        if (p.size() < 5 || Lower(p.substr(p.size() - 4)) != ".lua")
            return *why = "only .lua files can be listed", false;
        return true;
    }

    std::string ModuleKey(std::string name) // "lib.utils" / "lib/utils.lua" / "lib\\utils" -> "lib/utils"
    {
        name = Lower(name);
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".lua") == 0)
            name.resize(name.size() - 4);
        std::replace(name.begin(), name.end(), '\\', '/');
        if (name.find('/') == std::string::npos)
            std::replace(name.begin(), name.end(), '.', '/');
        return name;
    }

    std::string Concat(lua_State* L, int first) // аргументы через пробел, как print
    {
        std::string out;
        int n = lua_gettop(L);
        for (int i = first; i <= n; ++i)
        {
            if (i > first)
                out += ' ';
            out += luaL_tolstring(L, i, nullptr);
            lua_pop(L, 1);
        }
        return out;
    }

    int Traceback(lua_State* L)
    {
        const char* msg = lua_tostring(L, 1);
        luaL_traceback(L, L, msg ? msg : "(error object is not a string)", 1);
        return 1;
    }

    // ---------- чей это расход ----------
    //
    // Обращения к игре стоят дорого: каждое game.exec — компиляция и исполнение
    // куска Pascal внутри движка, а каждый НОВЫЙ текст ещё и навсегда занимает
    // состояние в машине GUI (снять его нечем до конца партии).
    //
    // Раньше всё это считалось общей кучей: в логе было "500 cached script calls"
    // без имени виновника, а профайлер мерил всех вместе. Оба раза, когда это
    // выстрелило — фриз раз в секунду и утечка состояний, — виновника искали
    // руками по многу часов. Здесь он называется сам.
    //
    // Владелец берётся из того же who, с которым уже вызывается любой код мода.
    struct Cost
    {
        long long calls = 0;      // обращений к игре
        long long micros = 0;     // суммарное время в них
        long long states = 0;     // новых состояний движка (то, что не вернуть)
    };
    std::map<std::string, Cost> g_cost;
    std::vector<std::string> g_owners; // стек: обработчик мода может позвать другой код

    const std::string& CurrentOwner()
    {
        static const std::string none = "(модлоадер)";
        return g_owners.empty() ? none : g_owners.back();
    }

    // pcall с трассировкой; false — ошибка уже залогирована.
    bool Call(int nargs, int nresults, const std::string& who)
    {
        CrashHandler::Scope scope("Lua: " + who);
        g_owners.push_back(who);
        struct Pop { ~Pop() { g_owners.pop_back(); } } pop;
        int base = lua_gettop(L) - nargs;
        lua_pushcfunction(L, Traceback);
        lua_insert(L, base);
        int rc = lua_pcall(L, nargs, nresults, base);
        lua_remove(L, base);
        if (rc != LUA_OK)
        {
            LOG_ERROR("[lua:%s] %s", who.c_str(), lua_tostring(L, -1));
            lua_pop(L, 1);
            return false;
        }
        return true;
    }

    // Загрузить чанк из текста и выставить ему _ENV = env (из реестра).
    bool LoadChunk(const std::string& code, const std::string& chunkName, int envRef, std::string* error)
    {
        if (luaL_loadbufferx(L, code.data(), code.size(), chunkName.c_str(), "t") != LUA_OK)
        {
            *error = lua_tostring(L, -1);
            lua_pop(L, 1);
            return false;
        }
        lua_rawgeti(L, LUA_REGISTRYINDEX, envRef);
        lua_setupvalue(L, -2, 1);
        return true;
    }

    // Замыкания API получают (индекс мода, сторона) в upvalue 1 и 2.
    Mod* ModFromUpvalue(lua_State* L)
    {
        int index = static_cast<int>(lua_tointeger(L, lua_upvalueindex(1)));
        return index < 0 ? &g_console : &g_mods[index];
    }

    int SideFromUpvalue(lua_State* L)
    {
        return static_cast<int>(lua_tointeger(L, lua_upvalueindex(2)));
    }

    std::string Who(const Mod& mod, int side)
    {
        return mod.id + ":" + SideName(side);
    }

    // ---------- сериализация для сети (без load(): из пакета нельзя выполнить код) ----------

    void Encode(lua_State* L, int idx, std::string& out, int depth)
    {
        if (depth > 16)
            luaL_error(L, "net: table is nested too deeply");
        idx = lua_absindex(L, idx);
        switch (lua_type(L, idx))
        {
        case LUA_TNIL: out += 'n'; break;
        case LUA_TBOOLEAN: out += lua_toboolean(L, idx) ? 't' : 'f'; break;
        case LUA_TNUMBER:
        {
            char buf[64];
            if (lua_isinteger(L, idx))
                snprintf(buf, sizeof(buf), "i%lld;", static_cast<long long>(lua_tointeger(L, idx)));
            else
                snprintf(buf, sizeof(buf), "d%.17g;", lua_tonumber(L, idx));
            out += buf;
            break;
        }
        case LUA_TSTRING:
        {
            size_t len;
            const char* s = lua_tolstring(L, idx, &len);
            out += 's' + std::to_string(len) + ':';
            out.append(s, len);
            break;
        }
        case LUA_TTABLE:
            out += '{';
            lua_pushnil(L);
            while (lua_next(L, idx))
            {
                int kt = lua_type(L, -2);
                if (kt != LUA_TSTRING && kt != LUA_TNUMBER && kt != LUA_TBOOLEAN)
                    luaL_error(L, "net: table keys must be strings, numbers or booleans");
                Encode(L, -2, out, depth + 1);
                Encode(L, -1, out, depth + 1);
                lua_pop(L, 1);
            }
            out += '}';
            break;
        default:
            luaL_error(L, "net: cannot send a %s", luaL_typename(L, idx));
        }
    }

    // Кладёт значение на стек; false — данные повреждены.
    bool Decode(lua_State* L, const std::string& s, size_t& pos, int depth)
    {
        if (pos >= s.size() || depth > 16)
            return false;
        char tag = s[pos++];
        auto readUntil = [&](char end, std::string* out) {
            size_t e = s.find(end, pos);
            if (e == std::string::npos)
                return false;
            *out = s.substr(pos, e - pos);
            pos = e + 1;
            return true;
        };
        switch (tag)
        {
        case 'n': lua_pushnil(L); return true;
        case 't': lua_pushboolean(L, 1); return true;
        case 'f': lua_pushboolean(L, 0); return true;
        case 'i':
        {
            std::string num;
            if (!readUntil(';', &num))
                return false;
            lua_pushinteger(L, strtoll(num.c_str(), nullptr, 10));
            return true;
        }
        case 'd':
        {
            std::string num;
            if (!readUntil(';', &num))
                return false;
            lua_pushnumber(L, strtod(num.c_str(), nullptr));
            return true;
        }
        case 's':
        {
            std::string len;
            if (!readUntil(':', &len) || len.empty() || len.size() > 9)
                return false;
            size_t n = strtoul(len.c_str(), nullptr, 10);
            if (pos + n > s.size())
                return false;
            lua_pushlstring(L, s.data() + pos, n);
            pos += n;
            return true;
        }
        case '{':
            lua_newtable(L);
            while (pos < s.size() && s[pos] != '}')
            {
                if (!Decode(L, s, pos, depth + 1))
                    return lua_pop(L, 1), false;
                if (lua_isnil(L, -1) || !Decode(L, s, pos, depth + 1))
                    return lua_pop(L, 2), false;
                lua_rawset(L, -3);
            }
            if (pos >= s.size())
                return lua_pop(L, 1), false;
            ++pos; // '}'
            return true;
        default:
            return false;
        }
    }

    // ---------- API: log / print / require ----------

    int l_log(lua_State* L, int level)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string text = Concat(L, 1);
        std::string who = mod == &g_console ? mod->id : Who(*mod, SideFromUpvalue(L));
        if (level == 0) LOG_INFO("\x1b[34m[%s]\x1b[0m %s", who.c_str(), text.c_str());
        else if (level == 1) LOG_WARN("\x1b[34m[%s]\x1b[0m %s", who.c_str(), text.c_str());
        else LOG_ERROR("\x1b[34m[%s]\x1b[0m %s", who.c_str(), text.c_str());
        return 0;
    }
    int l_logInfo(lua_State* L) { return l_log(L, 0); }
    int l_logWarn(lua_State* L) { return l_log(L, 1); }
    int l_logError(lua_State* L) { return l_log(L, 2); }

    int l_require(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        int side = SideFromUpvalue(L);
        std::string key = ModuleKey(luaL_checkstring(L, 1));

        lua_rawgeti(L, LUA_REGISTRYINDEX, mod->env[side].loadedRef);
        lua_getfield(L, -1, key.c_str());
        if (!lua_isnil(L, -1))
            return 1;
        lua_pop(L, 1);

        auto it = mod->files.find(key);
        if (it == mod->files.end())
            return luaL_error(L, "module '%s' is not listed in manifest.lua files", key.c_str());

        std::string code, error;
        if (!ReadFile(it->second, &code))
            return luaL_error(L, "cannot read %s", key.c_str());
        if (!LoadChunk(code, "@" + mod->id + "/" + key + ".lua", mod->env[side].envRef, &error))
            return luaL_error(L, "%s", error.c_str());
        lua_call(L, 0, 1);
        if (lua_isnil(L, -1))
        {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        }
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, key.c_str()); // loaded[key] = result (у каждой стороны свой экземпляр модуля)
        return 1;
    }

    // ---------- API: game ----------

    std::vector<std::string> SplitLines(const std::string& s)
    {
        std::vector<std::string> lines;
        std::string line;
        std::istringstream in(s);
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            lines.push_back(line);
        }
        return lines;
    }

    std::string PascalQuote(const std::string& s)
    {
        std::string out = "'";
        for (char c : s)
            out += c == '\'' ? std::string("''") : std::string(1, c);
        return out + "'";
    }

    // game.run(code) — асинхронно, как строка из консоли. Только server.
    int l_gameRun(lua_State* L)
    {
        ScriptRunner::Queue(SplitLines(Text::Utf8ToAnsi(luaL_checkstring(L, 1))));
        return 0;
    }

    // game.command(text) — как текст в чате игры (res all 5000, cheat fog, ...). Только server.
    int l_gameCommand(lua_State* L)
    {
        std::string text = Text::Utf8ToAnsi(luaL_checkstring(L, 1));
        ScriptRunner::Queue({
            "var modloaderCmd : String = " + PascalQuote(text) + ";",
            "_misc_ProcessMessage(modloaderCmd);",
        });
        return 0;
    }

    // Почему последний ScriptCall не удался (для сообщения в Lua): состояние, строка кода, слова движка.
    std::string ScriptFailure()
    {
        const std::string& why = ScriptRunner::LastError();
        return why.empty() ? "see the [engine]/Pascal messages above" : Text::AnsiToUtf8(why);
    }

    // Синхронный вызов скрипта; результат ML_RET(...) — строкой (или nil).
    bool ScriptCall(const std::string& code, const std::string& arg, std::string* result,
                    ScriptRunner::SmKind kind = ScriptRunner::SmKind::Gui)
    {
        bool created = false;
        auto started = std::chrono::steady_clock::now();
        bool ok = ScriptRunner::CallIn(kind, Text::Utf8ToAnsi(code), Text::Utf8ToAnsi(arg), result, &created);
        auto spent = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count();

        Cost& cost = g_cost[CurrentOwner()];
        cost.calls += 1;
        cost.micros += spent;
        cost.states += created ? 1 : 0;

        if (!ok)
            return false;
        *result = Text::AnsiToUtf8(*result);
        return true;
    }

    // game.exec(code [, arg]) -> строка из ML_RET или nil. ML_ARG в коде — это arg. Только server.
    int l_gameExec(lua_State* L)
    {
        std::string code = luaL_checkstring(L, 1);
        std::string arg = luaL_optstring(L, 2, "");
        std::string result;
        if (!ScriptCall(code, arg, &result))
            return luaL_error(L, "game script failed: %s", ScriptFailure().c_str());
        lua_pushstring(L, result.c_str());
        return 1;
    }

    // game.execIn(where, code [, arg]) -> строка из ML_RET или nil. where: "gui" (как game.exec) | "map" — игровая
    // state machine партии. План Б для приказов (CPP_FIX_REPORT.md §3): ЗАЧЕМ — у GUI-машины другой набор подключённых
    // библиотек, и тяжёлая функция игры может не скомпилироваться там, а в машине карты скомпилируется.
    // Адрес StateMachineGetMapSMHandle взят из NativesTable.inc; в игре НЕ проверено. Нет партии — ошибка.
    // Состояния кэшируются по тексту отдельно для каждой SM, как у game.exec. Только server.
    int l_gameExecIn(lua_State* L)
    {
        std::string where = luaL_checkstring(L, 1);
        std::string code = luaL_checkstring(L, 2);
        std::string arg = luaL_optstring(L, 3, "");
        ScriptRunner::SmKind kind;
        if (where == "gui")
            kind = ScriptRunner::SmKind::Gui;
        else if (where == "map")
            kind = ScriptRunner::SmKind::Map;
        else
            return luaL_error(L, "game.execIn: unknown state machine '%s' (gui | map)", where.c_str());
        if (kind == ScriptRunner::SmKind::Map && !Game::InGame())
            return luaL_error(L, "game.execIn('map'): no active game");
        std::string result;
        if (!ScriptCall(code, arg, &result, kind))
            return luaL_error(L, "game script failed in %s: %s", where.c_str(), ScriptFailure().c_str());
        lua_pushstring(L, result.c_str());
        return 1;
    }

    // wrapper — код с '#' на месте выражения; кладёт результат-строку на стек.
    int EvalAs(lua_State* L, const std::string& wrapper)
    {
        std::string expr = luaL_checkstring(L, 1);
        std::string code = wrapper;
        code.replace(code.find('#'), 1, expr);
        std::string result;
        if (!ScriptCall(code, "", &result))
            return luaL_error(L, "cannot evaluate '%s': %s", expr.c_str(), ScriptFailure().c_str());
        lua_pushstring(L, result.c_str());
        return 1;
    }

    int l_gameEval(lua_State* L) { return EvalAs(L, "ML_RET(#);"); }

    int l_gameEvalInt(lua_State* L)
    {
        EvalAs(L, "ML_RET(IntToStr(#));");
        lua_Integer v = 0;
        sscanf_s(lua_tostring(L, -1), "%lld", &v);
        lua_pushinteger(L, v);
        return 1;
    }

    int l_gameEvalFloat(lua_State* L)
    {
        EvalAs(L, "ML_RET(FloatToStr(#));");
        std::string s = lua_tostring(L, -1);
        std::replace(s.begin(), s.end(), ',', '.'); // FloatToStr зависит от локали
        lua_pushnumber(L, atof(s.c_str()));
        return 1;
    }

    int l_gameEvalBool(lua_State* L)
    {
        EvalAs(L, "if (#) then ML_RET('1') else ML_RET('0');");
        lua_pushboolean(L, strcmp(lua_tostring(L, -1), "1") == 0);
        return 1;
    }

    // Роль этого компьютера: "offline" / "client" / "host".
    int l_gameMode(lua_State* L)
    {
        Game::LanMode m = Game::Mode();
        lua_pushstring(L, m == Game::LanMode::Server ? "host" : m == Game::LanMode::Client ? "client" : "offline");
        return 1;
    }

    // game.patchFailures() -> { {who, line, cmd, arg, why, builtin, generated, effect}, ... }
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

    // ui._rpcPush(kind, name, data [, id]) -> bool. Внутренний вызов api/83_uirpc.lua: сообщение Lua -> страница.
    // kind "event" | "call". Данные становятся JSON (функции -> null), в страницу идёт готовый литерал.
    int l_uiRpcPush(lua_State* L)
    {
        std::string kind = luaL_checkstring(L, 1);
        std::string name = luaL_checkstring(L, 2);
        if (kind != "event" && kind != "call")
            return luaL_error(L, "ui.rpc: bad message kind '%s'", kind.c_str());
        JsonLua::Json msg = JsonLua::Json::object();
        msg["t"] = kind;
        msg["n"] = name; // имя проверено api/83_uirpc.lua: только ASCII
        if (!lua_isnoneornil(L, 3))
            msg["d"] = JsonLua::FromLua(L, 3);
        if (lua_isstring(L, 4))
            msg["id"] = std::string(lua_tostring(L, 4));
        // ensure_ascii: всё не-ASCII уходит escape-последовательностями, а строка JSON — корректным выражением JavaScript.
        std::string text = msg.dump(-1, ' ', true, JsonLua::Json::error_handler_t::replace);
        constexpr size_t kMaxRpc = 256 * 1024;
        if (text.size() > kMaxRpc)
            return luaL_error(L, "ui.rpc: message is too large (%d bytes, max 256 KB)", static_cast<int>(text.size()));
        lua_pushboolean(L, WebUi::PushRpc(text));
        return 1;
    }

    int l_gameIsAuthority(lua_State* L)
    {
        lua_pushboolean(L, Game::IsAuthority());
        return 1;
    }

    // ---------- API: events ----------

    // Обработчик события из Lua (главный поток игры; L — глобальное состояние).
    void CallEventHandler(int ref, int side, bool everywhere, const std::string& who, const std::string& event,
                          const std::string& payload)
    {
        if (!L)
            return;
        if (side == Server && !everywhere && !Game::IsAuthority())
            return; // серверная логика работает только там, где решается игра
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        lua_pushstring(L, event.c_str());
        // События объектов (unit.spawn, building.death ...) приходят "хендл|тип": отдаём сразу
        // числом и строкой — function(event, handle, basename).
        if (event == "unit.damage")
        {
            int a = 0, t = 0, d = 0;
            sscanf_s(payload.c_str(), "%d|%d|%d", &a, &t, &d);
            lua_pushinteger(L, a);
            lua_pushinteger(L, t);
            lua_pushinteger(L, d);
            Call(4, 0, who);
            return;
        }
        // Страж урона (до удара): function(event, attacker, target, damage); true — отменить удар. Подписчиков нет,
        // пока мод не попросит (diplomacy.guard{ damage = "block" }). Решение обязано быть одинаковым на всех машинах.
        if (event == "unit.damage.guard")
        {
            int a = 0, t = 0, d = 0;
            sscanf_s(payload.c_str(), "%d|%d|%d", &a, &t, &d);
            lua_pushinteger(L, a);
            lua_pushinteger(L, t);
            lua_pushinteger(L, d);
            if (Call(4, 1, who))
            {
                if (lua_isboolean(L, -1) && lua_toboolean(L, -1)) // только настоящее true: случайный truthy-результат не отменяет
                    Events::RequestBlock();
                lua_pop(L, 1);
            }
            return;
        }
        // Приказ любому юниту (игрок, ИИ, сеть): function(event, handle, type, target, x, z); true — отменить.
        if (event == "unit.order")
        {
            static const char* const kTypes[] = {
                "none", "move", "attackobj", "gainres", "produce", "patrol", "attackpoint", "continueattackpoint",
                "performupgrade", "fishing", "creategates", "buildwallcontinue", "buildwall", "gotomine",
                "gototransport", "leavetransport", "leavebuilding", "build", "guard", "repair", "exitunits",
            };
            std::string p = payload;
            std::replace(p.begin(), p.end(), ',', '.');
            int h = 0, type = 0, trg = 0;
            double x = 0, z = 0;
            sscanf_s(p.c_str(), "%d|%d|%d|%lf|%lf", &h, &type, &trg, &x, &z);
            lua_pushinteger(L, h);
            if (type >= 0 && type < static_cast<int>(std::size(kTypes)))
                lua_pushstring(L, kTypes[type]);
            else
                lua_pushinteger(L, type);
            lua_pushinteger(L, trg);
            lua_pushnumber(L, x);
            lua_pushnumber(L, z);
            if (Call(6, 1, who))
            {
                if (lua_toboolean(L, -1))
                    Events::RequestBlock();
                lua_pop(L, 1);
            }
            return;
        }
        // Приказ игрока: function(event, order) — order = {kind, target, x, z, group}; true — отменить.
        if (event == "player.order")
        {
            std::vector<std::string> parts;
            for (size_t from = 0;;)
            {
                size_t to = payload.find('|', from);
                parts.push_back(payload.substr(from, to == std::string::npos ? std::string::npos : to - from));
                if (to == std::string::npos)
                    break;
                from = to + 1;
            }
            parts.resize(5);
            auto number = [](std::string s) {
                std::replace(s.begin(), s.end(), ',', '.'); // FloatToStr пишет по локали системы
                return atof(s.c_str());
            };
            lua_createtable(L, 0, 5);
            lua_pushstring(L, parts[0].c_str());
            lua_setfield(L, -2, "kind");
            lua_pushinteger(L, atoi(parts[1].c_str()));
            lua_setfield(L, -2, "target");
            lua_pushnumber(L, number(parts[2]));
            lua_setfield(L, -2, "x");
            lua_pushnumber(L, number(parts[3]));
            lua_setfield(L, -2, "z");
            lua_pushinteger(L, atoi(parts[4].c_str()));
            lua_setfield(L, -2, "group");
            if (Call(2, 1, who))
            {
                if (lua_toboolean(L, -1))
                    Events::RequestBlock();
                lua_pop(L, 1);
            }
            return;
        }
        size_t bar = payload.find('|');
        if ((event.rfind("unit.", 0) == 0 || event.rfind("building.", 0) == 0) && bar != std::string::npos)
        {
            lua_pushinteger(L, atoi(payload.c_str()));
            lua_pushstring(L, Text::AnsiToUtf8(payload.substr(bar + 1)).c_str());
            Call(3, 0, who);
            return;
        }
        lua_pushstring(L, Text::AnsiToUtf8(payload).c_str());
        Call(2, 0, who);
    }

    // Подписка на несуществующее событие — самая дорогая опечатка в моддинге:
    // events.on принимает любую строку, обработчик просто никогда не вызывается,
    // и мод "написан, но не работает". Сверяем имя с каталогом (api/59_events.lua)
    // и, если похоже на опечатку, называем ближайшее имя.
    //
    // Это предупреждение, а не ошибка: каталог может отстать от свежего события,
    // и ломать из-за этого чужой мод нельзя.
    void WarnUnknownEvent(int side, const std::string& event, const std::string& who)
    {
        if (g_baseEnvRef[side] == LUA_NOREF)
            return;
        lua_rawgeti(L, LUA_REGISTRYINDEX, g_baseEnvRef[side]);
        lua_getfield(L, -1, "eventKnown");
        if (!lua_isfunction(L, -1)) // api/59_events.lua не загружен — молчим
        {
            lua_pop(L, 2);
            return;
        }
        lua_pushstring(L, event.c_str());
        if (lua_pcall(L, 1, 2, 0) != LUA_OK)
        {
            lua_pop(L, 2);
            return;
        }
        bool known = lua_toboolean(L, -2) != 0;
        const char* hint = lua_tostring(L, -1); // готовая фраза из eventKnown, либо nullptr
        if (!known)
            LOG_WARN("[lua] %s: unknown event '%s', handler will never run. %s",
                     who.c_str(), event.c_str(), hint ? hint : "See api/59_events.lua for the list.");
        lua_pop(L, 3);
    }

    int l_eventsOn(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        int side = SideFromUpvalue(L);
        std::string event = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        std::string who = Who(*mod, side);
        WarnUnknownEvent(side, event, who);

        bool everywhere = mod->shared;
        int id = Events::Subscribe(event, [ref, side, everywhere, who](const std::string& name, const std::string& payload) {
            CallEventHandler(ref, side, everywhere, who, name, payload);
        });
        mod->subscriptions.push_back(id);
        lua_pushinteger(L, id);
        return 1;
    }

    int l_eventsOff(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        int id = static_cast<int>(luaL_checkinteger(L, 1));
        Events::Unsubscribe(id);
        std::erase(mod->subscriptions, id);
        return 0;
    }

    // events для api-модулей (таймеры weapon/status/ai/...): базовое окружение
    // стороны, без привязки к моду. Сторона зашита в upvalue; обработчики работают
    // везде (как shared): armed only where the caller runs (server gates inside).
    int l_baseEventsOn(lua_State* L)
    {
        int side = static_cast<int>(lua_tointeger(L, lua_upvalueindex(1)));
        std::string event = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        std::string who = std::string("api:base:") + SideName(side);
        WarnUnknownEvent(side, event, who);
        int id = Events::Subscribe(event, [ref, side, who](const std::string& name, const std::string& payload) {
            CallEventHandler(ref, side, true /*everywhere*/, who, name, payload);
        });
        g_baseSubs.push_back(id);
        lua_pushinteger(L, id);
        return 1;
    }

    int l_baseEventsOff(lua_State* L)
    {
        int id = static_cast<int>(luaL_checkinteger(L, 1));
        Events::Unsubscribe(id);
        std::erase(g_baseSubs, id);
        return 0;
    }

    int l_eventsHook(lua_State* L)
    {
        Events::HookGuiState(luaL_checkstring(L, 1), lua_toboolean(L, 2) != 0);
        return 0;
    }

    // ---------- API: net ----------

    int l_netOn(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        int side = SideFromUpvalue(L);
        std::string event = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        mod->netHandlers[side][event].push_back(luaL_ref(L, LUA_REGISTRYINDEX));
        return 0;
    }

    std::string EncodeArg(lua_State* L, int idx)
    {
        std::string data;
        if (!lua_isnoneornil(L, idx))
            Encode(L, idx, data, 0);
        return data;
    }

    // client: net.send(event, data) — хосту (в одиночной игре — своему server-скрипту).
    int l_netSend(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string event = luaL_checkstring(L, 1);
        std::string error;
        if (!Net::SendToServer(mod->id, event, EncodeArg(L, 2), &error))
            return luaL_error(L, "net.send: %s", error.c_str());
        return 0;
    }

    // server: net.broadcast(event, data) — всем клиентам, включая клиентскую сторону хоста.
    int l_netBroadcast(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string event = luaL_checkstring(L, 1);
        std::string error;
        if (!Net::Broadcast(mod->id, event, EncodeArg(L, 2), &error))
            return luaL_error(L, "net.broadcast: %s", error.c_str());
        return 0;
    }

    // ---------- API: input (client) ----------

    int ParseKey(const std::string& name)
    {
        std::string k = Lower(name);
        if (k.size() == 1 && isalnum(static_cast<unsigned char>(k[0])))
            return toupper(k[0]);
        if (k.size() >= 2 && k[0] == 'f' && isdigit(static_cast<unsigned char>(k[1])))
        {
            int n = atoi(k.c_str() + 1);
            return n >= 1 && n <= 12 ? VK_F1 + n - 1 : 0;
        }
        if (k.rfind("num", 0) == 0 && k.size() == 4 && isdigit(static_cast<unsigned char>(k[3])))
            return VK_NUMPAD0 + (k[3] - '0');
        static const std::map<std::string, int> named = {
            { "lmb", VK_LBUTTON }, { "rmb", VK_RBUTTON }, { "mmb", VK_MBUTTON }, // кнопки мыши
            { "space", VK_SPACE }, { "enter", VK_RETURN }, { "tab", VK_TAB }, { "escape", VK_ESCAPE },
            { "backspace", VK_BACK }, { "delete", VK_DELETE }, { "home", VK_HOME }, { "pageup", VK_PRIOR },
            { "pagedown", VK_NEXT }, { "up", VK_UP }, { "down", VK_DOWN }, { "left", VK_LEFT }, { "right", VK_RIGHT },
        };
        auto it = named.find(k);
        return it != named.end() ? it->second : 0;
    }

    // input.bind("Ctrl+F5", function(key) ... end)
    int l_inputBind(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string spec = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);

        Bind bind;
        bind.key = spec;
        std::string rest = spec;
        for (;;)
        {
            std::string low = Lower(rest);
            if (low.rfind("ctrl+", 0) == 0) { bind.ctrl = true; rest = rest.substr(5); }
            else if (low.rfind("shift+", 0) == 0) { bind.shift = true; rest = rest.substr(6); }
            else if (low.rfind("alt+", 0) == 0) { bind.alt = true; rest = rest.substr(4); }
            else break;
        }
        bind.vk = ParseKey(rest);
        if (!bind.vk)
            return luaL_error(L, "input.bind: unknown key '%s' (F1-F12, A-Z, 0-9, Num0-Num9, Space, Enter, arrows, LMB/RMB/MMB...)", spec.c_str());
        if (!bind.ctrl && !bind.shift && !bind.alt && (bind.vk == VK_F9))
            LOG_WARN("[%s] input.bind: %s is also used by the modloader", mod->id.c_str(), spec.c_str());

        lua_pushvalue(L, 2);
        bind.ref = luaL_ref(L, LUA_REGISTRYINDEX);
        mod->binds.push_back(bind);
        return 0;
    }

    // ---------- API: ui (client) ----------

    Ui::Color ReadColor(lua_State* L, int t)
    {
        Ui::Color c;
        if (lua_getfield(L, t, "color") == LUA_TTABLE)
        {
            int ct = lua_gettop(L);
            auto channel = [&](int i, int def) {
                lua_rawgeti(L, ct, i);
                int v = lua_isinteger(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : def;
                lua_pop(L, 1);
                return std::clamp(v, 0, 255);
            };
            c = { channel(1, 255), channel(2, 255), channel(3, 255), channel(4, 255) };
        }
        lua_pop(L, 1);
        return c;
    }

    int IntField(lua_State* L, int t, const char* key, int def)
    {
        lua_getfield(L, t, key);
        int v = lua_isnumber(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : def;
        lua_pop(L, 1);
        return v;
    }

    std::string StrField(lua_State* L, int t, const char* key, const std::string& def = {})
    {
        lua_getfield(L, t, key);
        std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : def;
        lua_pop(L, 1);
        return v;
    }

    // align = "middle" / "parentMiddle" / { "parentMiddle", "parentTop" } / { h = ..., v = ... }.
    // Значения — суффиксы констант игры. Их два семейства, и это легко перепутать:
    //   left/middle/right, top/middle/bottom                 — отсчёт от ЭКРАНА;
    //   parentLeft/parentMiddle/..., parentTop/parentBottom  — от родительского элемента.
    // Всё, что лежит внутри контейнера, выравнивают parent*, иначе оно прилипнет к краю экрана.
    Ui::Align ReadAlign(lua_State* L, int t)
    {
        Ui::Align a;
        auto name = [](const char* prefix, const std::string& v) { return std::string(prefix) + char(toupper(v[0])) + v.substr(1); };
        if (lua_getfield(L, t, "align") == LUA_TSTRING)
        {
            std::string v = lua_tostring(L, -1);
            if (!v.empty())
                a = { name("gc_hal", v), name("gc_val", v) };
        }
        else if (lua_type(L, -1) == LUA_TTABLE)
        {
            int at = lua_gettop(L);
            auto part = [&](const char* key, int index) {
                if (lua_getfield(L, at, key) != LUA_TSTRING)
                {
                    lua_pop(L, 1);
                    lua_rawgeti(L, at, index);
                }
                std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
                lua_pop(L, 1);
                return v;
            };
            std::string h = part("h", 1), v = part("v", 2);
            if (!h.empty()) a.h = name("gc_hal", h);
            if (!v.empty()) a.v = name("gc_val", v);
        }
        lua_pop(L, 1);
        return a;
    }

    int PushElement(lua_State* L, int handle, const std::string& what, const std::string& name)
    {
        if (!handle)
            return luaL_error(L, "ui.%s '%s' failed (see [engine] messages above)", what.c_str(), name.c_str());
        lua_pushinteger(L, handle);
        return 1;
    }

    // ui.window{ name=, parent=0, x=, y=, w=, h= }
    int l_uiWindow(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        std::string name = StrField(L, 1, "name");
        return PushElement(L, Ui::CreateGameWindow(name, IntField(L, 1, "parent", 0), IntField(L, 1, "x", 0), IntField(L, 1, "y", 0),
                                               IntField(L, 1, "w", 200), IntField(L, 1, "h", 100)), "window", name);
    }

    // ui.text{ name=, parent=0, text=, x=, y=, w=0, h=0, font="gc_font_serif_15", color={r,g,b,a} }
    int l_uiText(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        std::string name = StrField(L, 1, "name");
        return PushElement(L, Ui::CreateGameText(name, IntField(L, 1, "parent", 0), StrField(L, 1, "text"), IntField(L, 1, "x", 0),
                                             IntField(L, 1, "y", 0), IntField(L, 1, "w", 0), IntField(L, 1, "h", 0),
                                             StrField(L, 1, "font", "gc_font_serif_15"), ReadColor(L, 1), ReadAlign(L, 1)),
                          "text", name);
    }

    // ui.container{ name=, parent=0, x=, y=, w=, h=, align= } — пустой элемент под остальные.
    // Свой экран начинается с него: элемент, созданный прямо под верхним уровнем, движок прячет.
    int l_uiContainer(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        std::string name = StrField(L, 1, "name");
        return PushElement(L, Ui::CreateGameContainer(name, IntField(L, 1, "parent", 0), IntField(L, 1, "x", 0),
                                                      IntField(L, 1, "y", 0), IntField(L, 1, "w", 0),
                                                      IntField(L, 1, "h", 0), ReadAlign(L, 1)), "container", name);
    }

    // ui.image{ name=, parent=0, material="mainmenu_art", x=, y=, w=0, h=0, align= }
    // w/h 0 — размер самой текстуры игры.
    int l_uiImage(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        std::string name = StrField(L, 1, "name");
        return PushElement(L, Ui::CreateGameImage(name, IntField(L, 1, "parent", 0), StrField(L, 1, "material"),
                                                  IntField(L, 1, "x", 0), IntField(L, 1, "y", 0), IntField(L, 1, "w", 0),
                                                  IntField(L, 1, "h", 0), ReadAlign(L, 1)), "image", name);
    }

    // ui.exec("ShowSettings") — запустить состояние интерфейса игры как есть.
    int l_uiExec(lua_State* L)
    {
        Ui::ExecuteState(luaL_checkstring(L, 1));
        return 0;
    }

    // ui.sendTag("EventMainMenu", 103) — то же, что нажатие родной кнопки с этим тэгом.
    int l_uiSendTag(lua_State* L)
    {
        Ui::SendTag(luaL_checkstring(L, 1), static_cast<int>(luaL_checkinteger(L, 2)));
        return 0;
    }

    // ui.button{ name=, parent=0, text=, x=, y=, w=0, h=0, material="btn.large", hint="", tag=0, align=,
    //            onClick=function(element) end }
    // w/h 0 — размер картинки материала; иначе картинка тянется под заданный размер.
    int l_uiButton(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        std::string name = StrField(L, 1, "name");
        int handle = Ui::CreateGameButton(name, IntField(L, 1, "parent", 0), StrField(L, 1, "text"), IntField(L, 1, "x", 0),
                                      IntField(L, 1, "y", 0), IntField(L, 1, "w", 0), IntField(L, 1, "h", 0),
                                      StrField(L, 1, "material", "btn.large"), StrField(L, 1, "hint"),
                                      IntField(L, 1, "tag", 0), ReadAlign(L, 1));
        if (handle && lua_getfield(L, 1, "onClick") == LUA_TFUNCTION)
        {
            auto it = mod->clickHandlers.find(handle);
            if (it != mod->clickHandlers.end())
                luaL_unref(L, LUA_REGISTRYINDEX, it->second); // кнопку пересоздали — старый обработчик не нужен
            mod->clickHandlers[handle] = luaL_ref(L, LUA_REGISTRYINDEX);
        }
        else
            lua_pop(L, 1);
        return PushElement(L, handle, "button", name);
    }

    // ui.onClick(element, function(element) end) — для любой нашей кнопки
    int l_uiOnClick(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        int handle = static_cast<int>(luaL_checkinteger(L, 1));
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        mod->clickHandlers[handle] = luaL_ref(L, LUA_REGISTRYINDEX);
        return 0;
    }

    // Обработчик ui.hookState (главный поток игры; L — глобальное состояние). payload: "элемент|press|tag".
    void CallStateHook(int ref, const std::string& who, const std::string& payload)
    {
        if (!L)
            return;
        int element = atoi(payload.c_str());
        size_t a = payload.find('|'), b = a == std::string::npos ? a : payload.find('|', a + 1);
        std::string press = a != std::string::npos ? payload.substr(a + 1, (b == std::string::npos ? payload.size() : b) - a - 1) : "";
        int tag = b != std::string::npos ? atoi(payload.c_str() + b + 1) : 0;

        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        lua_pushinteger(L, element);
        lua_pushstring(L, press.c_str());
        lua_pushinteger(L, tag);
        if (Call(3, 1, who))
        {
            if (lua_toboolean(L, -1))
                Events::RequestBlock(); // обработчик вернул true — игра это нажатие не обработает
            lua_pop(L, 1);
        }
    }

    // ui.hookState("EventMenu", function(element, press, tag) return true --[[ = игра не обработает ]] end)
    int l_uiHookState(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string state = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        std::string who = Who(*mod, Client);

        Ui::HookState(state);
        int id = Events::Subscribe("guistate." + state, [ref, who](const std::string&, const std::string& payload) {
            CallStateHook(ref, who, payload);
        });
        mod->subscriptions.push_back(id);
        return 0;
    }

    // Обработчик ui.screen (главный поток игры, внутри перехваченного состояния; L — глобальное состояние).
    void CallScreenHook(int ref, const std::string& who)
    {
        if (!L)
            return;
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        if (!Call(0, 1, who))
            return; // ошибка в моде — блок не ставим, игра нарисует свой экран
        bool keepOriginal = lua_isboolean(L, -1) && !lua_toboolean(L, -1);
        lua_pop(L, 1);
        if (!keepOriginal)
            Events::RequestBlock();
    }

    // ui.screen("MainMenu", function() ... end) — рисовать экран самим.
    // Игра строит экраны состояниями ShowMainMenu / ShowSettings / ShowHud и т.д.; мы перехватываем
    // состояние целиком: родной код не выполняется, вместо него зовётся функция мода, и она создаёт
    // элементы теми же ui.*. Вернуть false — построить своё И оставить родной экран.
    // Ошибка в функции мода тоже оставляет родной экран: без интерфейса игрок не останется.
    int l_uiScreen(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string screen = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        std::string who = Who(*mod, Client);
        std::string state = screen.rfind("Show", 0) == 0 ? screen : "Show" + screen;

        Ui::HookScreen(state);
        int id = Events::Subscribe("guiscreen." + state, [ref, who](const std::string&, const std::string&) {
            CallScreenHook(ref, who);
        });
        mod->subscriptions.push_back(id);
        return 0;
    }

    // mod.files("LoadScreen") — имена файлов в папке мода. Нужен, чтобы страница могла показать
    // содержимое папки: сама она каталог прочитать не может.
    // ---------- API: savedata — данные модов внутри сейва игры ----------
    // Все моды складываются в одну строковую глобальную переменную скриптов gstring_modloader_save
    // (встроенная правка dmscript.global/.source): движок сам пишет её в файл сохранения и читает при
    // загрузке. Формат: hex от "<ключ Encode><значение Encode>..." — ключ = "<id мода>\x1f<ключ мода>".

    std::map<std::string, std::string> g_saveData; // полный ключ -> значение в формате Encode
    bool g_saveDirty = false;
    ULONGLONG g_saveLoadedAt = 0;

    std::string SaveKey(const Mod& mod, const char* key) { return mod.id + '\x1f' + key; }

    std::string ToHex(const std::string& s)
    {
        static const char* d = "0123456789abcdef";
        std::string out;
        out.reserve(s.size() * 2);
        for (unsigned char c : s)
            out += d[c >> 4], out += d[c & 15];
        return out;
    }

    bool FromHex(const std::string& h, std::string* out)
    {
        if (h.size() % 2)
            return false;
        auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
        out->clear();
        for (size_t i = 0; i < h.size(); i += 2)
        {
            int a = v(h[i]), b = v(h[i + 1]);
            if (a < 0 || b < 0)
                return false;
            *out += static_cast<char>(a * 16 + b);
        }
        return true;
    }

    // Записать данные в переменную игры (главный поток). Зовётся на такте, если что-то менялось.
    void SaveFlush()
    {
        if (!g_saveDirty)
            return;
        g_saveDirty = false;
        std::string packed;
        for (const auto& [k, v] : g_saveData)
            packed += "s" + std::to_string(k.size()) + ":" + k + v;
        std::string result;
        if (!ScriptRunner::Call("gstring_modloader_save := ML_ARG;", ToHex(packed), &result))
            LOG_WARN("[savedata] cannot write mod data into the game (is the dmscript patch applied?)");
    }

    // Прочитать данные из переменной игры после загрузки сейва.
    bool SaveLoad()
    {
        std::string hex, packed;
        if (!ScriptRunner::Call("ML_RET(gstring_modloader_save);", "", &hex) || !FromHex(hex, &packed))
            return false;
        std::map<std::string, std::string> data;
        size_t pos = 0;
        lua_State* tmp = luaL_newstate(); // только проверить и разрезать записи — без кода
        while (pos < packed.size())
        {
            size_t start = pos;
            if (!Decode(tmp, packed, pos, 0) || !lua_isstring(tmp, -1))
                break;
            std::string key = lua_tostring(tmp, -1);
            lua_pop(tmp, 1);
            size_t valueStart = pos;
            if (!Decode(tmp, packed, pos, 0))
                break;
            lua_pop(tmp, 1);
            data[key] = packed.substr(valueStart, pos - valueStart);
            (void)start;
        }
        lua_close(tmp);
        g_saveData = std::move(data);
        g_saveDirty = false;
        return true;
    }

    // savedata.set("veterans", tbl) — nil удаляет.
    int l_saveSet(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        const char* key = luaL_checkstring(L, 1);
        std::string full = SaveKey(*mod, key);
        if (lua_isnoneornil(L, 2))
            g_saveData.erase(full);
        else
        {
            std::string v;
            Encode(L, 2, v, 0);
            g_saveData[full] = v;
        }
        g_saveDirty = true;
        return 0;
    }

    int l_saveGet(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        auto it = g_saveData.find(SaveKey(*mod, luaL_checkstring(L, 1)));
        size_t pos = 0;
        if (it == g_saveData.end() || !Decode(L, it->second, pos, 0))
            lua_pushnil(L);
        return 1;
    }

    // savedata.keys() -> { "veterans", ... } — ключи этого мода.
    int l_saveKeys(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string prefix = mod->id + '\x1f';
        lua_newtable(L);
        int n = 0;
        for (const auto& [k, v] : g_saveData)
            if (k.rfind(prefix, 0) == 0)
            {
                lua_pushstring(L, k.c_str() + prefix.size());
                lua_rawseti(L, -2, ++n);
            }
        return 1;
    }

    // mods.list() -> { { id=, name=, version=, loaded=, shared=, permissions = {...} }, ... }
    // Для content.check: какие моды стоят и их версии/разрешения.
    // mods.cost() -> { { who, calls, ms, states }, ... } по убыванию времени.
    // who — "мод/сторона" ровно в том виде, в каком он пишется в лог, чтобы одно
    // с другим можно было сопоставить глазами.
    int l_modsCost(lua_State* L)
    {
        std::vector<std::pair<std::string, Cost>> rows(g_cost.begin(), g_cost.end());
        std::sort(rows.begin(), rows.end(),
                  [](const auto& a, const auto& b) { return a.second.micros > b.second.micros; });
        lua_createtable(L, static_cast<int>(rows.size()), 0);
        int n = 0;
        for (const auto& [who, cost] : rows)
        {
            lua_newtable(L);
            lua_pushstring(L, who.c_str());                lua_setfield(L, -2, "who");
            lua_pushinteger(L, cost.calls);                lua_setfield(L, -2, "calls");
            lua_pushnumber(L, cost.micros / 1000.0);       lua_setfield(L, -2, "ms");
            lua_pushinteger(L, cost.states);               lua_setfield(L, -2, "states");
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }

    // mods.costReset() — обнулить счёт (мерить отдельный кусок игры).
    int l_modsCostReset(lua_State*)
    {
        g_cost.clear();
        return 0;
    }

    int l_modsList(lua_State* L)
    {
        lua_newtable(L);
        int n = 0;
        for (const Mod& m : g_mods)
        {
            if (!m.error.empty() || !m.enabled)
                continue;
            lua_newtable(L);
            lua_pushstring(L, m.id.c_str());       lua_setfield(L, -2, "id");
            lua_pushstring(L, m.name.c_str());     lua_setfield(L, -2, "name");
            lua_pushstring(L, m.version.c_str());  lua_setfield(L, -2, "version");
            lua_pushboolean(L, m.loaded);          lua_setfield(L, -2, "loaded");
            lua_pushboolean(L, m.shared);          lua_setfield(L, -2, "shared");
            lua_newtable(L);
            for (const auto& [k, v] : m.permissions)
            {
                lua_pushboolean(L, v);
                lua_setfield(L, -2, k.c_str());
            }
            lua_setfield(L, -2, "permissions");
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }

    int l_modFiles(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string sub = luaL_optstring(L, 1, "");
        // Только внутри мода: ".." и абсолютные пути не пропускаем.
        if (sub.find("..") != std::string::npos || sub.find(':') != std::string::npos ||
            (!sub.empty() && (sub[0] == '/' || sub[0] == '\\')))
            return luaL_error(L, "mod.files: only folders inside the mod are allowed");

        fs::path dir = sub.empty() ? mod->dir : mod->dir / fs::path(sub);
        lua_newtable(L);
        std::error_code ec;
        int n = 0;
        for (const auto& entry : fs::directory_iterator(dir, ec))
        {
            if (!entry.is_regular_file(ec))
                continue;
            lua_pushstring(L, entry.path().filename().string().c_str());
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }

    // mod.path("audio/shot.ogg") — полный путь к файлу внутри папки мода (для audio.load и подобного).
    int l_modPath(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string sub = luaL_optstring(L, 1, "");
        if (sub.find("..") != std::string::npos || sub.find(':') != std::string::npos ||
            (!sub.empty() && (sub[0] == '/' || sub[0] == '\\')))
            return luaL_error(L, "mod.path: only paths inside the mod are allowed");
        fs::path p = sub.empty() ? mod->dir : mod->dir / fs::path(std::u8string(sub.begin(), sub.end()));
        std::u8string u = p.u8string();
        lua_pushlstring(L, reinterpret_cast<const char*>(u.data()), u.size());
        return 1;
    }

    // mod.read("locale/ru.json") -> текст файла или nil, "причина". Файл строго внутри папки мода и до 1 МБ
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

    // web.open("menu") — страница <папка мода>/web/menu.html. Можно передать и полный адрес.
    int l_webOpen(lua_State* L)
    {
        Mod* mod = ModFromUpvalue(L);
        std::string page = luaL_checkstring(L, 1);
        if (!WebUi::Available())
            return luaL_error(L, "web.open: CEF is not installed (see <game>/cef)");
        if (page.find("://") != std::string::npos)
            WebUi::RequestOpen(page);
        else
            WebUi::RequestOpen((mod->dir / L"web" / page).string());
        return 0;
    }

    int l_webClose(lua_State*)  { WebUi::RequestClose();  return 0; }
    int l_webReload(lua_State*) { WebUi::RequestReload(); return 0; }

    // web.isOpen() — страница уже на экране (экран интерфейса игра строит не один раз).
    int l_webIsOpen(lua_State* L)
    {
        lua_pushboolean(L, WebUi::IsOpen());
        return 1;
    }

    // web.eval("document.title = 'x'") — выполнить код в открытой странице.
    // web.keyboard(true) — клавиатура странице, а не игре (в режиме HUD).
    // Обычно этим управляет сама страница (game.keyboard в JS): ей видно, когда
    // её поле в фокусе. Модам нужно, когда страница чужая или без скриптов.
    int l_webKeyboard(lua_State* L)
    {
        WebUi::SetKeyboard(lua_toboolean(L, 1) != 0);
        return 0;
    }

    // web.passthrough(true) — режим HUD: прозрачные места страницы пропускают мышь в игру.
    int l_webPassthrough(lua_State* L)
    {
        WebUi::SetPassthrough(lua_toboolean(L, 1) != 0);
        return 0;
    }

    // web.url() — адрес открытой страницы ("" — ничего не открыто).
    int l_webUrl(lua_State* L)
    {
        lua_pushstring(L, WebUi::CurrentUrl().c_str());
        return 1;
    }

    int l_webEval(lua_State* L)
    {
        WebUi::RequestEval(luaL_checkstring(L, 1));
        return 0;
    }

    // Общие функции работы с элементами (базовое окружение клиента).
    const char* kClientPrelude = R"lua(
ui = {}

-- Элемент интерфейса по имени: верхнего уровня или внутри parent. nil — не найден.
function ui.find(name, parent)
    local h = parent and native.GetGUIElementIndexByNameParent(name, parent) or native.GetGUIElementTopIndexByName(name)
    if h == 0 then return nil end
    return h
end
function ui.name(h) return native.GetGUIElementNameByIndex(h) end
function ui.getText(h) return native.GetGUIElementText(h) end
function ui.setText(h, text) native.SetGUIElementText(h, text) end
function ui.isVisible(h) return native.GetGUIElementVisible(h) end
function ui.setVisible(h, visible) native.SetGUIElementVisible(h, visible) end
function ui.getPosition(h) return native.GetGUIElementPositionX(h), native.GetGUIElementPositionY(h) end
function ui.setPosition(h, x, y) native.SetGUIElementPosition(h, x, y) end
function ui.setHint(h, hint) native.SetGUIElementHint(h, hint) end
-- Прозрачность элемента вместе с детьми: 1 — непрозрачный, 0 — невидимый.
function ui.setBlend(h, alpha) native.SetGUIElementUserBlend(h, alpha) end
function ui.remove(h) native.RemoveGUIElement(h) end
-- Размер окна игры: свой экран надо раскладывать от него, разрешение меняется на лету.
function ui.size() return native.GetViewerWidth(), native.GetViewerHeight() end
-- Размер картинки из библиотек интерфейса ('mainmenu_art', 'logo_small').
function ui.imageSize(material) return native.GetGUITextureWidth(material), native.GetGUITextureHeight(material) end
-- Строка из локализации игры: ui.locale('gui', 'menu.btn.exit') — свой экран будет на языке игрока.
function ui.locale(table, key) return native.GetLocaleTableListItemByID(table, key) end
-- Отладка: что движок думает про элемент — имя, родитель, видимость, положение, размер, материал.
function ui.dump(h)
    if not h or h == 0 then return "nil" end
    return string.format("%d '%s' parent=%d vis=%s pos=%d,%d size=%dx%d z=%d mat='%s'",
        h, native.GetGUIElementNameByIndex(h), native.GetGUIElementParentByIndex(h),
        tostring(native.GetGUIElementVisible(h)),
        native.GetGUIElementPositionX(h), native.GetGUIElementPositionY(h),
        native.GetGUIElementWidth(h), native.GetGUIElementHeight(h),
        native.GetGUIElementZOrder(h), native.GetGUIElementMaterial(h))
end
function ui.children(h)
    local list = {}
    for i = 0, native.GetGUIElementChildrenCount(h) - 1 do
        list[#list + 1] = native.GetGUIElementChildrenByIndex(h, i)
    end
    return list
end
)lua";

    // ---------- API: native ----------

    // Клиентским скриптам — нативы, которые ничего не меняют в игре: чтение (Get*, Is*, ...) и интерфейс
    // (*GUI* — меняет только картинку у этого игрока), кроме запуска состояний, которые могут делать что угодно.
    bool IsClientNative(const std::string& name)
    {
        // Только читают, но по имени не угадать: нужны objects (api/20_objects.lua) на клиенте.
        if (name == "StateMachineGetArgDataByInd" || name == "RayCastHeight") // высота земли — только чтение
            return true;
        static const char* prefixes[] = { "Get", "Is", "Has", "Can", "Calc", "Check", "Find", "Count" };
        for (const char* p : prefixes)
            if (name.rfind(p, 0) == 0)
                return true;
        bool runsStates = name.find("ExecuteState") != std::string::npos || name.find("DelayExecute") != std::string::npos ||
                          name.find("TimeExec") != std::string::npos;
        if (runsStates)
            return false;
        if (name.find("GUI") != std::string::npos)
            return true;
        // api/22_camera.lua: free camera and tracks - local view only.
        if (name.find("Camera") != std::string::npos)
            return true;
        // api/26_decals.lua: ground marks - visual only.
        if (name.find("Decal") != std::string::npos)
            return true;
        // api/25_effects.lua: smoke/fire/explosions/highlight - visual (damage via abilities only).
        if (name.find("PFX") != std::string::npos || name.rfind("Effect", 0) == 0 ||
            name.find("EffectHighlight") != std::string::npos)
            return true;
        // api/24_animation.lua: animations and appearance - visual (no position/world change).
        // Position (SetGameObjectPosition*), creation and destroy stay server-only.
        static const char* kVisual[] = {
            "GameObjectSetFrameAnimationByHandle", "GameObjectSwitchToFrameAnimationByHandle",
            "GameObjectSwitchToAnimationCyclesByHandle", "GameObjectSwitchToTreeAnimationCyclesByHandle",
            "GameObjectSwitchToFBAnimationCyclesByHandle", "GameObjectSwitchToFrameAnimationBlendByHandle",
            "GameObjectSwitchToAnimationCyclesBlendByHandle", "GameObjectSwitchToTreeAnimationCyclesBlendByHandle",
            "GameObjectSwitchToFBAnimationCyclesBlendByHandle", "GameObjectSwitchToAnimationCyclesDefaultByHandle",
            "GameObjectSwitchToTreeAnimationCyclesDefaultByHandle", "GameObjectSwitchToFBAnimationCyclesDefaultByHandle",
            "SetGameObjectCurrentFrameByHandle", "SetGameObjectActorNameByHandle",
            "SetGameObjectMaterialNameByHandle", "SetGameObjectScaleByHandle",
            "SetGameObjectVisibleByHandle", "GameObjectRotateAbsoluteByHandle", "GameObjectPointToByHandle",
            "SetGameObjectAnimationCyclesModeByHandle", "SetGameObjectAnimationCyclesListByHandle",
            "SetGameObjectFrameAnimationSynchronizeOptionByHandle", "SetGameObjectActorIndexByHandle",
            "GameObjectResetFrameAnimationBlend",
        };
        for (const char* v : kVisual)
            if (name == v)
                return true;
        // api/29_pathfind.lua: synchronous path queries - read-only.
        if (name.find("CalcPath") != std::string::npos ||
            name == "TopologyGetPathDistance" ||
            name == "GroupGetFindPathByHandle" ||
            name == "RayCastTerrain")
            return true;
        // api/34_dbg.lua: debug overlay text - visual only.
        if (name.rfind("DebugText", 0) == 0)
            return true;
        // api/34_dbg.lua draw: figures - visual only.
        if (name.rfind("DebugDraw", 0) == 0)
            return true;
        // api/37_sound.lua: local audio - this player only.
        if (name.rfind("Snd", 0) == 0 || name.rfind("SetSnd", 0) == 0 ||
            name.rfind("GetSnd", 0) == 0)
            return true;
        return false;
    }

    int l_nativeCall(lua_State* L)
    {
        auto sig = static_cast<const NativeCall::Signature*>(lua_touserdata(L, lua_upvalueindex(1)));
        if (!sig->error.empty())
            return luaL_error(L, "native.%s: %s", sig->name.c_str(), sig->error.c_str());
        if (lua_gettop(L) != sig->inputCount)
            return luaL_error(L, "native.%s expects %d argument(s): %s", sig->name.c_str(),
                              sig->inputCount, sig->decl.c_str());

        // var-параметры не передаются, а возвращаются — берём только обычные.
        std::vector<NativeCall::Type> inputs;
        for (size_t i = 0; i < sig->params.size(); ++i)
            if (!sig->byRef[i])
                inputs.push_back(sig->params[i]);

        std::vector<NativeCall::Value> args(inputs.size());
        for (size_t i = 0; i < inputs.size(); ++i)
        {
            int idx = static_cast<int>(i) + 1;
            NativeCall::Value& v = args[i];
            v.type = inputs[i];
            switch (v.type)
            {
            case NativeCall::Type::Int:    v.i = static_cast<int32_t>(luaL_checkinteger(L, idx)); break;
            case NativeCall::Type::Bool:   v.b = lua_toboolean(L, idx) != 0; break;
            case NativeCall::Type::Float:  v.f = static_cast<float>(luaL_checknumber(L, idx)); break;
            case NativeCall::Type::String: v.s = Text::Utf8ToAnsi(luaL_checkstring(L, idx)); break;
            default: break;
            }
        }

        NativeCall::Value result;
        std::vector<NativeCall::Value> outs;
        std::string error;
        if (!NativeCall::Invoke(*sig, args, &result, &error, &outs))
            return luaL_error(L, "native.%s: %s", sig->name.c_str(), error.c_str());

        int pushed = 0;
        switch (result.type)
        {
        case NativeCall::Type::Int:    lua_pushinteger(L, result.i); ++pushed; break;
        case NativeCall::Type::Bool:   lua_pushboolean(L, result.b); ++pushed; break;
        case NativeCall::Type::Float:  lua_pushnumber(L, result.f); ++pushed; break;
        case NativeCall::Type::String: lua_pushstring(L, Text::AnsiToUtf8(result.s).c_str()); ++pushed; break;
        default: break;
        }
        // Значения var-параметров идут следом: local x, y, z = native.GetCameraPosition()
        for (const NativeCall::Value& v : outs)
        {
            switch (v.type)
            {
            case NativeCall::Type::Bool:  lua_pushboolean(L, v.b); break;
            case NativeCall::Type::Float: lua_pushnumber(L, v.f); break;
            default:                      lua_pushinteger(L, v.i); break;
            }
            ++pushed;
        }
        return pushed;
    }

    int l_nativeServerOnly(lua_State* L)
    {
        return luaL_error(L, "native.%s can change the game — call it from server scripts",
                          lua_tostring(L, lua_upvalueindex(1)));
    }

    // native.<Name> — функция создаётся при первом обращении и кэшируется в таблице. upvalue 1 — сторона.
    // ---------- API: mem — прямое чтение памяти игры (быстрый доступ к объектам, api/20_objects.lua) ----------
    // Неверный адрес не роняет игру: чтение под SEH, в ответ nil.

    bool SafeCopy(void* dst, uintptr_t src, size_t n)
    {
        if (src < 0x10000)
            return false;
        __try
        {
            memcpy(dst, reinterpret_cast<const void*>(src), n);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    uintptr_t MemAddr(lua_State* L)
    {
        return static_cast<uintptr_t>(static_cast<uint32_t>(luaL_checkinteger(L, 1))) +
               static_cast<uintptr_t>(luaL_optinteger(L, 2, 0));
    }

    template <typename T>
    int MemRead(lua_State* L)
    {
        T v{};
        if (!SafeCopy(&v, MemAddr(L), sizeof(T)))
            return lua_pushnil(L), 1;
        if constexpr (std::is_floating_point_v<T>)
            lua_pushnumber(L, static_cast<lua_Number>(v));
        else
            lua_pushinteger(L, static_cast<lua_Integer>(v));
        return 1;
    }

    // mem.str(p, off) — поле String (AnsiString: указатель на символы, длина перед ними).
    int l_memStr(lua_State* L)
    {
        uint32_t text = 0;
        if (!SafeCopy(&text, MemAddr(L), 4))
            return lua_pushnil(L), 1;
        if (!text)
            return lua_pushstring(L, ""), 1;
        int32_t len = 0;
        if (!SafeCopy(&len, text - 4, 4) || len < 0 || len > (1 << 20))
            return lua_pushnil(L), 1;
        std::string out(static_cast<size_t>(len), '\0');
        if (len && !SafeCopy(out.data(), text, static_cast<size_t>(len)))
            return lua_pushnil(L), 1;
        lua_pushstring(L, Text::AnsiToUtf8(out).c_str());
        return 1;
    }

    // mem.bytes(p, off, n) — сырые байты строкой (для отладки раскладки).
    int l_memBytes(lua_State* L)
    {
        lua_Integer n = luaL_checkinteger(L, 3);
        if (n < 0 || n > 65536)
            return luaL_error(L, "mem.bytes: 0..65536 bytes");
        std::string out(static_cast<size_t>(n), '\0');
        if (n && !SafeCopy(out.data(), MemAddr(L), static_cast<size_t>(n)))
            return lua_pushnil(L), 1;
        lua_pushlstring(L, out.data(), out.size());
        return 1;
    }

    int l_nativeIndex(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 2);
        const NativeCall::Signature* sig = NativeCall::Find(name);
        if (!sig)
            return 0; // nil
        if (lua_tointeger(L, lua_upvalueindex(1)) == Client && !IsClientNative(sig->name))
        {
            lua_pushstring(L, sig->name.c_str());
            lua_pushcclosure(L, l_nativeServerOnly, 1);
        }
        else
        {
            lua_pushlightuserdata(L, const_cast<NativeCall::Signature*>(sig));
            lua_pushcclosure(L, l_nativeCall, 1);
        }
        lua_pushvalue(L, -1);
        lua_setfield(L, 1, name);
        return 1;
    }

    // ---------- API: perf (client-only замеры кадров) ----------
    // perf.now() — метка времени (секунды); perf.since(t) — итог по кадрам после метки или nil;
    // perf.info() — что влияет на цифры (доля треугольников юнитов из lod.txt);
    // perf.save(имя, текст) — файл в modloader/bench/ (только имя, без пути). Пишет перед выходом на диск —
    // Lua не имеет io, а результаты замера надо сохранять между запусками игры.

    int l_perfNow(lua_State* L)
    {
        lua_pushnumber(L, FrameStats::Now());
        return 1;
    }

    int l_perfSince(lua_State* L)
    {
        FrameStats::Summary s;
        if (!FrameStats::Measure(luaL_checknumber(L, 1), &s))
        {
            lua_pushnil(L);
            return 1;
        }
        lua_newtable(L);
        auto num = [&](const char* k, double v) { lua_pushnumber(L, v); lua_setfield(L, -2, k); };
        num("frames", static_cast<double>(s.frames));
        num("seconds", s.seconds);
        num("avg_fps", s.avgFps);
        num("avg_ms", s.avgMs);
        num("median_ms", s.medianMs);
        num("p99_ms", s.p99Ms);
        num("low1_fps", s.low1Fps);
        num("worst_ms", s.worstMs);
        num("draws", s.avgDraws);
        num("indices", s.avgIndices);
        return 1;
    }

    int l_perfInfo(lua_State* L)
    {
        lua_newtable(L);
        lua_pushinteger(L, Assets::LodPercent());
        lua_setfield(L, -2, "lod_units");
        return 1;
    }

    int l_perfSave(lua_State* L)
    {
        std::string name = luaL_checkstring(L, 1);
        size_t len = 0;
        const char* text = luaL_checklstring(L, 2, &len);
        for (char c : name)
            if (!(isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.'))
                return luaL_error(L, "perf.save: имя файла — только буквы, цифры, _ - .");
        if (name.find("..") != std::string::npos)
            return luaL_error(L, "perf.save: имя файла без '..'");
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::filesystem::path dir = std::filesystem::path(exe).parent_path() / L"modloader" / L"bench";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::ofstream out(dir / name, std::ios::binary | std::ios::trunc);
        out.write(text, static_cast<std::streamsize>(len));
        if (!out)
            return luaL_error(L, "perf.save: не записать %s", (dir / name).string().c_str());
        lua_pushstring(L, (dir / name).string().c_str());
        return 1;
    }

    // ---------- API: steam (client-only Rich Presence) ----------
    // Только главный поток игры (там живёт Steam). Чужие потоки — в очередь.
    // Строки уже UTF-8 из Lua: в ANSI не перекодируем (русские имена).

    int l_steamAvailable(lua_State* L)
    {
        if (!ScriptRunner::IsGameThread())
        {
            lua_pushboolean(L, 0);
            return 1;
        }
        lua_pushboolean(L, SteamPresence::Available());
        return 1;
    }

    int l_steamStatus(lua_State* L)
    {
        if (!ScriptRunner::IsGameThread())
        {
            lua_pushstring(L, "not_game_thread");
            return 1;
        }
        lua_pushstring(L, SteamPresence::Status().c_str());
        return 1;
    }

    int l_steamSet(lua_State* L)
    {
        std::string key = luaL_checkstring(L, 1);
        std::string value = luaL_checkstring(L, 2);
        if (!ScriptRunner::IsGameThread())
        {
            // Не из сетевого/фонового потока: отложить в безопасный поток игры.
            ScriptRunner::RunOnGameThread([key, value] { SteamPresence::Set(key, value); });
            lua_pushboolean(L, 1);
            return 1;
        }
        lua_pushboolean(L, SteamPresence::Set(key, value));
        return 1;
    }

    int l_steamClear(lua_State* L)
    {
        if (!ScriptRunner::IsGameThread())
        {
            ScriptRunner::RunOnGameThread([] { SteamPresence::Clear(); });
            lua_pushboolean(L, 1);
            return 1;
        }
        lua_pushboolean(L, SteamPresence::Clear());
        return 1;
    }

    int l_steamPlayedWith(lua_State* L)
    {
        const char* id = luaL_checkstring(L, 1);
        unsigned long long steamId = strtoull(id, nullptr, 10);
        if (!steamId)
            return luaL_error(L, "steam.playedWith: bad SteamID64");
        if (!ScriptRunner::IsGameThread())
        {
            ScriptRunner::RunOnGameThread([steamId] { SteamPresence::PlayedWith(steamId); });
            lua_pushboolean(L, 1);
            return 1;
        }
        lua_pushboolean(L, SteamPresence::PlayedWith(steamId));
        return 1;
    }

    int l_steamMyId(lua_State* L)
    {
        if (!ScriptRunner::IsGameThread())
        {
            lua_pushnil(L);
            return 1;
        }
        std::string id = SteamPresence::MyId();
        if (id.empty())
            lua_pushnil(L);
        else
            lua_pushstring(L, id.c_str());
        return 1;
    }

    // ---------- API: gfx ----------

    // gfx.<Name> — как native.<Name>, но только нативы графики (GfxApi::IsGraphicsNative) и без
    // деления на стороны: картинка у каждого своя, на ход партии не влияет.
    // gfx.capture(path, x, y, w, h) — снимок части кадра игры в BMP (в ближайшем кадре, без страницы и меню).
    int l_gfxCapture(lua_State* L)
    {
        std::string path = luaL_checkstring(L, 1);
        int x = static_cast<int>(luaL_checkinteger(L, 2)), y = static_cast<int>(luaL_checkinteger(L, 3));
        int w = static_cast<int>(luaL_checkinteger(L, 4)), h = static_cast<int>(luaL_checkinteger(L, 5));
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || path.find("..") != std::string::npos)
            return luaL_error(L, "gfx.capture: bad size or path");
        Overlay::QueueCapture(path, x, y, w, h);
        return 0;
    }

    // game.readFile(path) — файл из папки игры (только чтение): "data/gen/terrainmasks/....tga" -> байты или nil.
    // Путь — внутри папки игры: без "..", без диска и без абсолютного пути.
    int l_gameReadFile(lua_State* L)
    {
        std::string rel = luaL_checkstring(L, 1);
        if (rel.empty() || rel.find("..") != std::string::npos || rel.find(':') != std::string::npos ||
            rel[0] == '/' || rel[0] == '\\')
            return luaL_error(L, "game.readFile: path must be inside the game folder");
        while (rel.rfind(".\\", 0) == 0 || rel.rfind("./", 0) == 0)
            rel.erase(0, 2);
        std::string data;
        if (!ReadFile(ModsDir().parent_path().parent_path() / fs::path(std::u8string(rel.begin(), rel.end())), &data))
            return 0;
        lua_pushlstring(L, data.data(), data.size());
        return 1;
    }

    int l_gfxIndex(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 2);
        if (!GfxApi::IsGraphicsNative(name))
            return 0; // nil
        const NativeCall::Signature* sig = NativeCall::Find(name);
        if (!sig)
            return 0;
        lua_pushlightuserdata(L, const_cast<NativeCall::Signature*>(sig));
        lua_pushcclosure(L, l_nativeCall, 1);
        lua_pushvalue(L, -1);
        lua_setfield(L, 1, name);
        return 1;
    }

    // ---------- API: gfx.fx (поля пресета пост-обработки) ----------

    int FxIndex(lua_State* L, int arg)
    {
        return lua_isnoneornil(L, arg) ? -1 : static_cast<int>(luaL_checkinteger(L, arg));
    }

    void PushFxValue(lua_State* L, const PostFx::Value& v)
    {
        switch (v.type)
        {
        case PostFx::Type::Bool:   lua_pushboolean(L, v.boolean); break;
        case PostFx::Type::String: lua_pushstring(L, Text::AnsiToUtf8(v.text).c_str()); break;
        case PostFx::Type::Vector:
            lua_newtable(L);
            for (size_t i = 0; i < v.vector.size(); ++i)
            {
                lua_pushnumber(L, v.vector[i]);
                lua_rawseti(L, -2, static_cast<int>(i) + 1);
            }
            break;
        default: lua_pushnumber(L, v.number); break;
        }
    }

    // gfx.fx.fields() -> { {name=, type=, count=}, ... }
    int l_fxFields(lua_State* L)
    {
        static const char* kTypeName[] = { "float", "int", "bool", "string", "vector" };
        lua_newtable(L);
        int i = 1;
        for (const PostFx::Field& f : PostFx::Fields())
        {
            lua_newtable(L);
            lua_pushstring(L, f.name);                              lua_setfield(L, -2, "name");
            lua_pushstring(L, kTypeName[static_cast<int>(f.type)]); lua_setfield(L, -2, "type");
            lua_pushinteger(L, f.count);                            lua_setfield(L, -2, "count");
            lua_rawseti(L, -2, i++);
        }
        return 1;
    }

    // gfx.fx.info() -> количество, номер текущего, имя текущего
    int l_fxInfo(lua_State* L)
    {
        lua_pushinteger(L, PostFx::Count());
        lua_pushinteger(L, PostFx::Current());
        lua_pushstring(L, Text::AnsiToUtf8(PostFx::Name(-1)).c_str());
        return 3;
    }

    // gfx.fx.name(номер) — имя пресета из posteffects.lib
    int l_fxName(lua_State* L)
    {
        lua_pushstring(L, Text::AnsiToUtf8(PostFx::Name(FxIndex(L, 1))).c_str());
        return 1;
    }

    int l_fxGet(lua_State* L)
    {
        PostFx::Value value;
        std::string error;
        if (!PostFx::Get(FxIndex(L, 2), luaL_checkstring(L, 1), &value, &error))
            return luaL_error(L, "gfx.fx.get: %s", error.c_str());
        PushFxValue(L, value);
        return 1;
    }

    int l_fxSet(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 1);
        PostFx::Value value;
        switch (lua_type(L, 2))
        {
        case LUA_TBOOLEAN:
            value.type = PostFx::Type::Bool;
            value.boolean = lua_toboolean(L, 2) != 0;
            break;
        case LUA_TSTRING:
            value.type = PostFx::Type::String;
            value.text = Text::Utf8ToAnsi(lua_tostring(L, 2));
            break;
        case LUA_TTABLE:
            value.type = PostFx::Type::Vector;
            for (lua_Integer i = 1; i <= luaL_len(L, 2); ++i)
            {
                lua_rawgeti(L, 2, i);
                value.vector.push_back(static_cast<float>(lua_tonumber(L, -1)));
                lua_pop(L, 1);
            }
            break;
        default:
            value.type = PostFx::Type::Float;
            value.number = luaL_checknumber(L, 2);
            break;
        }

        std::string error;
        if (!PostFx::Set(FxIndex(L, 3), name, value, &error))
            return luaL_error(L, "gfx.fx.set: %s", error.c_str());
        return 0;
    }

    int l_fxApply(lua_State* L)
    {
        std::string error;
        if (!PostFx::Apply(FxIndex(L, 1), &error))
            return luaL_error(L, "gfx.fx.apply: %s", error.c_str());
        return 0;
    }

    // gfx.lightProbe() — разведка кадра для самодельного света: результат в журнале, строки [lightprobe].
    // gfx.viewCenter() -> x, y, z точки земли в середине экрана (nil — кадра ещё не было или не в партии)
    int l_viewCenter(lua_State* L)
    {
        float x, y, z;
        if (!Gizmo::ViewCenter(&x, &y, &z))
            return 0;
        lua_pushnumber(L, x);
        lua_pushnumber(L, y);
        lua_pushnumber(L, z);
        return 3;
    }

    // gfx.objectPosition(handle) -> x, y, z (y — вверх); nil — handle не объект игры или объект исчез
    int l_objectPosition(lua_State* L)
    {
        const uint32_t handle = static_cast<uint32_t>(static_cast<int32_t>(luaL_checkinteger(L, 1)));
        float p[3];
        if (!Gizmo::ObjectPosition(handle, p))
            return 0;
        lua_pushnumber(L, p[0]);
        lua_pushnumber(L, p[1]);
        lua_pushnumber(L, p[2]);
        return 3;
    }

    int l_lightProbe(lua_State*)
    {
        LightProbe::Request();
        return 0;
    }

    // ---------- API: gfx.lights (самодельные точечные источники света) ----------

    // Поля из таблицы поверх base: x, y, z, radius, intensity, color = {r, g, b} (0..255).
    void ReadLight(lua_State* L, int index, Lights::Light* light)
    {
        auto number = [&](const char* key, float* out) {
            lua_getfield(L, index, key);
            if (lua_isnumber(L, -1))
                *out = static_cast<float>(lua_tonumber(L, -1));
            lua_pop(L, 1);
        };
        number("x", &light->x);
        number("y", &light->y);
        number("z", &light->z);
        number("radius", &light->radius);
        number("intensity", &light->intensity);
        number("dx", &light->dx);
        number("dy", &light->dy);
        number("dz", &light->dz);
        number("ttl", &light->ttl);
        lua_getfield(L, index, "follow"); // handle объекта; 0 — отвязать
        if (lua_isinteger(L, -1))
            light->follow = static_cast<uint32_t>(static_cast<int32_t>(lua_tointeger(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, index, "keep");
        if (lua_isboolean(L, -1))
            light->keep = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, index, "fade");
        if (lua_isboolean(L, -1))
            light->fade = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, index, "shadow");
        if (lua_isboolean(L, -1))
            light->shadow = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, index, "color");
        if (lua_istable(L, -1))
        {
            float* rgb[3] = { &light->r, &light->g, &light->b };
            for (int i = 0; i < 3; ++i)
            {
                lua_rawgeti(L, -1, i + 1);
                if (lua_isnumber(L, -1))
                    *rgb[i] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        if (light->radius < 0.01f)
            light->radius = 0.01f;
    }

    void PushLight(lua_State* L, const Lights::Light& l)
    {
        lua_newtable(L);
        lua_pushinteger(L, l.id);     lua_setfield(L, -2, "id");
        lua_pushnumber(L, l.x);       lua_setfield(L, -2, "x");
        lua_pushnumber(L, l.y);       lua_setfield(L, -2, "y");
        lua_pushnumber(L, l.z);       lua_setfield(L, -2, "z");
        lua_pushnumber(L, l.radius);  lua_setfield(L, -2, "radius");
        lua_pushnumber(L, l.intensity); lua_setfield(L, -2, "intensity");
        lua_pushboolean(L, l.shadow); lua_setfield(L, -2, "shadow");
        if (l.follow)
        {
            lua_pushinteger(L, static_cast<int32_t>(l.follow)); lua_setfield(L, -2, "follow");
            lua_pushnumber(L, l.dx); lua_setfield(L, -2, "dx");
            lua_pushnumber(L, l.dy); lua_setfield(L, -2, "dy");
            lua_pushnumber(L, l.dz); lua_setfield(L, -2, "dz");
            lua_pushboolean(L, l.keep); lua_setfield(L, -2, "keep");
        }
        if (l.ttl > 0.0f)
        {
            lua_pushnumber(L, l.ttl); lua_setfield(L, -2, "ttl");
            lua_pushboolean(L, l.fade); lua_setfield(L, -2, "fade");
        }
        lua_newtable(L);
        lua_pushnumber(L, l.r); lua_rawseti(L, -2, 1);
        lua_pushnumber(L, l.g); lua_rawseti(L, -2, 2);
        lua_pushnumber(L, l.b); lua_rawseti(L, -2, 3);
        lua_setfield(L, -2, "color");
    }

    // gfx.lights.add{ x=, y=, z=, radius=, intensity=, color={r,g,b},
    //                 follow=<handle объекта>, dx=, dy=, dz=, keep=, ttl=<сек>, fade= } -> id
    int l_lightsAdd(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        Lights::Light light;
        ReadLight(L, 1, &light);
        float probe[3];
        if (light.follow && !Gizmo::ObjectPosition(light.follow, probe))
            return luaL_error(L, "gfx.lights.add: follow = %d is not a game object", static_cast<int>(light.follow));
        int id = Lights::Add(light);
        if (!id)
            return luaL_error(L, "gfx.lights.add: at most %d lights", Lights::kMaxLights);
        lua_pushinteger(L, id);
        return 1;
    }

    // gfx.lights.set(id, { ... }) — меняет только указанные поля
    int l_lightsSet(lua_State* L)
    {
        int id = static_cast<int>(luaL_checkinteger(L, 1));
        luaL_checktype(L, 2, LUA_TTABLE);
        Lights::Light light;
        if (!Lights::Get(id, &light))
            return luaL_error(L, "gfx.lights.set: no light #%d", id);
        const uint32_t before = light.follow;
        ReadLight(L, 2, &light);
        float probe[3];
        if (light.follow && light.follow != before && !Gizmo::ObjectPosition(light.follow, probe))
            return luaL_error(L, "gfx.lights.set: follow = %d is not a game object", static_cast<int>(light.follow));
        Lights::Set(id, light);
        return 0;
    }

    int l_lightsGet(lua_State* L)
    {
        Lights::Light light;
        if (!Lights::Get(static_cast<int>(luaL_checkinteger(L, 1)), &light))
            return 0;
        PushLight(L, light);
        return 1;
    }

    // gfx.lights.flash{ ... } — то же, что add, но по умолчанию живёт полсекунды и гаснет (ttl = 0.5, fade = true)
    int l_lightsFlash(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        Lights::Light light;
        light.ttl = 0.5f;
        ReadLight(L, 1, &light);
        float probe[3];
        if (light.follow && !Gizmo::ObjectPosition(light.follow, probe))
            return luaL_error(L, "gfx.lights.flash: follow = %d is not a game object", static_cast<int>(light.follow));
        int id = Lights::Add(light);
        if (!id)
            return luaL_error(L, "gfx.lights.flash: at most %d lights", Lights::kMaxLights);
        lua_pushinteger(L, id);
        return 1;
    }

    // gfx.lights.shadows([{ strength=, steps=, bias=, thickness= }]) -> текущие настройки теней (меняет только указанное)
    int l_lightsShadows(lua_State* L)
    {
        Lights::Shadows s = Lights::GetShadows();
        if (lua_istable(L, 1))
        {
            auto number = [&](const char* key, float* out) {
                lua_getfield(L, 1, key);
                if (lua_isnumber(L, -1))
                    *out = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            };
            float steps = static_cast<float>(s.steps);
            number("strength", &s.strength);
            number("steps", &steps);
            number("bias", &s.bias);
            number("thickness", &s.thickness);
            s.steps = static_cast<int>(steps);
            Lights::SetShadows(s);
            s = Lights::GetShadows();
        }
        lua_newtable(L);
        lua_pushnumber(L, s.strength);  lua_setfield(L, -2, "strength");
        lua_pushinteger(L, s.steps);    lua_setfield(L, -2, "steps");
        lua_pushnumber(L, s.bias);      lua_setfield(L, -2, "bias");
        lua_pushnumber(L, s.thickness); lua_setfield(L, -2, "thickness");
        return 1;
    }

    // gfx.lights.nearest(x, z [, radius = 30]) -> handle, distance (nil — рядом никого). Для follow = handle.
    int l_lightsNearest(lua_State* L)
    {
        const float x = static_cast<float>(luaL_checknumber(L, 1));
        const float z = static_cast<float>(luaL_checknumber(L, 2));
        const float radius = static_cast<float>(luaL_optnumber(L, 3, 30.0));
        uint32_t handle = 0;
        float distance = 0;
        if (!Gizmo::NearestObject(x, z, radius, &handle, &distance))
            return 0;
        lua_pushinteger(L, static_cast<int32_t>(handle));
        lua_pushnumber(L, distance);
        return 2;
    }

    int l_lightsRemove(lua_State* L)
    {
        lua_pushboolean(L, Lights::Remove(static_cast<int>(luaL_checkinteger(L, 1))));
        return 1;
    }

    int l_lightsClear(lua_State*)
    {
        Lights::Clear();
        return 0;
    }

    int l_lightsList(lua_State* L)
    {
        lua_newtable(L);
        int i = 1;
        for (const Lights::Light& l : Lights::List())
        {
            PushLight(L, l);
            lua_rawseti(L, -2, i++);
        }
        return 1;
    }

    // gfx.lights.enabled([on]) -> включён ли проход
    int l_lightsEnabled(lua_State* L)
    {
        if (!lua_isnoneornil(L, 1))
            Lights::SetEnabled(lua_toboolean(L, 1) != 0);
        lua_pushboolean(L, Lights::Enabled());
        return 1;
    }

    // gfx.lights.error() -> текст ошибки, из-за которой проход выключен (nil, если всё в порядке)
    int l_lightsError(lua_State* L)
    {
        std::string error = Lights::LastError();
        if (error.empty())
            return 0;
        lua_pushstring(L, error.c_str());
        return 1;
    }

    // ---------- API: gfx.gizmo (контурные фигуры поверх 3D-сцены) ----------

    // Вектор из поля-таблицы: {x, y, z} или {x = , y = , z = }. false — поля нет или оно не таблица.
    bool ReadVec3(lua_State* L, int index, const char* key, float out[3])
    {
        lua_getfield(L, index, key);
        const int t = lua_gettop(L);
        bool ok = false;
        if (lua_istable(L, t))
        {
            static const char* names[3] = { "x", "y", "z" };
            for (int i = 0; i < 3; ++i)
            {
                lua_rawgeti(L, t, i + 1);
                if (!lua_isnumber(L, -1))
                {
                    lua_pop(L, 1);
                    lua_getfield(L, t, names[i]);
                }
                if (lua_isnumber(L, -1))
                {
                    out[i] = static_cast<float>(lua_tonumber(L, -1));
                    ok = true;
                }
                lua_pop(L, 1);
            }
        }
        lua_settop(L, t - 1);
        return ok;
    }

    // Цвет из таблицы по абсолютному индексу: {r, g, b[, a]}, 0..1 или 0..255 (если что-то больше 1.5).
    bool ReadColorValue(lua_State* L, int table, Gizmo::Color* color)
    {
        if (!lua_istable(L, table))
            return false;
        float v[4] = { color->r, color->g, color->b, color->a };
        int n = 0;
        for (int i = 0; i < 4; ++i)
        {
            lua_rawgeti(L, table, i + 1);
            if (lua_isnumber(L, -1))
            {
                v[i] = static_cast<float>(lua_tonumber(L, -1));
                n = i + 1;
            }
            lua_pop(L, 1);
        }
        if (n < 3)
            return false;
        float scale = (v[0] > 1.5f || v[1] > 1.5f || v[2] > 1.5f) ? 1.0f / 255.0f : 1.0f;
        color->r = v[0] * scale;
        color->g = v[1] * scale;
        color->b = v[2] * scale;
        if (n >= 4)
            color->a = v[3] > 1.5f ? v[3] / 255.0f : v[3];
        return true;
    }

    bool ReadColor(lua_State* L, int index, const char* key, Gizmo::Color* color)
    {
        lua_getfield(L, index, key);
        bool ok = ReadColorValue(L, lua_gettop(L), color);
        lua_pop(L, 1);
        return ok;
    }

    // gfx.gizmo.line / arrow / circle / sphere / box / cross / text { ... } -> id
    //   line, arrow: from = {x,y,z}, to = {x,y,z}      circle: at = , radius = , axis = "y" (нормаль; "y" — на земле)
    //   sphere: at = , radius =                        box: min = {x,y,z}, max = {x,y,z}
    //   cross: at = , size =                           text: at = , text = "..."
    //   у любой: color = {r,g,b[,a]}, ttl = секунды (без него — пока не удалишь), label = "подпись"
    int l_gizmoAdd(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        Gizmo::Shape s;
        s.kind = static_cast<Gizmo::Kind>(lua_tointeger(L, lua_upvalueindex(1)));
        if (!ReadVec3(L, 1, "from", s.a) && !ReadVec3(L, 1, "at", s.a) && !ReadVec3(L, 1, "min", s.a))
            ReadVec3(L, 1, "center", s.a);
        if (!ReadVec3(L, 1, "to", s.b))
            ReadVec3(L, 1, "max", s.b);
        lua_getfield(L, 1, "radius");
        if (lua_isnumber(L, -1))
            s.radius = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 1, "size");
        if (lua_isnumber(L, -1))
            s.radius = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 1, "ttl");
        if (lua_isnumber(L, -1))
            s.ttl = lua_tonumber(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "axis");
        if (lua_type(L, -1) == LUA_TSTRING)
        {
            char a = static_cast<char>(tolower(static_cast<unsigned char>(lua_tostring(L, -1)[0])));
            s.axis = a == 'x' ? 0 : (a == 'z' ? 2 : 1);
        }
        else if (lua_isnumber(L, -1))
            s.axis = std::max(0, std::min(2, static_cast<int>(lua_tointeger(L, -1))));
        lua_pop(L, 1);
        ReadColor(L, 1, "color", &s.color);
        lua_getfield(L, 1, "text");
        if (lua_type(L, -1) != LUA_TSTRING)
        {
            lua_pop(L, 1);
            lua_getfield(L, 1, "label");
        }
        if (lua_type(L, -1) == LUA_TSTRING)
            s.label = lua_tostring(L, -1);
        lua_pop(L, 1);

        int id = Gizmo::Add(s);
        if (!id)
            return luaL_error(L, "gfx.gizmo: too many shapes (at most 2000)");
        lua_pushinteger(L, id);
        return 1;
    }

    int l_gizmoRemove(lua_State* L)
    {
        lua_pushboolean(L, Gizmo::Remove(static_cast<int>(luaL_checkinteger(L, 1))));
        return 1;
    }

    int l_gizmoClear(lua_State*)
    {
        Gizmo::Clear();
        return 0;
    }

    int l_gizmoCount(lua_State* L)
    {
        lua_pushinteger(L, static_cast<lua_Integer>(Gizmo::List().size()));
        return 1;
    }

    // gfx.gizmo.layers() -> все настройки; gfx.gizmo.layers{ collision = true, range = 60 } — изменить
    int l_gizmoLayers(lua_State* L)
    {
        if (lua_istable(L, 1))
        {
            lua_pushnil(L);
            while (lua_next(L, 1))
            {
                if (lua_type(L, -2) != LUA_TSTRING)
                    return luaL_error(L, "gfx.gizmo.layers: option names must be strings");
                const char* name = lua_tostring(L, -2);
                double value = lua_isboolean(L, -1) ? (lua_toboolean(L, -1) ? 1.0 : 0.0) : lua_tonumber(L, -1);
                if (!lua_isboolean(L, -1) && !lua_isnumber(L, -1))
                    return luaL_error(L, "gfx.gizmo.layers: '%s' must be a boolean or a number", name);
                if (!Gizmo::SetOption(name, value))
                {
                    std::string known;
                    for (const std::string& n : Gizmo::OptionNames())
                        known += (known.empty() ? "" : ", ") + n;
                    return luaL_error(L, "gfx.gizmo.layers: unknown option '%s' (known: %s)", name, known.c_str());
                }
                lua_pop(L, 1);
            }
            return 0;
        }
        lua_newtable(L);
        for (const std::string& name : Gizmo::OptionNames())
        {
            double v = 0;
            Gizmo::GetOption(name, &v);
            if (Gizmo::OptionIsBool(name))
                lua_pushboolean(L, v != 0.0);
            else
                lua_pushnumber(L, v);
            lua_setfield(L, -2, name.c_str());
        }
        return 1;
    }

    // gfx.gizmo.colors{ collision = {0.2, 0.9, 1, 0.9} } — цвета слоёв; без аргумента — все цвета
    int l_gizmoColors(lua_State* L)
    {
        if (lua_istable(L, 1))
        {
            lua_pushnil(L);
            while (lua_next(L, 1))
            {
                if (lua_type(L, -2) != LUA_TSTRING || !lua_istable(L, -1))
                    return luaL_error(L, "gfx.gizmo.colors: use name = {r, g, b[, a]}");
                const char* name = lua_tostring(L, -2);
                Gizmo::Color c;
                if (!Gizmo::GetColorOption(name, &c))
                {
                    std::string known;
                    for (const std::string& n : Gizmo::ColorNames())
                        known += (known.empty() ? "" : ", ") + n;
                    return luaL_error(L, "gfx.gizmo.colors: unknown layer '%s' (known: %s)", name, known.c_str());
                }
                ReadColorValue(L, lua_gettop(L), &c);
                Gizmo::SetColorOption(name, c);
                lua_pop(L, 1);
            }
            return 0;
        }
        lua_newtable(L);
        for (const std::string& name : Gizmo::ColorNames())
        {
            Gizmo::Color c;
            Gizmo::GetColorOption(name, &c);
            lua_newtable(L);
            lua_pushnumber(L, c.r); lua_rawseti(L, -2, 1);
            lua_pushnumber(L, c.g); lua_rawseti(L, -2, 2);
            lua_pushnumber(L, c.b); lua_rawseti(L, -2, 3);
            lua_pushnumber(L, c.a); lua_rawseti(L, -2, 4);
            lua_setfield(L, -2, name.c_str());
        }
        return 1;
    }

    // gfx.gizmo.engine{ collision = true, topology = false } — родные оверлеи движка (сетка коллизий, топология).
    // Возвращает { present, wired, visible, collision, topology }.
    int l_gizmoEngine(lua_State* L)
    {
        Gizmo::EngineViewer v = Gizmo::ViewerStatus();
        if (lua_istable(L, 1))
        {
            bool collision = v.collision, topology = v.topology;
            lua_getfield(L, 1, "collision");
            if (lua_isboolean(L, -1))
                collision = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            lua_getfield(L, 1, "topology");
            if (lua_isboolean(L, -1))
                topology = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            std::string error;
            if (!Gizmo::SetViewer(collision, topology, &error))
                return luaL_error(L, "gfx.gizmo.engine: %s", error.c_str());
            v = Gizmo::ViewerStatus();
        }
        lua_newtable(L);
        lua_pushboolean(L, v.present);   lua_setfield(L, -2, "present");
        lua_pushboolean(L, v.wired);     lua_setfield(L, -2, "wired");
        lua_pushboolean(L, v.visible);   lua_setfield(L, -2, "visible");
        lua_pushboolean(L, v.collision); lua_setfield(L, -2, "collision");
        lua_pushboolean(L, v.topology);  lua_setfield(L, -2, "topology");
        return 1;
    }

    // gfx.gizmo.stats() -> { hooked, inGame, drawn, segments, truncated, objectsFound, objectsShown, refreshMs, error }
    int l_gizmoStats(lua_State* L)
    {
        Gizmo::Stats s = Gizmo::GetStats();
        lua_newtable(L);
        lua_pushboolean(L, s.hooked);       lua_setfield(L, -2, "hooked");
        lua_pushboolean(L, s.inGame);       lua_setfield(L, -2, "inGame");
        lua_pushboolean(L, s.hasCamera);    lua_setfield(L, -2, "hasCamera");
        lua_pushinteger(L, static_cast<lua_Integer>(s.drawn)); lua_setfield(L, -2, "drawn");
        lua_pushinteger(L, s.segments);     lua_setfield(L, -2, "segments");
        lua_pushboolean(L, s.truncated);    lua_setfield(L, -2, "truncated");
        lua_pushinteger(L, s.objectsFound); lua_setfield(L, -2, "objectsFound");
        lua_pushinteger(L, s.objectsShown); lua_setfield(L, -2, "objectsShown");
        lua_pushnumber(L, s.refreshMs);     lua_setfield(L, -2, "refreshMs");
        if (!s.error.empty())
        {
            lua_pushstring(L, s.error.c_str());
            lua_setfield(L, -2, "error");
        }
        return 1;
    }

    // ---------- API: gfx.env (поля статических цветовых таблиц: солнце, ambient, туман, небо) ----------

    // gfx.env.fields() -> { {name=, type="color"|"number"}, ... }
    int l_envFields(lua_State* L)
    {
        lua_newtable(L);
        int i = 1;
        for (const EnvColors::Field& f : EnvColors::Fields())
        {
            lua_newtable(L);
            lua_pushstring(L, f.name);                                              lua_setfield(L, -2, "name");
            lua_pushstring(L, f.kind == EnvColors::Kind::Color ? "color" : "number"); lua_setfield(L, -2, "type");
            lua_rawseti(L, -2, i++);
        }
        return 1;
    }

    // gfx.env.info() -> количество таблиц, номер текущей (-1 — нет)
    int l_envInfo(lua_State* L)
    {
        lua_pushinteger(L, EnvColors::Count());
        lua_pushinteger(L, EnvColors::Current());
        return 2;
    }

    // gfx.env.get(поле [, таблица]) -> {r, g, b, a} для цвета, число для остального
    int l_envGet(lua_State* L)
    {
        std::vector<double> value;
        std::string error;
        if (!EnvColors::Get(FxIndex(L, 2), luaL_checkstring(L, 1), &value, &error))
            return luaL_error(L, "gfx.env.get: %s", error.c_str());
        if (value.size() == 1)
        {
            lua_pushnumber(L, value[0]);
            return 1;
        }
        lua_newtable(L);
        for (size_t i = 0; i < value.size(); ++i)
        {
            lua_pushnumber(L, value[i]);
            lua_rawseti(L, -2, static_cast<int>(i) + 1);
        }
        return 1;
    }

    // gfx.env.set(поле, {r, g, b[, a]} | число [, таблица])
    int l_envSet(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 1);
        std::vector<double> value;
        if (lua_istable(L, 2))
        {
            for (lua_Integer i = 1; i <= luaL_len(L, 2); ++i)
            {
                lua_rawgeti(L, 2, i);
                value.push_back(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
        }
        else
            value.push_back(luaL_checknumber(L, 2));

        std::string error;
        if (!EnvColors::Set(FxIndex(L, 3), name, value, &error))
            return luaL_error(L, "gfx.env.set: %s", error.c_str());
        return 0;
    }

    // Обёртки поверх game/native на Lua (исполняются в базовом окружении каждой стороны).
    const char* kPrelude = R"lua(
local RES = { food = 1, wood = 2, stone = 3, gold = 4, iron = 5, coal = 6 }

local function serverOnly(what)
    error(what .. " can only be changed by server scripts (client: send a request with net.send)", 3)
end

local Player = {}
Player.__index = function(self, key)
    local r = RES[key]
    if r then
        -- ресурсы хранятся инвертированными (not value) — защита игры от сканеров памяти
        return game.evalInt("not gPlayer[" .. rawget(self, "index") .. "].res[" .. r .. "]")
    end
    return Player[key]
end
Player.__newindex = function(self, key, value)
    local r = RES[key]
    if not r then error("player." .. tostring(key) .. " cannot be set", 2) end
    if not game.exec then serverOnly("player." .. key) end
    game.exec("_res_SetResToPlayerByIndex(" .. rawget(self, "index") .. ", " .. r .. ", StrToInt(ML_ARG));",
              tostring(math.floor(value)))
end
function Player:add(res, amount)
    local r = RES[res] or error("unknown resource '" .. tostring(res) .. "'", 2)
    if not game.exec then serverOnly("player resources") end
    game.exec("_res_AddResToPlayerByIndex(" .. self.index .. ", " .. r .. ", StrToInt(ML_ARG));",
              tostring(math.floor(amount)))
end

-- Идёт партия (не меню, не редактор, не наблюдатель) — так же проверяют скрипты игры.
function game.isInGame()
    return game.evalBool("gInterface.gamemode = gc_gamemode_game")
end

-- Индекс игрока по отправителю сетевого сообщения (from в net.on). 0 — этот компьютер вне сети.
-- Серверу нужно определять игрока так, а не верить номеру из данных: иначе клиент попросит за другого.
function game.playerIndexOf(from)
    if from == 0 then return native.GetPlayerIndexInterfaceIO() end
    return game.evalInt("_misc_GetMapPlayerIndexByLanID(" .. math.tointeger(from) .. ")")
end

-- Параметры будущей карты: игра читает их в самом начале создания партии (состояние DoNewGame,
-- data/gui/menu.inc/donewgame.inc), поэтому менять их надо в обработчике события game.prepare —
-- оно приходит ровно перед тем, как игра ими воспользуется.
--   world{ size = 2, mines = 3 }   -- записать (только сервер: это правила партии)
--   world()                        -- прочитать всё
local GEN = {
    size      = "mapsize",       -- 0 = 320, 1 = 480, 2 = 640, 3 = 256 клеток
    season    = "season",        -- 0 лето, 2 зима, 3 пустыня; меньше 0 — игра выберет сама
    terrain   = "terraintype",   -- 0..5, больше — случайный
    relief    = "relieftype",    -- 0..4, больше — случайный
    mines     = "resourcemines", -- плотность шахт
    resources = "resourcestart", -- 0 = 1000, 1 = 4000, 2 = 5000, иначе 1000000 каждого
    seed0     = "randkey0",      -- зерно генератора: одинаковое зерно — одинаковая карта
    seed1     = "randkey1",
}

local function worldRead()
    local out = {}
    for key, field in pairs(GEN) do
        out[key] = game.evalInt("gMap.settings.gen." .. field)
    end
    return out
end

local function worldWrite(values)
    if not game.exec then serverOnly("world settings") end
    for key, value in pairs(values) do
        local field = GEN[key] or error("world: unknown setting '" .. tostring(key) .. "'", 3)
        game.exec("gMap.settings.gen." .. field .. " := StrToInt(ML_ARG);", tostring(math.floor(value)))
    end
end

world = setmetatable({}, { __call = function(_, values)
    if values == nil then return worldRead() end
    worldWrite(values)
end })

-- player() — игрок за этим компьютером, player(i) — по индексу
function player(index)
    if index == nil then
        -- вне партии натив падает (игрока ещё нет) — сообщаем понятно
        if not game.isInGame() then error("player(): no local player outside of a game (check game.isInGame())", 2) end
        index = native.GetPlayerIndexInterfaceIO()
    end
    return setmetatable({ index = index }, Player)
end
)lua";

    // ---------- api/*.lua ----------

    // Библиотека поверх игры на Lua: <игра>/modloader/api/*.lua, по порядку имён (00_schema,
    // 01_state, 10_profile...). Лежит отдельными файлами, чтобы её можно было дописывать без
    // пересборки модлоадера: поправил файл — .lua reload.
    void LoadApiFolder(int side)
    {
        fs::path dir = ModsDir().parent_path() / L"api";
        std::error_code ec;
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(dir, ec))
            if (entry.is_regular_file(ec) && entry.path().extension() == L".lua")
                files.push_back(entry.path());
        std::sort(files.begin(), files.end());

        int loaded = 0;
        for (const fs::path& file : files)
        {
            std::string code, error;
            if (!ReadFile(file, &code))
                continue;
            std::string name = "@api/" + file.filename().string();
            if (!LoadChunk(code, name, g_baseEnvRef[side], &error))
            {
                LOG_ERROR("[lua] %s", error.c_str());
                continue;
            }
            if (Call(0, 0, name))
                ++loaded;
        }
        if (side == Server && loaded)
            LOG_INFO("[lua] api: %d module(s) from %s", loaded, dir.string().c_str());
    }

    // ---------- окружения ----------

    void SetFunc(const char* name, lua_CFunction fn, int modIndex, int side)
    {
        lua_pushinteger(L, modIndex);
        lua_pushinteger(L, side);
        lua_pushcclosure(L, fn, 2);
        lua_setfield(L, -2, name);
    }

    void SetPlain(const char* name, lua_CFunction fn)
    {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, name);
    }

    // Базовое окружение стороны: стандартная библиотека (безопасная часть), game, native, player.
    void BuildBaseEnv(int side)
    {
        lua_newtable(L);

        // Без load/dofile/loadfile/io/debug/package.
        static const char* kGlobals[] = { "assert", "error", "ipairs", "next", "pairs", "pcall", "xpcall", "select",
                                          "tonumber", "tostring", "type", "rawequal", "rawget", "rawset", "rawlen",
                                          "setmetatable", "getmetatable", "collectgarbage",
                                          "string", "table", "math", "utf8", "coroutine" };
        for (const char* g : kGlobals)
        {
            lua_getglobal(L, g);
            lua_setfield(L, -2, g);
        }
        lua_newtable(L); // os: только время
        for (const char* f : { "time", "clock", "date", "difftime" })
        {
            lua_getglobal(L, "os");
            lua_getfield(L, -1, f);
            lua_setfield(L, -3, f);
            lua_pop(L, 1);
        }
        lua_setfield(L, -2, "os");

        lua_newtable(L); // game
        SetPlain("eval", l_gameEval);
        SetPlain("evalInt", l_gameEvalInt);
        SetPlain("readFile", l_gameReadFile);
        SetPlain("evalFloat", l_gameEvalFloat);
        SetPlain("evalBool", l_gameEvalBool);
        SetPlain("mode", l_gameMode);
        SetPlain("isAuthority", l_gameIsAuthority);
        SetPlain("patchFailures", l_gamePatchFailures);
        if (side == Server)
        {
            SetPlain("run", l_gameRun);
            SetPlain("command", l_gameCommand);
            SetPlain("exec", l_gameExec);
            SetPlain("execIn", l_gameExecIn);
        }
        lua_pushstring(L, SideName(side));
        lua_setfield(L, -2, "side");
        // Режим разработчика (есть ли modloader/dev.txt). Нужен модам, которые дают
        // возможности не для игроков: их следует включать только там, где модлоадер
        // уже разрешает себе подобное (F9 с ресурсами, End, DevTools страницы).
        lua_pushboolean(L, Console::Dev());
        lua_setfield(L, -2, "dev");
        lua_setfield(L, -2, "game");

        lua_newtable(L); // native
        lua_newtable(L);
        lua_pushinteger(L, side);
        lua_pushcclosure(L, l_nativeIndex, 1);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);
        lua_setfield(L, -2, "native");

        lua_newtable(L); // mem
        SetPlain("i32", MemRead<int32_t>);
        SetPlain("u32", MemRead<uint32_t>);
        SetPlain("u16", MemRead<uint16_t>);
        SetPlain("i16", MemRead<int16_t>);
        SetPlain("u8", MemRead<uint8_t>);
        SetPlain("f32", MemRead<float>);
        SetPlain("f64", MemRead<double>);
        SetPlain("str", l_memStr);
        SetPlain("bytes", l_memBytes);
        lua_setfield(L, -2, "mem");

        if (side == Client)
        {
            lua_newtable(L); // gfx
            lua_newtable(L);
            lua_pushcfunction(L, l_gfxIndex);
            lua_setfield(L, -2, "__index");
            lua_setmetatable(L, -2);

            lua_newtable(L); // gfx.fx — поля пресета пост-обработки (не нативы, прямой доступ)
            SetPlain("fields", l_fxFields);
            SetPlain("info", l_fxInfo);
            SetPlain("name", l_fxName);
            SetPlain("get", l_fxGet);
            SetPlain("set", l_fxSet);
            SetPlain("apply", l_fxApply);
            lua_setfield(L, -2, "fx");

            lua_newtable(L); // gfx.lights — самодельные точечные источники света
            SetPlain("add", l_lightsAdd);
            SetPlain("set", l_lightsSet);
            SetPlain("get", l_lightsGet);
            SetPlain("remove", l_lightsRemove);
            SetPlain("flash", l_lightsFlash);
            SetPlain("shadows", l_lightsShadows);
            SetPlain("nearest", l_lightsNearest);
            SetPlain("clear", l_lightsClear);
            SetPlain("list", l_lightsList);
            SetPlain("enabled", l_lightsEnabled);
            SetPlain("error", l_lightsError);
            lua_setfield(L, -2, "lights");

            lua_newtable(L); // gfx.gizmo — контурные фигуры поверх 3D-сцены
            {
                struct KindName { const char* name; Gizmo::Kind kind; };
                static const KindName kinds[] = { { "line", Gizmo::Kind::Line },     { "arrow", Gizmo::Kind::Arrow },
                                                  { "circle", Gizmo::Kind::Circle }, { "sphere", Gizmo::Kind::Sphere },
                                                  { "box", Gizmo::Kind::Box },       { "cross", Gizmo::Kind::Cross },
                                                  { "text", Gizmo::Kind::Text } };
                for (const KindName& k : kinds)
                {
                    lua_pushinteger(L, static_cast<lua_Integer>(k.kind));
                    lua_pushcclosure(L, l_gizmoAdd, 1);
                    lua_setfield(L, -2, k.name);
                }
            }
            SetPlain("remove", l_gizmoRemove);
            SetPlain("clear", l_gizmoClear);
            SetPlain("count", l_gizmoCount);
            SetPlain("layers", l_gizmoLayers);
            SetPlain("colors", l_gizmoColors);
            SetPlain("engine", l_gizmoEngine);
            SetPlain("stats", l_gizmoStats);
            lua_setfield(L, -2, "gizmo");

            lua_newtable(L); // gfx.env — поля цветовых таблиц окружения (прямой доступ)
            SetPlain("fields", l_envFields);
            SetPlain("info", l_envInfo);
            SetPlain("get", l_envGet);
            SetPlain("set", l_envSet);
            lua_setfield(L, -2, "env");
            SetPlain("capture", l_gfxCapture);
            SetPlain("lightProbe", l_lightProbe);
            SetPlain("viewCenter", l_viewCenter);
            SetPlain("objectPosition", l_objectPosition);

            lua_setfield(L, -2, "gfx");

            lua_newtable(L); // perf — замеры кадров (client-only)
            SetPlain("now", l_perfNow);
            SetPlain("since", l_perfSince);
            SetPlain("info", l_perfInfo);
            SetPlain("save", l_perfSave);
            lua_setfield(L, -2, "perf");

            lua_newtable(L); // steam — Rich Presence локального игрока (client-only)
            SetPlain("available", l_steamAvailable);
            SetPlain("status", l_steamStatus);
            SetPlain("set", l_steamSet);
            SetPlain("clear", l_steamClear);
            SetPlain("playedWith", l_steamPlayedWith);
            SetPlain("myId", l_steamMyId);
            lua_setfield(L, -2, "steam");

            lua_newtable(L); // audio — свои звуки и музыка поверх OpenAL игры (client-only)
            AudioApi::Fill(L);
            lua_setfield(L, -2, "audio");
        }

        lua_newtable(L); // store — файлы данных мода в modloader/data/<ns>/ (обе стороны)
        StoreApi::Fill(L);
        lua_setfield(L, -2, "store");
        lua_newtable(L); // json — encode/decode Lua <-> JSON
        StoreApi::FillJson(L);
        lua_setfield(L, -2, "json");
        lua_newtable(L); // bridge — почтовый ящик страница (консоль) -> мод на client
        StoreApi::FillBridge(L);
        lua_setfield(L, -2, "bridge");

        lua_newtable(L); // hub — каталог и установка модов с GitHub (общий для обеих сторон: страницы идут через консоль)
        HubApi::Fill(L);
        lua_setfield(L, -2, "hub");
        lua_newtable(L); // lobby — свой публичный сервер Cossacks 3 и подмена списка серверов игры (LOBBY.md)
        LobbyApi::Fill(L);
        lua_setfield(L, -2, "lobby");

        lua_newtable(L); // events — таймеры api-модулей (снимаются в Close)
        lua_pushinteger(L, side);
        lua_pushcclosure(L, l_baseEventsOn, 1);
        lua_setfield(L, -2, "on");
        lua_pushcfunction(L, l_baseEventsOff);
        lua_setfield(L, -2, "off");
        lua_setfield(L, -2, "events");

        lua_newtable(L); // mods — какие моды загружены (для content.check, всем)
        lua_pushcfunction(L, l_modsList);
        lua_setfield(L, -2, "list");
        lua_pushcfunction(L, l_modsCost);
        lua_setfield(L, -2, "cost");
        lua_pushcfunction(L, l_modsCostReset);
        lua_setfield(L, -2, "costReset");
        lua_setfield(L, -2, "mods");

        g_baseEnvRef[side] = luaL_ref(L, LUA_REGISTRYINDEX);

        std::string error;
        if (!LoadChunk(kPrelude, "=prelude", g_baseEnvRef[side], &error))
            LOG_ERROR("[lua] prelude: %s", error.c_str());
        else
            Call(0, 0, "prelude");

        if (side == Client)
        {
            if (!LoadChunk(kClientPrelude, "=prelude.client", g_baseEnvRef[side], &error))
                LOG_ERROR("[lua] client prelude: %s", error.c_str());
            else
                Call(0, 0, "prelude.client");

            if (!LoadChunk(GfxApi::Prelude(), "=prelude.gfx", g_baseEnvRef[side], &error))
                LOG_ERROR("[lua] gfx prelude: %s", error.c_str());
            else
                Call(0, 0, "prelude.gfx");

            lua_rawgeti(L, LUA_REGISTRYINDEX, g_baseEnvRef[side]); // ui.window / ui.text — без привязки к моду
            lua_getfield(L, -1, "ui");
            SetPlain("window", l_uiWindow);
            SetPlain("text", l_uiText);
            SetPlain("image", l_uiImage);
            SetPlain("container", l_uiContainer);
            SetPlain("exec", l_uiExec);
            SetPlain("sendTag", l_uiSendTag);
            SetPlain("_rpcPush", l_uiRpcPush);
            lua_pop(L, 2);
        }

        LoadApiFolder(side);
    }

    // Окружение стороны мода: свои log/print/require/events/net/(input)/mod, остальное — из базового.
    void CreateEnv(Mod& mod, int modIndex, int side)
    {
        lua_newtable(L);

        lua_newtable(L); // log
        SetFunc("info", l_logInfo, modIndex, side);
        SetFunc("warn", l_logWarn, modIndex, side);
        SetFunc("error", l_logError, modIndex, side);
        lua_setfield(L, -2, "log");
        SetFunc("print", l_logInfo, modIndex, side);
        SetFunc("require", l_require, modIndex, side);

        lua_newtable(L); // events (подписки привязаны к моду — снимаются при выгрузке)
        SetFunc("on", l_eventsOn, modIndex, side);
        SetFunc("off", l_eventsOff, modIndex, side);
        SetPlain("hook", l_eventsHook);
        lua_setfield(L, -2, "events");

        lua_newtable(L); // net
        SetFunc("on", l_netOn, modIndex, side);
        if (side == Server)
            SetFunc("broadcast", l_netBroadcast, modIndex, side);
        else
            SetFunc("send", l_netSend, modIndex, side);
        lua_setfield(L, -2, "net");

        if (side == Client)
        {
            lua_newtable(L); // input
            SetFunc("bind", l_inputBind, modIndex, side);
            lua_setfield(L, -2, "input");

            lua_newtable(L); // web — страницы мода в браузере
            SetFunc("open", l_webOpen, modIndex, side);
            SetPlain("close", l_webClose);
            SetPlain("reload", l_webReload);
            SetPlain("isOpen", l_webIsOpen);
            SetPlain("eval", l_webEval);
            SetPlain("passthrough", l_webPassthrough);
            SetPlain("keyboard", l_webKeyboard);
            SetPlain("url", l_webUrl);
            lua_setfield(L, -2, "web");

            lua_newtable(L); // ui: своё (кнопки, клики, перехват) + общее из базового окружения через __index
            SetFunc("button", l_uiButton, modIndex, side);
            SetFunc("onClick", l_uiOnClick, modIndex, side);
            SetFunc("hookState", l_uiHookState, modIndex, side);
            SetFunc("screen", l_uiScreen, modIndex, side);
            lua_newtable(L);
            lua_rawgeti(L, LUA_REGISTRYINDEX, g_baseEnvRef[Client]);
            lua_getfield(L, -1, "ui");
            lua_setfield(L, -3, "__index");
            lua_pop(L, 1);
            lua_setmetatable(L, -2);
            lua_setfield(L, -2, "ui");

            // screens (api/15_screens.lua): перехваты кнопок идут через ui этого мода, поэтому
            // мод получает свою копию — screens.bind(ui) — и снимаются они вместе с модом.
            lua_rawgeti(L, LUA_REGISTRYINDEX, g_baseEnvRef[Client]);
            lua_getfield(L, -1, "screens");
            if (lua_istable(L, -1))
            {
                lua_getfield(L, -1, "bind");
                if (lua_isfunction(L, -1))
                {
                    lua_getfield(L, -4, "ui");
                    if (Call(1, 1, "screens.bind"))
                        lua_setfield(L, -4, "screens");
                }
                else
                    lua_pop(L, 1);
            }
            lua_pop(L, 2);
        }

        lua_newtable(L); // mod — информация о себе и свои файлы
        SetFunc("files", l_modFiles, modIndex, side);
        SetFunc("path", l_modPath, modIndex, side);
        SetFunc("read", l_modRead, modIndex, side);
        lua_setfield(L, -2, "mod");

        lua_newtable(L); // savedata — данные мода внутри сейва игры
        SetFunc("set", l_saveSet, modIndex, side);
        SetFunc("get", l_saveGet, modIndex, side);
        SetFunc("keys", l_saveKeys, modIndex, side);
        lua_setfield(L, -2, "savedata");



        lua_getfield(L, -1, "mod");
        lua_pushstring(L, mod.id.c_str());      lua_setfield(L, -2, "id");
        lua_pushstring(L, mod.name.c_str());    lua_setfield(L, -2, "name");
        lua_pushstring(L, mod.version.c_str()); lua_setfield(L, -2, "version");
        lua_pushstring(L, SideName(side));      lua_setfield(L, -2, "side");
        lua_setfield(L, -2, "mod");

        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "_G");

        lua_newtable(L); // метатаблица: __index = base env стороны
        lua_rawgeti(L, LUA_REGISTRYINDEX, g_baseEnvRef[side]);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);

        lua_newtable(L);
        mod.env[side].loadedRef = luaL_ref(L, LUA_REGISTRYINDEX);
        mod.env[side].envRef = luaL_ref(L, LUA_REGISTRYINDEX);
    }

    // ---------- манифест ----------

    std::string GetStringField(int table, const char* key, const std::string& def = {})
    {
        lua_getfield(L, table, key);
        std::string v = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : def;
        lua_pop(L, 1);
        return v;
    }

    // Порядок загрузки: по priority (меньше — раньше), при равном — по имени папки; зависимости всегда
    // раньше зависящих от них. Мод, которому не хватает зависимости, не грузится.
    // Тот же порядок у замены файлов и патчей (Assets) — она читает priority из manifest.lua сама.
    void SortAndCheckDependencies()
    {
        std::stable_sort(g_mods.begin(), g_mods.end(), [](const Mod& a, const Mod& b) { return a.priority < b.priority; });

        auto find = [](const std::string& id) -> Mod* {
            for (Mod& m : g_mods)
                if (m.error.empty() && m.id == id)
                    return &m;
            return nullptr;
        };
        // Нет зависимости — ошибка; повторяем, пока что-то меняется (цепочки A -> B -> C).
        for (bool changed = true; changed;)
        {
            changed = false;
            for (Mod& m : g_mods)
            {
                if (!m.error.empty() || !m.enabled)
                    continue;
                for (const std::string& id : m.dependencies)
                {
                    Mod* dep = find(id);
                    std::string why = !dep ? "is not installed" : !dep->enabled ? "is disabled" : "";
                    if (why.empty())
                        continue;
                    m.error = "requires mod '" + id + "', which " + why;
                    LOG_ERROR("Мод «%s» не загружен: %s", m.folder.c_str(), m.error.c_str());
                    changed = true;
                    break;
                }
            }
        }
        // Зависимости — раньше: обход в глубину по исходному порядку.
        std::vector<size_t> order;
        std::vector<int> state(g_mods.size(), 0); // 0 — не был, 1 — в обходе, 2 — готов
        std::function<void(size_t)> visit = [&](size_t i) {
            if (state[i])
            {
                if (state[i] == 1 && g_mods[i].error.empty())
                    LOG_WARN("[lua] mod '%s': circular requires", g_mods[i].folder.c_str());
                return;
            }
            state[i] = 1;
            for (const std::string& id : g_mods[i].dependencies)
                for (size_t j = 0; j < g_mods.size(); ++j)
                    if (g_mods[j].id == id && g_mods[j].error.empty())
                        visit(j);
            state[i] = 2;
            order.push_back(i);
        };
        for (size_t i = 0; i < g_mods.size(); ++i)
            visit(i);
        std::vector<Mod> ordered;
        ordered.reserve(g_mods.size());
        for (size_t i : order)
            ordered.push_back(std::move(g_mods[i]));
        g_mods = std::move(ordered);
    }

    bool ReadManifest(Mod& mod)
    {
        fs::path manifest = mod.dir / L"manifest.lua";
        std::string code;
        if (!ReadFile(manifest, &code))
            return mod.error = "manifest.lua not found", false;

        // Манифест исполняется в пустом окружении: только данные, никаких функций.
        lua_newtable(L);
        int emptyEnv = luaL_ref(L, LUA_REGISTRYINDEX);
        std::string error;
        bool ok = LoadChunk(code, "@" + mod.folder + "/manifest.lua", emptyEnv, &error);
        luaL_unref(L, LUA_REGISTRYINDEX, emptyEnv);
        if (!ok)
            return mod.error = error, false;

        lua_pushcfunction(L, Traceback);
        lua_insert(L, -2);
        if (lua_pcall(L, 0, 1, -2) != LUA_OK)
        {
            mod.error = lua_tostring(L, -1);
            lua_pop(L, 2);
            return false;
        }
        lua_remove(L, -2);
        if (!lua_istable(L, -1))
        {
            lua_pop(L, 1);
            return mod.error = "manifest.lua must return a table", false;
        }
        int t = lua_gettop(L);

        mod.id = GetStringField(t, "id");
        mod.name = GetStringField(t, "name", mod.id);
        mod.version = GetStringField(t, "version", "0.0.0");
        mod.author = GetStringField(t, "author");
        mod.description = GetStringField(t, "description");
        mod.entry[Client] = GetStringField(t, "client");
        mod.entry[Server] = GetStringField(t, "server");
        std::string sharedEntry = GetStringField(t, "shared");
        mod.multiplayer = GetStringField(t, "multiplayer", "required");
        std::string legacyEntry = GetStringField(t, "entry");
        lua_getfield(L, t, "enabled");
        mod.enabled = lua_isnil(L, -1) || lua_toboolean(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, t, "priority");
        mod.priority = lua_isinteger(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : 0;
        bool badPriority = !lua_isnil(L, -1) && !lua_isinteger(L, -1);
        lua_pop(L, 1);
        if (!mod.builtin && !badPriority)
        {
            auto ov = LoadOrderOverrides();
            if (auto it = ov.find(mod.id); it != ov.end())
                mod.priority = it->second;
        }
        lua_getfield(L, t, "requires");
        if (lua_isstring(L, -1))
            mod.dependencies.push_back(lua_tostring(L, -1));
        else if (lua_istable(L, -1))
            for (lua_Integer i = 1; lua_rawgeti(L, -1, i) == LUA_TSTRING; ++i)
            {
                mod.dependencies.push_back(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        lua_pop(L, lua_istable(L, -1) ? 2 : 1);
        lua_getfield(L, t, "permissions");
        if (lua_istable(L, -1))
        {
            lua_pushnil(L);
            while (lua_next(L, -2))
            {
                if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TBOOLEAN)
                    mod.permissions[lua_tostring(L, -2)] = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        if (badPriority)
        {
            lua_pop(L, 1);
            return mod.error = "priority must be a whole number", false;
        }

        std::vector<std::string> files;
        lua_getfield(L, t, "files");
        if (lua_istable(L, -1))
        {
            for (lua_Integer i = 1; lua_rawgeti(L, -1, i) == LUA_TSTRING; ++i)
            {
                files.push_back(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 2); // files, manifest

        if (mod.id.empty() || !std::all_of(mod.id.begin(), mod.id.end(), [](unsigned char c) { return isalnum(c) || c == '_'; }))
            return mod.error = "id is required: latin letters, digits and _", false;
        if (!legacyEntry.empty())
            return mod.error = "'entry' was replaced: use client = \"client.lua\" and/or server = \"server.lua\"", false;
        if (!sharedEntry.empty())
        {
            if (!mod.entry[Server].empty())
                return mod.error = "use either server = \"...\" or shared = \"...\", not both", false;
            mod.entry[Server] = sharedEntry;
            mod.shared = true;
        }
        // Мод без скриптов — только данные: замена файлов (assets/) и патчи скриптов игры (patches/).
        mod.data = fs::is_directory(mod.dir / L"assets") || fs::is_directory(mod.dir / L"patches") ||
                   fs::is_regular_file(mod.dir / L"content.lua");
        if (mod.entry[Client].empty() && mod.entry[Server].empty() && !mod.data)
            return mod.error = "set client = \"...\" and/or server = \"...\" (or add assets/, patches/ or content.lua)", false;
        if (mod.multiplayer != "required" && mod.multiplayer != "optional")
            return mod.error = "multiplayer must be \"required\" or \"optional\"", false;

        for (int side : { Client, Server })
            if (!mod.entry[side].empty())
                files.push_back(mod.entry[side]);
        for (const auto& f : files)
        {
            std::string why;
            if (!ValidRelativePath(f, &why))
                return mod.error = "file '" + f + "': " + why, false;
            fs::path full = mod.dir / FromUtf8(f);
            if (!fs::is_regular_file(full))
                return mod.error = "file '" + f + "' listed in manifest does not exist", false;
            mod.files[ModuleKey(f)] = full;
        }
        return true;
    }

    // ---------- жизненный цикл ----------

    void OpenLibs()
    {
        static const luaL_Reg libs[] = {
            { LUA_GNAME, luaopen_base }, { LUA_TABLIBNAME, luaopen_table }, { LUA_STRLIBNAME, luaopen_string },
            { LUA_MATHLIBNAME, luaopen_math }, { LUA_UTF8LIBNAME, luaopen_utf8 }, { LUA_COLIBNAME, luaopen_coroutine },
            { LUA_OSLIBNAME, luaopen_os },
        };
        for (const auto& lib : libs)
        {
            luaL_requiref(L, lib.name, lib.func, 1);
            lua_pop(L, 1);
        }
    }

    // Снять всё, что мод зарегистрировал (при ошибке одной из сторон или выгрузке).
    void Detach(Mod& mod)
    {
        for (int id : mod.subscriptions)
            Events::Unsubscribe(id);
        mod.subscriptions.clear();
        for (auto& handlers : mod.netHandlers)
            handlers.clear();
        mod.binds.clear();
        mod.clickHandlers.clear();
    }

    void Close()
    {
        if (!L)
            return;
        SteamPresence::Shutdown(); // убрать статус; steam_api.dll не трогаем
        for (int id : g_baseSubs)
            Events::Unsubscribe(id);
        g_baseSubs.clear();
        for (auto& mod : g_mods)
            Detach(mod);
        Detach(g_console);
        g_mods.clear();
        ++g_generation; // все обходы g_mods с живыми ссылками через Call() — недействительны
        g_console = {};
        lua_close(L);
        L = nullptr;
    }

    bool RunEntry(Mod& mod, int modIndex, int side)
    {
        CreateEnv(mod, modIndex, side);
        std::string code, error;
        ReadFile(mod.files[ModuleKey(mod.entry[side])], &code);
        if (!LoadChunk(code, "@" + mod.id + "/" + mod.entry[side], mod.env[side].envRef, &error))
        {
            mod.error = error;
            LOG_ERROR("[lua] %s", error.c_str());
            return false;
        }
        if (!Call(0, 0, Who(mod, side)))
        {
            mod.error = std::string(SideName(side)) + " script failed (see above)";
            return false;
        }
        return true;
    }

    void LoadAll()
    {
        Close();
        L = luaL_newstate();
        OpenLibs();
        BuildBaseEnv(Client);
        BuildBaseEnv(Server);

        g_console.id = "console";
        CreateEnv(g_console, -1, Server);
        // Консоли — ещё и клиентские таблицы: интерфейс (ui.find/setText/window…) и графика (gfx).
        lua_rawgeti(L, LUA_REGISTRYINDEX, g_console.env[Server].envRef);
        lua_rawgeti(L, LUA_REGISTRYINDEX, g_baseEnvRef[Client]);
        for (const char* table : { "ui", "gfx" })
        {
            lua_getfield(L, -1, table);
            lua_setfield(L, -3, table);
        }
        lua_pop(L, 2);

        fs::path root = ModsDir();
        std::error_code ec;
        fs::create_directories(root, ec);

        // Встроенные компоненты модлоадера (детектор рассинхронов и т.п.) — первыми, затем моды.
        std::vector<fs::path> dirs;
        size_t builtinCount = 0;
        for (const fs::path& base : { ModsDir().parent_path() / L"builtin", root })
        {
            size_t from = dirs.size();
            for (const auto& e : fs::directory_iterator(base, ec))
                if (e.is_directory())
                    dirs.push_back(e.path());
            std::sort(dirs.begin() + from, dirs.end()); // порядок загрузки — по имени папки
            if (builtinCount == 0 && base != root)
                builtinCount = dirs.size();
        }

        auto modState = LoadModState();
        g_mods.reserve(dirs.size());
        for (size_t d = 0; d < dirs.size(); ++d)
        {
            const fs::path& dir = dirs[d];
            Mod mod;
            mod.dir = dir;
            mod.builtin = d < builtinCount;
            mod.folder = ToUtf8(dir.filename());
            if (!ReadManifest(mod))
            {
                LOG_ERROR("Мод «%s» не загружен: %s", mod.folder.c_str(), mod.error.c_str());
                g_mods.push_back(std::move(mod));
                continue;
            }
            if (auto it = modState.find(mod.id); it != modState.end() && !mod.builtin)
                mod.enabled = it->second;
            if (mod.builtin)
                mod.enabled = true;
            bool duplicate = std::any_of(g_mods.begin(), g_mods.end(), [&](const Mod& m) { return m.error.empty() && m.id == mod.id; });
            if (duplicate)
            {
                mod.error = "duplicate id";
                LOG_ERROR("Мод «%s» не загружен: id '%s' уже занят другим модом (id в manifest.lua у каждого мода свой)", mod.folder.c_str(), mod.id.c_str());
            }
            g_mods.push_back(std::move(mod));
        }

        SortAndCheckDependencies();

        for (size_t i = 0; i < g_mods.size(); ++i)
        {
            Mod& mod = g_mods[i];
            if (!mod.error.empty() || !mod.enabled)
                continue;

            // Сначала server — он регистрирует правила, затем client.
            bool ok = true;
            for (int side : { Server, Client })
                if (ok && !mod.entry[side].empty())
                    ok = RunEntry(mod, static_cast<int>(i), side);

            mod.loaded = ok;
            if (!ok)
                Detach(mod);
            else
                Console::Note("Мод «%s» %s загружен (%s) [%s]", mod.name.c_str(), mod.version.c_str(), mod.id.c_str(),
                         mod.shared ? "shared" : mod.entry[Client].empty() && mod.entry[Server].empty() ? "data"
                         : mod.entry[Client].empty() ? "server" : mod.entry[Server].empty() ? "client" : "client+server");
        }

        size_t loaded = std::count_if(g_mods.begin(), g_mods.end(), [](const Mod& m) { return m.loaded; });
        Console::Note("Модов загружено: %zu из %zu (остальные выключены или с ошибкой). Папка: %s", loaded, g_mods.size(), ToUtf8(root).c_str());
    }

    bool ModifiersMatch(const Bind& b)
    {
        auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        return down(VK_CONTROL) == b.ctrl && down(VK_SHIFT) == b.shift && down(VK_MENU) == b.alt;
    }
}

void LuaHost::Start()
{
    ScriptRunner::RunOnGameThread(LoadAll);

    // savedata: запись — на такте партии; при выходе из партии — сброс; после загрузки сейва — чтение.
    static bool subscribed = false;
    if (subscribed)
        return;
    subscribed = true;
    Events::Subscribe("game.tick", [](const std::string&, const std::string&) { SaveFlush(); });
    // Выход из партии — только забыть (в игру не писать: следом может загружаться сейв, и пустая запись
    // затёрла бы его данные). Новая партия (game.prepare, сейвы через него не идут) — записать пустоту,
    // иначе переменная игры унесла бы в новый сейв данные прошлой партии.
    for (const char* e : { "game.end", "game.menu" })
        Events::Subscribe(e, [](const std::string&, const std::string&) {
            g_saveData.clear();
            g_saveDirty = false;
        });
    Events::Subscribe("game.prepare", [](const std::string&, const std::string&) {
        g_saveData.clear();
        g_saveDirty = true;
        SaveFlush();
    });
    // OnAfterLoad есть у глобального скрипта каждого игрока — событие приходит несколько раз подряд.
    Events::Subscribe("save.afterload", [](const std::string&, const std::string&) {
        ULONGLONG now = GetTickCount64();
        if (now - g_saveLoadedAt < 3000)
            return;
        g_saveLoadedAt = now;
        if (SaveLoad())
        {
            LOG_INFO("[savedata] loaded from the save: %zu record(s)", g_saveData.size());
            Events::Emit("save.loaded");
        }
        else
            LOG_WARN("[savedata] could not read mod data from the save");
    });
}

void LuaHost::Reload()
{
    ScriptRunner::RunOnGameThread(LoadAll);
}

void LuaHost::Shutdown()
{
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ScriptRunner::RunOnGameThread([done] {
        Close();
        SetEvent(done);
    });
    if (WaitForSingleObject(done, 3000) == WAIT_TIMEOUT)
        LOG_WARN("[lua] game thread did not respond — Lua state left open");
    CloseHandle(done);
}

void LuaHost::OnNetMessage(char direction, const std::string& modId, const std::string& event, const std::string& data, int from)
{
    if (!L)
        return;
    int side = direction == 's' ? Server : Client;

    // Индекс вместо ссылки: Call() может дотянуться до LoadAll (см. PollInput).
    for (size_t mi = 0; mi < g_mods.size(); ++mi)
    {
        if (!g_mods[mi].loaded || g_mods[mi].id != modId)
            continue;
        // Серверная логика работает только там, где решается игра; shared-моды считают у всех.
        if (side == Server && !g_mods[mi].shared && !Game::IsAuthority())
            return;
        auto it = g_mods[mi].netHandlers[side].find(event);
        if (it == g_mods[mi].netHandlers[side].end())
        {
            LOG_WARN("[%s] net message '%s' has no %s handler", Who(g_mods[mi], side).c_str(), event.c_str(), SideName(side));
            return;
        }
        uint64_t gen = g_generation;
        std::string who = Who(g_mods[mi], side);
        std::vector<int> refs = it->second; // обработчик может добавить новые
        for (int ref : refs)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (data.empty())
                lua_pushnil(L);
            else
            {
                size_t pos = 0;
                if (!Decode(L, data, pos, 0) || pos != data.size())
                {
                    lua_pop(L, 1);
                    LOG_WARN("[%s] net message '%s' from %d is malformed", who.c_str(), event.c_str(), from);
                    return;
                }
            }
            lua_pushinteger(L, from);
            Call(2, 0, who);
            if (gen != g_generation || !L)
                return; // моды перезагружены внутри обработчика
        }
        return;
    }
    LOG_WARN("[lua] net message for mod '%s' which is not loaded here", modId.c_str());
}

void LuaHost::OnUiPress(int element, const std::string& press, int tag)
{
    if (!L || press != "c") // onClick — только щелчок
        return;
    for (auto& mod : g_mods)
    {
        if (!mod.loaded)
            continue;
        auto it = mod.clickHandlers.find(element);
        if (it == mod.clickHandlers.end())
            continue;
        lua_rawgeti(L, LUA_REGISTRYINDEX, it->second);
        lua_pushinteger(L, element);
        lua_pushinteger(L, tag);
        Call(2, 0, Who(mod, Client));
        return;
    }
}

void LuaHost::PollInput(bool active)
{
    if (!L)
        return;
    // Обход по индексам, ссылки — только до Call(): обработчик может через очередь
    // сообщений дотянуться до LoadAll (g_mods.clear + переаллокация), и Mod&/Bind&
    // станут висячими. После каждого Call сверяем поколение и выходим целиком —
    // продолжать нечего: при reload все привязки уже перерегистрированы заново.
    for (size_t mi = 0; mi < g_mods.size(); ++mi)
    {
        if (!g_mods[mi].loaded)
            continue;
        for (size_t i = 0; i < g_mods[mi].binds.size(); ++i)
        {
            uint64_t gen = g_generation;
            int vk = g_mods[mi].binds[i].vk;
            bool ctrl = g_mods[mi].binds[i].ctrl;
            bool shift = g_mods[mi].binds[i].shift;
            bool alt = g_mods[mi].binds[i].alt;
            bool wasDown = g_mods[mi].binds[i].wasDown;
            Bind tmp{ g_mods[mi].binds[i].key, vk, ctrl, shift, alt,
                      g_mods[mi].binds[i].ref, wasDown };
            bool isDown = active && (GetAsyncKeyState(tmp.vk) & 0x8000) != 0 &&
                          ModifiersMatch(tmp);
            if (isDown && !tmp.wasDown)
            {
                g_mods[mi].binds[i].wasDown = true;
                int ref = tmp.ref;
                std::string key = tmp.key;
                std::string who = Who(g_mods[mi], Client);
                lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
                lua_pushstring(L, key.c_str());
                Call(1, 0, who);
                if (gen != g_generation || !L)
                    return; // моды перезагружены (или Lua закрыт) внутри обработчика
            }
            else if (!isDown)
            {
                if (gen != g_generation || !L)
                    return;
                g_mods[mi].binds[i].wasDown = false;
            }
        }
    }
}

void LuaHost::OnFrame()
{
    if (!L || g_baseEnvRef[Client] == LUA_NOREF)
        return;
    static ULONGLONG last = 0;
    ULONGLONG now = GetTickCount64();
    float dt = last ? static_cast<float>(now - last) / 1000.0f : 0.0f;
    last = now;
    // Таблицы api, которым нужен покадровый вызов (в том числе в меню): audio, cine.
    static bool failedTable[2] = { false, false };
    static const char* const kFrameTables[] = { "audio", "cine" };
    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, g_baseEnvRef[Client]);
    int env = lua_gettop(L);
    for (int i = 0; i < 2; ++i)
    {
        if (failedTable[i])
            continue;
        lua_getfield(L, env, kFrameTables[i]);
        if (lua_istable(L, -1))
        {
            lua_getfield(L, -1, "_frame");
            if (lua_isfunction(L, -1))
            {
                lua_pushnumber(L, dt);
                if (!Call(1, 0, kFrameTables[i]))
                    failedTable[i] = true; // ошибку показали один раз; дальше не сыплем её каждый кадр
            }
        }
        lua_settop(L, env);
    }
    lua_settop(L, top);
}

namespace
{
    // Значение Lua -> JSON. Таблица с ключами 1..n становится массивом, остальные — объектом.
    void ToJson(lua_State* L, int idx, std::string& out, int depth)
    {
        idx = lua_absindex(L, idx);
        if (depth > 12)
            return out.append("null"), void();

        switch (lua_type(L, idx))
        {
        case LUA_TNIL:
        case LUA_TNONE:
            out += "null";
            return;
        case LUA_TBOOLEAN:
            out += lua_toboolean(L, idx) ? "true" : "false";
            return;
        case LUA_TNUMBER:
        {
            char buf[40];
            if (lua_isinteger(L, idx))
                sprintf_s(buf, "%lld", static_cast<long long>(lua_tointeger(L, idx)));
            else
                sprintf_s(buf, "%.14g", lua_tonumber(L, idx));
            out += buf;
            return;
        }
        case LUA_TSTRING:
        {
            size_t len = 0;
            const char* str = lua_tolstring(L, idx, &len);
            out += '"';
            for (size_t i = 0; i < len; ++i)
            {
                unsigned char c = static_cast<unsigned char>(str[i]);
                if (c == '"' || c == '\\')
                {
                    out += '\\';
                    out += static_cast<char>(c);
                }
                else if (c == '\n') out += "\\n";
                else if (c == '\r') out += "\\r";
                else if (c == '\t') out += "\\t";
                else if (c < 0x20)
                {
                    char esc[8];
                    sprintf_s(esc, "\\u%04X", c);
                    out += esc;
                }
                else
                    out += static_cast<char>(c);
            }
            out += '"';
            return;
        }
        case LUA_TTABLE:
        {
            lua_Integer count = luaL_len(L, idx);
            bool array = count > 0;
            out += array ? '[' : '{';
            if (array)
            {
                for (lua_Integer i = 1; i <= count; ++i)
                {
                    if (i > 1)
                        out += ',';
                    lua_geti(L, idx, i);
                    ToJson(L, -1, out, depth + 1);
                    lua_pop(L, 1);
                }
            }
            else
            {
                bool first = true;
                lua_pushnil(L);
                while (lua_next(L, idx))
                {
                    if (lua_type(L, -2) == LUA_TSTRING)
                    {
                        if (!first)
                            out += ',';
                        first = false;
                        ToJson(L, -2, out, depth + 1);
                        out += ':';
                        ToJson(L, -1, out, depth + 1);
                    }
                    lua_pop(L, 1);
                }
            }
            out += array ? ']' : '}';
            return;
        }
        default:
            out += '"';
            out += lua_typename(L, lua_type(L, idx));
            out += '"';
            return;
        }
    }
}

std::string LuaHost::EvalJson(const std::string& code, bool* ok)
{
    if (ok)
        *ok = false;
    if (!L)
        return "lua is not started";

    std::string error;
    int top = lua_gettop(L);
    int env = g_console.env[Server].envRef;
    // Как в консоли: сначала как выражение, потом как оператор.
    if (!LoadChunk("return " + code, "=web", env, &error) && !LoadChunk(code, "=web", env, &error))
        return error;
    if (!Call(0, 1, "web"))
        return "error while running the code, see the log";

    std::string json;
    ToJson(L, -1, json, 0);
    lua_settop(L, top);
    if (ok)
        *ok = true;
    return json;
}

std::string LuaHost::CallApiJson(const std::string& name, const std::string& argsJson, bool* ok)
{
    if (ok)
        *ok = false;
    if (!L)
        return "lua is not started";

    JsonLua::Json args = JsonLua::ParseSafe(argsJson.empty() ? "[]" : argsJson, 256 * 1024);
    if (args.is_discarded())
        return "arguments are not valid JSON (or nested deeper than 32 levels)";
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

std::string LuaHost::RpcDispatch(const std::string& kind, const std::string& name, const std::string& argJson, bool* ok)
{
    if (ok)
        *ok = false;
    if (!L)
        return "lua is not started";
    JsonLua::Json arg = JsonLua::ParseSafe(argJson.empty() ? "null" : argJson, 256 * 1024);
    if (arg.is_discarded())
        return "payload is not valid JSON (or nested deeper than 32 levels)";

    // ui.rpc живёт в клиентской таблице ui: консольное окружение держит ту же таблицу (см. Start).
    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, g_console.env[Server].envRef);
    lua_getfield(L, -1, "ui");
    lua_remove(L, -2);
    if (lua_istable(L, -1))
    {
        lua_getfield(L, -1, "rpc");
        lua_remove(L, -2);
    }
    if (!lua_istable(L, -1))
    {
        lua_settop(L, top);
        return "ui.rpc is not available";
    }
    lua_getfield(L, -1, "_dispatch");
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1))
    {
        lua_settop(L, top);
        return "ui.rpc._dispatch is not available";
    }
    lua_pushlstring(L, kind.data(), kind.size());
    lua_pushlstring(L, name.data(), name.size());
    JsonLua::ToLua(L, arg);
    if (!Call(3, 2, "web"))
    {
        lua_settop(L, top);
        return "error in ui.rpc, see the log";
    }
    bool success = lua_toboolean(L, -2) != 0;
    std::string out;
    if (success)
        ToJson(L, -1, out, 0);
    else
        out = lua_tostring(L, -1) ? lua_tostring(L, -1) : "rpc failed";
    lua_settop(L, top);
    if (ok)
        *ok = success;
    return out;
}

void LuaHost::RunConsole(const std::string& code)
{
    ScriptRunner::RunOnGameThread([code] {
        if (!L)
        {
            LOG_WARN("[lua] not started");
            return;
        }
        // Как REPL: сначала пробуем как выражение ("= 1 + 2"), потом как оператор.
        std::string error;
        int top = lua_gettop(L);
        int env = g_console.env[Server].envRef;
        if (!LoadChunk("return " + code, "=console", env, &error) && !LoadChunk(code, "=console", env, &error))
        {
            LOG_ERROR("[lua] %s", error.c_str());
            return;
        }
        if (!Call(0, LUA_MULTRET, "console"))
            return;
        int n = lua_gettop(L) - top;
        if (n > 0)
        {
            std::string out = Concat(L, top + 1);
            Console::Print("= %s", out.c_str());
        }
        lua_settop(L, top);
    });
}

std::vector<LuaHost::ModView> LuaHost::Mods()
{
    std::vector<ModView> out;
    for (const auto& m : g_mods)
    {
        ModStatus status = m.loaded ? ModStatus::Loaded : !m.error.empty() ? ModStatus::Error : ModStatus::Disabled;
        std::string sides = !m.entry[Client].empty() && !m.entry[Server].empty() ? "client+server"
                          : !m.entry[Server].empty() ? "server" : !m.entry[Client].empty() ? "client" : m.data ? "data" : "";
        out.push_back({ m.folder, m.id, m.name, m.version, m.author, m.description, m.error, sides, m.multiplayer, status });
    }
    return out;
}

void LuaHost::SetModEnabled(const std::string& id, bool enabled)
{
    auto state = LoadModState();
    state[id] = enabled;
    SaveModState(state);
    LOG_INFO("[lua] mod '%s' %s — reloading Lua mods", id.c_str(), enabled ? "enabled" : "disabled");
    Reload();
}

void LuaHost::PrintMods()
{
    ScriptRunner::RunOnGameThread([] {
        if (g_mods.empty())
            Console::Print("  no mods in %s", ToUtf8(ModsDir()).c_str());
        for (const auto& v : Mods())
        {
            const char* status = v.status == ModStatus::Loaded ? "\x1b[32mloaded\x1b[0m"
                               : v.status == ModStatus::Error ? "\x1b[31merror\x1b[0m" : "disabled";
            Console::Print("  %-20s %-10s %-8s %-14s %s%s%s", v.id.empty() ? v.folder.c_str() : v.id.c_str(), v.version.c_str(),
                           status, v.sides.c_str(), v.name.c_str(), v.error.empty() ? "" : " — ", v.error.c_str());
        }
    });
}

std::vector<LuaHost::MultiplayerMod> LuaHost::MultiplayerMods()
{
    std::vector<MultiplayerMod> out;
    for (const Mod& m : g_mods)
    {
        if (!m.loaded || m.multiplayer != "required" || (!m.shared && m.entry[Server].empty() && !m.data))
            continue;
        // FNV-1a по путям и содержимому всех файлов мода по порядку; web/ — интерфейс, не партия.
        std::vector<fs::path> files;
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(m.dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            if (it->is_directory(ec) && it->path().filename() == L"web")
            {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec))
                files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        uint64_t h = 1469598103934665603ull;
        auto mix = [&h](const char* p, size_t n) {
            for (size_t i = 0; i < n; ++i)
                h = (h ^ static_cast<uint8_t>(p[i])) * 1099511628211ull;
        };
        for (const fs::path& f : files)
        {
            std::string rel = fs::relative(f, m.dir, ec).generic_string();
            mix(rel.data(), rel.size());
            std::string data;
            if (ReadFile(f, &data))
            {
                data.erase(std::remove(data.begin(), data.end(), '\r'), data.end()); // CRLF/LF после git — один и тот же мод
                mix(data.data(), data.size());
            }
        }
        char hex[17];
        snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
        out.push_back({ m.id, m.version, hex });
    }
    std::sort(out.begin(), out.end(), [](const MultiplayerMod& a, const MultiplayerMod& b) { return a.id < b.id; });
    return out;
}

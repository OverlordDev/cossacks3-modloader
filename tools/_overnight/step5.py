import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
root = os.path.join(os.path.dirname(__file__), '..', '..')
os.chdir(os.path.join(root, 'Modloader For Cossacks 3', 'core'))

# ---------------- GameApi.h ----------------
patch('GameApi.h', '''        constexpr uintptr_t StateMachineGetGUISMHandle   = 0x6C4B00; // function StateMachineGetGUISMHandle: Integer
''', '''        constexpr uintptr_t StateMachineGetGUISMHandle   = 0x6C4B00; // function StateMachineGetGUISMHandle: Integer
        constexpr uintptr_t StateMachineGetMapSMHandle   = 0x6C4AF0; // function StateMachineGetMapSMHandle: Integer (NativesTable.inc)
''')

# ---------------- Engine ----------------
patch('Engine.h', '''    uint8_t* GuiStateMachine();                             // TXStateMachine главного меню/интерфейса (menu.aix)
''', '''    uint8_t* GuiStateMachine();                             // TXStateMachine главного меню/интерфейса (menu.aix)
    // TXStateMachine карты (игровая партия). nullptr, пока движок не готов или партии нет. В игре НЕ проверено:
    // адрес и сигнатура взяты из NativesTable.inc (function StateMachineGetMapSMHandle: Integer).
    uint8_t* MapStateMachine();
    // Отвечает ли указатель как state machine (SEH-проба StateCount): карта умирает вместе с партией.
    bool StateMachineAlive(uint8_t* sm);
''')
patch('Engine.cpp', '''int Engine::StateIndex(uint8_t* sm, const char* delphiName)''', '''uint8_t* Engine::MapStateMachine()
{
    if (!Ready())
        return nullptr;
    auto getMapSm = reinterpret_cast<GameApi::GetIntFn>(GameApi::Addr(GameApi::Va::StateMachineGetMapSMHandle));
    uint8_t* sm = nullptr;
    __try
    {
        sm = reinterpret_cast<uint8_t*>(getMapSm());
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        sm = nullptr;
    }
    return sm;
}

bool Engine::StateMachineAlive(uint8_t* sm)
{
    if (!sm)
        return false;
    bool alive = false;
    __try
    {
        alive = StateCount(sm) >= 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        alive = false;
    }
    return alive;
}

int Engine::StateIndex(uint8_t* sm, const char* delphiName)''')

# ---------------- ScriptRunner.h ----------------
patch('ScriptRunner.h', '''    bool Call(const std::string& code, const std::string& arg, std::string* result,
              bool* createdState = nullptr);
''', '''    bool Call(const std::string& code, const std::string& arg, std::string* result,
              bool* createdState = nullptr);

    // То же в выбранной state machine: интерфейс (GUI, как Call) или партия (карта). Код компилируется и
    // кэшируется отдельно для каждой SM; имена состояний общие ("ModLoader.Call.N", номер сквозной).
    // Карта: false, если партии нет (LastError скажет "not available"). План Б для приказов (CPP_FIX_REPORT.md §3):
    // в игре НЕ проверено, поэтому пользуются им только по явной просьбе (game.execIn).
    enum class SmKind { Gui, Map };
    bool CallIn(SmKind kind, const std::string& code, const std::string& arg, std::string* result,
                bool* createdState = nullptr);
''')

# ---------------- ScriptRunner.cpp ----------------
f = 'ScriptRunner.cpp'
patch(f, '''    std::string SmLabel(uint8_t* sm)
    {
        char buf[48];
        snprintf(buf, sizeof(buf), "%s SM @%p", sm == Engine::GuiStateMachine() ? "gui" : "other", sm);
        return buf;
    }''', '''    uint8_t* g_kindSm[2] = {}; // последняя SM каждого вида (GUI, карта): сменилась — прежний кэш пропал вместе с ней

    std::string SmLabel(uint8_t* sm)
    {
        const char* kind = sm == g_kindSm[1] ? "map" : sm == g_kindSm[0] || sm == Engine::GuiStateMachine() ? "gui" : "other";
        char buf[48];
        snprintf(buf, sizeof(buf), "%s SM @%p", kind, sm);
        return buf;
    }''')

patch(f, '''    // Код -> имя закэшированного state в GUI state machine (живёт, пока жива эта state machine).
    std::unordered_map<std::string, std::string> g_callCache;
    uint8_t* g_callCacheSm = nullptr;
    int g_callCounter = 0;
}

bool ScriptRunner::Call(const std::string& code, const std::string& arg, std::string* result,
                        bool* createdState)
{
    if (createdState)
        *createdState = false;
    CrashHandler::Scope scope("скрипт игры: " + code.substr(0, 160) + (code.size() > 160 ? "..." : "") +
                              (arg.empty() ? "" : "  [ML_ARG=" + arg.substr(0, 80) + "]"));
    uint8_t* sm = Engine::GuiStateMachine();
    if (!sm)
        return false;
    if (sm != g_callCacheSm) // GUI перезагрузился — старые state пропали
    {
        if (g_callCacheSm)
            LOG_INFO("ScriptRunner: state machine changed (%s -> %s), %d cached call states dropped",
                     SmLabel(g_callCacheSm).c_str(), SmLabel(sm).c_str(), static_cast<int>(g_callCache.size()));
        g_callCache.clear();
        g_callCacheSm = sm;
        std::lock_guard lock(g_statsMutex);
        g_stats.smResets += 1;
        g_stats.cachedStates = 0;
    }
    {
        std::lock_guard lock(g_statsMutex);
        g_stats.calls += 1;
    }

    auto it = g_callCache.find(code);
    if (it == g_callCache.end() || !Engine::FindState(sm, it->second))
    {''', '''    // Код -> имя закэшированного state. Свой кэш у каждой state machine; живёт, пока жива эта SM.
    std::map<uint8_t*, std::unordered_map<std::string, std::string>> g_callCaches;
    int g_callCounter = 0;

    int CachedTotal()
    {
        int n = 0;
        for (const auto& [sm, cache] : g_callCaches)
            n += static_cast<int>(cache.size());
        return n;
    }
}

bool ScriptRunner::Call(const std::string& code, const std::string& arg, std::string* result,
                        bool* createdState)
{
    return CallIn(SmKind::Gui, code, arg, result, createdState);
}

bool ScriptRunner::CallIn(SmKind kind, const std::string& code, const std::string& arg, std::string* result,
                          bool* createdState)
{
    if (createdState)
        *createdState = false;
    CrashHandler::Scope scope(std::string(kind == SmKind::Map ? "скрипт игры (карта): " : "скрипт игры: ") + code.substr(0, 160) +
                              (code.size() > 160 ? "..." : "") + (arg.empty() ? "" : "  [ML_ARG=" + arg.substr(0, 80) + "]"));
    uint8_t* sm = kind == SmKind::Map ? Engine::MapStateMachine() : Engine::GuiStateMachine();
    if (kind == SmKind::Map && !Engine::StateMachineAlive(sm))
        sm = nullptr;
    if (!sm)
    {
        g_lastError = kind == SmKind::Map ? "map state machine is not available (no active game?)"
                                          : "GUI state machine is not available";
        return false;
    }
    uint8_t*& last = g_kindSm[static_cast<int>(kind)];
    if (sm != last) // интерфейс перезагрузился или партия сменилась — старые state пропали вместе со своей SM
    {
        if (last)
        {
            LOG_INFO("ScriptRunner: state machine changed (%s -> %s), %d cached call states dropped",
                     SmLabel(last).c_str(), SmLabel(sm).c_str(),
                     static_cast<int>(g_callCaches[last].size()));
            g_callCaches.erase(last);
        }
        last = sm;
        std::lock_guard lock(g_statsMutex);
        g_stats.smResets += 1;
        g_stats.cachedStates = CachedTotal();
    }
    {
        std::lock_guard lock(g_statsMutex);
        g_stats.calls += 1;
    }

    auto& g_callCache = g_callCaches[sm];
    auto it = g_callCache.find(code);
    if (it == g_callCache.end() || !Engine::FindState(sm, it->second))
    {''')

patch(f, '''        g_stats.cachedStates = static_cast<int>(g_callCache.size());
    }

    Events::SetScriptArg(arg);''', '''        g_stats.cachedStates = CachedTotal();
    }

    Events::SetScriptArg(arg);''')

# повторный отказ того же текста в другой SM — отдельный отчёт
patch(f, '''        auto seen = g_failedSummary.find(code);
        if (seen == g_failedSummary.end())
        {
            std::string text = ReplaceAll(ReplaceAll(code, "ML_ARG", "DScriptGetgDbgString0"),
                                          "ML_RET(", "DScriptSetgDbgString0('ML:ret:' + ");
            std::string summary = ReportCompileFailure(sm, it->second, SplitLines(code), SplitLines(text), engine);
            seen = g_failedSummary.emplace(code, summary).first;''', '''        const std::string failKey = (kind == SmKind::Map ? "map\\n" : "gui\\n") + code;
        auto seen = g_failedSummary.find(failKey);
        if (seen == g_failedSummary.end())
        {
            std::string text = ReplaceAll(ReplaceAll(code, "ML_ARG", "DScriptGetgDbgString0"),
                                          "ML_RET(", "DScriptSetgDbgString0('ML:ret:' + ");
            std::string summary = ReportCompileFailure(sm, it->second, SplitLines(code), SplitLines(text), engine);
            seen = g_failedSummary.emplace(failKey, summary).first;''')

# ---------------- LuaHost ----------------
f = 'LuaHost.cpp'
patch(f, '''    bool ScriptCall(const std::string& code, const std::string& arg, std::string* result)
    {
        bool created = false;
        auto started = std::chrono::steady_clock::now();
        bool ok = ScriptRunner::Call(Text::Utf8ToAnsi(code), Text::Utf8ToAnsi(arg), result, &created);''', '''    bool ScriptCall(const std::string& code, const std::string& arg, std::string* result,
                    ScriptRunner::SmKind kind = ScriptRunner::SmKind::Gui)
    {
        bool created = false;
        auto started = std::chrono::steady_clock::now();
        bool ok = ScriptRunner::CallIn(kind, Text::Utf8ToAnsi(code), Text::Utf8ToAnsi(arg), result, &created);''')

patch(f, '''    // wrapper — код с '#' на месте выражения; кладёт результат-строку на стек.''', '''    // game.execIn(where, code [, arg]) -> строка из ML_RET или nil. where: "gui" (как game.exec) | "map" — игровая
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

    // wrapper — код с '#' на месте выражения; кладёт результат-строку на стек.''')
patch(f, '''            SetPlain("exec", l_gameExec);
        }''', '''            SetPlain("exec", l_gameExec);
            SetPlain("execIn", l_gameExecIn);
        }''')

# ---------------- api/38_orders.lua ----------------
os.chdir(root)
patch('api/38_orders.lua', '''orders = {}
''', '''orders = {}

-- В какой state machine исполняются приказы. По умолчанию — GUI (game.exec): проверено в игре. План Б
-- (CPP_FIX_REPORT.md §3) — игровая машина партии: orders.useMapSm = true шлёт приказы через game.execIn("map", ...).
-- В игре НЕ проверено, поэтому по умолчанию выключено. Если map-машина недоступна или код в ней не компилируется,
-- приказ уходит прежним путём (game.exec), а после orders.MAP_FAIL_LIMIT неудач подряд флаг сам снимается;
-- orders.mapStats() показывает счётчики. Ошибки выполнения (не компиляции) на запасной путь НЕ уводятся:
-- приказ мог уже примениться, и второй вызов поставил бы его в очередь дважды.
orders.useMapSm = false
orders.MAP_FAIL_LIMIT = 3
local mapOk, mapFallbacks, mapFailRun, mapLastError = 0, 0, 0, nil

local function run(code, arg)
    if orders.useMapSm and game.execIn then
        local ok, err = pcall(game.execIn, "map", code, arg)
        if ok then
            mapOk, mapFailRun = mapOk + 1, 0
            return
        end
        local msg = tostring(err)
        local retryable = msg:find("does not compile", 1, true) or msg:find("not available", 1, true)
                          or msg:find("no active game", 1, true)
        if not retryable then error(err, 0) end
        mapFallbacks, mapFailRun, mapLastError = mapFallbacks + 1, mapFailRun + 1, msg
        if mapFailRun >= orders.MAP_FAIL_LIMIT then orders.useMapSm = false end
    end
    game.exec(code, arg)
end

-- { ok = исполнено в map-машине, fallbacks = ушло на game.exec, enabled = флаг сейчас, lastError = последняя причина }.
function orders.mapStats()
    return { ok = mapOk, fallbacks = mapFallbacks, enabled = orders.useMapSm, lastError = mapLastError }
end
''')
patch('api/38_orders.lua', '''    game.exec(code, table.concat({ h, trg,''', '''    run(code, table.concat({ h, trg,''')
patch('api/38_orders.lua', '''        game.exec(code, tostring(checkHandle(h)))''', '''        run(code, tostring(checkHandle(h)))''')
print('ok')

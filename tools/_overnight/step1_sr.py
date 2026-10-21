import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))
f = 'ScriptRunner.cpp'

patch(f, '''#include <mutex>
#include <set>
#include <atomic>
#include <unordered_map>
''', '''#include "Text.h"

#include <mutex>
#include <set>
#include <map>
#include <regex>
#include <atomic>
#include <unordered_map>
''')

diag = r'''
    // ─── Диагностика ошибок компиляции ──────────────────────────────────────
    //
    // Движок на ошибку компиляции пишет только "Compile script error: <имя state>" — без строки и причины.
    // Поэтому при неудаче мы сами: (1) печатаем имя state, SM и код с номерами строк, (2) копим то, что движок
    // успел сказать за время вызова (OnEngineMessage), (3) ищем первую строку, на которой префикс кода
    // перестаёт компилироваться (FindFailingLine). Пункт 3 — эвристика, в игре не проверена.
    std::mutex g_statsMutex;
    struct SmInfo { std::string label; int states = 0; };
    std::map<uint8_t*, SmInfo> g_sms;       // SM, в которых мы заводили состояния
    ScriptRunner::Stats g_stats;
    std::string g_lastError;                // игровой поток
    std::map<std::string, std::string> g_failedSummary; // текст кода -> сводка (повторный отказ не печатаем заново)

    bool g_capturing = false; // игровой поток: копим сообщения движка
    bool g_swallow = false;   // ...и не печатаем их (идёт поиск строки: десятки пробных компиляций)
    std::vector<std::string> g_captured;

    // Вложенные вызовы (скрипт -> событие -> Lua -> game.exec) не должны мешать буферам друг друга.
    struct CaptureScope
    {
        std::vector<std::string> saved;
        bool savedCapturing;
        CaptureScope() : saved(std::move(g_captured)), savedCapturing(g_capturing)
        {
            g_captured.clear();
            g_capturing = true;
        }
        std::vector<std::string> Take() { return std::move(g_captured); }
        ~CaptureScope()
        {
            g_captured = std::move(saved);
            g_capturing = savedCapturing;
        }
    };

    std::string SmLabel(uint8_t* sm)
    {
        char buf[48];
        snprintf(buf, sizeof(buf), "%s SM @%p", sm == Engine::GuiStateMachine() ? "gui" : "other", sm);
        return buf;
    }

    // Учёт: в этой SM заведено ещё одно состояние.
    void NoteStateCreated(uint8_t* sm)
    {
        std::lock_guard lock(g_statsMutex);
        auto it = g_sms.find(sm);
        if (it == g_sms.end())
        {
            it = g_sms.emplace(sm, SmInfo{ SmLabel(sm), 0 }).first;
            g_stats.smSeen = static_cast<int>(g_sms.size());
        }
        it->second.states += 1;
        g_stats.statesCreated += 1;
    }

    std::vector<std::string> SplitLines(const std::string& text)
    {
        std::vector<std::string> out;
        for (size_t pos = 0; pos <= text.size();)
        {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos)
                end = text.size();
            out.push_back(text.substr(pos, end - pos));
            pos = end + 1;
        }
        return out;
    }

    // Ищет первую строку, на которой код перестаёт компилироваться: компилирует префиксы кода в служебном
    // состоянии ModLoader.Diag (по одному на SM, переиспользуется — удалить state у движка нельзя).
    // Для линейного кода это строка с ошибкой; если ошибка внутри begin/end или if-блока, префикс упадёт на
    // строке, открывающей блок. 0 — выяснить не удалось (причина в *why).
    int FindFailingLine(uint8_t* sm, const std::vector<std::string>& lines, std::string* why)
    {
        constexpr size_t kMaxLines = 80;
        if (lines.empty() || lines.size() > kMaxLines)
        {
            *why = "code is too long for the line search";
            return 0;
        }
        auto addState = reinterpret_cast<GameApi::StateAddFn>(GameApi::Addr(GameApi::Va::StateMachineStateAdd));
        auto addLine  = reinterpret_cast<GameApi::StateAddCodeLineFn>(GameApi::Addr(GameApi::Va::StateMachineStateAddCodeLine));

        GameApi::DelphiString dname("ModLoader.Diag");
        uint8_t* state = Engine::FindState(sm, "ModLoader.Diag");
        if (!state)
        {
            addState(reinterpret_cast<int>(sm), dname.get());
            state = Engine::FindState(sm, "ModLoader.Diag");
        }
        if (!state)
        {
            *why = "diagnostic state could not be created";
            return 0;
        }

        auto clear = [&] {
            uint8_t* list = Engine::StateCode(state);
            while (Engine::ListCount(list) > 0)
                Engine::ListDelete(list, 0);
            Engine::StateReset(state);
        };
        auto compilePrefix = [&](size_t count) {
            clear();
            for (size_t i = 0; i < count; ++i)
                addLine(reinterpret_cast<int>(sm), dname.get(), GameApi::DelphiString(lines[i]).get());
            return Engine::StateCompileSafe(sm, state);
        };

        int found = 0;
        g_swallow = true; // пробные компиляции пишут "Compile script error: ModLoader.Diag" — это шум
        if (compilePrefix(lines.size()))
            *why = "the code compiles in the diagnostic state - the failure depends on the state it runs in";
        else
            for (size_t k = 1; k <= lines.size() && !found; ++k)
                if (!compilePrefix(k))
                    found = static_cast<int>(k);
        g_swallow = false;
        clear();
        return found;
    }

    // Печатает отчёт и возвращает одну строку для сообщения об ошибке в Lua.
    //   shown    — код как его написал автор (для вывода); compiled — то, что ушло в движок (после ML_ARG/ML_RET).
    std::string ReportCompileFailure(uint8_t* sm, const std::string& stateName, const std::vector<std::string>& shown,
                                     const std::vector<std::string>& compiled, const std::vector<std::string>& engine)
    {
        // Префикс "Pascal:" а не "ScriptRunner" — иначе строка уходит в служебный шум и не попадает в modloader.log.
        LOG_ERROR("Pascal: script does not compile: state '%s' in %s", stateName.c_str(), SmLabel(sm).c_str());
        std::string engineSays;
        for (const std::string& m : engine)
        {
            LOG_ERROR("Pascal:   engine said: %s", Text::AnsiToUtf8(m.c_str()).c_str());
            if (engineSays.empty())
                engineSays = Text::AnsiToUtf8(m.c_str());
        }
        for (size_t i = 0; i < shown.size(); ++i)
            LOG_ERROR("Pascal:   %3d| %s", static_cast<int>(i + 1), shown[i].c_str());

        std::string why;
        int line = FindFailingLine(sm, compiled, &why);
        std::string summary = "state '" + stateName + "' does not compile";
        if (line > 0)
        {
            LOG_ERROR("Pascal:   first line where the code stops compiling: %d (found by compiling prefixes; "
                      "if it opens a begin/if block, look inside the block)", line);
            summary += "; first failing line " + std::to_string(line) + ": " + shown[line - 1].substr(0, 100);
        }
        else if (!why.empty())
            LOG_ERROR("Pascal:   line search: %s", why.c_str());

        // Частая причина: функции стандартного Pascal, которых нет в диалекте игры.
        static const std::regex missing(R"(\b(Pos|Copy|Delete|Length)\s*\()", std::regex::icase);
        for (size_t i = 0; i < shown.size(); ++i)
        {
            std::smatch m;
            if (std::regex_search(shown[i], m, missing))
            {
                LOG_ERROR("Pascal:   line %d uses %s(...) - the game's Pascal has no Pos/Copy/Delete/Length for strings: "
                          "use StrPos(sub, s), SubStr(s, index, count), StrLength(s) (see data/scripts, tools/check_pascal.py)",
                          static_cast<int>(i + 1), m[1].str().c_str());
                summary += "; line " + std::to_string(i + 1) + " uses " + m[1].str() + "()";
                break;
            }
        }
        if (!engineSays.empty())
            summary += "; engine: " + engineSays.substr(0, 120);
        return summary;
    }
'''
patch(f, '''    void Execute(const std::vector<std::string>& lines)
    {''', diag + '''
    void Execute(const std::vector<std::string>& lines)
    {''')

# Execute: учёт состояния
patch(f, '''        GameApi::DelphiString name("ModLoader.Exec." + std::to_string(next));
        next = (next + 1) % kPool;''', '''        const std::string stateName = "ModLoader.Exec." + std::to_string(next);
        GameApi::DelphiString name(stateName);
        next = (next + 1) % kPool;''')

patch(f, '''            addState(reinterpret_cast<int>(sm), name.get());
        }
        else
        {
            // Чистим код прошлого вызова''', '''            addState(reinterpret_cast<int>(sm), name.get());
            NoteStateCreated(sm);
        }
        else
        {
            // Чистим код прошлого вызова''')

patch(f, '''        uint8_t* state = nullptr;
        DWORD code = 0;
        if (!ExecuteStateRaw(sm, name.get(), &state, &code))
        {
            if (code)
                LOG_ERROR("ScriptRunner: exception 0x%08lX while executing script", code);
            else
                LOG_ERROR("ScriptRunner: state not found after adding code");
            return;
        }
        if (state && state[GameApi::Off::StateHasErrors])
            LOG_ERROR("ScriptRunner: compile error (see [engine] messages above)");
    }''', '''        uint8_t* state = nullptr;
        DWORD code = 0;
        CaptureScope capture;
        bool ok = ExecuteStateRaw(sm, name.get(), &state, &code);
        std::vector<std::string> engine = capture.Take();
        if (!ok)
        {
            if (code)
            {
                LOG_ERROR("ScriptRunner: exception 0x%08lX while executing script", code);
                std::lock_guard lock(g_statsMutex);
                g_stats.exceptions += 1;
            }
            else
                LOG_ERROR("ScriptRunner: state not found after adding code");
            return;
        }
        if (state && state[GameApi::Off::StateHasErrors])
        {
            {
                std::lock_guard lock(g_statsMutex);
                g_stats.compileFailures += 1;
            }
            ReportCompileFailure(sm, stateName, lines, lines, engine);
        }
    }''')

# Call
patch(f, '''    if (sm != g_callCacheSm) // GUI перезагрузился — старые state пропали
    {
        g_callCache.clear();
        g_callCacheSm = sm;
    }
''', '''    if (sm != g_callCacheSm) // GUI перезагрузился — старые state пропали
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
''')

patch(f, '''        if (g_callCounter % 500 == 0)
            LOG_WARN("ScriptRunner: %d cached script calls — pass changing values via arg, not in the code text", g_callCounter);
''', '''        if (g_callCounter % 500 == 0)
            LOG_WARN("ScriptRunner: %d cached script calls in %d state machine(s) — pass changing values via arg, "
                     "not in the code text", g_callCounter, GetStats().smSeen);
''')

patch(f, '''        it = g_callCache.insert_or_assign(code, name).first;
    }

    Events::SetScriptArg(arg);
    Events::BeginCapture();

    GameApi::DelphiString dname(it->second);
    uint8_t* state = nullptr;
    DWORD exc = 0;
    bool ok = ExecuteStateRaw(sm, dname.get(), &state, &exc);

    std::string value;
    bool returned = Events::EndCapture(&value);
    if (!ok)
    {
        LOG_ERROR("ScriptRunner::Call: %s", exc ? "exception while executing script" : "state not found");
        return false;
    }
    if (state && state[GameApi::Off::StateHasErrors])
    {
        // Движок пишет только имя состояния ("Compile script error: ModLoader.Call.N") — без строки и причины.
        // Показываем сам код (один раз на текст) и частую причину: функции стандартного Pascal, которых нет
        // в диалекте игры.
        static std::set<std::string> reported;
        if (reported.insert(code).second)
        {
            LOG_ERROR("ScriptRunner::Call: %s does not compile. Code:", it->second.c_str());
            int n = 0;
            for (size_t pos = 0; pos <= code.size();)
            {
                size_t end = code.find('\\n', pos);
                if (end == std::string::npos)
                    end = code.size();
                LOG_ERROR("  %3d| %s", ++n, code.substr(pos, end - pos).c_str());
                pos = end + 1;
            }
            LOG_ERROR("  hint: the game's Pascal has no Pos/Copy/Delete/Length for strings — use StrPos(sub, s), "
                      "SubStr(s, index, count), StrLength(s) (see scripts in data/scripts, tools/check_pascal.py)");
        }
        return false;
    }
    if (result)
        *result = returned ? value : std::string();
    return true;
}''', '''        it = g_callCache.insert_or_assign(code, name).first;
        NoteStateCreated(sm);
        std::lock_guard lock(g_statsMutex);
        g_stats.cachedStates = static_cast<int>(g_callCache.size());
    }

    Events::SetScriptArg(arg);
    Events::BeginCapture();

    GameApi::DelphiString dname(it->second);
    uint8_t* state = nullptr;
    DWORD exc = 0;
    CaptureScope capture;
    bool ok = ExecuteStateRaw(sm, dname.get(), &state, &exc);
    std::vector<std::string> engine = capture.Take();

    std::string value;
    bool returned = Events::EndCapture(&value);
    if (!ok)
    {
        g_lastError = exc ? "exception while executing script" : "state not found";
        LOG_ERROR("ScriptRunner::Call: %s", g_lastError.c_str());
        std::lock_guard lock(g_statsMutex);
        g_stats.exceptions += exc ? 1 : 0;
        return false;
    }
    if (state && state[GameApi::Off::StateHasErrors])
    {
        {
            std::lock_guard lock(g_statsMutex);
            g_stats.compileFailures += 1;
        }
        // Один подробный отчёт на текст кода; повторы только считаются.
        auto seen = g_failedSummary.find(code);
        if (seen == g_failedSummary.end())
        {
            std::string text = ReplaceAll(ReplaceAll(code, "ML_ARG", "DScriptGetgDbgString0"),
                                          "ML_RET(", "DScriptSetgDbgString0('ML:ret:' + ");
            std::string summary = ReportCompileFailure(sm, it->second, SplitLines(code), SplitLines(text), engine);
            seen = g_failedSummary.emplace(code, summary).first;
            std::lock_guard lock(g_statsMutex);
            g_stats.failedTexts += 1;
        }
        g_lastError = seen->second;
        return false;
    }
    g_lastError.clear();
    if (result)
        *result = returned ? value : std::string();
    return true;
}

const std::string& ScriptRunner::LastError()
{
    return g_lastError;
}

bool ScriptRunner::OnEngineMessage(const char* msg)
{
    if (!msg || GetCurrentThreadId() != g_scriptThread)
        return false;
    if (g_swallow)
        return true;
    if (g_capturing && g_captured.size() < 16)
        g_captured.emplace_back(msg);
    return false;
}

ScriptRunner::Stats ScriptRunner::GetStats()
{
    std::lock_guard lock(g_statsMutex);
    return g_stats;
}

void ScriptRunner::PrintStats()
{
    std::lock_guard lock(g_statsMutex);
    Console::Print("script states: %d created in %d state machine(s) (%d resets), %d cached Call states",
                   g_stats.statesCreated, g_stats.smSeen, g_stats.smResets, g_stats.cachedStates);
    for (const auto& [sm, info] : g_sms)
        Console::Print("  %s: %d states", info.label.c_str(), info.states);
    Console::Print("script calls: %d, compile failures: %d (%d distinct texts), exceptions: %d",
                   g_stats.calls, g_stats.compileFailures, g_stats.failedTexts, g_stats.exceptions);
    for (const auto& [code, summary] : g_failedSummary)
        Console::Print("  failed: %s", summary.c_str());
}''')
print('ok')

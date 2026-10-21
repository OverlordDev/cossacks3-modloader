#include "pch.h"
#include "CrashHandler.h"
#include "Hooks.h"
#include "ScriptRunner.h"
#include "GameApi.h"
#include "Console.h"
#include "Engine.h"
#include "Events.h"
#include "Game.h"
#include "Overlay.h"
#include "WndChain.h"

#include "SafeRun.h"
#include "Text.h"

#include <mutex>
#include <set>
#include <map>
#include <regex>
#include <atomic>
#include <unordered_map>

namespace
{
    // Задание для главного потока игры: строки скрипта или C++-функция.
    struct Job
    {
        std::vector<std::string> lines;
        std::function<void()> fn;
    };

    std::mutex g_mutex;
    std::vector<Job> g_queue;
    std::atomic<DWORD> g_scriptThread = 0;
    bool g_running = false; // трогается только из потока скриптов
    // Примечание: states ModLoader.Exec.* переиспользуются пулом (см. Execute),
    // счётчика больше нет — иначе они копились бы в машине скриптов навсегда.

    void CallStateExecute(uint8_t* state)
    {
        __asm
        {
            mov eax, state
            mov edx, [eax]
            call dword ptr [edx + 8] // GameApi::Off::StateVmtExecute
        }
    }

    // Повторяет движковый sub_8638E0, но без сетевого гейта sub_732414: в сетевом режиме (лобби, онлайн, повтор)
    // он пропускает state без флагов LanClientExecute — наш код молча не исполнялся бы.
    // Исключение из скрипта не должно пролететь через наш хук в игру — ловим SEH.
    bool ExecuteStateRaw(uint8_t* sm, const char* name, uint8_t** outState, DWORD* outCode)
    {
        auto currentSm = reinterpret_cast<uint8_t**>(Engine::ScriptEngine() + GameApi::Off::ScriptCurrentSM);
        uint8_t* saved = *currentSm;
        bool ok = false;
        __try
        {
            int index = Engine::StateIndex(sm, name);
            if (index >= 0)
            {
                *currentSm = sm;
                *outState = Engine::StateByIndex(sm, index);
                CallStateExecute(*outState);
                ok = true;
            }
        }
        __except (*outCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
        {
        }
        *currentSm = saved;
        return ok;
    }

    uint8_t NetGateMode()
    {
        uint8_t* engine = Engine::ScriptEngine();
        uint8_t* project = *reinterpret_cast<uint8_t**>(engine + GameApi::Off::ScriptProject);
        uint8_t* gate = project ? *reinterpret_cast<uint8_t**>(project + GameApi::Off::ProjectNetGate) : nullptr;
        return gate ? gate[GameApi::Off::NetGateMode] : 0;
    }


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

    uint8_t* g_kindSm[2] = {}; // последняя SM каждого вида (GUI, карта): сменилась — прежний кэш пропал вместе с ней

    std::string SmLabel(uint8_t* sm)
    {
        const char* kind = sm == g_kindSm[1] ? "map" : sm == g_kindSm[0] || sm == Engine::GuiStateMachine() ? "gui" : "other";
        char buf[48];
        snprintf(buf, sizeof(buf), "%s SM @%p", kind, sm);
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
        struct Swallow // пробные компиляции пишут "Compile script error: ModLoader.Diag" — это шум
        {
            Swallow() { g_swallow = true; }
            ~Swallow() { g_swallow = false; }
        } swallow;
        if (compilePrefix(lines.size()))
            *why = "the code compiles in the diagnostic state - the failure depends on the state it runs in";
        else
            for (size_t k = 1; k <= lines.size() && !found; ++k)
                if (!compilePrefix(k))
                    found = static_cast<int>(k);
        clear();
        return found;
    }

    // Пробные компиляции (FindFailingLine) — только когда они не могут задеть игру:
    //  * state machine интерфейса (GUI), НЕ карты: ModLoader.Diag — лишнее состояние в машине, а состояния машины
    //    партии у машин сетевой игры должны совпадать (в тесте рассинхронов это был бы чужой для чистой партии след);
    //  * либо одиночная игра/меню, либо режим разработчика (dev.txt). В сети у обычного игрока мы только печатаем
    //    код и сообщения движка.
    // Сами пробы лишь компилируют (ничего не исполняют и не меняют переменные игры), GUI-машина у каждого компьютера
    // своя и в lockstep не участвует — но в сети это не проверено, поэтому по умолчанию выключено.
    bool ProbeAllowed(bool guiMachine)
    {
        return guiMachine && (Console::Dev() || Game::Mode() == Game::LanMode::Offline);
    }

    // Печатает отчёт и возвращает одну строку для сообщения об ошибке в Lua.
    //   shown    — код как его написал автор (для вывода); compiled — то, что ушло в движок (после ML_ARG/ML_RET).
    std::string ReportCompileFailure(uint8_t* sm, const std::string& stateName, const std::vector<std::string>& shown,
                                     const std::vector<std::string>& compiled, const std::vector<std::string>& engine,
                                     bool probeAllowed)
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
        int line = 0;
        if (probeAllowed)
            line = FindFailingLine(sm, compiled, &why);
        else
            why = "not done: test compilations run only for the interface state machine in offline games or with dev.txt";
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

    void Execute(const std::vector<std::string>& lines)
    {
        auto addState = reinterpret_cast<GameApi::StateAddFn>(GameApi::Addr(GameApi::Va::StateMachineStateAdd));
        auto addLine  = reinterpret_cast<GameApi::StateAddCodeLineFn>(GameApi::Addr(GameApi::Va::StateMachineStateAddCodeLine));

        uint8_t* sm = Engine::GuiStateMachine();
        if (!sm)
        {
            LOG_WARN("ScriptRunner: GUI state machine not ready");
            return;
        }

        // Режим гейта: 0 — вне сети/записи; в партии с ботами тоже бывает ненулевым (запись повтора).
        static int lastMode = -1;
        if (int mode = NetGateMode(); mode != lastMode)
        {
            lastMode = mode;
            LOG_INFO("ScriptRunner: engine net/record mode = %d (execution gate bypassed)", mode);
        }

        // Пул переиспользуемых states: раньше каждый вызов создавал новый
        // "ModLoader.Exec.N" и они копились в машине скриптов навсегда (утечка:
        // за партию набегали тысячи состояний). Удаления state у движка нет, зато
        // строки кода можно стереть (ListDelete) и записать заново — так один state
        // служит бесконечно. Пул из нескольких штук — на случай вложенности:
        // скрипт внутри Execute может через событие дойти до нового game.exec,
        // и общий state перезаписался бы под выполняющимся внешним вызовом.
        // Вызовы идут только из главного потока игры — гонок за пул нет.
        constexpr int kPool = 8;
        static int next = 0;
        const std::string stateName = "ModLoader.Exec." + std::to_string(next);
        GameApi::DelphiString name(stateName);
        next = (next + 1) % kPool;
        uint8_t* reused = Engine::FindState(sm, name.get());
        if (!reused)
        {
            // Первый круг: state ещё нет — создаём явно, иначе AddCodeLine сначала
            // ищет state и движок логирует ошибку "StateByName".
            addState(reinterpret_cast<int>(sm), name.get());
            NoteStateCreated(sm);
        }
        else
        {
            // Чистим код прошлого вызова: AddCodeLine только дописывает в конец.
            uint8_t* list = Engine::StateCode(reused);
            while (Engine::ListCount(list) > 0)
                Engine::ListDelete(list, 0);
            Engine::StateReset(reused);
        }
        for (const auto& line : lines)
            addLine(reinterpret_cast<int>(sm), name.get(), GameApi::DelphiString(line).get());

        uint8_t* state = nullptr;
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
            ReportCompileFailure(sm, stateName, lines, lines, engine, ProbeAllowed(true));
        }
    }

    void Pump()
    {
        if (g_running)
            return; // исполняемый код мог сам вызвать Log — не заходим повторно

        std::vector<Job> batch;
        {
            std::lock_guard lock(g_mutex);
            batch.swap(g_queue);
        }
        if (batch.empty())
            return;

        // Флаг сбрасывается деструктором, а исключение задания ловится на месте: иначе одно упавшее задание
        // оставляло g_running = true, и Pump больше никогда ничего не исполнял (очередь молча копилась).
        struct Running
        {
            Running() { g_running = true; }
            ~Running() { g_running = false; }
        } running;
        for (const auto& job : batch)
        {
            std::string why;
            if (!RunGuarded([&] {
                    if (job.fn)
                        job.fn();
                    else
                        Execute(job.lines);
                }, &why))
                LOG_ERROR("ScriptRunner: a queued job threw an exception (%s) — skipped, the queue goes on", why.c_str());
        }
    }

    // Код исполняется в главном VCL-потоке игры (там же работают скрипты): подменяем оконную процедуру
    // главного окна и будим её своим сообщением. Сообщения обрабатываются и когда игра в фоне и не рисует кадры.
    HWND g_wnd = nullptr;
    UINT g_pumpMsg = 0;

    LRESULT CALLBACK WndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp);
    // Цепочка окна (WndChain.h): на одном окне с нами сидит Overlay, и в каком порядке — решает, кто раньше
    // увидел окно. Своей «следующей» процедуры у нас нет в одной переменной — она хранится на каждое окно.
    WndChain::Hook g_chain(WndProc);
    std::atomic<bool> g_loopLogged = false;

    LRESULT CALLBACK WndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        Hooks::InFlight inFlight;
        if (g_chain.Probe(msg, lp))
            return 1; // зонд Attach: «наша процедура ещё в цепочке?»
        WndChain::Reentry depth(g_chain, wnd, msg, wp, lp);
        if (depth.TooDeep())
        {
            // Чужая процедура замкнула цепочку на нас: рвём рекурсию, иначе до переполнения стека недалеко,
            // и вешаемся прямо на процедуру, что стояла на окне до нас (иначе игра перестала бы получать ввод).
            const bool relinked = g_chain.Repair(wnd);
            if (!g_loopLogged.exchange(true))
                LOG_ERROR("ScriptRunner: the window procedure chain of %p loops back to itself — recursion cut%s", wnd,
                          relinked ? ", re-linked to the procedure the window had before us" : ", could not be re-linked");
            return WndChain::Fallback(wnd, msg, wp, lp);
        }
        if (msg == g_pumpMsg)
        {
            Pump();
            return 0;
        }
        return g_chain.Next(wnd, msg, wp, lp);
    }

    BOOL CALLBACK FindGameWindow(HWND wnd, LPARAM out)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(wnd, &pid);
        if (pid != GetCurrentProcessId() || wnd == GetConsoleWindow() || !IsWindowVisible(wnd))
            return TRUE;
        RECT rc;
        if (!GetWindowRect(wnd, &rc) || rc.right - rc.left < 200 || rc.bottom - rc.top < 200)
            return TRUE; // пропускаем служебные/крошечные окна
        *reinterpret_cast<HWND*>(out) = wnd;
        return FALSE;
    }
}

void ScriptRunner::Install()
{
    g_pumpMsg = RegisterWindowMessageW(L"Cossacks3ModLoader.Pump");
}

namespace
{
    void Detach()
    {
        if (!g_wnd)
            return;
        // Снимется, только если мы сверху; иначе процедура остаётся в цепочке и пересылает сообщения дальше
        // (чужую не трогаем) — снять получится в Release, когда та отпустит.
        g_chain.Detach(g_wnd);
        g_wnd = nullptr;
    }

    void Attach(HWND wnd)
    {
        if (g_chain.Attach(wnd) == WndChain::Result::Failed)
            return;
        g_scriptThread = GetWindowThreadProcessId(wnd, nullptr);
        g_wnd = wnd;
        LOG_INFO("ScriptRunner: attached to game window %p, script thread = %lu", wnd, g_scriptThread.load());

        std::lock_guard lock(g_mutex);
        if (!g_queue.empty())
            PostMessageW(g_wnd, g_pumpMsg, 0, 0);
    }
}

// Окно игры может смениться: при автозагрузке мы стартуем раньше игры и поначалу видим только
// служебные окна, а настоящее окно рендера появляется позже. Поэтому на каждом такте сверяемся
// с тем, в котором игра рисует, и перевешиваемся, если это другое окно или игра выбросила нашу процедуру.
//
// Чужая процедура сверху — не повод перевешиваться: Overlay (а за ним Steam и NVIDIA) встаёт поверх нас,
// и переставиться «поверх них» значило бы замкнуть цепочку на нас самих (игра так падала на старте, стек
// кончался на первом же сообщении окна). Перевешиваемся, только если сообщения до нас уже не доходят.
void ScriptRunner::Update()
{
    HWND want = Overlay::RenderWindow();
    if (!want && !g_wnd) // кадров ещё не было (игра свёрнута?) — берём по признакам
        EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&want));
    if (!want || !IsWindow(want))
        return;

    if (g_wnd == want)
    {
        if (g_chain.Attach(want) == WndChain::Result::Hooked)
            LOG_WARN("ScriptRunner: the game replaced the window procedure — hooked again");
        return;
    }
    if (g_wnd)
    {
        LOG_INFO("ScriptRunner: game window changed %p -> %p", g_wnd, want);
        Detach();
    }
    Attach(want);
}

void ScriptRunner::Uninstall()
{
    Detach();
    g_chain.Release();
}

bool ScriptRunner::ReleaseWindow()
{
    return g_chain.Release();
}

DWORD ScriptRunner::GameThreadId()
{
    return g_scriptThread;
}

namespace
{
    void Push(Job job)
    {
        std::lock_guard lock(g_mutex);
        g_queue.push_back(std::move(job));
        if (g_wnd)
            PostMessageW(g_wnd, g_pumpMsg, 0, 0);
        else
            LOG_WARN("ScriptRunner: game window not found yet, job will run once it is");
    }
}

bool ScriptRunner::IsGameThread()
{
    return GetCurrentThreadId() == g_scriptThread;
}

namespace
{
    std::string ReplaceAll(std::string s, const std::string& from, const std::string& to)
    {
        for (size_t pos = 0; (pos = s.find(from, pos)) != std::string::npos; pos += to.size())
            s.replace(pos, from.size(), to);
        return s;
    }

    // Код -> имя закэшированного state. Свой кэш у каждой state machine; живёт, пока жива эта SM.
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
    {
        auto addState = reinterpret_cast<GameApi::StateAddFn>(GameApi::Addr(GameApi::Va::StateMachineStateAdd));
        auto addLine  = reinterpret_cast<GameApi::StateAddCodeLineFn>(GameApi::Addr(GameApi::Va::StateMachineStateAddCodeLine));

        if (createdState)
            *createdState = true;
        std::string name = "ModLoader.Call." + std::to_string(++g_callCounter);
        if (g_callCounter % 500 == 0)
            LOG_WARN("ScriptRunner: %d cached script calls in %d state machine(s) — pass changing values via arg, "
                     "not in the code text", g_callCounter, GetStats().smSeen);

        std::string text = ReplaceAll(code, "ML_ARG", "DScriptGetgDbgString0");
        text = ReplaceAll(text, "ML_RET(", "DScriptSetgDbgString0('ML:ret:' + ");

        GameApi::DelphiString dname(name);
        addState(reinterpret_cast<int>(sm), dname.get());
        for (size_t pos = 0; pos <= text.size();)
        {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos)
                end = text.size();
            addLine(reinterpret_cast<int>(sm), dname.get(), GameApi::DelphiString(text.substr(pos, end - pos)).get());
            pos = end + 1;
        }
        it = g_callCache.insert_or_assign(code, name).first;
        NoteStateCreated(sm);
        std::lock_guard lock(g_statsMutex);
        g_stats.cachedStates = CachedTotal();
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
        const std::string failKey = (kind == SmKind::Map ? "map\n" : "gui\n") + code;
        auto seen = g_failedSummary.find(failKey);
        if (seen == g_failedSummary.end())
        {
            std::string text = ReplaceAll(ReplaceAll(code, "ML_ARG", "DScriptGetgDbgString0"),
                                          "ML_RET(", "DScriptSetgDbgString0('ML:ret:' + ");
            std::string summary = ReportCompileFailure(sm, it->second, SplitLines(code), SplitLines(text), engine,
                                                       ProbeAllowed(kind == SmKind::Gui));
            seen = g_failedSummary.emplace(failKey, summary).first;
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

bool ScriptRunner::OnEngineMessage(const char* msg, bool isError)
{
    if (!msg || GetCurrentThreadId() != g_scriptThread)
        return false;
    if (g_swallow)
        return true;
    if (isError && g_capturing && g_captured.size() < 16)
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
}

void ScriptRunner::Queue(std::vector<std::string> lines)
{
    Push({ std::move(lines), nullptr });
}

void ScriptRunner::RunOnGameThread(std::function<void()> fn)
{
    Push({ {}, std::move(fn) });
}

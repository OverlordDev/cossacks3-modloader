#include "pch.h"
#include "CrashHandler.h"
#include "Loader.h"
#include "MemMap.h"
#include "ModCheck.h"
#include "Assets.h"
#include "AudioEngine.h"
#include "Checksum.h"
#include "Console.h"
#include "DevConsole.h"
#include "Engine.h"
#include "Events.h"
#include "FrameStats.h"
#include "LightProbe.h"
#include "Gizmo.h"
#include "Game.h"
#include "HubApi.h"
#include "LobbyApi.h"
#include "Hooks.h"
#include "LuaHost.h"
#include "Net.h"
#include "Overlay.h"
#include "Profiler.h"
#include "ScriptRunner.h"
#include "MultiInstance.h"
#include "Ui.h"
#include "WebUi.h"

#include <set>

#include "../mods/ExampleMod.h"
#include "../mods/ScriptLog.h"
#include "../mods/Cheats.h"

namespace
{
    bool GameHasFocus()
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        return pid == GetCurrentProcessId() && GetForegroundWindow() != GetConsoleWindow();
    }

    // Лаунчер показывает экран загрузки, пока игра стартует, и ждёт от нас сигнала: как только
    // игра дошла до главного меню, картинку можно убирать. Без лаунчера события просто нет.
    void SignalReadyToLauncher()
    {
        if (HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\Cossacks3Modloader.Ready"))
        {
            SetEvent(ready);
            CloseHandle(ready);
            LOG_INFO("Launcher: splash screen dismissed");
        }
    }

    // Часть модлоадера, которой нужны скрипты игры: вставки в состояния интерфейса и моды.
    // При автозагрузке мы стартуем раньше самой игры, поэтому ставится не сразу, а как только
    // движок скриптов и интерфейс готовы (Engine::Ready). При инжекте в идущую игру это первый же такт.
    void InstallScriptParts()
    {
        if (Events::Install())
        {
            // Отладка: первое срабатывание каждого события — в лог (дальше счётчики в .events).
            Events::Subscribe("*", [](const std::string& event, const std::string&) {
                static std::set<std::string> seen; // только главный поток игры
                if (seen.insert(event).second)
                    LOG_INFO("\x1b[35m[event]\x1b[0m %s fired (first time)", event.c_str());
            });
            Game::Install();
        // Главное меню — момент, когда игру уже можно показывать.
        Events::Subscribe("game.menu", [](const std::string&, const std::string&) {
            static bool once = false;
            if (!once)
            {
                once = true;
                SignalReadyToLauncher();
            }
        });
            Net::Install([](char direction, const std::string& mod, const std::string& event, const std::string& data, int from) {
                if (mod == ModCheck::kModId)
                    ModCheck::OnMessage(direction, event, data, from); // служебные пакеты модлоадера
                else
                    LuaHost::OnNetMessage(direction, mod, event, data, from);
            });
            ModCheck::Install();
            HubApi::Install(); // ModHub: версия игры, перезагрузка Lua после установки
            LobbyApi::Install(); // свой сервер лобби и подмена списка серверов игры
            Ui::Install();
            Ui::SetPressHandler(LuaHost::OnUiPress);
        }
        else
            LOG_WARN("Events failed to install");

        if (!ExampleMod::Install())
            LOG_WARN("ExampleMod failed to install");

        ScriptLog::PrintBuildVersion();
        LuaHost::Start();
        LOG_INFO("Ready. F9 - set all resources to 100000, END (in game) or .unload - unload, .reload - reload build.");
    }
}

DWORD WINAPI Loader::MainThread(LPVOID param)
{
    HMODULE self = static_cast<HMODULE>(param);

    Console::Init(L"Cossacks 3 Modloader");
    LOG_INFO("Cossackss 3 Modloader injected");
    CrashHandler::Install(); // как можно раньше: сбой при установке хуков тоже должен дать отчёт
    LOG_INFO("Game base: %p", GetModuleHandleW(nullptr));

    ScriptRunner::Install();
    ScriptRunner::Update();

    // Перехваты кода ставятся сразу: адреса в exe постоянны, игра к ним ещё не обращалась.
    bool hooks = Hooks::Init();
    if (hooks)
    {
        MultiInstance::Install(); // dev: несколько экземпляров игры на одном компьютере (C3ML_INSTANCE)
        if (!MemMap::InstallAllocHook())
            LOG_WARN("MemMap alloc hook failed to install (.allocs unavailable)");
        if (!WebUi::InstallKeyHooks())
            LOG_WARN("WebUi key polling hooks failed to install (game may still see keys typed into a page)");
        if (!FrameStats::Install())
            LOG_WARN("FrameStats failed to install");
        if (!Checksum::Install()) // до вставок событий: лобби должно видеть хеш чистой игры
            LOG_WARN("Checksum failed to install — multiplayer lobbies will reject this game");
        if (!Assets::Install()) // как можно раньше: игра читает шейдеры и текстуры на старте
            LOG_WARN("Assets failed to install — mods cannot replace game files");
        if (!ScriptLog::Install())
            LOG_WARN("ScriptLog failed to install");
        if (!LightProbe::Install())
            LOG_WARN("LightProbe failed to install (gfx.lightProbe unavailable)");
        if (!Gizmo::Install())
            LOG_WARN("Gizmo failed to install (no outlines in the 3D scene)");
    }

    Audio::Install(); // аудио-поток ждёт, пока игра создаст контекст OpenAL; сам по себе звука не издаёт
    DevConsole::Start();
    bool scriptParts = false;
    if (!Engine::Ready())
        LOG_INFO("Waiting for the game to start...");

    // END срабатывает только когда активно окно игры — чтобы не выгрузиться, двигая курсор в консоли.
    DevConsole::ExitRequest exit = DevConsole::ExitRequest::None;
    while (exit == DevConsole::ExitRequest::None)
    {
        ScriptRunner::Update();
        if (hooks && !scriptParts && Engine::Ready() && ScriptRunner::GameThreadId())
        {
            scriptParts = true;
            InstallScriptParts();
        }
        Console::PollInput();
        FrameStats::Update();
        MemMap::Poll();
        if (scriptParts) // до установки трогать состояния игры нечем и незачем
        {
            Events::Update();
            Ui::Update();
        }
        Cheats::Update();
        Sleep(50);

        exit = DevConsole::GetExitRequest();
        // Выгрузка по End — только для разработки (dev.txt): игроку легко нажать её случайно в партии.
        if ((GetAsyncKeyState(VK_END) & 1) && GameHasFocus() && Console::Dev())
            exit = DevConsole::ExitRequest::Unload;
    }

    bool reload = exit == DevConsole::ExitRequest::Reload;
    LOG_INFO(reload ? "Reloading..." : "Unloading...");
    if (Profiler::IsRunning())
        LOG_INFO("Waiting for the profiler to finish...");
    while (Profiler::IsRunning()) // его поток исполняет код этой DLL
        Sleep(100);
    DevConsole::Stop();
    LuaHost::Shutdown(); // до Uninstall: Lua закрывается в главном потоке игры через нашу оконную процедуру
    HubApi::Shutdown();  // отменяет закачки и ждёт их потоки
    LobbyApi::Shutdown(); // останавливает свой сервер лобби (его поток исполняет код этой DLL)
    Audio::Shutdown();   // после Lua: голоса мода уже никому не нужны; до Hooks — поток использует OpenAL игры
    WebUi::Shutdown();   // до Overlay: CefShutdown тоже исполняется в хуке SwapBuffers
    Overlay::Shutdown(); // до Hooks::Shutdown: освобождение идёт в хуке SwapBuffers
    ScriptRunner::Uninstall();
    // Кто из двух стоял сверху, тот снимается первым, а второй — следующим проходом (оба снимаются «только если
    // сверху»; порядок зависит от того, кто раньше увидел окно). Побитовое &: оба вызова нужны каждый раз.
    bool windowFree = false;
    for (int pass = 0; pass < 3 && !windowFree; ++pass)
        windowFree = Overlay::ReleaseWindow() & ScriptRunner::ReleaseWindow();
    Hooks::Shutdown();
    // Ждём выхода потоков из наших detour (счётчик Hooks::InFlight во всех хуках)
    // вместо слепого Sleep(200): иначе возможен use-after-free при SwapBuffers,
    // WndProc, файловых хуках и событиях уже после FreeLibrary.
    if (!Hooks::WaitForZero(5000))
        LOG_WARN("Unload: detour calls still in flight after 5 s — proceeding anyway");
    CrashHandler::Uninstall();
    Console::Shutdown(); // консоль загрузчика не закрывается — она его

    // Загружены через Cossacks3Loader.dll — сообщаем ему; он дождётся выгрузки и при reload загрузит свежую копию.
    using OnCoreExit_t = void(__cdecl*)(DWORD, BOOL);
    if (HMODULE loader = GetModuleHandleW(L"Cossacks3Loader.dll"))
        if (auto onExit = reinterpret_cast<OnCoreExit_t>(GetProcAddress(loader, "Loader_OnCoreExit")))
            onExit(GetCurrentThreadId(), reload);

    if (!windowFree)
        ExitThread(0); // окно всё ещё зовёт нашу процедуру: DLL остаётся в памяти (иначе сбой при первом же сообщении окна)
    FreeLibraryAndExitThread(self, 0);
}

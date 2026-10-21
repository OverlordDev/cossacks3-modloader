import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))
f = 'ScriptRunner.cpp'

patch(f, '#include "Events.h"\n', '#include "Events.h"\n#include "Game.h"\n')

patch(f, '''    // Печатает отчёт и возвращает одну строку для сообщения об ошибке в Lua.''', '''    // Пробные компиляции (FindFailingLine) — только когда они не могут задеть игру:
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

    // Печатает отчёт и возвращает одну строку для сообщения об ошибке в Lua.''')

patch(f, '''    std::string ReportCompileFailure(uint8_t* sm, const std::string& stateName, const std::vector<std::string>& shown,
                                     const std::vector<std::string>& compiled, const std::vector<std::string>& engine)
    {''', '''    std::string ReportCompileFailure(uint8_t* sm, const std::string& stateName, const std::vector<std::string>& shown,
                                     const std::vector<std::string>& compiled, const std::vector<std::string>& engine,
                                     bool probeAllowed)
    {''')
patch(f, '''        std::string why;
        int line = FindFailingLine(sm, compiled, &why);''', '''        std::string why;
        int line = 0;
        if (probeAllowed)
            line = FindFailingLine(sm, compiled, &why);
        else
            why = "not done: test compilations run only for the interface state machine in offline games or with dev.txt";''')

# g_swallow сбрасывается RAII
patch(f, '''        int found = 0;
        g_swallow = true; // пробные компиляции пишут "Compile script error: ModLoader.Diag" — это шум
        if (compilePrefix(lines.size()))''', '''        int found = 0;
        struct Swallow // пробные компиляции пишут "Compile script error: ModLoader.Diag" — это шум
        {
            Swallow() { g_swallow = true; }
            ~Swallow() { g_swallow = false; }
        } swallow;
        if (compilePrefix(lines.size()))''')
patch(f, '''                if (!compilePrefix(k))
                    found = static_cast<int>(k);
        g_swallow = false;
        clear();''', '''                if (!compilePrefix(k))
                    found = static_cast<int>(k);
        clear();''')

patch(f, '''            ReportCompileFailure(sm, stateName, lines, lines, engine);''', '''            ReportCompileFailure(sm, stateName, lines, lines, engine, ProbeAllowed(true));''')
patch(f, '''            std::string summary = ReportCompileFailure(sm, it->second, SplitLines(code), SplitLines(text), engine);''',
      '''            std::string summary = ReportCompileFailure(sm, it->second, SplitLines(code), SplitLines(text), engine,
                                                       ProbeAllowed(kind == SmKind::Gui));''')
print('ok')

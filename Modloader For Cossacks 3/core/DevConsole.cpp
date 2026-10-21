#include "pch.h"
#include "CrashHandler.h"
#include "ModCheck.h"
#include "DevConsole.h"
#include "Assets.h"
#include "Checksum.h"
#include "Console.h"
#include "Content.h"
#include "WebUi.h"
#include "Engine.h"
#include "Events.h"
#include "FrameStats.h"
#include "GameApi.h"
#include "Profiler.h"
#include "LuaHost.h"
#include "MemMap.h"
#include "ScriptPatch.h"
#include "ScriptRunner.h"
#include "Text.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>

namespace fs = std::filesystem;

namespace
{
    // .crashtest av: настоящее нарушение доступа, пойманное здесь же, — проверка отчётов о сбоях
    // без падения игры (обработчик видит исключение раньше, чем этот __except).
    bool TriggerAccessViolation()
    {
        __try
        {
            volatile int* p = reinterpret_cast<volatile int*>(0x24);
            *p = 1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return true;
        }
        return false;
    }

    std::atomic<DevConsole::ExitRequest> g_exit = DevConsole::ExitRequest::None;

    // Функции библиотеки скриптов игры (data/scripts/lib/*.script) — вызываются из скриптов так же, как нативы.
    struct LibFunc
    {
        std::string file;
        std::string decl;
    };
    std::vector<LibFunc> g_lib;
    std::once_flag g_libOnce;

    using Text::Utf8ToAnsi;

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
        return s;
    }

    std::string Trim(const std::string& s)
    {
        size_t b = s.find_first_not_of(" \t");
        if (b == std::string::npos)
            return {};
        size_t e = s.find_last_not_of(" \t");
        return s.substr(b, e - b + 1);
    }

    void LoadScriptLibrary()
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        fs::path dir = fs::path(exe).parent_path() / L"data" / L"scripts" / L"lib";

        std::error_code ec;
        std::set<std::string> seen;
        for (const auto& entry : fs::directory_iterator(dir, ec))
        {
            if (entry.path().extension() != L".script")
                continue;
            std::ifstream in(entry.path());
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if ((line.rfind("procedure ", 0) == 0 || line.rfind("function ", 0) == 0) && seen.insert(line).second)
                    g_lib.push_back({ entry.path().filename().string(), line });
            }
        }
        LOG_INFO("Script library: %zu functions from %s", g_lib.size(), dir.string().c_str());
    }

    // Ранг совпадения: 0 — имя целиком равно первому слову, 1 — начинается с него, 2 — просто содержит; -1 — нет.
    // Все слова должны встречаться в имени (или во всём объявлении при fullDecl).
    int Rank(std::string_view decl, const std::vector<std::string>& terms, bool fullDecl)
    {
        std::string name = Lower(std::string(GameApi::NameOf(decl)));
        std::string hay = fullDecl ? Lower(std::string(decl)) : name;
        for (const auto& t : terms)
            if (hay.find(t) == std::string::npos)
                return -1;
        if (name == terms[0])
            return 0;
        return name.rfind(terms[0], 0) == 0 ? 1 : 2;
    }

    void Find(const std::string& query)
    {
        std::call_once(g_libOnce, LoadScriptLibrary);

        bool fullDecl = false;
        std::vector<std::string> terms;
        for (size_t pos = 0; pos < query.size();)
        {
            size_t end = query.find(' ', pos);
            if (end == std::string::npos)
                end = query.size();
            std::string t = Lower(query.substr(pos, end - pos));
            if (t == "-d")
                fullDecl = true;
            else if (!t.empty())
                terms.push_back(t);
            pos = end + 1;
        }
        if (terms.empty())
        {
            Console::Print("Usage: .find [-d] <words>   (-d — искать и в параметрах)");
            return;
        }

        struct Hit { int rank; std::string line; };
        std::vector<Hit> natives, scripts;
        char buf[1024];
        for (const auto& n : GameApi::Natives())
            if (int r = Rank(n.decl, terms, fullDecl); r >= 0)
            {
                snprintf(buf, sizeof(buf), "  \x1b[33mnative\x1b[0m %08X      %s", static_cast<unsigned>(n.va), n.decl);
                natives.push_back({ r, buf });
            }
        for (const auto& f : g_lib)
            if (int r = Rank(f.decl, terms, fullDecl); r >= 0)
            {
                snprintf(buf, sizeof(buf), "  \x1b[36mscript\x1b[0m %-14s %s", f.file.c_str(), f.decl.c_str());
                scripts.push_back({ r, buf });
            }

        constexpr size_t kLimit = 40; // на каждую группу
        auto print = [](std::vector<Hit>& hits) {
            std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.rank < b.rank; });
            for (size_t i = 0; i < hits.size() && i < kLimit; ++i)
                Console::Print("%s", hits[i].line.c_str());
            if (hits.size() > kLimit)
                Console::Print("  ... ещё %zu, уточни запрос", hits.size() - kLimit);
        };
        print(natives);
        print(scripts);
        Console::Print("  natives: %zu, script library: %zu", natives.size(), scripts.size());
    }

    void Help()
    {
        Console::Print(
            "\x1b[1mDev console\x1b[0m — строка выполняется как код скрипта игры (Pascal/DWScript).\n"
            "  <code>              выполнить код:  gPlayer[0].res[4] := 500;\n"
            "  ? <expr>            вывести строку:  ? GetBuildVersion\n"
            "  ?i / ?f / ?b <expr> вывести Integer / Float / Boolean:  ?i GetPlayerIndexInterfaceIO\n"
            "  /<text>             команда чата игры:  /res all 5000   /cheat fog   /fps\n"
            "  .find <words>       поиск функций по имени (нативы + библиотека скриптов):  .find player res\n"
            "  .find -d <words>    то же, но слова ищутся во всём объявлении, включая параметры\n"
            "  (вставка нескольких строк выполняется одним блоком скрипта; вставленный лог игнорируется)\n"
            "  .fps [сек]          FPS и время кадра за последние N секунд (по умолчанию 5)\n"
            "  .fps on / off       выводить FPS каждые 5 секунд\n"
            "  .prof [сек]         профилировщик главного потока (по умолчанию 10 с), топ функций\n"
            "  .state <Name> [N]   код состояния GUI state machine (menu.aix): флаги и первые N строк\n"
            "  .hook <Name> [end]  событие gui.<Name> в начале (или в конце) состояния GUI\n"
            "  .events             счётчики событий\n"
            "  .scripts            состояния game.exec: сколько state machine и состояний заведено, какие тексты не компилируются\n"
            "  .patches            патчи скриптов игры, которые не легли (якорь не найден), сборка игры и когда патчи ложились в последний раз\n"
            "  .checksum           хеш скриптов для лобби: движка, чистый (без модлоадера) и сохранённый игрой\n"
            "  =<lua>              выполнить Lua:  =player().gold   =native.GetBuildVersion()\n"
            "  .lod [процент]      доля треугольников у юнитов (10..100): без числа — текущая, с числом — сменить на ходу\n"
            "  .actorlod [НЕ РАБОТАЕТ, отключено] [НЕ РАБОТАЕТ, отключено] <актёр>   параметры LOD актёра: шейдеры, дистанции, imposter (результат в лог)\n"
            "  .impostor [НЕ РАБОТАЕТ, отключено] [НЕ РАБОТАЕТ, отключено] <актёр|units> on|off      включить/выключить imposter-режим (эксперимент)\n"
            "  .shaderlod [НЕ РАБОТАЕТ, отключено] [НЕ РАБОТАЕТ, отключено] <актёр|units> <min> <max> [minIM maxIM]   дистанции шейдерного LOD ('-' = не менять)\n"
            "  .farlod [НЕ РАБОТАЕТ, отключено] [НЕ РАБОТАЕТ, отключено] <актёр|units> <дистанция|off>   дальше дистанции — шейдер без костей (эксперимент)\n"
            "  .mem                адресное пространство процесса: сколько занято/свободно (для \"out of memory\")\n"
            "  .allocs             крупные выделения памяти игры: кто и сколько просил (с момента запуска)\n"
            "  .dup                искать одинаковые блоки в памяти игры (сколько лежит копиями)\n"
            "  .opens [reset]      сколько раз игра открывала одни и те же файлы\n"
            "  .content            нации и типы юнитов из content.lua модов\n"
            "  .content reload     перечитать content.lua (увидит следующая партия)\n"
            "  .mods               Lua-моды (modloader/mods/*/manifest.lua) и их статус\n"
            "  .lua reload         перезагрузить все Lua-моды\n"
            "  .natives            количество нативов\n"
            "  .crashtest [av]     отчёт о сбое вручную / настоящий сбой (пойманный) — проверка modloader\\crashes\n"
            "  .reload             перезагрузить модлоадер из свежей сборки (при инжекте через Cossacks3Loader.dll)\n"
            "  .unload             выгрузить модлоадер\n"
            "  .help               эта справка");
    }

    void RunCode(const std::string& code)
    {
        ScriptRunner::Queue({ Utf8ToAnsi(code) });
    }

    // ---------- эксперименты с LOD актёров движка (.actorlod / .impostor / .shaderlod) ----------
    // Нативы библиотеки актёров принимают var-параметры, C++-вызов их не умеет — поэтому Pascal через ScriptRunner.
    // Что означают поля — по именам нативов и по data/actors/ref/refobj.actor; в игре не проверено, для того и команды.

    // Имена актёров юнитов: файлы data/actors/units/*.actor (имя актёра = имя файла, actors.lib).
    std::vector<std::string> UnitActorNames()
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(fs::path(exe).parent_path() / L"data" / L"actors" / L"units", ec))
            if (e.is_regular_file() && e.path().extension() == ".actor")
                out.push_back(e.path().stem().string());
        std::sort(out.begin(), out.end());
        return out;
    }

    // Цель команды: имя одного актёра или "units" — все актёры юнитов. Вызовы Apply('имя'); по одному на строку.
    std::string ApplyCalls(const std::string& target)
    {
        std::string calls;
        if (target == "units")
            for (const std::string& n : UnitActorNames())
                calls += "Apply('" + n + "');\n";
        else
            calls = "Apply('" + target + "');\n";
        return calls;
    }

    // Число из аргумента команды -> выражение Pascal; "-" — не менять (оставить как есть).
    std::string NumOr(const std::string& arg, const char* keep)
    {
        char* end = nullptr;
        double v = strtod(arg.c_str(), &end);
        if (arg.empty() || end == arg.c_str() || *end)
            return keep;
        char buf[64];
        snprintf(buf, sizeof buf, "%.3f", v);
        return buf;
    }

    std::string Replace(std::string text, const std::string& from, const std::string& to)
    {
        for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
            text.replace(at, from.size(), to);
        return text;
    }

    const char* const kActorDump = R"PAS(
        var h : Integer = GetLibActorHandleByLibActorName('@NAME@');
        Log('[actorlod] @NAME@: handle=' + IntToStr(h));
        if (h <> 0) then
        begin
            var i, n : Integer;
            var en : Boolean;
            var cp : Integer;
            var cpm : Float;
            GetLibActorShaderLODListDataByHandle(h, en, cp, cpm);
            n := GetLibActorShaderLODListCountByHandle(h);
            Log('[actorlod] shader LOD list: entries=' + IntToStr(n) + ' enabled=' + BoolToStr(en) +
                ' childpooled=' + IntToStr(cp) + ' poolmax=' + FloatToStr(cpm));
            for i := 0 to n-1 do
            begin
                var sid, snb, sim : Integer;
                var mdim, nrim : Boolean;
                var mn, mx, mnim, mxim : Float;
                GetLibActorShaderLODDataByHandleByIndex(h, i, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
                Log('[actorlod]   entry ' + IntToStr(i) + ': shader=' + IntToStr(sid) + ' nobones=' + IntToStr(snb) +
                    ' im=' + IntToStr(sim) + ' dist=' + FloatToStr(mn) + '..' + FloatToStr(mx) +
                    ' distIM=' + FloatToStr(mnim) + '..' + FloatToStr(mxim) +
                    ' matDisableIM=' + BoolToStr(mdim) + ' noRenderIM=' + BoolToStr(nrim));
            end;
            n := GetLibActorLODActorCollectionCountByHandle(h);
            Log('[actorlod] LOD collections: ' + IntToStr(n));
            for i := 0 to n-1 do
            begin
                var k, m, sx, sy, tx, ty : Integer;
                m := GetLibActorLODActorCollectionCountLODByHandleByIndex(h, i);
                GetLibActorLODActorCollectionImposterSamplesPerAxisByHandleByIndex(h, i, sx, sy);
                GetLibActorLODActorCollectionImposterTextureSizeByHandleByIndex(h, i, tx, ty);
                Log('[actorlod]   collection ' + IntToStr(i) + ': impostored=' +
                    BoolToStr(GetLibActorLODActorCollectionImpostoredByHandleByIndex(h, i)) +
                    ' lods=' + IntToStr(m) + ' samples=' + IntToStr(sx) + 'x' + IntToStr(sy) +
                    ' texture=' + IntToStr(tx) + 'x' + IntToStr(ty));
                for k := 0 to m-1 do
                    Log('[actorlod]     lod ' + IntToStr(k) + ': dist ' +
                        FloatToStr(GetLibActorLODActorCollectionDistanceMinByHandleByIndex(h, i, k)) + '..' +
                        FloatToStr(GetLibActorLODActorCollectionDistanceMaxByHandleByIndex(h, i, k)));
            end;
        end;
    )PAS";

    const char* const kImpostor = R"PAS(
        procedure Apply(const nm : String);
        begin
            var h : Integer = GetLibActorHandleByLibActorName(nm);
            if (h = 0) then exit;
            var i, tx, ty : Integer;
            for i := 0 to GetLibActorLODActorCollectionCountByHandle(h)-1 do
            begin
                // Без imposter-текстуры (у юнитов она 0x0) включение роняет движок: чтение по нулевому указателю.
                GetLibActorLODActorCollectionImposterTextureSizeByHandleByIndex(h, i, tx, ty);
                if (tx > 0) and (ty > 0) then
                    SetLibActorLODActorCollectionImpostoredByHandleByIndex(h, i, @ON@)
                else
                    Log('[impostor] ' + nm + ': нет imposter-текстуры, пропущен');
            end;
        end;
        @CALLS@
        Log('[impostor] @ON@ -> @TARGET@');
    )PAS";

    const char* const kShaderLod = R"PAS(
        procedure Apply(const nm : String);
        begin
            var h : Integer = GetLibActorHandleByLibActorName(nm);
            if (h = 0) then exit;
            var i : Integer;
            for i := 0 to GetLibActorShaderLODListCountByHandle(h)-1 do
            begin
                var sid, snb, sim : Integer;
                var mdim, nrim : Boolean;
                var mn, mx, mnim, mxim : Float;
                GetLibActorShaderLODDataByHandleByIndex(h, i, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
                mn := @MIN@;
                mx := @MAX@;
                mnim := @MINIM@;
                mxim := @MAXIM@;
                SetLibActorShaderLODDataByHandleByIndex(h, i, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
            end;
        end;
        @CALLS@
        Log('[shaderlod] @TARGET@: dist @MIN@..@MAX@ distIM @MINIM@..@MAXIM@');
    )PAS";

    // Вторая запись шейдерного LOD: до D — как есть, дальше — шейдер без костей (ShaderIDNoBones актёра).
    // D = 2500 (максимум) возвращает исходное поведение: вторая запись остаётся, но её диапазон пуст.
    const char* const kFarLod = R"PAS(
        procedure Apply(const nm : String);
        begin
            var h : Integer = GetLibActorHandleByLibActorName(nm);
            if (h = 0) then exit;
            var n : Integer = GetLibActorShaderLODListCountByHandle(h);
            if (n < 1) then exit;
            var sid, snb, sim : Integer;
            var mdim, nrim : Boolean;
            var mn, mx, mnim, mxim : Float;
            if (n = 1) then
            begin
                GetLibActorShaderLODDataByHandleByIndex(h, 0, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
                if (snb < 0) then exit;
                LibActorShaderLODListAddByHandle(h);
                var s2, nb2, im2 : Integer;
                s2 := snb; nb2 := snb; im2 := sim;
                mn := 0; mx := 2500; mnim := 0; mxim := 2500;
                SetLibActorShaderLODDataByHandleByIndex(h, 1, s2, nb2, im2, mdim, nrim, mn, mx, mnim, mxim);
            end;
            GetLibActorShaderLODDataByHandleByIndex(h, 0, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
            mn := 0; mx := @D@; mnim := 0; mxim := @D@;
            SetLibActorShaderLODDataByHandleByIndex(h, 0, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
            GetLibActorShaderLODDataByHandleByIndex(h, 1, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
            mn := @D@; mx := 2500; mnim := @D@; mxim := 2500;
            SetLibActorShaderLODDataByHandleByIndex(h, 1, sid, snb, sim, mdim, nrim, mn, mx, mnim, mxim);
        end;
        @CALLS@
        Log('[farlod] @TARGET@: shader with bones up to @D@, no bones beyond');
    )PAS";

    std::vector<std::string> SplitWords(const std::string& s)
    {
        std::vector<std::string> out;
        size_t i = 0;
        while (i < s.size())
        {
            while (i < s.size() && s[i] == ' ')
                ++i;
            size_t j = i;
            while (j < s.size() && s[j] != ' ')
                ++j;
            if (j > i)
                out.push_back(s.substr(i, j - i));
            i = j;
        }
        return out;
    }

    // ОТКЛЮЧЕНО, НЕ РАБОТАЕТ: .impostor и .farlod роняют игру (ACCESS_VIOLATION в движке), .shaderlod ничего
    // не дал, .actorlod — только просмотр. Код оставлен как заметка о том, что уже пробовали; в репозиторий
    // не коммитится. Чтобы включить для отладки — kActorLodExperiments = true (и быть готовым к падению).
    constexpr bool kActorLodExperiments = false;

    void ActorLodCommand(const std::string& cmd, const std::string& arg)
    {
        if (!kActorLodExperiments)
        {
            Console::Print(".%s: отключено — не работает (роняет игру / не даёт эффекта)", cmd.c_str());
            return;
        }
        std::vector<std::string> w = SplitWords(arg);
        if (cmd == "actorlod")
        {
            if (w.empty())
            {
                Console::Print("Usage: .actorlod <имя актёра>   например: .actorlod musketeer18");
                return;
            }
            RunCode(Replace(kActorDump, "@NAME@", w[0]));
        }
        else if (cmd == "impostor")
        {
            if (w.size() < 2 || (w[1] != "on" && w[1] != "off"))
            {
                Console::Print("Usage: .impostor <актёр|units> on|off  — включить/выключить imposter-режим (спрайты вместо мешей)");
                return;
            }
            std::string code = Replace(kImpostor, "@ON@", w[1] == "on" ? "True" : "False");
            code = Replace(code, "@TARGET@", w[0]);
            RunCode(Replace(code, "@CALLS@", ApplyCalls(w[0])));
        }
        else if (cmd == "farlod")
        {
            if (w.size() < 2)
            {
                Console::Print("Usage: .farlod <актёр|units> <дистанция|off>  — дальше дистанции шейдер без костей");
                return;
            }
            std::string dist = w[1] == "off" ? "2500.000" : NumOr(w[1], "");
            if (dist.empty())
            {
                Console::Print(".farlod: дистанция должна быть числом или off");
                return;
            }
            std::string code = Replace(kFarLod, "@D@", dist);
            code = Replace(code, "@TARGET@", w[0]);
            RunCode(Replace(code, "@CALLS@", ApplyCalls(w[0])));
        }
        else // shaderlod
        {
            if (w.size() < 3)
            {
                Console::Print("Usage: .shaderlod <актёр|units> <mindist> <maxdist> [mindistIM maxdistIM]   ('-' = не менять)");
                return;
            }
            std::string code = Replace(kShaderLod, "@MIN@", NumOr(w[1], "mn"));
            code = Replace(code, "@MAX@", NumOr(w[2], "mx"));
            code = Replace(code, "@MINIM@", NumOr(w.size() > 3 ? w[3] : "-", "mnim"));
            code = Replace(code, "@MAXIM@", NumOr(w.size() > 4 ? w[4] : "-", "mxim"));
            code = Replace(code, "@TARGET@", w[0]);
            RunCode(Replace(code, "@CALLS@", ApplyCalls(w[0])));
        }
    }


    void OnLine(const std::string& raw)
    {
        std::string line = Trim(raw);
        if (line.empty())
            return;

        if (line[0] == '=')
        {
            LuaHost::RunConsole(line.substr(1));
            return;
        }

        if (line[0] == '.')
        {
            std::string cmd = line.substr(1), arg;
            if (size_t sp = cmd.find(' '); sp != std::string::npos)
            {
                arg = Trim(cmd.substr(sp + 1));
                cmd = cmd.substr(0, sp);
            }

            if (cmd == "help")
                Help();
            else if (cmd == "find")
                Find(arg);
            else if (cmd == "fps")
            {
                if (arg == "on" || arg == "off")
                {
                    FrameStats::SetAutoReport(arg == "on");
                    Console::Print("fps auto report: %s", arg.c_str());
                }
                else
                    FrameStats::Report(arg.empty() ? 5.0 : atof(arg.c_str()));
            }
            else if (cmd == "prof")
            {
                if (DWORD tid = ScriptRunner::GameThreadId())
                    Profiler::Start(tid, arg.empty() ? 10 : atoi(arg.c_str()));
                else
                    Console::Print("Game thread unknown yet");
            }
            else if (cmd == "state")
            {
                std::string name = arg;
                int lines = 20;
                if (size_t sp = arg.find(' '); sp != std::string::npos)
                {
                    name = arg.substr(0, sp);
                    lines = atoi(arg.c_str() + sp + 1);
                }
                ScriptRunner::RunOnGameThread([name, lines] { Engine::DumpState(name, lines); });
            }
            else if (cmd == "hook")
            {
                bool atEnd = arg.size() > 4 && arg.compare(arg.size() - 4, 4, " end") == 0;
                std::string state = atEnd ? Trim(arg.substr(0, arg.size() - 4)) : arg;
                if (state.empty())
                    Console::Print("Usage: .hook <GuiState> [end]");
                else
                    Events::HookGuiState(state, atEnd);
            }
            else if (cmd == "modcheck")
                ModCheck::Print();
            else if (cmd == "events")
                Events::PrintStats();
            else if (cmd == "scripts")
                ScriptRunner::PrintStats();
            else if (cmd == "patches")
                ScriptPatch::PrintReport();
            else if (cmd == "checksum")
                Checksum::Print();
            else if (cmd == "mods")
                LuaHost::PrintMods();
            else if (cmd == "content")
            {
                if (arg == "reload")
                {
                    // Правка юнита или нации больше не требует перезапуска игры:
                    // это был последний рестарт, оставшийся в цикле разработки —
                    // моды и страницы перечитываются на ходу давно.
                    int files = Assets::ReloadContent();
                    Console::Print("content: перечитан, затронуто файлов игры: %d. "
                                   "Изменения увидит СЛЕДУЮЩАЯ партия — текущая построена "
                                   "по старым описаниям.", files);
                }
                else
                    Content::Print();
            }
            else if (cmd == "assets")
                Assets::Print();
            else if (cmd == "mem")
                MemMap::Print();
            else if (cmd == "allocs")
                MemMap::PrintAllocs();
            else if (cmd == "dup")
                MemMap::PrintDuplicates();
            else if (cmd == "opens")
                Assets::PrintOpens(arg == "reset");
            else if (cmd == "actorlod" || cmd == "impostor" || cmd == "shaderlod" || cmd == "farlod")
                ActorLodCommand(cmd, arg);
            else if (cmd == "lod")
            {
                if (arg.empty())
                {
                    Console::Print("lod: units = %d%% (10..100; .lod <процент> — сменить на ходу)", Assets::LodPercent());
                    Console::Print("%s", Assets::TextureStatus().c_str());
                }
                else
                {
                    int pct = atoi(arg.c_str());
                    // Подмена путей и перезагрузка библиотеки — в потоке игры: движок в это время не должен читать файлы.
                    ScriptRunner::RunOnGameThread([pct] {
                        Assets::SetLod(pct);
                        RunCode("ResourceLODActorLibraryFullReload;");
                        Console::Print("lod: units = %d%%, библиотека моделей перечитывается", Assets::LodPercent());
                    });
                }
            }
            else if (cmd == "crashtest")
            {
                CrashHandler::Scope scope("консоль: .crashtest " + arg);
                if (arg == "av")
                {
                    TriggerAccessViolation();
                    Console::Print("crashtest: access violation raised and caught — see modloader\\crashes");
                }
                else
                    Console::Print("crashtest: report written to %s", CrashHandler::ReportNow("ручной отчёт (.crashtest)").c_str());
            }
            else if (cmd == "web")
            {
                if (arg.empty() || arg == "status")
                    Console::Print("web: %s", WebUi::Status().c_str());
                else if (arg == "close")
                    WebUi::RequestClose();
                else if (arg == "reload")
                    WebUi::RequestReload();
                else
                    WebUi::RequestOpen(arg);
            }
            else if (cmd == "lua")
            {
                if (arg == "reload")
                    LuaHost::Reload();
                else
                    Console::Print("Usage: .lua reload");
            }
            else if (cmd == "natives")
                Console::Print("%zu natives", GameApi::Natives().size());
            else if ((cmd == "unload" || cmd == "reload") && WebUi::Running())
            {
                // CEF нельзя поднять второй раз в том же процессе, а новая сборка модлоадера попробует —
                // и уронит игру. Поэтому после запуска браузера выгрузка закрыта.
                Console::Print(".%s is not available after the browser (CEF) was started: restart the game.\n"
                               "  Lua mods: .lua reload    pages: saved files reload by themselves (dev.txt), or .web reload",
                               cmd.c_str());
            }
            else if (cmd == "unload")
                g_exit = DevConsole::ExitRequest::Unload;
            else if (cmd == "reload")
            {
                if (GetModuleHandleW(L"Cossacks3Loader.dll"))
                    g_exit = DevConsole::ExitRequest::Reload;
                else
                    Console::Print(".reload works only when injected via Cossacks3Loader.dll");
            }
            else
                Console::Print("Unknown command .%s, see .help", cmd.c_str());
            return;
        }

        if (line[0] == '/')
        {
            std::string text = Utf8ToAnsi(line.substr(1));
            std::string escaped;
            for (char c : text)
                escaped += c == '\'' ? std::string("''") : std::string(1, c);
            ScriptRunner::Queue({
                "var modloaderCmd : String = '" + escaped + "';",
                "_misc_ProcessMessage(modloaderCmd);",
            });
            return;
        }

        if (line[0] == '?')
        {
            const char* conv = nullptr;
            size_t skip = 1;
            if (line.size() > 1 && line[1] == 'i') conv = "IntToStr", skip = 2;
            else if (line.size() > 1 && line[1] == 'f') conv = "FloatToStr", skip = 2;
            else if (line.size() > 1 && line[1] == 'b') conv = "BoolToStr", skip = 2;

            std::string expr = Trim(line.substr(skip));
            if (!expr.empty() && expr.back() == ';')
                expr.pop_back();
            RunCode(conv ? "Log('= ' + " + std::string(conv) + "(" + expr + "));" : "Log('= ' + (" + expr + "));");
            return;
        }

        RunCode(line);
    }

    // Похоже на вывод нашей же консоли: "[15:17:11] [INFO] ..." или строки результатов .find.
    bool LooksLikeLogOutput(const std::string& line)
    {
        bool timestamp = line.size() >= 10 && line[0] == '[' && isdigit(static_cast<unsigned char>(line[1])) &&
                         line[3] == ':' && line[6] == ':' && line[9] == ']';
        return timestamp || line.rfind("  native ", 0) == 0 || line.rfind("  script ", 0) == 0;
    }

    void OnLines(const std::vector<std::string>& lines)
    {
        std::vector<std::string> nonEmpty;
        for (const auto& l : lines)
            if (!Trim(l).empty())
                nonEmpty.push_back(l);

        if (nonEmpty.size() <= 1)
        {
            if (!nonEmpty.empty())
                OnLine(nonEmpty[0]);
            return;
        }

        // Вставка нескольких строк.
        size_t logLike = std::count_if(nonEmpty.begin(), nonEmpty.end(), LooksLikeLogOutput);
        if (logLike > 0)
        {
            LOG_WARN("Pasted %zu lines that look like console output — ignored", nonEmpty.size());
            return;
        }

        // Есть команды консоли (. ? /) — это список команд, выполняем по одной.
        bool hasCommands = std::any_of(nonEmpty.begin(), nonEmpty.end(), [](const std::string& l) {
            char c = Trim(l)[0];
            return c == '.' || c == '?' || c == '/' || c == '=';
        });
        if (hasCommands)
        {
            for (const auto& l : nonEmpty)
            {
                Console::Print("> %s", Trim(l).c_str());
                OnLine(l);
            }
            return;
        }
        LOG_INFO("Pasted %zu lines — running as one script block", nonEmpty.size());
        std::vector<std::string> code;
        for (const auto& l : lines)
            code.push_back(Utf8ToAnsi(l));
        ScriptRunner::Queue(std::move(code));
    }
}

void DevConsole::Start()
{
    Console::StartInput(OnLines);
    LOG_INFO("Dev console ready — type .help");
}

void DevConsole::Stop()
{
    Console::StopInput();
}

DevConsole::ExitRequest DevConsole::GetExitRequest()
{
    return g_exit;
}

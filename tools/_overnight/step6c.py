import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))

open('SafeRun.h', 'w', encoding='utf-8', newline='').write('''#pragma once

#include <exception>
#include <string>

// Выполнить функцию так, чтобы исключение не пролетело в вызывающего. Нужно там, где вызывающий — не наш код:
// оконная процедура игры, насос заданий главного потока. Раньше исключение из задания проходило мимо сброса флага
// "насос занят", и очередь заданий навсегда замолкала (ScriptRunner::Pump). true — без исключения.
// Исключения SEH (нарушение доступа) сюда не попадают: их ловят места, где они возможны (ExecuteStateRaw, NativeCall).
template <class Fn>
inline bool RunGuarded(Fn&& fn, std::string* error = nullptr)
{
    try
    {
        fn();
        return true;
    }
    catch (const std::exception& e)
    {
        if (error)
            *error = e.what();
    }
    catch (...)
    {
        // В том числе исключение Lua, собранного как C++ (luaL_error вне lua_pcall).
        if (error)
            *error = "unknown exception";
    }
    return false;
}
'''.replace('\n', '\r\n'))

patch('ScriptRunner.cpp', '#include "Text.h"\n', '#include "SafeRun.h"\n#include "Text.h"\n')
patch('ScriptRunner.cpp', '''        g_running = true;
        for (const auto& job : batch)
        {
            if (job.fn)
                job.fn();
            else
                Execute(job.lines);
        }
        g_running = false;
    }''', '''        // Флаг сбрасывается деструктором, а исключение задания ловится на месте: иначе одно упавшее задание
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
    }''')
print('ok')

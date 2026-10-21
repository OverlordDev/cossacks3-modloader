#pragma once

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

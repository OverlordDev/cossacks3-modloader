// Подставной Console.h для проверок вне игры (в игре — core/Console.h).
#pragma once
#include <cstdarg>
#include <cstdio>

namespace Console
{
    inline void Note(const char* fmt, ...)
    {
        va_list a;
        va_start(a, fmt);
        std::printf("  [note] ");
        std::vprintf(fmt, a);
        std::printf("\n");
        va_end(a);
    }
}

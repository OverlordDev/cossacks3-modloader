// Подставной Console.h: журнал аудио-ядра в стандартный вывод (в игре — core/Console.h).
#pragma once
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

namespace Console
{
    inline bool Dev() { return std::getenv("AUDIO_TEST_VERBOSE") != nullptr; }
    inline void Dev(const char* fmt, ...)
    {
        va_list a;
        va_start(a, fmt);
        std::printf("  [dev] ");
        std::vprintf(fmt, a);
        std::printf("\n");
        va_end(a);
    }
    inline void Info(const char* fmt, ...)
    {
        va_list a;
        va_start(a, fmt);
        std::printf("  [info] ");
        std::vprintf(fmt, a);
        std::printf("\n");
        va_end(a);
    }
}
#define LOG_INFO(...)  Console::Info(__VA_ARGS__)
#define LOG_WARN(...)  Console::Info(__VA_ARGS__)
#define LOG_ERROR(...) Console::Info(__VA_ARGS__)
#define LOG_DEV(...)   do { if (Console::Dev()) Console::Dev(__VA_ARGS__); } while (0)

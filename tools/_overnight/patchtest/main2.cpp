#include "pch.h"
#include "Console.h"
#include "ScriptPatch.h"
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <sstream>
namespace Console
{
    static void Out(const char* tag, const char* fmt, va_list ap) { std::printf("[%s] ", tag); std::vprintf(fmt, ap); std::printf("\n"); }
    void Info(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("info", fmt, ap); va_end(ap); }
    void Warn(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("WARN", fmt, ap); va_end(ap); }
    void Error(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("ERROR", fmt, ap); va_end(ap); }
    void Print(const char* fmt, ...) { va_list ap; va_start(ap, fmt); std::vprintf(fmt, ap); std::printf("\n"); va_end(ap); }
    void Note(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("note", fmt, ap); va_end(ap); }
    bool Dev() { return false; }
    void Dev(const char*, ...) {}
}
// patchtest2 <game> : применяет встроенные патчи к настоящим скриптам игры и печатает вставки
int main(int argc, char** argv)
{
    std::string game = argc > 1 ? argv[1] : "";
    const char* keys[] = { "data\\scripts\\lib\\miscext2.script", "data\\scripts\\lib\\unit.script" };
    for (const char* key : keys)
    {
        std::ifstream in(game + "\\" + key, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        std::string text = ss.str();
        std::string builtin = ScriptPatch::Builtin(key);
        int n = ScriptPatch::Apply(text, builtin, std::string("modloader/") + key);
        std::printf("%s: applied=%d failed=%d size=%zu\n", key, n, ScriptPatch::FailedBlocks(), text.size());
        size_t p = text.find("ML:");
        int shown = 0;
        while (p != std::string::npos && shown < 3)
        {
            size_t a = text.rfind("\n", p), b = text.find("\n", p);
            std::printf("  | %s\n", text.substr(a + 1, b - a - 2).c_str());
            p = text.find("ML:", b);
            ++shown;
        }
    }
    return 0;
}

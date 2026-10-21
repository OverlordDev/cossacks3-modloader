#include "pch.h"
#include "Console.h"
#include "ScriptPatch.h"
#include <cstdarg>
#include <cstdio>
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
int main()
{
    const std::string unitKey = "data\\scripts\\lib\\unit.script";
    const std::string globalKey = "data\\scripts\\dmscript.global";
    std::string text = "function _unit_AddOrder(a : Integer) : Pointer;\r\nbegin\r\n  x := 1;\r\nend;\r\n";
    // 1. хороший блок + плохая функция + плохой @find (мод)
    int n = ScriptPatch::Apply(text, "@begin _unit_AddOrder\r\n  Log('hi');\r\n@begin _no_such_fn\r\n  Log('x');\r\n@find\r\n   gpointer_register0 = Pointer\r\n@with\r\n   y\r\n", "mymod/" + unitKey);
    std::printf("applied=%d failed(thread)=%d\n", n, ScriptPatch::FailedBlocks());
    ScriptPatch::OnFileBuilt(unitKey, false, ScriptPatch::FailedBlocks(), 0);
    // 2. встроенный, не ложится (в тексте нет gpointer_register0)
    int before = ScriptPatch::FailedBlocks(), beforeB = ScriptPatch::FailedBlocks(true);
    ScriptPatch::Apply(text, ScriptPatch::Builtin(globalKey), "modloader/" + globalKey);
    ScriptPatch::OnFileBuilt(globalKey, true, ScriptPatch::FailedBlocks() - before, ScriptPatch::FailedBlocks(true) - beforeB);
    // 2b. то же при перестройке кеша: про файл уже сказано, второй раз сообщения о версии быть не должно
    before = ScriptPatch::FailedBlocks(), beforeB = ScriptPatch::FailedBlocks(true);
    ScriptPatch::Apply(text, ScriptPatch::Builtin(globalKey), "modloader/" + globalKey);
    ScriptPatch::OnFileBuilt(globalKey, true, ScriptPatch::FailedBlocks() - before, ScriptPatch::FailedBlocks(true) - beforeB);
    // 3. чистый встроенный файл: сборка запоминается
    ScriptPatch::OnFileBuilt("data\\scripts\\dmscript.source", true, 0, 0);
    // 4. из content.lua
    ScriptPatch::Apply(text, "@@ generated from content.lua\r\n@find\r\nobjprop.id := id;\r\n@with\r\nz\r\n", "nation_mod/" + unitKey);
    // 5. повтор — не должен плодить копии
    ScriptPatch::Apply(text, "@begin _no_such_fn\r\n  Log('x');\r\n", "mymod/" + unitKey);
    ScriptPatch::PrintReport();
    std::printf("Failures()=%zu\n", ScriptPatch::Failures().size());
    return 0;
}

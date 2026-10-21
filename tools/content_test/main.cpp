// Стенд для Content::Generate без игры: читает файлы игры с диска, прогоняет content.lua модов и записывает
// всё, что модлоадер создал бы, — сгенерированные файлы и патчи, применённые к базовым текстам (тем же
// ScriptPatch::Apply, что и в игре). Так видно результат целиком, без запуска игры.
//
//   content_test <папка игры> <папка вывода> <папка мода> [ещё папки модов...]
//
// Сборка и запуск: tools/content_test/run.bat "<игра>" <вывод> <мод>
#include "pch.h"
#include "Console.h"
#include "Content.h"
#include "Hooks.h"
#include "NativeCall.h"
#include "ScriptPatch.h"

#include <fstream>
#include <map>
#include <sstream>

#include <cstdarg>
#include <cstdio>

// ---- заглушки того, что в модлоадере живёт в игре ----
namespace Console
{
    static void Out(const char* tag, const char* fmt, va_list ap)
    {
        std::printf("[%s] ", tag);
        std::vprintf(fmt, ap);
        std::printf("\n");
    }
    void Info(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("info", fmt, ap); va_end(ap); }
    void Warn(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("WARN", fmt, ap); va_end(ap); }
    void Error(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("ERROR", fmt, ap); va_end(ap); }
    void Print(const char* fmt, ...) { va_list ap; va_start(ap, fmt); std::vprintf(fmt, ap); std::printf("\n"); va_end(ap); }
    void Note(const char* fmt, ...) { va_list ap; va_start(ap, fmt); Out("note", fmt, ap); va_end(ap); }
    bool Dev() { return false; }
    void Dev(const char*, ...) {}
}
namespace Hooks
{
    bool CreateRaw(const char*, void*, void*, void**) { return true; }
}
namespace NativeCall
{
    const Signature* Find(const std::string&) { return nullptr; }
    bool Invoke(const Signature&, const std::vector<Value>&, Value*, std::string*, std::vector<Value>*) { return false; }
}
namespace fs = std::filesystem;

static std::string ReadAll(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void WriteAll(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(s.data(), static_cast<std::streamsize>(s.size()));
}

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::printf("usage: content_test <game dir> <out dir> <mod dir> [mod dir...]\n");
        return 2;
    }
    fs::path game = argv[1], out = argv[2];
    std::vector<Content::ModDir> mods;
    for (int i = 3; i < argc; ++i)
        mods.push_back({ fs::path(argv[i]).filename().string(), fs::path(argv[i]) });

    // Файлы, которые мод уже сгенерировал, при повторном чтении базы не подмешиваем — как и в игре (Generate
    // читает игру и assets/ мода, а не собственные результаты).
    auto readBase = [&](const std::string& key) {
        std::string k = key;
        for (char& c : k)
            if (c == '\\')
                c = '/';
        return ReadAll(game / k);
    };
    auto listDir = [&](const std::string& key) {
        std::vector<std::string> names;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(game / key, ec))
            if (e.is_regular_file())
                names.push_back(e.path().filename().string());
        return names;
    };

    Content::Result r = Content::Generate(mods, readBase, listDir);
    std::printf("\n=== %zu file(s), %zu patch(es), %zu link(s)\n", r.files.size(), r.patches.size(), r.links.size());
    for (const Content::File& f : r.files)
    {
        std::string k = f.key;
        for (char& c : k)
            if (c == '\\')
                c = '/';
        WriteAll(out / "files" / k, f.text);
        std::printf("  file  %-70s %8zu bytes  (%s)\n", f.key.c_str(), f.text.size(), f.mod.c_str());
    }

    // Патчи -> итоговые тексты: последовательно, как Assets::Build.
    std::map<std::string, std::string> patched;
    for (const Content::Patch& p : r.patches)
    {
        auto it = patched.find(p.key);
        if (it == patched.end())
            it = patched.emplace(p.key, readBase(p.key)).first;
        int applied = ScriptPatch::Apply(it->second, p.text, p.mod + "/" + p.key);
        std::printf("  patch %-60s applied %d block(s)\n", p.key.c_str(), applied);
    }
    for (auto& [key, text] : patched)
    {
        std::string k = key;
        for (char& c : k)
            if (c == '\\')
                c = '/';
        WriteAll(out / "patched" / k, text);
    }
    return 0;
}

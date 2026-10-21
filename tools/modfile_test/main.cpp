// Проверки core/ModFile.cpp (Lua mod.read) вне игры: чтение внутри папки мода и отказ на всех путях наружу.
// Запуск: python tools/modfile_test/run.py (Visual Studio; игра не нужна). Junction создаётся через mklink /J.
#include "pch.h"
#include "ModFile.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void Write(const fs::path& p, const std::string& data)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << data;
}

static bool Reads(const fs::path& dir, const std::string& rel, std::string* out = nullptr, std::string* err = nullptr)
{
    std::string o, e;
    bool ok = ModFile::Read(dir, rel, &o, &e);
    if (out) *out = o;
    if (err) *err = e;
    return ok;
}

int main(int argc, char** argv)
{
    fs::path root = fs::path(argc > 1 ? argv[1] : ".") / "modfile_case";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::path mod = root / "mod", outside = root / "outside";
    Write(mod / "locale" / "ru.json", std::string("\xEF\xBB\xBF{\"a\":\"\xD0\xBF\xD1\x80\"}\0tail", 21));
    Write(mod / "locale" / fs::path(L"\x0440\x0443.json"), "{}");
    Write(mod / "plain.txt", "hello");
    Write(mod / "big.bin", std::string(ModFile::kMaxBytes + 1, 'x'));
    Write(mod / "exact.bin", std::string(ModFile::kMaxBytes, 'y'));
    Write(root / "secret.txt", "SECRET");
    Write(outside / "secret.txt", "OUTSIDE");
    Write(root / "mod_evil" / "x.txt", "NEIGHBOUR");

    std::string out, err;
    // Обычное чтение
    CHECK(Reads(mod, "plain.txt", &out) && out == "hello");
    CHECK(Reads(mod, "locale/ru.json", &out) && out.size() == 21 && out[0] == '\xEF');   // сырые байты, BOM и NUL на месте
    CHECK(Reads(mod, "locale\\ru.json"));
    CHECK(Reads(mod, "LOCALE/RU.JSON"));                                                // регистр Windows не различает
    CHECK(Reads(mod, "./plain.txt"));
    CHECK(Reads(mod, std::string("locale/") + "\xD1\x80\xD1\x83.json"));                // кириллица в имени
    CHECK(Reads(mod, "exact.bin", &out) && out.size() == ModFile::kMaxBytes);            // ровно 1 МБ можно

    // Отказы формы пути
    for (const char* bad : { "", "..", "../secret.txt", "..\\secret.txt", "locale/../../secret.txt", "locale\\..\\..\\secret.txt",
                              "locale/..", "/plain.txt", "\\plain.txt", "\\\\server\\share\\x", "C:\\Windows\\win.ini",
                              "C:plain.txt", "plain.txt:stream", "plain.txt::$DATA", "...", ".. ", "locale/.../x", "a<b", "a|b", "a?b", "a*b",
                              "\\\\?\\C:\\Windows\\win.ini", "\\\\.\\C:\\Windows\\win.ini" })
    {
        bool ok = Reads(mod, bad, &out, &err);
        CHECK(!ok);
        if (ok) std::printf("  пропущено: %s\n", bad);
    }
    CHECK(!Reads(mod, std::string("plain.txt\0x", 11)));                                 // NUL внутри

    // Файл есть, но читать нельзя
    CHECK(!Reads(mod, "locale"));                                                       // каталог
    CHECK(!Reads(mod, "locale/"));
    CHECK(!Reads(mod, "nope.txt"));
    CHECK(!Reads(mod, "big.bin", &out, &err) && err.find("1 MB") != std::string::npos); // 1 МБ + 1 байт
    CHECK(!Reads(mod, "CON"));                                                          // устройства Windows
    CHECK(!Reads(mod, "NUL"));
    CHECK(!Reads(mod, "locale/aux"));
    // Соседняя папка с общим префиксом имени
    CHECK(!Reads(mod, "../mod_evil/x.txt"));

    // Junction внутри мода, ведущий наружу: "link/secret.txt" -> outside/secret.txt
    std::string cmd = "cmd /c mklink /J \"" + (mod / "link").string() + "\" \"" + outside.string() + "\" >nul 2>nul";
    bool junction = std::system(cmd.c_str()) == 0 && fs::exists(mod / "link" / "secret.txt");
    if (junction)
    {
        CHECK(!Reads(mod, "link/secret.txt", &out, &err) && err.find("outside") != std::string::npos);
        CHECK(!Reads(mod, "link\\secret.txt"));
    }
    else
        std::printf("  junction создать не удалось - проверка пропущена\n");
    CHECK(junction);   // если вдруг среда не даёт junction, это должно быть видно, а не тихо зелёным

    // Символическая ссылка на файл снаружи (нужны права/режим разработчика; без них пропускаем)
    std::error_code sec;
    fs::create_symlink(root / "secret.txt", mod / "sym.txt", sec);
    if (!sec)
        CHECK(!Reads(mod, "sym.txt"));
    else
        std::printf("  symlink создать не удалось (%s) - проверка пропущена\n", sec.message().c_str());

    // Сама папка мода — junction (так бывает при разработке): внутри неё читать можно, наружу - нельзя
    std::string cmd2 = "cmd /c mklink /J \"" + (root / "modlink").string() + "\" \"" + mod.string() + "\" >nul 2>nul";
    if (std::system(cmd2.c_str()) == 0 && fs::exists(root / "modlink"))
    {
        CHECK(Reads(root / "modlink", "plain.txt", &out) && out == "hello");
        CHECK(!Reads(root / "modlink", "../secret.txt"));
    }

    // Папки мода нет
    CHECK(!Reads(root / "ghost", "plain.txt"));

    std::printf("modfile_test: %d passed, %d failed\n", g_pass, g_fail);
    // Убираем: junction удаляем отдельно (remove_all не должен пойти по ссылке в чужие файлы)
    fs::remove(mod / "link", ec);
    fs::remove(root / "modlink", ec);
    fs::remove_all(root, ec);
    return g_fail ? 1 : 0;
}

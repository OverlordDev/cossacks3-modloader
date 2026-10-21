#pragma once

#include <filesystem>
#include <string>

// Безопасное чтение файла из папки мода (Lua: mod.read). Мод не должен достать ничего за пределами своей папки:
// ни "..", ни диска, ни абсолютного пути, ни обхода через символическую ссылку или junction внутри папки.
namespace ModFile
{
    constexpr size_t kMaxBytes = 1u << 20; // больше 1 МБ не читаем (локализация, таблицы — не ресурсы)

    // Путь относительно папки мода, как его пишет автор мода: "locale/ru.json". Отклоняются: пустой, с NUL,
    // абсолютный (начинается с / или \, либо содержит ':' — диск, поток NTFS, "\?\"), с компонентом "..",
    // с символами <>"|?*, длиннее 260 знаков. true — форма допустима (дальше Read проверит сам файл).
    bool ValidRelative(const std::string& rel, std::string* error = nullptr);

    // Читает файл rel внутри modDir. Проверка идёт по ОТКРЫТОМУ файлу: итоговый путь дескриптора
    // (GetFinalPathNameByHandle, с разворотом symlink/junction) обязан лежать внутри итогового пути modDir —
    // между проверкой и чтением файл подменить нельзя. Только обычный файл на диске до kMaxBytes.
    // false — *error: причина (одна строка, без путей игрока).
    bool Read(const std::filesystem::path& modDir, const std::string& rel, std::string* out, std::string* error);
}

#pragma once

// Безопасная распаковка zip для ModHub (miniz). Архив пришёл из интернета, поэтому ему не верим:
//   * имена нормализуются и проверяются (абсолютные пути, «..», диски и потоки NTFS «a:b», служебные имена
//     Windows CON/NUL/COM1, управляющие символы, повтор имени без учёта регистра);
//   * символьные ссылки отвергаются;
//   * исполняемое запрещено: .exe .dll .bat .cmd .ps1 .vbs .scr .msi .lnk и родственники — мод состоит из
//     Lua, данных и страниц, нативного кода в нём быть не может;
//   * ограничены число файлов, размер каждого, общий размер и степень сжатия (защита от zip-бомбы);
//   * единственная корневая папка (как у архивов GitHub «owner-repo-sha/») снимается.
// Распаковка идёт в указанную папку; чистить её после неудачи — дело вызывающего.
#include <cstdint>
#include <string>
#include <vector>

namespace Zip
{
    struct Limits
    {
        int maxEntries = 6000;
        int64_t maxArchiveBytes = 300LL << 20;
        int64_t maxFileBytes = 256LL << 20;
        int64_t maxTotalBytes = 1024LL << 20;
        double maxRatio = 200.0; // для файлов крупнее 1 МБ
    };

    struct Result
    {
        bool ok = false;
        std::string error;
        int files = 0;
        int64_t bytes = 0;
        std::string stripped;             // какая корневая папка снята ("" — не снималась)
        std::vector<std::string> names;   // записанные файлы, пути относительно папки назначения, '/'
    };

    Result Extract(const std::wstring& zipPath, const std::wstring& destDir, const Limits& limits = {});

    // Для тестов и проверок: разрешено ли имя файла в архиве (why — причина отказа).
    bool IsSafeName(const std::string& name, std::string* why);
    bool ExtensionBlocked(const std::string& name);
}

#include "pch.h"
#include "ModFile.h"

#include <cwctype>
#include <vector>

namespace
{
    // Итоговый путь открытого дескриптора ("\\?\C:\...") в нижнем регистре, без префикса "\\?\"; пусто — не вышло.
    std::wstring FinalPath(HANDLE h)
    {
        std::vector<wchar_t> buf(1024);
        DWORD n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n >= buf.size())
        {
            buf.resize(n + 1);
            n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        }
        if (n == 0 || n >= buf.size())
            return {};
        std::wstring s(buf.data(), n);
        if (s.rfind(L"\\\\?\\UNC\\", 0) == 0)
            s = L"\\\\" + s.substr(8);
        else if (s.rfind(L"\\\\?\\", 0) == 0)
            s = s.substr(4);
        for (wchar_t& c : s)
            c = static_cast<wchar_t>(towlower(c));
        return s;
    }

    HANDLE OpenForRead(const std::filesystem::path& p, bool directory)
    {
        return CreateFileW(p.c_str(), directory ? FILE_LIST_DIRECTORY : GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, nullptr);
    }
}

bool ModFile::ValidRelative(const std::string& rel, std::string* error)
{
    auto fail = [&](const char* why) {
        if (error)
            *error = why;
        return false;
    };
    if (rel.empty())
        return fail("empty path");
    if (rel.size() > 260)
        return fail("path is too long");
    if (rel[0] == '/' || rel[0] == '\\')
        return fail("absolute paths are not allowed");
    for (unsigned char c : rel)
    {
        if (c == 0)
            return fail("invalid character in path");
        if (c == ':')
            return fail("':' is not allowed in a path (drives and streams)");
        if (c < 0x20 || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*')
            return fail("invalid character in path");
    }
    // Компоненты: ".." нельзя. Windows отбрасывает хвостовые точки и пробелы в имени компонента, поэтому "..." и ".. "
    // тоже стали бы ".." — отвергаем всё, что состоит только из точек и пробелов (кроме одиночной ".").
    size_t pos = 0;
    while (pos <= rel.size())
    {
        size_t end = rel.find_first_of("/\\", pos);
        if (end == std::string::npos)
            end = rel.size();
        std::string part = rel.substr(pos, end - pos);
        if (!part.empty() && part != "." && part.find_first_not_of(". ") == std::string::npos)
            return fail("'..' is not allowed in a path");
        pos = end + 1;
    }
    return true;
}

bool ModFile::Read(const std::filesystem::path& modDir, const std::string& rel, std::string* out, std::string* error)
{
    auto fail = [&](const char* why) {
        if (error)
            *error = why;
        return false;
    };
    if (!ValidRelative(rel, error))
        return false;

    HANDLE dir = OpenForRead(modDir, true);
    if (dir == INVALID_HANDLE_VALUE)
        return fail("mod folder is not available");
    std::wstring base = FinalPath(dir);
    CloseHandle(dir);
    if (base.empty())
        return fail("cannot resolve the mod folder");
    if (base.back() != L'\\')
        base += L'\\';

    std::filesystem::path full = modDir / std::filesystem::path(std::u8string(rel.begin(), rel.end()));
    HANDLE h = OpenForRead(full, false);
    if (h == INVALID_HANDLE_VALUE)
        return fail("file not found");
    struct Closer { HANDLE h; ~Closer() { CloseHandle(h); } } closer{ h };

    if (GetFileType(h) != FILE_TYPE_DISK)
        return fail("not a regular file");
    std::wstring finalPath = FinalPath(h);
    if (finalPath.empty() || finalPath.rfind(base, 0) != 0)
        return fail("path leads outside the mod folder");
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return fail("not a regular file");
    if (info.nFileSizeHigh != 0 || info.nFileSizeLow > kMaxBytes)
        return fail("file is larger than 1 MB");

    std::string data(info.nFileSizeLow, '\0');
    size_t done = 0;
    while (done < data.size())
    {
        DWORD got = 0;
        if (!ReadFile(h, &data[done], static_cast<DWORD>(data.size() - done), &got, nullptr) || got == 0)
            break;
        done += got;
    }
    data.resize(done);
    *out = std::move(data);
    return true;
}

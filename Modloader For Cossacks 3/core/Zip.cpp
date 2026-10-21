#include "pch.h"
#include "Zip.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>

#include "miniz/miniz.h"

namespace fs = std::filesystem;

namespace Zip
{
    namespace
    {
        std::string LowerAscii(std::string s)
        {
            for (char& c : s)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return s;
        }

        std::vector<std::string> SplitPath(const std::string& p)
        {
            std::vector<std::string> parts;
            size_t from = 0;
            while (from <= p.size())
            {
                size_t to = p.find('/', from);
                if (to == std::string::npos)
                    to = p.size();
                parts.push_back(p.substr(from, to - from));
                from = to + 1;
            }
            return parts;
        }

        bool ReservedDeviceName(const std::string& segment)
        {
            // CON, PRN, AUX, NUL, COM1-9, LPT1-9 — с любым расширением и в любом регистре
            std::string s = LowerAscii(segment);
            size_t dot = s.find('.');
            if (dot != std::string::npos)
                s.resize(dot);
            while (!s.empty() && s.back() == ' ')
                s.pop_back();
            if (s == "con" || s == "prn" || s == "aux" || s == "nul" || s == "conin$" || s == "conout$")
                return true;
            if (s.size() == 4 && (s.compare(0, 3, "com") == 0 || s.compare(0, 3, "lpt") == 0) && s[3] >= '1' && s[3] <= '9')
                return true;
            return false;
        }

        size_t ReadCb(void* opaque, mz_uint64 offset, void* buf, size_t n)
        {
            FILE* f = static_cast<FILE*>(opaque);
            if (_fseeki64(f, static_cast<__int64>(offset), SEEK_SET) != 0)
                return 0;
            return fread(buf, 1, n, f);
        }

        struct WriteCtx
        {
            FILE* f = nullptr;
            int64_t written = 0;
            int64_t limit = 0;
            bool overflow = false;
        };

        size_t WriteCb(void* opaque, mz_uint64, const void* buf, size_t n)
        {
            WriteCtx* c = static_cast<WriteCtx*>(opaque);
            if (c->written + static_cast<int64_t>(n) > c->limit)
            {
                c->overflow = true;
                return 0;
            }
            size_t w = fwrite(buf, 1, n, c->f);
            c->written += static_cast<int64_t>(w);
            return w;
        }

        struct Entry
        {
            mz_uint index = 0;
            std::string name;      // нормализованное имя (с '/')
            bool dir = false;
            int64_t size = 0, packed = 0;
        };
    }

    bool ExtensionBlocked(const std::string& name)
    {
        static const char* const kBlocked[] = { ".exe", ".dll", ".sys", ".scr", ".com", ".bat", ".cmd", ".ps1", ".psm1",
                                                ".vbs", ".vbe", ".wsf", ".wsh", ".msi", ".msp", ".lnk", ".jar", ".hta",
                                                ".cpl", ".reg", ".pif", ".gadget", ".application", ".ocx", ".drv" };
        std::string lower = LowerAscii(name);
        for (const char* ext : kBlocked)
        {
            size_t n = strlen(ext);
            if (lower.size() >= n && lower.compare(lower.size() - n, n, ext) == 0)
                return true;
        }
        return false;
    }

    bool IsSafeName(const std::string& nameIn, std::string* why)
    {
        auto fail = [&](const char* m) {
            if (why)
                *why = m;
            return false;
        };
        if (nameIn.empty())
            return fail("empty name");
        if (nameIn.size() > 220)
            return fail("path is too long");
        for (unsigned char c : nameIn)
            if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == '|' || c == '"' || c == '*' || c == '?')
                return fail("forbidden character in the name");
        std::string name = nameIn;
        std::replace(name.begin(), name.end(), '\\', '/');
        if (name[0] == '/')
            return fail("absolute path");
        if (name.find(':') != std::string::npos)
            return fail("drive letter or NTFS stream in the name");
        for (const std::string& seg : SplitPath(name))
        {
            if (seg.empty())
                continue; // «a//b» и хвостовой '/' у каталога — безвредны
            if (seg == "..")
                return fail("path escapes the target folder (..)");
            if (seg.size() > 120)
                return fail("path segment is too long");
            if (seg.back() == ' ' || seg.back() == '.')
            {
                if (seg != ".")
                    return fail("segment ends with a dot or space (Windows renames it)");
            }
            if (ReservedDeviceName(seg))
                return fail("reserved Windows device name");
        }
        return true;
    }

    Result Extract(const std::wstring& zipPath, const std::wstring& destDir, const Limits& lim)
    {
        Result r;
        FILE* f = nullptr;
        if (_wfopen_s(&f, zipPath.c_str(), L"rb") != 0 || !f)
        {
            r.error = "cannot open the archive";
            return r;
        }
        _fseeki64(f, 0, SEEK_END);
        int64_t fileSize = _ftelli64(f);
        _fseeki64(f, 0, SEEK_SET);
        struct Closer { FILE* f; ~Closer() { if (f) fclose(f); } } closer{ f };
        if (fileSize <= 0 || fileSize > lim.maxArchiveBytes)
        {
            r.error = fileSize <= 0 ? "archive is empty" : "archive is too large";
            return r;
        }

        mz_zip_archive zip;
        memset(&zip, 0, sizeof(zip));
        zip.m_pRead = ReadCb;
        zip.m_pIO_opaque = f;
        if (!mz_zip_reader_init(&zip, static_cast<mz_uint64>(fileSize), 0))
        {
            r.error = "not a valid zip archive";
            return r;
        }
        struct ZipEnd { mz_zip_archive* z; ~ZipEnd() { mz_zip_reader_end(z); } } zipEnd{ &zip };

        mz_uint count = mz_zip_reader_get_num_files(&zip);
        if (static_cast<int>(count) > lim.maxEntries)
        {
            r.error = "too many files in the archive";
            return r;
        }

        // ---- 1. осмотр: ничего не пишем, пока не проверили всё ----
        std::vector<Entry> entries;
        std::set<std::string> seen;
        int64_t total = 0;
        for (mz_uint i = 0; i < count; ++i)
        {
            mz_zip_archive_file_stat st;
            if (!mz_zip_reader_file_stat(&zip, i, &st))
            {
                r.error = "damaged archive directory";
                return r;
            }
            Entry e;
            e.index = i;
            e.name = st.m_filename;
            std::replace(e.name.begin(), e.name.end(), '\\', '/');
            e.dir = mz_zip_reader_is_file_a_directory(&zip, i) != 0;
            e.size = static_cast<int64_t>(st.m_uncomp_size);
            e.packed = static_cast<int64_t>(st.m_comp_size);

            std::string why;
            if (!IsSafeName(e.name, &why))
            {
                r.error = "unsafe path '" + std::string(st.m_filename) + "': " + why;
                return r;
            }
            // символьная ссылка: архив создан в Unix (version_made_by >> 8 == 3), режим в старших 16 битах атрибутов
            if ((st.m_version_made_by >> 8) == 3 && (((st.m_external_attr >> 16) & 0170000) == 0120000))
            {
                r.error = "symbolic links are not allowed ('" + e.name + "')";
                return r;
            }
            if (st.m_bit_flag & 1)
            {
                r.error = "encrypted archives are not supported";
                return r;
            }
            if (!e.dir)
            {
                if (ExtensionBlocked(e.name))
                {
                    r.error = "executable files are not allowed in a mod ('" + e.name + "')";
                    return r;
                }
                if (e.size > lim.maxFileBytes)
                {
                    r.error = "file '" + e.name + "' is too large";
                    return r;
                }
                if (e.size > (1 << 20) && e.packed > 0 && static_cast<double>(e.size) / static_cast<double>(e.packed) > lim.maxRatio)
                {
                    r.error = "suspicious compression ratio in '" + e.name + "' (zip bomb?)";
                    return r;
                }
                total += e.size;
                if (total > lim.maxTotalBytes)
                {
                    r.error = "the archive unpacks to too much data";
                    return r;
                }
                std::string key = LowerAscii(e.name);
                if (!seen.insert(key).second)
                {
                    r.error = "duplicate file name (ignoring case): '" + e.name + "'";
                    return r;
                }
            }
            entries.push_back(std::move(e));
        }
        if (total == 0)
        {
            r.error = "the archive has no files";
            return r;
        }

        // ---- 2. единственная корневая папка снимается ----
        std::set<std::string> tops;
        bool rootFile = false;
        for (const Entry& e : entries)
        {
            size_t slash = e.name.find('/');
            if (slash == std::string::npos)
            {
                if (e.dir)
                    tops.insert(e.name);
                else
                    rootFile = true;
            }
            else
                tops.insert(e.name.substr(0, slash));
        }
        std::string prefix;
        if (!rootFile && tops.size() == 1)
        {
            prefix = *tops.begin() + "/";
            r.stripped = *tops.begin();
        }

        // ---- 3. запись ----
        std::error_code ec;
        fs::path dest = fs::path(destDir);
        fs::create_directories(dest, ec);
        fs::path destCanon = fs::weakly_canonical(dest, ec);
        for (const Entry& e : entries)
        {
            std::string rel = e.name;
            if (!prefix.empty())
            {
                if (rel.compare(0, prefix.size(), prefix) != 0)
                    continue; // сама корневая папка
                rel = rel.substr(prefix.size());
            }
            while (!rel.empty() && rel.back() == '/')
                rel.pop_back();
            if (rel.empty())
                continue;
            std::u8string u8(rel.begin(), rel.end());
            fs::path target = dest / fs::path(u8);
            fs::path canon = fs::weakly_canonical(target, ec);
            std::wstring a = destCanon.wstring(), b = canon.wstring();
            if (b.size() <= a.size() || _wcsnicmp(b.c_str(), a.c_str(), a.size()) != 0 ||
                (b[a.size()] != L'\\' && b[a.size()] != L'/'))
            {
                r.error = "path leaves the target folder: '" + e.name + "'";
                return r;
            }
            if (e.dir)
            {
                fs::create_directories(target, ec);
                continue;
            }
            fs::create_directories(target.parent_path(), ec);
            WriteCtx ctx;
            if (_wfopen_s(&ctx.f, target.c_str(), L"wb") != 0 || !ctx.f)
            {
                r.error = "cannot write '" + rel + "'";
                return r;
            }
            ctx.limit = e.size; // не больше заявленного: заниженный размер в каталоге не обманет лимиты
            mz_bool ok = mz_zip_reader_extract_to_callback(&zip, e.index, WriteCb, &ctx, 0);
            fclose(ctx.f);
            if (!ok || ctx.overflow || ctx.written != e.size)
            {
                r.error = "cannot unpack '" + rel + "' (damaged data)";
                return r;
            }
            ++r.files;
            r.bytes += ctx.written;
            r.names.push_back(rel);
        }
        r.ok = r.files > 0;
        if (!r.ok)
            r.error = "the archive has no files";
        return r;
    }
}

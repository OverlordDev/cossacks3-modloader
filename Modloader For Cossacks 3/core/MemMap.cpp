#include "pch.h"
#include "MemMap.h"
#include "Console.h"
#include "CrashHandler.h"
#include "Hooks.h"
#include <intrin.h>

#include <algorithm>
#include <cstdio>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>
#include <psapi.h>

#pragma comment(lib, "psapi.lib")

namespace
{
    constexpr uint64_t kMb = 1024 * 1024;
    constexpr uint64_t kWarnFree = 400 * kMb; // меньше — предупреждаем: крупные выделения игры начнут падать

    uint64_t g_minFree = UINT64_MAX; // наименьший запас, который видели за сессию
    uint64_t g_lastPoll = 0, g_lastWarn = 0;
}

MemMap::Stats MemMap::Take()
{
    Stats s;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    s.limit = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress) + 1;

    uintptr_t addr = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
    MEMORY_BASIC_INFORMATION mbi;
    while (addr < s.limit && VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof mbi) == sizeof mbi)
    {
        uint64_t size = mbi.RegionSize;
        if (mbi.State == MEM_FREE)
        {
            s.free += size;
            s.largestFree = std::max<uint64_t>(s.largestFree, size);
        }
        else if (mbi.State == MEM_RESERVE)
            s.reserved += size;
        else if (mbi.Type == MEM_IMAGE)
            s.committedImage += size;
        else if (mbi.Type == MEM_MAPPED)
            s.committedMapped += size;
        else
            s.committedPrivate += size;
        uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= addr)
            break;
        addr = next;
    }
    return s;
}

void MemMap::Summary(char* buf, size_t size)
{
    Stats s = Take();
    snprintf(buf, size,
             "Память:       адресное пространство %llu МБ: private %llu, образы DLL %llu, файлы %llu, "
             "зарезервировано %llu; СВОБОДНО %llu МБ (самый большой кусок %llu МБ)",
             s.limit / kMb, s.committedPrivate / kMb, s.committedImage / kMb, s.committedMapped / kMb,
             s.reserved / kMb, s.free / kMb, s.largestFree / kMb);
}

void MemMap::Print()
{
    Stats s = Take();
    // Разница с прошлым вызовом: вход в карту / выход в меню / повторная загрузка — если private после выхода не
    // возвращается к прежнему, что-то не освобождено.
    static bool havePrev = false;
    static Stats prev;
    if (havePrev)
        Console::Print("mem: с прошлого .mem: private %+lld МБ, образы %+lld МБ, файлы %+lld МБ, свободно %+lld МБ",
                       (long long)(s.committedPrivate / kMb) - (long long)(prev.committedPrivate / kMb),
                       (long long)(s.committedImage / kMb) - (long long)(prev.committedImage / kMb),
                       (long long)(s.committedMapped / kMb) - (long long)(prev.committedMapped / kMb),
                       (long long)(s.free / kMb) - (long long)(prev.free / kMb));
    prev = s;
    havePrev = true;
    Console::Print("mem: адресное пространство %llu МБ (игра 32-битная; \"out of memory\" — когда оно кончается)", s.limit / kMb);
    Console::Print("  private (куча игры, драйвер): %6llu МБ", s.committedPrivate / kMb);
    Console::Print("  образы DLL/exe:               %6llu МБ", s.committedImage / kMb);
    Console::Print("  отображённые файлы:           %6llu МБ", s.committedMapped / kMb);
    Console::Print("  зарезервировано:              %6llu МБ", s.reserved / kMb);
    Console::Print("  СВОБОДНО:                     %6llu МБ, самый большой непрерывный кусок %llu МБ", s.free / kMb, s.largestFree / kMb);
    if (g_minFree != UINT64_MAX)
        Console::Print("  наименьший запас за сессию:   %6llu МБ", g_minFree / kMb);

    // Самые большие образы: тут видно, сколько отъедают libcef (наш CEF-интерфейс) и драйвер видеокарты.
    struct Mod { char name[64]; uint64_t size; };
    HMODULE mods[512];
    DWORD needed = 0;
    static Mod list[512];
    int n = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &needed))
    {
        for (DWORD i = 0; i < needed / sizeof(HMODULE) && n < 512; ++i)
        {
            MODULEINFO mi;
            wchar_t path[MAX_PATH];
            if (!GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi) || !GetModuleFileNameW(mods[i], path, MAX_PATH))
                continue;
            const wchar_t* base = wcsrchr(path, L'\\');
            base = base ? base + 1 : path;
            WideCharToMultiByte(CP_UTF8, 0, base, -1, list[n].name, sizeof list[n].name, nullptr, nullptr);
            list[n].size = mi.SizeOfImage;
            ++n;
        }
        std::sort(list, list + n, [](const Mod& a, const Mod& b) { return a.size > b.size; });
        Console::Print("  самые большие образы:");
        for (int i = 0; i < std::min(n, 8); ++i)
            Console::Print("    %-28s %6.1f МБ", list[i].name, list[i].size / 1048576.0);
    }
}

void MemMap::Poll()
{
    uint64_t now = GetTickCount64();
    if (now - g_lastPoll < 10000)
        return;
    g_lastPoll = now;
    Stats s = Take();
    g_minFree = std::min(g_minFree, s.free);
    if (s.free < kWarnFree && now - g_lastWarn >= 60000)
    {
        g_lastWarn = now;
        Console::Warn("[mem] адресное пространство почти кончилось: свободно %llu МБ (самый большой кусок %llu МБ) — "
                      "игра может упасть с \"out of memory\". Подробности: .mem",
                      s.free / kMb, s.largestFree / kMb);
    }
}

namespace
{
    // Хеш блока. Живая память игры: страницу могут освободить между запросом и чтением — __try, без объектов C++.
    bool HashBlock(const void* p, size_t bytes, uint64_t* out, bool* zero)
    {
        __try
        {
            const uint64_t* w = static_cast<const uint64_t*>(p);
            uint64_t h = 1469598103934665603ull, any = 0;
            for (size_t i = 0; i < bytes / 8; ++i)
            {
                any |= w[i];
                h = (h ^ w[i]) * 1099511628211ull;
                h ^= h >> 29;
            }
            *out = h;
            *zero = any == 0;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // Первые байты чужого блока. ReadProcessMemory вместо __try: недоступная страница даёт false, а не исключение
    // (обработчик сбоев видел бы его и писал в лог CRASH, хотя игра жива).
    bool ReadHead(uintptr_t addr, uint8_t* out, size_t n)
    {
        SIZE_T got = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), out, n, &got) && got == n;
    }

    struct Block
    {
        uint64_t hash;
        uintptr_t addr;
    };

    void ReportGranule(const char* name, std::vector<Block>& blocks, size_t bytes, uint64_t zeroBlocks)
    {
        std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& b) { return a.hash < b.hash; });
        uint64_t dupBytes = 0, dupGroups = 0;
        struct Top { uint64_t copies; uintptr_t addr; };
        std::vector<Top> top;
        for (size_t i = 0; i < blocks.size();)
        {
            size_t j = i;
            while (j < blocks.size() && blocks[j].hash == blocks[i].hash)
                ++j;
            if (j - i > 1)
            {
                dupBytes += static_cast<uint64_t>(j - i - 1) * bytes;
                ++dupGroups;
                top.push_back({ j - i, blocks[i].addr });
            }
            i = j;
        }
        std::sort(top.begin(), top.end(), [](const Top& a, const Top& b) { return a.copies > b.copies; });
        // Игра 32-битная: size_t там 32 бита, а %llu ждёт 64 — приводим всё явно (иначе в лог идёт мусор).
        using ull = unsigned long long;
        const ull nonzero = blocks.size();
        Console::Print("  блоки %s: с данными %llu (%llu МБ), нулевых %llu (%llu МБ), КОПИЯМИ лежит %llu МБ в %llu группах",
                       name, nonzero, nonzero * bytes / kMb, static_cast<ull>(zeroBlocks), static_cast<ull>(zeroBlocks) * bytes / kMb,
                       static_cast<ull>(dupBytes / kMb), static_cast<ull>(dupGroups));
        for (size_t i = 0; i < std::min<size_t>(top.size(), 6); ++i)
            Console::Print("      %llu копий, например по адресу 0x%08X", static_cast<ull>(top[i].copies), static_cast<unsigned>(top[i].addr));
    }
}

void MemMap::PrintDuplicates()
{
    // Одна проходка: хешируем по 4 КБ, для 64 КБ склеиваем 16 хешей подряд (блок должен целиком лежать в регионе).
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t limit = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress) + 1;
    std::vector<Block> small, big;
    uint64_t zeroSmall = 0, zeroBig = 0, scanned = 0, skipped = 0;
    struct Alloc { uintptr_t base; uint64_t size, zero; };
    std::vector<Alloc> allocs; // по AllocationBase: сколько закоммичено и сколько из этого нулевых страниц
    constexpr size_t k4 = 4096, k64 = 65536;

    uintptr_t addr = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
    MEMORY_BASIC_INFORMATION mbi;
    while (addr < limit && VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof mbi) == sizeof mbi)
    {
        uintptr_t start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        uintptr_t end = start + mbi.RegionSize;
        bool readable = mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                        (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY));
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE)
        {
            uintptr_t ab = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
            if (allocs.empty() || allocs.back().base != ab)
                allocs.push_back({ ab, 0, 0 });
            allocs.back().size += mbi.RegionSize;
        }
        if (readable)
        {
            uint64_t combined = 0;
            bool combinedOk = true, combinedZero = true;
            int inBig = 0;
            for (uintptr_t p = start; p + k4 <= end; p += k4)
            {
                uint64_t h;
                bool zero;
                if (!HashBlock(reinterpret_cast<void*>(p), k4, &h, &zero))
                {
                    ++skipped;
                    combinedOk = false;
                }
                else
                {
                    scanned += k4;
                    if (zero)
                    {
                        ++zeroSmall;
                        allocs.back().zero += k4;
                    }
                    else
                        small.push_back({ h, p });
                    combined = (combined ^ h) * 1099511628211ull;
                    combinedZero = combinedZero && zero;
                }
                if (++inBig == 16)
                {
                    if (combinedOk)
                    {
                        if (combinedZero)
                            ++zeroBig;
                        else
                            big.push_back({ combined, p + k4 - k64 });
                    }
                    combined = 0;
                    combinedOk = true;
                    combinedZero = true;
                    inBig = 0;
                }
            }
        }
        if (end <= addr)
            break;
        addr = end;
    }
    Console::Print("dup: просмотрено %llu МБ private-памяти (страниц пропущено: %llu)", scanned / kMb, skipped);
    ReportGranule("4 КБ", small, k4, zeroSmall);
    ReportGranule("64 КБ", big, k64, zeroBig);
    // Самые большие выделения (VirtualAlloc целиком): размер, доля нулевых страниц. Нули = выделено, но не тронуто.
    std::sort(allocs.begin(), allocs.end(), [](const Alloc& a, const Alloc& b) { return a.size > b.size; });
    Console::Print("  крупнейшие выделения (private, закоммичено):");
    using ull = unsigned long long;
    for (size_t i = 0; i < std::min<size_t>(allocs.size(), 14); ++i)
        Console::Print("    0x%08X  %6llu МБ, из них нулевых %3llu%%", static_cast<unsigned>(allocs[i].base), static_cast<ull>(allocs[i].size / kMb),
                       allocs[i].size ? static_cast<ull>(allocs[i].zero * 100 / allocs[i].size) : 0ull);
    // Почти пустые блоки 8..16 МБ (кучные сегменты: выделено под запас, не тронуто).
    {
        int n = 0;
        uint64_t mb = 0, zeroMb = 0;
        int shown = 0;
        for (const Alloc& a : allocs)
            if (a.size >= 8 * kMb && a.size <= 16 * kMb && a.zero * 100 / a.size >= 90)
            {
                ++n;
                mb += a.size;
                zeroMb += a.zero;
                if (shown < 3)
                {
                    uint8_t h[32] = {};
                    if (ReadHead(a.base, h, sizeof h))
                    {
                        char hex[100];
                        for (int i = 0; i < 32; ++i)
                            snprintf(hex + i * 3, 4, "%02X ", h[i]);
                        Console::Print("    начало 0x%08X: %s", static_cast<unsigned>(a.base), hex);
                        ++shown;
                    }
                }
            }
        Console::Print("  почти пустых (>=90%% нулей) блоков по 8..16 МБ: %d шт., закоммичено %llu МБ, из них нулей %llu МБ", n,
                       static_cast<unsigned long long>(mb / kMb), static_cast<unsigned long long>(zeroMb / kMb));
    }
    uint64_t big16 = 0, big16zero = 0;
    for (const Alloc& a : allocs)
        if (a.size >= 16 * kMb)
            big16 += a.size, big16zero += a.zero;
    Console::Print("  выделения от 16 МБ: всего %llu МБ, нулевых %llu МБ; остальное (мелочь и куча): %llu МБ нулевых",
                   static_cast<ull>(big16 / kMb), static_cast<ull>(big16zero / kMb), static_cast<ull>((zeroSmall * k4 - big16zero) / kMb));
    Console::Print("  \"копиями\" — лишние экземпляры одинаковых блоков. Много на 64 КБ = крупные данные лежат дважды; "
                   "мало на 64 КБ при многом на 4 КБ — таблицы и мелочь, экономить нечего.");
}

namespace
{
    constexpr SIZE_T kBigAlloc = 8 * 1024 * 1024;
    constexpr int kFrames = 8, kMaxRecords = 512, kRaw = 6;

    struct AllocRecord
    {
        uintptr_t base;
        SIZE_T size;
        ULONG protect;
        void* frames[kFrames];
        uintptr_t raw[kRaw]; // адреса возврата из кода exe, найденные сканом стека (Delphi без кадров EBP)
    };

    AllocRecord g_records[kMaxRecords];
    std::atomic<long> g_recordCount{ 0 };
    long g_droppedRecords = 0;

    using NtAllocFn = LONG(NTAPI*)(HANDLE, PVOID*, ULONG_PTR, PSIZE_T, ULONG, ULONG);
    NtAllocFn oNtAlloc = nullptr;

    LONG NTAPI hkNtAlloc(HANDLE process, PVOID* base, ULONG_PTR zeroBits, PSIZE_T size, ULONG type, ULONG protect)
    {
        Hooks::InFlight inFlight;
        LONG st = oNtAlloc(process, base, zeroBits, size, type, protect);
        if (st >= 0 && (type & MEM_COMMIT) && process == reinterpret_cast<HANDLE>(-1) && size && *size >= kBigAlloc)
        {
            long i = g_recordCount.fetch_add(1);
            if (i < kMaxRecords)
            {
                AllocRecord& r = g_records[i];
                r.base = base ? reinterpret_cast<uintptr_t>(*base) : 0;
                r.size = *size;
                r.protect = protect;
                memset(r.frames, 0, sizeof r.frames);
                RtlCaptureStackBackTrace(1, kFrames, r.frames, nullptr);
                memset(r.raw, 0, sizeof r.raw);
                // Скан стека: слова, похожие на адрес возврата в коде игры (перед ним байт E8 — call rel32).
                static const uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                const uintptr_t lo = exeBase + 0x1000, hi = lo + 5180840;
                const uintptr_t* sp = static_cast<const uintptr_t*>(_AddressOfReturnAddress());
                for (int w = 1, k = 0; w < 160 && k < kRaw; ++w)
                {
                    uintptr_t v = sp[w];
                    if (v >= lo + 5 && v < hi && *reinterpret_cast<const uint8_t*>(v - 5) == 0xE8)
                        r.raw[k++] = v;
                }
            }
        }
        return st;
    }

    // "модуль+смещение" для адреса. Без выделений из кучи — пишем в буфер вызывающего.
    void Where(void* addr, char* out, size_t n)
    {
        HMODULE mod = nullptr;
        if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       static_cast<LPCWSTR>(addr), &mod) && mod)
        {
            wchar_t path[MAX_PATH];
            GetModuleFileNameW(mod, path, MAX_PATH);
            const wchar_t* base = wcsrchr(path, L'\\');
            base = base ? base + 1 : path;
            char name[64];
            WideCharToMultiByte(CP_UTF8, 0, base, -1, name, sizeof name, nullptr, nullptr);
            snprintf(out, n, "%s+0x%X", name, static_cast<unsigned>(reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod)));
        }
        else
            snprintf(out, n, "0x%08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(addr)));
    }
}

bool MemMap::InstallAllocHook()
{
    return Hooks::CreateApi(L"ntdll.dll", "NtAllocateVirtualMemory", hkNtAlloc, &oNtAlloc);
}

void MemMap::PrintAllocs()
{
    long n = g_recordCount.load();
    long shown = std::min<long>(n, kMaxRecords);
    unsigned long long total = 0;
    for (long i = 0; i < shown; ++i)
        total += g_records[i].size;
    Console::Print("allocs: крупных (>= 8 МБ) выделений с запуска: %ld (записано %ld), всего %llu МБ", n, shown, total / kMb);

    // Группируем по "подписи": первый кадр стека, который не ntdll/kernelbase/kernel32 (кто на самом деле просил память).
    struct Group { std::string who; unsigned long long bytes; int count; SIZE_T size; };
    std::vector<Group> groups;
    for (long i = 0; i < shown; ++i)
    {
        std::string who = "?";
        for (int f = 0; f < kFrames && g_records[i].frames[f]; ++f)
        {
            char w[160];
            Where(g_records[i].frames[f], w, sizeof w);
            std::string s = w;
            if (s.rfind("ntdll", 0) == 0 || s.rfind("KERNELBASE", 0) == 0 || s.rfind("kernel32", 0) == 0 || s.rfind("KERNEL32", 0) == 0 ||
                s.rfind("ucrtbase", 0) == 0 || s.rfind("MSVCP", 0) == 0 || s.rfind("VCRUNTIME", 0) == 0)
                continue;
            who = s;
            break;
        }
        std::string key = who + " / " + std::to_string(g_records[i].size / 1024) + " КБ";
        auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.who == key; });
        if (it == groups.end())
            groups.push_back({ key, g_records[i].size, 1, g_records[i].size });
        else
            it->bytes += g_records[i].size, ++it->count;
    }
    std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.bytes > b.bytes; });
    for (size_t i = 0; i < std::min<size_t>(groups.size(), 14); ++i)
        Console::Print("  %4d шт. %6llu МБ  %s", groups[i].count, groups[i].bytes / kMb, groups[i].who.c_str());

    // Пример полной цепочки для трёх крупнейших групп: первый подходящий вызов.
    for (size_t g = 0; g < std::min<size_t>(groups.size(), 6); ++g)
        for (long i = 0; i < shown; ++i)
        {
            char w0[160];
            std::string key;
            for (int f = 0; f < kFrames && g_records[i].frames[f]; ++f)
            {
                Where(g_records[i].frames[f], w0, sizeof w0);
                std::string s = w0;
                if (s.rfind("ntdll", 0) == 0 || s.rfind("KERNELBASE", 0) == 0 || s.rfind("kernel32", 0) == 0 || s.rfind("KERNEL32", 0) == 0 ||
                s.rfind("ucrtbase", 0) == 0 || s.rfind("MSVCP", 0) == 0 || s.rfind("VCRUNTIME", 0) == 0)
                    continue;
                key = s + " / " + std::to_string(g_records[i].size / 1024) + " КБ";
                break;
            }
            if (key != groups[g].who)
                continue;
            Console::Print("  ^ пример для группы: %s", groups[g].who.c_str());
            for (int f = 0; f < kFrames && g_records[i].frames[f]; ++f)
            {
                char w[160];
                Where(g_records[i].frames[f], w, sizeof w);
                std::string s2 = w;
                if (s2.rfind("ntdll", 0) == 0 || s2.rfind("KERNELBASE", 0) == 0 || s2.rfind("kernel32", 0) == 0 || s2.rfind("ucrtbase", 0) == 0)
                    continue;
                Console::Print("      кадр: %s", CrashHandler::DescribeAddress(reinterpret_cast<uintptr_t>(g_records[i].frames[f])).c_str());
            }
            for (int k = 0; k < kRaw && g_records[i].raw[k]; ++k)
                Console::Print("      скан стека: %s", CrashHandler::DescribeAddress(g_records[i].raw[k]).c_str());
            break;
        }
    // Кто просит память у Delphi-менеджера игры: группируем по двум ближайшим адресам возврата после sub_4097F0.
    {
        struct Src { std::string a, b; int count; unsigned long long bytes; };
        std::vector<Src> srcs;
        for (long i = 0; i < shown; ++i)
        {
            const AllocRecord& r = g_records[i];
            if (!r.raw[0] || r.raw[0] - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x9815)
                continue;
            std::string a = r.raw[1] ? CrashHandler::DescribeAddress(r.raw[1]) : "?";
            std::string b = r.raw[2] ? CrashHandler::DescribeAddress(r.raw[2]) : "?";
            auto it = std::find_if(srcs.begin(), srcs.end(), [&](const Src& x) { return x.a == a && x.b == b; });
            if (it == srcs.end())
                srcs.push_back({ a, b, 1, r.size });
            else
                ++it->count, it->bytes += r.size;
        }
        std::sort(srcs.begin(), srcs.end(), [](const Src& x, const Src& y) { return x.bytes > y.bytes; });
        Console::Print("  кто просит крупные блоки у менеджера памяти игры (sub_4097F0), по двум вызывающим:");
        for (size_t i = 0; i < std::min<size_t>(srcs.size(), 10); ++i)
            Console::Print("    %3d шт. %5llu МБ  %s  <  %s", srcs[i].count, srcs[i].bytes / kMb, srcs[i].a.c_str(), srcs[i].b.c_str());
    }
    Console::Print("  выделения были ДО установки перехвата не видны; ядро драйвера видеокарты идёт своими путями.");
}

#include "pch.h"
#include "Console.h"

#include <cstdarg>
#include <cstring>
#include <deque>
#include <share.h>
#include <mutex>
#include <atomic>

namespace
{
    FILE* g_out = nullptr;
    FILE* g_err = nullptr;
    bool g_ownsConsole = false;
    std::mutex g_writeMutex; // пишут игровой поток, поток ввода и наш поток

    HANDLE g_inHandle = INVALID_HANDLE_VALUE;
    HANDLE g_inThread = nullptr;
    std::atomic<bool> g_inStop = false;
    std::function<void(const std::vector<std::string>&)> g_onLines;

    // Строки копятся и отдаются пачкой после паузы: вставка из буфера приходит за миллисекунды,
    // а человек так быстро Enter не жмёт — так отличаем вставку нескольких строк от ввода.
    std::mutex g_pendingMutex;
    std::vector<std::string> g_pending;
    ULONGLONG g_lastLineTick = 0;
    constexpr ULONGLONG kPasteGapMs = 120;

    std::wstring ModloaderPath(const wchar_t* name)
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring path = exe;
        path.resize(path.find_last_of(L"\\/") + 1);
        return path + L"modloader\\" + name;
    }

    FILE* g_file = nullptr;      // modloader.debug.log — ВСЁ, как раньше: для разработчика модлоадера и для отчётов о сбоях
    FILE* g_humanFile = nullptr; // modloader.log — только то, что нужно автору мода и игроку

    std::deque<std::string> g_recent; // под g_writeMutex
    constexpr size_t kRecentMax = 200;

    // В файл — без цветовых кодов консоли.
    std::string StripAnsi(const char* msg)
    {
        std::string clean;
        for (const char* p = msg; *p; ++p)
        {
            if (*p == '\x1b')
            {
                while (*p && *p != 'm')
                    ++p;
                if (!*p)
                    break;
                continue;
            }
            clean += *p;
        }
        return clean;
    }

    // Строка, важная автору мода или игроку? Остальное (перехваты, кадры браузера, разбор файлов, шум движка)
    // остаётся в подробном журнале. Правило простое и грубое, чтобы его можно было прочесть и поправить:
    //  * вывод самих модов (log.info/warn/error, print) и результат команд консоли — всегда;
    //  * загрузка модов и результат content.lua (нации, юниты, модели) — да;
    //  * предупреждения и ошибки — да, кроме служебных тегов движка и внутренностей модлоадера;
    //  * всё прочее из INFO/DEV — нет.
    bool StartsWith(const char* s, const char* prefix) { return std::strncmp(s, prefix, std::strlen(prefix)) == 0; }

    bool IsHuman(const char* tag, const char* msg)
    {
        if (!tag)
            return true; // Print: ответ на команду консоли
        if (StartsWith(msg, "\x1b[34m["))
            return true; // log.* из мода (Who — синий тег)
        if (!std::strcmp(tag, "NOTE"))
            return true;
        if (!std::strcmp(tag, "DEV"))
            return false;
        if (!std::strcmp(tag, "INFO"))
        {
            static const char* const kAllow[] = { "[lua] loaded ", "[lua] mod '", "[content] nation", "[content] unit",
                                                  "[content] model", "[content] battle", "[game] start", "[game] end" };
            for (const char* p : kAllow)
                if (StartsWith(msg, p))
                    return true;
            return std::strstr(msg, "mod(s) loaded") != nullptr;
        }
        // WARN / ERROR: служебные теги движка и модлоадера не показываем. Сравниваем текст без цветовых кодов:
        // "[engine] ..." может прийти с ANSI-префиксом (22:55 — «ОШИБКА: [engine] Compile script error» просочилась).
        const std::string plain = StripAnsi(msg);
        msg = plain.c_str();
        static const char* const kNoise[] = { "[engine]", "Events:", "ScriptRunner", "[steam]", "[web", "[input]", "Overlay",
                                              "Hook", "MinHook", "[script", "FrameStats", "[desync_watchdog", "[game] library" };
        for (const char* p : kNoise)
            if (StartsWith(msg, p))
                return false;
        return true;
    }

    // Проверка сетевых режимов запускает несколько экземпляров игры из одной папки: переменная окружения
    // C3ML_INSTANCE=<имя> (только режим разработчика) даёт каждому свои журналы modloader.<имя>.log и
    // modloader.<имя>.debug.log — иначе второй экземпляр не смог бы открыть занятые файлы.
    std::wstring InstanceLogName(const wchar_t* name)
    {
        wchar_t instance[64] = {};
        if (!Console::Dev() || !GetEnvironmentVariableW(L"C3ML_INSTANCE", instance, 64) || !instance[0])
            return name;
        std::wstring s = name; // "modloader.log" / "modloader.debug.log"
        const std::wstring prefix = L"modloader.";
        if (s.compare(0, prefix.size(), prefix) == 0)
            s.insert(prefix.size(), std::wstring(instance) + L".");
        return s;
    }

    FILE* OpenLog(const wchar_t* name)
    {
        return _wfsopen(ModloaderPath(InstanceLogName(name).c_str()).c_str(), L"w", _SH_DENYWR); // читать журнал можно, пока игра идёт
    }

    void WriteFile(const SYSTEMTIME& t, const char* tag, const char* msg)
    {
        static bool tried = false;
        if (!tried)
        {
            tried = true;
            g_file = OpenLog(L"modloader.debug.log");
            g_humanFile = OpenLog(L"modloader.log");
            if (g_humanFile)
            {
                std::fprintf(g_humanFile,
                             "Журнал Cossacks 3 Modloader. Здесь — вывод ваших модов, загрузка модов и настоящие проблемы.\n"
                             "Подробности для разработчика модлоадера (перехваты, кадры, разбор файлов) — в modloader.debug.log.\n\n");
                std::fflush(g_humanFile);
            }
        }
        std::string clean = StripAnsi(msg);
        char head[64] = "";
        if (tag)
            snprintf(head, sizeof(head), "[%02d:%02d:%02d] [%s] ", t.wHour, t.wMinute, t.wSecond, tag);
        g_recent.push_back(head + clean);
        if (g_recent.size() > kRecentMax)
            g_recent.pop_front();

        if (g_file)
        {
            if (tag)
                std::fprintf(g_file, "[%02d:%02d:%02d] [%s] %s\n", t.wHour, t.wMinute, t.wSecond, tag, clean.c_str());
            else
                std::fprintf(g_file, "%s\n", clean.c_str());
            std::fflush(g_file);
        }
        if (g_humanFile && IsHuman(tag, msg))
        {
            if (!tag)
                std::fprintf(g_humanFile, "%s\n", clean.c_str());
            else
            {
                const char* mark = !std::strcmp(tag, "ERROR") ? "ОШИБКА: " : !std::strcmp(tag, "WARN") ? "Внимание: " : "";
                std::fprintf(g_humanFile, "%02d:%02d:%02d  %s%s\n", t.wHour, t.wMinute, t.wSecond, mark, clean.c_str());
            }
            std::fflush(g_humanFile);
        }
    }

    void Write(const char* color, const char* tag, const char* fmt, va_list args)
    {
        char msg[4096];
        vsnprintf(msg, sizeof(msg), fmt, args);

        std::lock_guard lock(g_writeMutex);
        SYSTEMTIME t;
        GetLocalTime(&t);
        WriteFile(t, tag, msg);
        if (!g_out)
            return;
        if (tag)
        {
            std::printf("\x1b[90m[%02d:%02d:%02d]\x1b[0m %s[%s]\x1b[0m %s\n", t.wHour, t.wMinute, t.wSecond, color, tag, msg);
        }
        else
        {
            std::printf("%s\n", msg);
        }
        std::fflush(stdout);
    }

    std::string WideToUtf8(const wchar_t* w, int len)
    {
        int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
        std::string out(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w, len, out.data(), n, nullptr, nullptr);
        return out;
    }

    DWORD WINAPI InputThread(LPVOID)
    {
        wchar_t buf[2048];
        while (!g_inStop)
        {
            DWORD read = 0;
            if (!ReadConsoleW(g_inHandle, buf, _countof(buf) - 1, &read, nullptr))
                break;
            if (g_inStop)
                break;

            int len = static_cast<int>(read);
            while (len > 0 && (buf[len - 1] == L'\r' || buf[len - 1] == L'\n'))
                --len;

            std::lock_guard lock(g_pendingMutex);
            g_pending.push_back(WideToUtf8(buf, len)); // пустые строки тоже: они часть вставленного блока
            g_lastLineTick = GetTickCount64();
        }
        return 0;
    }
}

bool Console::Init(const wchar_t* title)
{
    g_ownsConsole = AllocConsole() != FALSE;
    if (!g_ownsConsole && !AttachConsole(ATTACH_PARENT_PROCESS) && !GetConsoleWindow())
        return false;

    freopen_s(&g_out, "CONOUT$", "w", stdout);
    freopen_s(&g_err, "CONOUT$", "w", stderr);

    SetConsoleTitleW(title);
    SetConsoleOutputCP(CP_UTF8);

    // Включаем ANSI-цвета.
    HANDLE h = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD mode = 0;
    if (GetConsoleMode(h, &mode))
        SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    CloseHandle(h);

    // Закрытие консоли крестиком убило бы процесс игры — убираем пункт "Закрыть".
    if (HWND wnd = GetConsoleWindow())
        if (HMENU menu = GetSystemMenu(wnd, FALSE))
            DeleteMenu(menu, SC_CLOSE, MF_BYCOMMAND);

    return true;
}

void Console::Shutdown()
{
    StopInput();
    std::lock_guard lock(g_writeMutex);
    if (g_out) { fclose(g_out); g_out = nullptr; }
    if (g_err) { fclose(g_err); g_err = nullptr; }
    if (g_ownsConsole)
        FreeConsole();
}

void Console::PollInput()
{
    std::vector<std::string> batch;
    {
        std::lock_guard lock(g_pendingMutex);
        if (g_pending.empty() || GetTickCount64() - g_lastLineTick < kPasteGapMs)
            return;
        batch.swap(g_pending);
    }
    g_onLines(batch);
}

void Console::StartInput(std::function<void(const std::vector<std::string>&)> onLines)
{
    g_onLines = std::move(onLines);
    g_inHandle = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (g_inHandle == INVALID_HANDLE_VALUE)
        return;
    // Quick Edit выключен: выделение текста мышью блокирует вывод, и игровой поток завис бы в логе.
    SetConsoleMode(g_inHandle, ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT |
                               ENABLE_EXTENDED_FLAGS | ENABLE_INSERT_MODE);
    g_inStop = false;
    g_inThread = CreateThread(nullptr, 0, InputThread, nullptr, 0, nullptr);
}

void Console::StopInput()
{
    if (!g_inThread)
        return;

    g_inStop = true;

    // ReadConsoleW ждёт Enter — отправляем его сами, чтобы поток вышел до выгрузки DLL.
    INPUT_RECORD rec[2] = {};
    for (int i = 0; i < 2; ++i)
    {
        rec[i].EventType = KEY_EVENT;
        rec[i].Event.KeyEvent.bKeyDown = i == 0;
        rec[i].Event.KeyEvent.wRepeatCount = 1;
        rec[i].Event.KeyEvent.wVirtualKeyCode = VK_RETURN;
        rec[i].Event.KeyEvent.uChar.UnicodeChar = L'\r';
    }
    DWORD written = 0;
    WriteConsoleInputW(g_inHandle, rec, 2, &written);

    if (WaitForSingleObject(g_inThread, 2000) == WAIT_TIMEOUT)
    {
        // Поток мог не увидеть Enter (фокус не на консоли): будим отменой синхронного
        // чтения вместо TerminateThread — убитый поток мог держать g_pendingMutex,
        // и следующая выгрузка/перезагрузка повисла бы на нём навсегда.
        CancelSynchronousIo(g_inThread);
        if (WaitForSingleObject(g_inThread, 2000) == WAIT_TIMEOUT)
        {
            LOG_ERROR("Console input thread is stuck — terminating it (may destabilize unload)");
            TerminateThread(g_inThread, 0);
        }
    }
    CloseHandle(g_inThread);
    g_inThread = nullptr;
    CloseHandle(g_inHandle);
    g_inHandle = INVALID_HANDLE_VALUE;
}

void Console::Info(const char* fmt, ...)
{
    va_list a; va_start(a, fmt); Write("\x1b[32m", "INFO", fmt, a); va_end(a);
}

void Console::Note(const char* fmt, ...)
{
    va_list a; va_start(a, fmt); Write("[32m", "NOTE", fmt, a); va_end(a);
}

void Console::Warn(const char* fmt, ...)
{
    va_list a; va_start(a, fmt); Write("\x1b[33m", "WARN", fmt, a); va_end(a);
}

void Console::Error(const char* fmt, ...)
{
    va_list a; va_start(a, fmt); Write("\x1b[31m", "ERROR", fmt, a); va_end(a);
}

void Console::Print(const char* fmt, ...)
{
    va_list a; va_start(a, fmt); Write(nullptr, nullptr, fmt, a); va_end(a);
}

bool Console::Dev()
{
    static const bool dev = GetFileAttributesW(ModloaderPath(L"dev.txt").c_str()) != INVALID_FILE_ATTRIBUTES;
    return dev;
}

void Console::Dev(const char* fmt, ...)
{
    va_list a; va_start(a, fmt); Write("\x1b[36m", "DEV", fmt, a); va_end(a);
}

std::vector<std::string> Console::Recent(size_t count)
{
    std::unique_lock lock(g_writeMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return {};
    size_t from = g_recent.size() > count ? g_recent.size() - count : 0;
    return { g_recent.begin() + from, g_recent.end() };
}

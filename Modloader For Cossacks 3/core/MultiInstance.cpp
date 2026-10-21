#include "pch.h"
#include "MultiInstance.h"
#include "Console.h"
#include "Hooks.h"

namespace
{
    using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    CreateFileA_t g_origA = nullptr;
    CreateFileW_t g_origW = nullptr;

    // Только чтение существующего файла: ни записи, ни удаления, ни создания.
    bool ReadOnlyOpen(DWORD access, DWORD disposition)
    {
        constexpr DWORD kWrite = GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE | WRITE_DAC | WRITE_OWNER;
        return (access & kWrite) == 0 && (disposition == OPEN_EXISTING);
    }

    HANDLE WINAPI CreateFileA_Hook(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                                   DWORD flags, HANDLE tmpl)
    {
        Hooks::InFlight inFlight;
        if (ReadOnlyOpen(access, disposition))
            share |= FILE_SHARE_READ;
        return g_origA(name, access, share, sa, disposition, flags, tmpl);
    }

    HANDLE WINAPI CreateFileW_Hook(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                                   DWORD flags, HANDLE tmpl)
    {
        Hooks::InFlight inFlight;
        if (ReadOnlyOpen(access, disposition))
            share |= FILE_SHARE_READ;
        return g_origW(name, access, share, sa, disposition, flags, tmpl);
    }
}

namespace
{
    // TMainForm.ApplicationEventsActivate / ApplicationEventsDeactivate (cossacks.exe 2.2.3). Потеря фокуса: окно
    // сворачивается (полный экран), главный цикл замирает. Для двух экземпляров на одном столе это смертельно:
    // активно только одно окно, второе не играет. Обработчики превращаем в пустые.
    constexpr uintptr_t kAppActivate = 0x008F0884;
    constexpr uintptr_t kAppDeactivate = 0x008F0918;
    using Handler_t = void(__fastcall*)(void* self);
    Handler_t g_origActivate = nullptr, g_origDeactivate = nullptr;

    void __fastcall Activate_Hook(void*)
    {
        Hooks::InFlight inFlight;
    }

    void __fastcall Deactivate_Hook(void*)
    {
        Hooks::InFlight inFlight;
    }
}

void MultiInstance::Install()
{
    wchar_t instance[64] = {};
    if (!Console::Dev() || !GetEnvironmentVariableW(L"C3ML_INSTANCE", instance, 64) || !instance[0])
        return;
    const bool a = Hooks::CreateApi(L"kernel32.dll", "CreateFileA", CreateFileA_Hook, &g_origA);
    const bool w = Hooks::CreateApi(L"kernel32.dll", "CreateFileW", CreateFileW_Hook, &g_origW);
    LOG_INFO("[multi] instance '%ls': read-only file opens are shared (CreateFileA %s, CreateFileW %s)", instance,
             a ? "ok" : "FAILED", w ? "ok" : "FAILED");

    const bool act = Hooks::Create("TMainForm.ApplicationEventsActivate", reinterpret_cast<void*>(kAppActivate),
                                   Activate_Hook, &g_origActivate);
    const bool deact = Hooks::Create("TMainForm.ApplicationEventsDeactivate", reinterpret_cast<void*>(kAppDeactivate),
                                     Deactivate_Hook, &g_origDeactivate);
    LOG_INFO("[multi] focus loss handlers neutralised (activate %s, deactivate %s)", act ? "ok" : "FAILED",
             deact ? "ok" : "FAILED");
}

#include "pch.h"
#include "FrameStats.h"
#include "Console.h"
#include "Hooks.h"
#include "Overlay.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace
{
    // Кольцевой буфер моментов конца кадра (QPC). 16k кадров — больше минуты даже на 240 FPS.
    constexpr size_t kCapacity = 16384;
    int64_t g_stamps[kCapacity];
    uint32_t g_draws[kCapacity];   // вызовов отрисовки в кадре, законченном в этот момент (только игра, без оверлея)
    uint64_t g_indices[kCapacity]; // индексов в этих вызовах (треугольников = индексы / 3 для списков треугольников)
    size_t g_count = 0; // всего записано
    std::mutex g_mutex;

    double g_qpcFreq = 0;
    bool g_auto = false;
    ULONGLONG g_lastAuto = 0;

    using SwapBuffers_t = BOOL(WINAPI*)(HDC);
    SwapBuffers_t oSwapBuffers = nullptr;

    // ОТКЛЮЧЕНО, НЕ РАБОТАЛО КАК НАДО (2026-09-29): счётчик вызовов отрисовки. Экспортные хуки не срабатывали
    // (движок берёт функции через wglGetProcAddress), хуки на адреса драйвера поймали ~150 вызовов на кадр,
    // не растущих с юнитами (движок рисует пулами) — полезного вывода это не дало. Код оставлен как заметка,
    // в репозиторий не коммитится; kCountDraws = true включает (хуки на горячем пути OpenGL).
    constexpr bool kCountDraws = false;

    // Счётчики вызовов отрисовки OpenGL 1.1 (экспорты opengl32.dll). Расширения через wglGetProcAddress
    // (инстансинг и т.п.) сюда не попадают, поэтому цифра — нижняя оценка. Только считаем: хуки на горячем пути.
    std::atomic<uint32_t> g_drawCalls{ 0 };
    std::atomic<uint64_t> g_indexCount{ 0 };
    using glDrawElements_t = void(WINAPI*)(unsigned, int, unsigned, const void*);
    using glDrawArrays_t = void(WINAPI*)(unsigned, int, int);
    glDrawElements_t oDrawElements = nullptr;
    glDrawArrays_t oDrawArrays = nullptr;

    void WINAPI hkDrawElements(unsigned mode, int count, unsigned type, const void* indices)
    {
        g_drawCalls.fetch_add(1, std::memory_order_relaxed);
        g_indexCount.fetch_add(static_cast<uint32_t>(count), std::memory_order_relaxed);
        oDrawElements(mode, count, type, indices);
    }

    void WINAPI hkDrawArrays(unsigned mode, int first, int count)
    {
        g_drawCalls.fetch_add(1, std::memory_order_relaxed);
        g_indexCount.fetch_add(static_cast<uint32_t>(count), std::memory_order_relaxed);
        oDrawArrays(mode, first, count);
    }

    // Движок рисует через функции расширений (их отдаёт wglGetProcAddress), а не через экспорты opengl32:
    // экспорты по логу ни разу не вызывались. Ставим хуки на те же адреса, что получит движок, — один раз,
    // когда появился текущий контекст (первый SwapBuffers).
    using glDrawRangeElements_t = void(WINAPI*)(unsigned, unsigned, unsigned, int, unsigned, const void*);
    using glMultiDrawElements_t = void(WINAPI*)(unsigned, const int*, unsigned, const void* const*, int);
    using glMultiDrawArrays_t = void(WINAPI*)(unsigned, const int*, const int*, int);
    using glDrawElementsInstanced_t = void(WINAPI*)(unsigned, int, unsigned, const void*, int);
    using glDrawArraysInstanced_t = void(WINAPI*)(unsigned, int, int, int);
    using glDrawElementsBaseVertex_t = void(WINAPI*)(unsigned, int, unsigned, const void*, int);
    glDrawRangeElements_t oDrawRangeElements = nullptr;
    glMultiDrawElements_t oMultiDrawElements = nullptr;
    glMultiDrawArrays_t oMultiDrawArrays = nullptr;
    glDrawElementsInstanced_t oDrawElementsInstanced = nullptr;
    glDrawArraysInstanced_t oDrawArraysInstanced = nullptr;
    glDrawElementsBaseVertex_t oDrawElementsBaseVertex = nullptr;

    void Count(int calls, int64_t indices)
    {
        g_drawCalls.fetch_add(static_cast<uint32_t>(calls), std::memory_order_relaxed);
        g_indexCount.fetch_add(static_cast<uint64_t>(indices), std::memory_order_relaxed);
    }
    void WINAPI hkDrawRangeElements(unsigned m, unsigned s, unsigned e, int count, unsigned t, const void* i)
    {
        Count(1, count);
        oDrawRangeElements(m, s, e, count, t, i);
    }
    void WINAPI hkMultiDrawElements(unsigned m, const int* count, unsigned t, const void* const* i, int n)
    {
        int64_t sum = 0;
        for (int k = 0; k < n && count; ++k)
            sum += count[k];
        Count(n, sum);
        oMultiDrawElements(m, count, t, i, n);
    }
    void WINAPI hkMultiDrawArrays(unsigned m, const int* first, const int* count, int n)
    {
        int64_t sum = 0;
        for (int k = 0; k < n && count; ++k)
            sum += count[k];
        Count(n, sum);
        oMultiDrawArrays(m, first, count, n);
    }
    void WINAPI hkDrawElementsInstanced(unsigned m, int count, unsigned t, const void* i, int inst)
    {
        Count(1, static_cast<int64_t>(count) * inst); // 1 вызов, но индексов отрисовано count * экземпляров
        oDrawElementsInstanced(m, count, t, i, inst);
    }
    void WINAPI hkDrawArraysInstanced(unsigned m, int first, int count, int inst)
    {
        Count(1, static_cast<int64_t>(count) * inst);
        oDrawArraysInstanced(m, first, count, inst);
    }
    void WINAPI hkDrawElementsBaseVertex(unsigned m, int count, unsigned t, const void* i, int base)
    {
        Count(1, count);
        oDrawElementsBaseVertex(m, count, t, i, base);
    }

    // Базовые функции по адресам ДРАЙВЕРА (wglGetProcAddress): Delphi-библиотека OpenGL берёт через неё всё подряд,
    // а не через экспорты opengl32 — экспортные хуки выше при этом ни разу не срабатывают. Свои детуры и свои
    // "оригиналы": одна функция не может быть под хуком дважды с одним трамплином.
    glDrawElements_t oDrawElementsW = nullptr;
    glDrawArrays_t oDrawArraysW = nullptr;
    using glBegin_t = void(WINAPI*)(unsigned);
    glBegin_t oBegin = nullptr, oBeginW = nullptr;

    void WINAPI hkDrawElementsW(unsigned m, int count, unsigned t, const void* i)
    {
        Count(1, count);
        oDrawElementsW(m, count, t, i);
    }
    void WINAPI hkDrawArraysW(unsigned m, int first, int count)
    {
        Count(1, count);
        oDrawArraysW(m, first, count);
    }
    // Непосредственный режим: считаем glBegin как вызов отрисовки без индексов.
    void WINAPI hkBegin(unsigned mode)
    {
        Count(1, 0);
        oBegin(mode);
    }
    void WINAPI hkBeginW(unsigned mode)
    {
        Count(1, 0);
        oBeginW(mode);
    }

    // Уже поставленные адреса: драйвер может отдать один и тот же указатель под двумя именами (X и XEXT/ARB).
    std::vector<void*> g_hookedTargets;

    template <typename Fn>
    void HookExt(const char* const* names, size_t n, Fn detour, Fn* original)
    {
        using WglGetProc = void* (WINAPI*)(const char*);
        static WglGetProc getProc = reinterpret_cast<WglGetProc>(
            GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "wglGetProcAddress"));
        if (!getProc)
            return;
        for (size_t i = 0; i < n; ++i)
        {
            void* p = getProc(names[i]);
            // wglGetProcAddress возвращает 0/1/2/3/-1 при неудаче.
            if (!p || reinterpret_cast<uintptr_t>(p) < 0x10000 || reinterpret_cast<intptr_t>(p) == -1)
                continue;
            if (std::find(g_hookedTargets.begin(), g_hookedTargets.end(), p) != g_hookedTargets.end())
                return; // тот же адрес уже под хуком
            if (Hooks::Create(names[i], p, detour, original))
            {
                g_hookedTargets.push_back(p);
                return;
            }
        }
    }

    void InstallExtDrawHooks()
    {
        static const char* const range[] = { "glDrawRangeElements", "glDrawRangeElementsEXT" };
        static const char* const multiE[] = { "glMultiDrawElements", "glMultiDrawElementsEXT" };
        static const char* const multiA[] = { "glMultiDrawArrays", "glMultiDrawArraysEXT" };
        static const char* const instE[] = { "glDrawElementsInstanced", "glDrawElementsInstancedARB",
                                             "glDrawElementsInstancedEXT" };
        static const char* const instA[] = { "glDrawArraysInstanced", "glDrawArraysInstancedARB",
                                             "glDrawArraysInstancedEXT" };
        static const char* const baseV[] = { "glDrawElementsBaseVertex" };
        static const char* const plainE[] = { "glDrawElements", "glDrawElementsEXT" };
        static const char* const plainA[] = { "glDrawArrays", "glDrawArraysEXT" };
        static const char* const begin[] = { "glBegin" };
        HookExt(plainE, 2, &hkDrawElementsW, &oDrawElementsW);
        HookExt(plainA, 2, &hkDrawArraysW, &oDrawArraysW);
        HookExt(begin, 1, &hkBeginW, &oBeginW);
        HookExt(range, 2, &hkDrawRangeElements, &oDrawRangeElements);
        HookExt(multiE, 2, &hkMultiDrawElements, &oMultiDrawElements);
        HookExt(multiA, 2, &hkMultiDrawArrays, &oMultiDrawArrays);
        HookExt(instE, 3, &hkDrawElementsInstanced, &oDrawElementsInstanced);
        HookExt(instA, 3, &hkDrawArraysInstanced, &oDrawArraysInstanced);
        HookExt(baseV, 1, &hkDrawElementsBaseVertex, &oDrawElementsBaseVertex);
        LOG_INFO("[fps] draw-call hooks on %d GL extension function(s)", static_cast<int>(g_hookedTargets.size()));
    }

    BOOL WINAPI hkSwapBuffers(HDC dc)
    {
        Hooks::InFlight inFlight;
        static bool extHooked = !kCountDraws;
        if (!extHooked)
        {
            extHooked = true;
            InstallExtDrawHooks();
        }
        // Что нарисовала игра — снимаем ДО оверлея: его вызовы отрисовки (ImGui, страница CEF) не игровые.
        uint32_t draws = g_drawCalls.load(std::memory_order_relaxed);
        uint64_t indices = g_indexCount.load(std::memory_order_relaxed);
        Overlay::OnSwapBuffers(dc); // меню рисуется поверх готового кадра
        BOOL result = oSwapBuffers(dc);
        g_drawCalls.store(0, std::memory_order_relaxed);
        g_indexCount.store(0, std::memory_order_relaxed);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        std::lock_guard lock(g_mutex);
        g_stamps[g_count % kCapacity] = now.QuadPart;
        g_draws[g_count % kCapacity] = draws;
        g_indices[g_count % kCapacity] = indices;
        ++g_count;
        return result;
    }
}

bool FrameStats::Install()
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpcFreq = static_cast<double>(f.QuadPart);
    bool ok = Hooks::CreateApi(L"gdi32.dll", "SwapBuffers", &hkSwapBuffers, &oSwapBuffers);
    if (kCountDraws)
    {
        // Счётчики отрисовки не обязательны: нет — просто нули в отчёте.
        if (!Hooks::CreateApi(L"opengl32.dll", "glDrawElements", &hkDrawElements, &oDrawElements) ||
            !Hooks::CreateApi(L"opengl32.dll", "glDrawArrays", &hkDrawArrays, &oDrawArrays))
            Console::Warn("[fps] draw call counters unavailable");
        Hooks::CreateApi(L"opengl32.dll", "glBegin", &hkBegin, &oBegin);
    }
    return ok;
}

void FrameStats::SetAutoReport(bool on)
{
    g_auto = on;
    g_lastAuto = GetTickCount64();
}

void FrameStats::Update()
{
    if (g_auto && GetTickCount64() - g_lastAuto >= 5000)
    {
        g_lastAuto = GetTickCount64();
        Report(5.0);
    }
}

namespace
{
    struct Frame { double ms; uint32_t draws; uint64_t indices; };

    // Кадры, законченные после момента from (QPC).
    std::vector<Frame> CollectFrames(int64_t from)
    {
        std::vector<Frame> frames;
        std::lock_guard lock(g_mutex);
        size_t available = std::min(g_count, kCapacity);
        for (size_t i = 1; i < available; ++i)
        {
            int64_t cur = g_stamps[(g_count - i) % kCapacity];
            int64_t prev = g_stamps[(g_count - i - 1) % kCapacity];
            if (prev < from)
                break;
            size_t at = (g_count - i) % kCapacity;
            frames.push_back({ (cur - prev) * 1000.0 / g_qpcFreq, g_draws[at], g_indices[at] });
        }
        return frames;
    }

    FrameStats::Summary Summarize(std::vector<Frame> frames)
    {
        FrameStats::Summary s;
        s.frames = frames.size();
        double total = 0, draws = 0, indices = 0;
        std::vector<double> ms;
        ms.reserve(frames.size());
        for (const Frame& f : frames)
        {
            total += f.ms;
            draws += f.draws;
            indices += static_cast<double>(f.indices);
            ms.push_back(f.ms);
        }
        std::sort(ms.begin(), ms.end());
        s.seconds = total / 1000.0;
        s.avgMs = total / ms.size();
        s.avgFps = ms.size() * 1000.0 / total;
        s.medianMs = ms[ms.size() / 2];
        s.p99Ms = ms[std::min(ms.size() - 1, static_cast<size_t>(ms.size() * 0.99))];
        s.low1Fps = 1000.0 / s.p99Ms;
        s.worstMs = ms.back();
        s.avgDraws = draws / ms.size();
        s.avgIndices = indices / ms.size();
        return s;
    }
}

double FrameStats::Now()
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart / g_qpcFreq;
}

bool FrameStats::Measure(double since, Summary* out)
{
    auto frames = CollectFrames(static_cast<int64_t>(since * g_qpcFreq));
    if (frames.size() < 2)
        return false;
    *out = Summarize(std::move(frames));
    return true;
}

void FrameStats::Report(double seconds)
{
    Summary s;
    if (!Measure(Now() - seconds, &s))
    {
        Console::Print("  fps: no frames in the last %.0f s (game minimized or not rendering?)", seconds);
        return;
    }
    Console::Print("  fps: avg %.1f | frame avg %.2f ms, median %.2f ms | 1%% low %.1f fps (%.2f ms) | worst %.2f ms | %zu frames / %.1f s",
                   s.avgFps, s.avgMs, s.medianMs, s.low1Fps, s.p99Ms, s.worstMs, s.frames, s.seconds);
    Console::Print("  draw: %.0f вызовов отрисовки на кадр, %.0f тыс. индексов (~%.0f тыс. треугольников)",
                   s.avgDraws, s.avgIndices / 1000.0, s.avgIndices / 3000.0);
}

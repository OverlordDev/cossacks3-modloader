// Проверки WndChain (core/WndChain.cpp) на настоящих окнах, без игры.
// Сценарии — то, что делают с окном игры ScriptRunner, Overlay и сторонние оверлеи:
//   * порядок «ScriptRunner раньше первого кадра, Overlay поверх, ScriptRunner перепроверяет окно» — игра падала
//     на нём бесконечной рекурсией A -> B -> A; теперь Attach видит, что до него доходят сообщения, и не трогает;
//   * чужая процедура сверху (пересылающая / глотающая незнакомые сообщения / не пересылающая вовсе);
//   * смена окна и возврат на прежнее («спящая» процедура под чужой не должна давать петли и путать окна);
//   * снятие в любом порядке, уничтоженное окно, вложенные сообщения.
#include <windows.h>
#include <cstdio>
#include <map>
#include <string>

#include "WndChain.h"

namespace
{
    int g_passed = 0, g_failed = 0;

    void Check(bool ok, const char* what, int line)
    {
        if (ok)
        {
            ++g_passed;
            return;
        }
        ++g_failed;
        std::printf("FAIL line %d: %s\n", line, what);
    }
#define CHECK(cond) Check((cond), #cond, __LINE__)

    const UINT kPing = WM_APP + 1;   // обычное сообщение: считаем, кто его видел
    const UINT kNested = WM_APP + 2; // вложенное: wParam — сколько ещё раз послать себе

    std::map<HWND, int> g_base;      // сколько kPing дошло до базовой процедуры окна
    int g_seenA = 0, g_seenB = 0, g_seenThird = 0;
    int g_trips = 0;                 // сколько раз сработала защита от рекурсии
    int g_nestedReached = 0;
    WNDPROC g_thirdPrev = nullptr;

    LRESULT CALLBACK BaseProc(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        if (m == kPing)
            ++g_base[h];
        if (m == kNested)
        {
            ++g_nestedReached;
            if (w > 0)
                SendMessageW(h, kNested, w - 1, 0);
        }
        return DefWindowProcW(h, m, w, l);
    }

    LRESULT CALLBACK ProcA(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT CALLBACK ProcB(HWND h, UINT m, WPARAM w, LPARAM l);
    WndChain::Hook g_a(ProcA);
    WndChain::Hook g_b(ProcB);

    // Так же устроены процедуры ScriptRunner и Overlay: зонд, счётчик вложенности, Next.
    LRESULT CALLBACK ProcA(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        if (g_a.Probe(m, l))
            return 1;
        WndChain::Reentry depth(g_a, h, m, w, l);
        if (depth.TooDeep())
        {
            ++g_trips;
            g_a.Repair(h);
            return WndChain::Fallback(h, m, w, l);
        }
        if (m == kPing)
            ++g_seenA;
        return g_a.Next(h, m, w, l);
    }

    LRESULT CALLBACK ProcB(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        if (g_b.Probe(m, l))
            return 1;
        WndChain::Reentry depth(g_b, h, m, w, l);
        if (depth.TooDeep())
        {
            ++g_trips;
            g_b.Repair(h);
            return WndChain::Fallback(h, m, w, l);
        }
        if (m == kPing)
            ++g_seenB;
        return g_b.Next(h, m, w, l);
    }

    // Три вида «чужих» процедур поверх нас.
    LRESULT CALLBACK ThirdForward(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        if (m == kPing)
            ++g_seenThird;
        return CallWindowProcW(g_thirdPrev, h, m, w, l);
    }

    LRESULT CALLBACK ThirdSwallow(HWND h, UINT m, WPARAM w, LPARAM l) // незнакомые зарегистрированные сообщения глотает
    {
        if (m >= 0xC000)
            return 0;
        if (m == kPing)
            ++g_seenThird;
        return CallWindowProcW(g_thirdPrev, h, m, w, l);
    }

    LRESULT CALLBACK ThirdDrop(HWND h, UINT m, WPARAM w, LPARAM l) // заменила процедуру и никуда не пересылает
    {
        if (m == kPing)
            ++g_seenThird;
        return DefWindowProcW(h, m, w, l);
    }

    HWND NewWindow()
    {
        static bool registered = false;
        static const wchar_t* kClass = L"WndChainTestWindow";
        if (!registered)
        {
            WNDCLASSW wc = {};
            wc.lpfnWndProc = BaseProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = kClass;
            RegisterClassW(&wc);
            registered = true;
        }
        return CreateWindowExW(0, kClass, L"t", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }

    WNDPROC Top(HWND h)
    {
        return reinterpret_cast<WNDPROC>(GetWindowLongPtrW(h, GWLP_WNDPROC));
    }

    WNDPROC Raw(HWND h, WNDPROC p)
    {
        return reinterpret_cast<WNDPROC>(SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(p)));
    }

    void Reset()
    {
        g_base.clear();
        g_seenA = g_seenB = g_seenThird = g_trips = g_nestedReached = 0;
        g_thirdPrev = nullptr;
    }

    void Ping(HWND h)
    {
        SendMessageW(h, kPing, 0, 0);
    }

    // ---------- сценарии ----------

    void BasicAttachDetach()
    {
        Reset();
        HWND w = NewWindow();
        WNDPROC original = Top(w);
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked);
        CHECK(g_a.OnTop(w));
        CHECK(g_a.Attach(w) == WndChain::Result::OnTop); // идемпотентно
        Ping(w);
        CHECK(g_seenA == 1 && g_base[w] == 1);
        CHECK(g_a.Detach(w));
        CHECK(Top(w) == original);
        Ping(w);
        CHECK(g_seenA == 1 && g_base[w] == 2); // после снятия — мимо нас
        CHECK(g_a.Detach(w)); // повторное снятие безвредно
        DestroyWindow(w);
    }

    // Тот самый сбой: A (ScriptRunner) встал первым, B (Overlay) — поверх, A «перепроверяет» окно на каждом такте.
    void CrashScenarioOverlayOnTop()
    {
        Reset();
        HWND w = NewWindow();
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked);
        CHECK(g_b.Attach(w) == WndChain::Result::Hooked);
        CHECK(g_b.OnTop(w) && !g_a.OnTop(w));
        for (int tick = 0; tick < 20; ++tick)
            CHECK(g_a.Attach(w) == WndChain::Result::Below);
        CHECK(g_b.OnTop(w)); // сверху по-прежнему B: A не переставлялся
        Ping(w);
        CHECK(g_seenA == 1 && g_seenB == 1 && g_base[w] == 1);
        CHECK(g_trips == 0);
        // Симметрично: B перепроверяет, пока снизу A.
        for (int tick = 0; tick < 5; ++tick)
            CHECK(g_b.Attach(w) == WndChain::Result::OnTop);
        DestroyWindow(w);
    }

    void ForwardingThirdOnTop()
    {
        Reset();
        HWND w = NewWindow();
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked);
        g_thirdPrev = Raw(w, ThirdForward); // Steam/NVIDIA: встали поверх и пересылают дальше
        CHECK(g_thirdPrev != nullptr);
        for (int tick = 0; tick < 10; ++tick)
            CHECK(g_a.Attach(w) == WndChain::Result::Below);
        CHECK(Top(w) == ThirdForward);
        Ping(w);
        CHECK(g_seenThird == 1 && g_seenA == 1 && g_base[w] == 1 && g_trips == 0);
        // Снятие: мы не сверху — спим, но пересылаем.
        CHECK(!g_a.Detach(w));
        CHECK(g_a.InChain());
        Ping(w);
        CHECK(g_seenThird == 2 && g_seenA == 2 && g_base[w] == 2);
        // Чужая отпустила — теперь можно.
        Raw(w, g_thirdPrev);
        CHECK(g_a.Release());
        CHECK(!g_a.InChain());
        DestroyWindow(w);
    }

    void GameReplacedProcedure()
    {
        Reset();
        HWND w = NewWindow();
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked);
        g_thirdPrev = Raw(w, ThirdDrop); // игра/библиотека заменила процедуру, нас выкинув
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked); // сообщения до нас не доходят — ставимся заново
        CHECK(g_a.OnTop(w));
        Ping(w);
        CHECK(g_seenA == 1 && g_seenThird == 1 && g_base[w] == 0 && g_trips == 0); // дальше — их процедура, не база
        CHECK(g_a.Detach(w));
        CHECK(Top(w) == ThirdDrop);
        DestroyWindow(w);
    }

    // Чужая процедура глотает незнакомые сообщения: зонд до нас не доходит, мы ставимся поверх и получаем петлю
    // A -> чужая -> A. Рекурсия обрывается защитой, цепочка перевешивается на базовую процедуру окна.
    void SwallowingThirdMakesLoopThatIsCut()
    {
        Reset();
        HWND w = NewWindow();
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked);
        g_thirdPrev = Raw(w, ThirdSwallow);
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked); // зонд проглочен — иначе узнать нельзя
        Ping(w);                                          // петля: сообщение не дошло до базы, но игра жива
        CHECK(g_trips >= 1);
        CHECK(g_base[w] == 0);
        const int trips = g_trips;
        Ping(w);                                          // после перевешивания A -> база
        CHECK(g_base[w] == 1);
        CHECK(g_trips == trips);
        DestroyWindow(w);
    }

    // Окно A -> окно B -> обратно на A, пока на A под нашей процедурой чужая.
    void WindowSwitchAndBack()
    {
        Reset();
        HWND w1 = NewWindow(), w2 = NewWindow();
        CHECK(g_a.Attach(w1) == WndChain::Result::Hooked);
        CHECK(g_b.Attach(w1) == WndChain::Result::Hooked); // B поверх A
        CHECK(!g_a.Detach(w1));                            // A «спит»: поверх B
        CHECK(g_a.Attach(w2) == WndChain::Result::Hooked); // у A теперь второе окно
        Ping(w1);
        Ping(w2);
        CHECK(g_base[w1] == 1 && g_base[w2] == 1); // каждое окно дошло до СВОЕЙ базы, не чужой
        CHECK(g_seenA == 2 && g_seenB == 1);       // A видел w1 (спящая) и w2
        // Игра вернулась на w1: Attach не должен ставить A второй раз поверх B.
        CHECK(g_a.Attach(w1) == WndChain::Result::Below);
        Ping(w1);
        CHECK(g_trips == 0 && g_base[w1] == 2);
        // Снятие в «неудобном» порядке.
        CHECK(!g_a.Release());   // с w2 A снялся, а на w1 она под B — нельзя
        CHECK(g_a.InChain());
        CHECK(g_b.Release());    // B сверху — снялся
        CHECK(g_a.Release());    // теперь A сверху
        CHECK(!g_a.InChain() && !g_b.InChain());
        CHECK(Top(w1) == BaseProc && Top(w2) == BaseProc);
        DestroyWindow(w1);
        DestroyWindow(w2);
    }

    void DestroyedWindow()
    {
        Reset();
        HWND w = NewWindow();
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked);
        CHECK(g_a.InChain());
        DestroyWindow(w);
        CHECK(!g_a.InChain());
        CHECK(g_a.Release());
        CHECK(g_a.Attach(w) == WndChain::Result::Failed);
    }

    void NestedMessages()
    {
        Reset();
        HWND w = NewWindow();
        CHECK(g_a.Attach(w) == WndChain::Result::Hooked);
        CHECK(g_b.Attach(w) == WndChain::Result::Hooked);
        SendMessageW(w, kNested, 10, 0); // 11 уровней вложенности (по 2 процедуры на каждый) — обычная жизнь
        CHECK(g_nestedReached == 11 && g_trips == 0);
        g_nestedReached = 0;
        // Очень глубокая, но честная вложенность: у каждого уровня свои параметры — это не петля, доходит до конца.
        SendMessageW(w, kNested, 200, 0);
        CHECK(g_nestedReached == 201 && g_trips == 0);
        CHECK(Top(w) == ProcB); // и цепочку при этом никто не «чинил»
        g_b.Release();
        g_a.Release();
        CHECK(Top(w) == BaseProc);
        DestroyWindow(w);
    }
}

int main()
{
    BasicAttachDetach();
    CrashScenarioOverlayOnTop();
    ForwardingThirdOnTop();
    GameReplacedProcedure();
    SwallowingThirdMakesLoopThatIsCut();
    WindowSwitchAndBack();
    DestroyedWindow();
    NestedMessages();
    std::printf("wndchain_test: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}

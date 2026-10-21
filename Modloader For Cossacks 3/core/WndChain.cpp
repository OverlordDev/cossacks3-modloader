#include "pch.h"
#include "WndChain.h"

#include <algorithm>

namespace
{
    // Зарегистрированное сообщение: у всех наших хуков одно, адресуется через lParam (адрес процедуры).
    UINT ProbeMessage()
    {
        static const UINT message = RegisterWindowMessageW(L"Cossacks3ModLoader.WndChain.Probe");
        return message;
    }

    WNDPROC TopProc(HWND hwnd, bool unicode)
    {
        return reinterpret_cast<WNDPROC>(
            unicode ? GetWindowLongPtrW(hwnd, GWLP_WNDPROC) : GetWindowLongPtrA(hwnd, GWLP_WNDPROC));
    }

    WNDPROC SetTopProc(HWND hwnd, bool unicode, WNDPROC proc)
    {
        const LONG_PTR value = reinterpret_cast<LONG_PTR>(proc);
        return reinterpret_cast<WNDPROC>(unicode ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC, value)
                                                 : SetWindowLongPtrA(hwnd, GWLP_WNDPROC, value));
    }

    struct Exclusive
    {
        explicit Exclusive(SRWLOCK& l) : lock(l) { AcquireSRWLockExclusive(&lock); }
        ~Exclusive() { ReleaseSRWLockExclusive(&lock); }
        SRWLOCK& lock;
    };

    struct Shared
    {
        explicit Shared(SRWLOCK& l) : lock(l) { AcquireSRWLockShared(&lock); }
        ~Shared() { ReleaseSRWLockShared(&lock); }
        SRWLOCK& lock;
    };

    int& Depth()
    {
        static thread_local int depth = 0;
        return depth;
    }

    // Последние сообщения, пришедшие в наши процедуры на этом потоке (кольцо по глубине вложенности).
    struct Frame
    {
        const void* owner;
        HWND hwnd;
        UINT msg;
        WPARAM wp;
        LPARAM lp;
    };
    constexpr int kRing = 16;
    Frame* Frames()
    {
        static thread_local Frame ring[kRing] = {};
        return ring;
    }

    // Процедура, стоявшая на окне до первого из наших хуков, — на случай, если цепочку придётся чинить.
    // Общая на все хуки процесса: у каждого хука свой список окон, а «до нас всех» — одно на окно.
    struct BaseEntry
    {
        HWND hwnd;
        WNDPROC proc;
    };
    SRWLOCK g_baseLock = SRWLOCK_INIT;
    std::vector<BaseEntry>& Bases()
    {
        static std::vector<BaseEntry> bases;
        return bases;
    }
    std::vector<WNDPROC>& Ours() // процедуры всех хуков процесса: «базой» они быть не могут
    {
        static std::vector<WNDPROC> ours;
        return ours;
    }

    void NoteBase(HWND hwnd, WNDPROC ours, WNDPROC top)
    {
        Exclusive guard(g_baseLock);
        auto& list = Ours();
        if (std::find(list.begin(), list.end(), ours) == list.end())
            list.push_back(ours);
        auto& bases = Bases();
        bases.erase(std::remove_if(bases.begin(), bases.end(), [](const BaseEntry& e) { return !IsWindow(e.hwnd); }),
                    bases.end());
        for (const BaseEntry& e : bases)
            if (e.hwnd == hwnd)
                return;
        if (std::find(list.begin(), list.end(), top) == list.end())
            bases.push_back({ hwnd, top });
    }

    WNDPROC BaseOf(HWND hwnd)
    {
        Shared guard(g_baseLock);
        for (const BaseEntry& e : Bases())
            if (e.hwnd == hwnd)
                return e.proc;
        return nullptr;
    }
}

namespace WndChain
{
    Hook::Hook(WNDPROC proc) : proc_(proc) {}

    Hook::Link* Hook::Find(HWND hwnd)
    {
        for (Link& l : links_)
            if (l.hwnd == hwnd)
                return &l;
        return nullptr;
    }

    void Hook::Purge()
    {
        // Окно умерло — процедура вместе с ним. Запись держим только пока она кому-то нужна: рядом со спящей
        // процедурой на живом окне.
        links_.erase(std::remove_if(links_.begin(), links_.end(), [](const Link& l) { return !IsWindow(l.hwnd); }),
                     links_.end());
    }

    bool Hook::Probe(UINT msg, LPARAM lp) const
    {
        if (msg != ProbeMessage() || lp != reinterpret_cast<LPARAM>(proc_))
            return false;
        hit_.store(true);
        return true;
    }

    Hook::Probed Hook::Reachable(HWND hwnd) const
    {
        // Без блокировок: SendMessage вызовет процедуры (в том числе наши, они берут замок для Next).
        hit_.store(false);
        DWORD_PTR ignored = 0;
        if (!SendMessageTimeoutW(hwnd, ProbeMessage(), 0, reinterpret_cast<LPARAM>(proc_),
                                 SMTO_ABORTIFHUNG | SMTO_NORMAL, 300, &ignored))
            return Probed::Unknown; // окно не ответило (занято загрузкой): решать нечем, оставляем как есть
        return hit_.load() ? Probed::Yes : Probed::No;
    }

    Result Hook::Attach(HWND hwnd)
    {
        if (!hwnd || !IsWindow(hwnd))
            return Result::Failed;
        const bool uni = IsWindowUnicode(hwnd) != FALSE;
        const WNDPROC top = TopProc(hwnd, uni);
        if (top == proc_)
            return Result::OnTop;
        NoteBase(hwnd, proc_, top);

        bool known = false;     // уже вешались на это окно и числимся в цепочке
        bool decided = false;   // зонд про именно этого «верхнего» уже спрашивали
        bool reachable = false;
        {
            Exclusive guard(lock_);
            Purge();
            if (Link* l = Find(hwnd); l && l->inChain)
            {
                known = true;
                if (l->probedTop == top)
                {
                    decided = true;
                    reachable = l->reachable;
                }
            }
        }
        if (known && !decided)
        {
            switch (Reachable(hwnd))
            {
            case Probed::Unknown:
                return Result::Below; // не знаем — не трогаем: ошибиться в эту сторону безопаснее
            case Probed::Yes:
                reachable = true;
                break;
            case Probed::No:
                reachable = false;
                break;
            }
            Exclusive guard(lock_);
            if (Link* l = Find(hwnd))
            {
                l->probedTop = top;
                l->reachable = reachable;
            }
        }
        if (known && reachable)
            return Result::Below;

        // Ставим. Запись — до подмены: сообщение, пришедшее сразу после неё, уже найдёт «следующую».
        {
            Exclusive guard(lock_);
            Link* l = Find(hwnd);
            if (!l)
            {
                links_.push_back({});
                l = &links_.back();
                l->hwnd = hwnd;
            }
            l->prev = top;
            l->uni = uni;
            l->inChain = true;
            l->probedTop = nullptr;
            l->reachable = false;
        }
        const WNDPROC prev = SetTopProc(hwnd, uni, proc_);
        if (prev != top) // между чтением и подменой кто-то успел встать — «следующая» именно он
        {
            Exclusive guard(lock_);
            if (Link* l = Find(hwnd))
                l->prev = prev;
        }
        return Result::Hooked;
    }

    bool Hook::OnTop(HWND hwnd) const
    {
        return hwnd && IsWindow(hwnd) && TopProc(hwnd, IsWindowUnicode(hwnd) != FALSE) == proc_;
    }

    bool Hook::Detach(HWND hwnd)
    {
        Link copy;
        {
            Shared guard(lock_);
            const Link* found = nullptr;
            for (const Link& l : links_)
                if (l.hwnd == hwnd)
                    found = &l;
            if (!found || !found->inChain)
                return true;
            copy = *found;
        }
        bool removed = false;
        if (!IsWindow(hwnd))
            removed = true;
        else if (TopProc(hwnd, copy.uni) == proc_)
        {
            SetTopProc(hwnd, copy.uni, copy.prev);
            removed = true;
        }
        if (removed)
        {
            // Запись остаётся: процедура, уже начавшая выполняться на другом потоке, дойдёт до Next().
            Exclusive guard(lock_);
            if (Link* l = Find(hwnd))
                l->inChain = false;
        }
        return removed;
    }

    bool Hook::Release()
    {
        std::vector<HWND> windows;
        {
            Shared guard(lock_);
            for (const Link& l : links_)
                if (l.inChain)
                    windows.push_back(l.hwnd);
        }
        bool free = true;
        for (HWND hwnd : windows)
            if (!Detach(hwnd))
                free = false;
        return free;
    }

    bool Hook::InChain() const
    {
        Shared guard(lock_);
        for (const Link& l : links_)
            if (l.inChain && IsWindow(l.hwnd))
                return true;
        return false;
    }

    LRESULT Hook::Next(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) const
    {
        WNDPROC prev = nullptr;
        bool uni = true;
        {
            Shared guard(lock_);
            for (const Link& l : links_)
                if (l.hwnd == hwnd)
                {
                    prev = l.prev;
                    uni = l.uni;
                    break;
                }
        }
        if (!prev)
            return Fallback(hwnd, msg, wp, lp);
        return uni ? CallWindowProcW(prev, hwnd, msg, wp, lp) : CallWindowProcA(prev, hwnd, msg, wp, lp);
    }

    bool Hook::Repair(HWND hwnd)
    {
        const WNDPROC base = BaseOf(hwnd);
        if (!base)
            return false;
        Exclusive guard(lock_);
        Link* l = Find(hwnd);
        if (!l || !l->inChain || l->prev == base)
            return false;
        l->prev = base;
        l->probedTop = nullptr;
        l->reachable = false;
        return true;
    }

    Reentry::Reentry(const Hook& owner, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) : depth_(++Depth())
    {
        Frames()[depth_ & (kRing - 1)] = { &owner, hwnd, msg, wp, lp };
    }

    Reentry::~Reentry() { --Depth(); }

    bool Reentry::TooDeep() const
    {
        if (depth_ <= kMaxDepth)
            return false;
        const Frame& now = Frames()[depth_ & (kRing - 1)];
        for (int back = 1; back <= kRing / 2; ++back)
        {
            const Frame& earlier = Frames()[(depth_ - back) & (kRing - 1)];
            if (earlier.owner == now.owner && earlier.hwnd == now.hwnd && earlier.msg == now.msg &&
                earlier.wp == now.wp && earlier.lp == now.lp)
                return true;
        }
        return false;
    }

    LRESULT Fallback(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        return IsWindowUnicode(hwnd) ? DefWindowProcW(hwnd, msg, wp, lp) : DefWindowProcA(hwnd, msg, wp, lp);
    }
}

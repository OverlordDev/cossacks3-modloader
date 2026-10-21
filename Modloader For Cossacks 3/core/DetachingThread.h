#pragma once

#include <thread>
#include <utility>

// std::thread, который при уничтожении отцепляется, а не вызывает std::terminate.
//
// Нужен для потоков, живущих в статических объектах (очередь заданий хаба, поток аудио). При закрытии игры система
// гасит остальные потоки ДО выгрузки DLL, а статические деструкторы выполняются уже в DLL_PROCESS_DETACH: joinable
// std::thread там завершал бы процесс аварийно (0xC0000409) на каждом выходе из игры. Поток к тому времени мёртв —
// отцепить его безопасно. Штатная выгрузка модлоадера (Shutdown) по-прежнему join'ит потоки сама.
class DetachingThread
{
public:
    DetachingThread() = default;
    template <class F, class... Args>
    explicit DetachingThread(F&& f, Args&&... args) : thread_(std::forward<F>(f), std::forward<Args>(args)...)
    {
    }
    DetachingThread(DetachingThread&&) = default;
    DetachingThread& operator=(DetachingThread&& other) noexcept
    {
        if (thread_.joinable())
            thread_.detach();
        thread_ = std::move(other.thread_);
        return *this;
    }
    DetachingThread(const DetachingThread&) = delete;
    DetachingThread& operator=(const DetachingThread&) = delete;
    ~DetachingThread()
    {
        if (thread_.joinable())
            thread_.detach();
    }

    bool joinable() const { return thread_.joinable(); }
    void join() { thread_.join(); }
    void detach() { thread_.detach(); }
    std::thread::id get_id() const { return thread_.get_id(); }

private:
    std::thread thread_;
};

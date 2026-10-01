#pragma once

#include <functional>

// Отладочная консоль модлоадера.
namespace Console
{
    bool Init(const wchar_t* title);
    void Shutdown();

    void Info(const char* fmt, ...);
    void Warn(const char* fmt, ...);
    void Error(const char* fmt, ...);
    void Print(const char* fmt, ...); // без времени и тега
    // Сообщение для ЧЕЛОВЕКА (игрока, автора мода): попадает в консоль и в modloader.log. Обычный Info — только в подробный журнал.
    void Note(const char* fmt, ...);

    // Режим разработчика: подробная диагностика (кадры браузера, окна, вставки в скрипты).
    // Включён, если есть файл <игра>/modloader/dev.txt. Журналов два, оба перезаписываются при каждом запуске:
    //   modloader.log        — для людей: вывод модов, загрузка модов, настоящие проблемы (правило — IsHuman в Console.cpp);
    //   modloader.debug.log  — ВСЁ, что выводится: для разработчика модлоадера и «лог с чужого ПК».
    bool Dev();

    // Последние строки вывода (без цвета) — для отчёта о сбое. Не ждёт блокировку: если поток
    // упал посреди записи в лог, вернёт пустой список, а не повиснет.
    std::vector<std::string> Recent(size_t count);
    void Dev(const char* fmt, ...);

    // Ввод из консоли в отдельном потоке. Строки (UTF-8) отдаются пачкой в PollInput:
    // одна строка — обычный ввод, несколько — вставка из буфера обмена.
    void StartInput(std::function<void(const std::vector<std::string>&)> onLines);
    void PollInput(); // из цикла модлоадера
    void StopInput();
}

#define LOG_INFO(...)  Console::Info(__VA_ARGS__)
#define LOG_WARN(...)  Console::Warn(__VA_ARGS__)
#define LOG_ERROR(...) Console::Error(__VA_ARGS__)
#define LOG_DEV(...)   do { if (Console::Dev()) Console::Dev(__VA_ARGS__); } while (0)

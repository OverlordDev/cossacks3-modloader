#pragma once

// HTTPS-клиент для ModHub: WinHTTP (системный, без лишних зависимостей).
//
// Правила безопасности (мод — это код в процессе игры, поэтому качаем только от GitHub):
//   * только https, и только хосты из белого списка (GitHub и его CDN); редиректы идут вручную и
//     каждый переход проверяется заново — «открытый редирект» на чужой хост не пройдёт;
//   * сертификаты проверяет система, отключить проверку нельзя;
//   * токен GitHub уходит только на api.github.com и никогда не пишется в журнал;
//   * размер ответа ограничен, скачивание можно отменить.
// Вызывать из любого потока, кроме главного потока игры (запросы блокируют).
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>

namespace Http
{
    struct Options
    {
        std::string accept = "application/json";
        std::string token;               // персональный токен GitHub; уходит только на api.github.com
        std::string etag;                // If-None-Match: кэш индекса
        int64_t maxBytes = 64LL << 20;   // предел размера ответа
        int timeoutMs = 20000;
        std::atomic<bool>* cancel = nullptr;
        std::function<void(int64_t done, int64_t total)> progress; // total = -1, если сервер не сказал
        std::wstring saveTo;             // писать тело в файл (через .part), а не в память
    };

    struct Result
    {
        int status = 0;                  // HTTP-код; 0 — до ответа не дошли (см. error)
        std::string body;                // пусто, если saveTo
        std::string etag, contentType, finalUrl;
        int64_t bytes = 0;
        std::string error;               // транспорт, политика, отмена, превышение размера
        std::map<std::string, std::string> headers; // имена в нижнем регистре
        bool Ok() const { return error.empty() && status >= 200 && status < 300; }
    };

    Result Get(const std::string& url, const Options& opt = {});

    // Разрешён ли хост политикой (для проверки адресов до запроса).
    bool HostAllowed(const std::string& host, bool secure);
    // Только для тестов: дополнительно разрешить хост:порт по обычному http (локальный mock-сервер).
    void AllowTestHost(const std::string& host, int port);

    // Версия модлоадера для User-Agent
    void SetUserAgent(const std::string& ua);

    std::string Sha256Hex(const void* data, size_t size);
    bool Sha256File(const std::wstring& path, std::string* hex, int64_t* size = nullptr);
}

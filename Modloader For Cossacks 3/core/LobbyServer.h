#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Свой публичный сервер Cossacks 3 — замена официального, которого больше нет (LOBBY.md).
//
// Клиент игры ходит на сервер из data/resources/servers.dat по TCP (порт 31523). Пакет: заголовок 14 байт
// { u32 size, u16 cmd, u32 id1, u32 id2 } (little-endian) + size байт данных. Сервер ведёт лобби (игроки, комнаты, чат)
// и ПЕРЕСЫЛАЕТ игровой трафик комнаты: от хозяина — всем, от остальных — хозяину (сама игра идёт через сервер).
//
// Ядро не зависит от игры: им пользуются и DLL модлоадера (вкладка Lobby, таблица lobby), и отдельный c3server.exe.
// Все публичные методы потокобезопасны; сеть крутится в одном собственном потоке (WSAPoll, без блокировок на клиентов).
namespace Lobby
{
    struct Config
    {
        uint16_t port = 31523;
        std::string bind = "0.0.0.0";   // "127.0.0.1" — только этот компьютер
        std::string auth = "open";      // "open": любой вход принимается; "accounts": регистрация и пароли
        std::string dataDir;            // куда писать accounts.json (пусто — аккаунты только в памяти)
        std::string motd;               // сообщение после входа (пусто — нет)
        int maxClients = 256;
        int maxPerAddress = 16;         // одновременных соединений с одного адреса
        int idleLoginSeconds = 60;      // не вошедшее соединение закрывается через столько секунд
        bool trace = false;             // в журнал (Debug) — КАЖДЫЙ пакет: код, отправитель, размер; для разбора настоящих матчей
    };

    struct PlayerInfo
    {
        uint32_t id = 0;
        std::string nick;
        std::string address;
        std::string props;
        uint8_t status = 1;             // 1 лобби, 3 в комнате, 5 хозяин комнаты, 0x0b в игре, 0x0f хозяин в игре
        uint32_t room = 0;              // id хозяина комнаты (0 — не в комнате)
    };

    struct RoomInfo
    {
        uint32_t host = 0;
        std::string description;       // "название"\t"пароль"\t[0|h]сборка
        std::string info;               // %d|%d|%d|%d|%d|%d
        std::vector<uint32_t> players;  // хозяин первым
        bool started = false;
    };

    struct Stats
    {
        uint64_t connections = 0;       // принято соединений за всё время
        uint64_t logins = 0;
        uint64_t loginFailures = 0;
        uint64_t packetsIn = 0, packetsOut = 0;
        uint64_t bytesIn = 0, bytesOut = 0;
        uint64_t unknownPackets = 0;
        uint64_t gamesStarted = 0;
    };

    // Сколько пакетов каждой команды пришло от клиентов (в том числе пересланных): так видно, что говорит настоящая игра.
    struct CommandStat
    {
        uint16_t cmd = 0;
        uint64_t count = 0;
        uint64_t bytes = 0;
        bool known = false;             // команда есть в таблице сервера (иначе пакет игнорируется)
    };

    struct Snapshot
    {
        bool running = false;
        uint16_t port = 0;
        std::string bind;
        std::string auth;
        int connected = 0;              // соединений (в том числе ещё не вошедших)
        int accounts = 0;
        std::vector<PlayerInfo> players;
        std::vector<RoomInfo> rooms;
        Stats stats;
        std::vector<CommandStat> commands; // по возрастанию кода
    };

    enum class LogLevel { Debug, Info, Warn, Error };
    using LogSink = std::function<void(LogLevel, const std::string&)>;

    class Server
    {
    public:
        Server();
        ~Server();
        Server(const Server&) = delete;
        Server& operator=(const Server&) = delete;

        // Слушать порт. false — не удалось (error: причина). Повторный Start без Stop — ошибка.
        bool Start(const Config& config, std::string* error);
        void Stop();
        bool Running() const;
        Snapshot GetSnapshot() const;

        // Приёмник журнала (вызывается из потока сервера). Ставить до Start.
        void SetLogSink(LogSink sink);

        // Кикнуть игрока с сервера по id (true — такой был).
        bool Kick(uint32_t id);
        // Системное сообщение в общий чат (от имени сервера).
        void Broadcast(const std::string& text);

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };

    // Для тестов и отладки: допустимый ли ник (латиница, цифры, ()+-_.[], 4..16).
    bool IsValidNick(const std::string& nick);
    // Привести произвольную строку к допустимому нику (подчёркивания вместо лишнего, дополнение до 4 знаков).
    std::string MakeNick(const std::string& raw);
}

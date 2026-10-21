// c3server — свой публичный сервер Cossacks 3 (замена умершему официальному). Консольная программа на ядре
// core/LobbyServer.cpp — том же, что встроено в DLL модлоадера (вкладка Lobby в меню Insert).
//
//   c3server.exe [--port 31523] [--bind 0.0.0.0] [--auth open|accounts] [--data папка] [--motd "текст"]
//                [--idle секунд] [--max-clients N] [--max-per-address N] [--quiet] [--debug]
//
// Команды в консоли сервера: who, rooms, stats, kick <id>, say <текст>, help, quit.
// Подробности — LOBBY.md.
#include "pch.h"
#include "LobbyServer.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

namespace
{
    std::atomic<bool> g_quit{ false };
    std::mutex g_out;
    bool g_debug = false;
    bool g_quiet = false;

    BOOL WINAPI OnCtrl(DWORD)
    {
        g_quit = true;
        return TRUE;
    }

    std::string Stamp()
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        char b[16];
        std::snprintf(b, sizeof(b), "%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond);
        return b;
    }

    void Print(const std::string& line)
    {
        std::lock_guard<std::mutex> lock(g_out);
        std::cout << line << std::endl;
    }

    void Usage()
    {
        std::cout << "c3server — свой публичный сервер Cossacks 3\n"
                     "  --port N             порт (по умолчанию 31523)\n"
                     "  --bind IP            адрес прослушивания (0.0.0.0 — все; 127.0.0.1 — только этот компьютер)\n"
                     "  --auth open|accounts open: любой вход принимается, ник берётся из поля «ключ игры»;\n"
                     "                       accounts: регистрация с паролем (accounts.json в папке --data)\n"
                     "  --data DIR           папка для accounts.json (по умолчанию .\\data)\n"
                     "  --motd TEXT          сообщение при входе\n"
                     "  --idle N             сколько секунд ждать вход (по умолчанию 60)\n"
                     "  --max-clients N      всего соединений (256)\n"
                     "  --max-per-address N  с одного адреса (16)\n"
                     "  --quiet              не печатать входы/выходы\n"
                     "  --debug              печатать подробности протокола\n";
    }

    void PrintWho(const Lobby::Snapshot& s)
    {
        std::ostringstream o;
        o << "игроков: " << s.players.size() << ", соединений: " << s.connected << ", комнат: " << s.rooms.size() << "\n";
        for (const auto& p : s.players)
            o << "  #" << p.id << "  " << p.nick << "  " << p.address << "  статус 0x" << std::hex << int(p.status)
              << std::dec << (p.room ? "  комната #" + std::to_string(p.room) : "") << "\n";
        std::cout << o.str();
    }

    void PrintRooms(const Lobby::Snapshot& s)
    {
        std::ostringstream o;
        if (s.rooms.empty())
            o << "комнат нет\n";
        for (const auto& r : s.rooms)
        {
            std::string name = r.description.substr(0, r.description.find('\t'));
            o << "  #" << r.host << "  \"" << name << "\"  игроков " << r.players.size() << (r.started ? "  [идёт игра]" : "") << "\n";
        }
        std::cout << o.str();
    }
}

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    Lobby::Config cfg;
    cfg.dataDir = ".\\data";
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc)
            {
                std::cerr << "нет значения у " << name << "\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--port") cfg.port = static_cast<uint16_t>(std::atoi(next("--port").c_str()));
        else if (a == "--bind") cfg.bind = next("--bind");
        else if (a == "--auth") cfg.auth = next("--auth");
        else if (a == "--data") cfg.dataDir = next("--data");
        else if (a == "--motd") cfg.motd = next("--motd");
        else if (a == "--idle") cfg.idleLoginSeconds = std::atoi(next("--idle").c_str());
        else if (a == "--max-clients") cfg.maxClients = std::atoi(next("--max-clients").c_str());
        else if (a == "--max-per-address") cfg.maxPerAddress = std::atoi(next("--max-per-address").c_str());
        else if (a == "--quiet") g_quiet = true;
        else if (a == "--debug") g_debug = true;
        else if (a == "--help" || a == "-h" || a == "/?") { Usage(); return 0; }
        else { std::cerr << "неизвестный параметр: " << a << "\n"; Usage(); return 2; }
    }
    if (cfg.auth != "open" && cfg.auth != "accounts")
    {
        std::cerr << "--auth: open или accounts\n";
        return 2;
    }

    SetConsoleCtrlHandler(OnCtrl, TRUE);
    Lobby::Server server;
    server.SetLogSink([](Lobby::LogLevel level, const std::string& msg) {
        if (level == Lobby::LogLevel::Debug && !g_debug)
            return;
        if (g_quiet && level == Lobby::LogLevel::Info && msg.rfind("lobby server", 0) != 0)
            return;
        const char* tag = level == Lobby::LogLevel::Error ? "ERR " : level == Lobby::LogLevel::Warn ? "WARN" :
                          level == Lobby::LogLevel::Debug ? "dbg " : "    ";
        Print(Stamp() + " " + tag + " " + msg);
    });

    std::string error;
    if (!server.Start(cfg, &error))
    {
        std::cerr << "не удалось запустить сервер: " << error << "\n";
        return 1;
    }
    std::cout << "Готово. Команды: who, rooms, stats, kick <id>, say <текст>, quit (Ctrl+C тоже останавливает).\n";
    if (cfg.bind == "0.0.0.0")
        std::cout << "Игроки вписывают адрес этого компьютера в data\\resources\\servers.dat: <IP>:" << cfg.port << "\n";

    // Ввод команд — в отдельном потоке: основной ждёт Ctrl+C.
    std::thread input([&] {
        std::string line;
        while (!g_quit && std::getline(std::cin, line))
        {
            std::istringstream is(line);
            std::string cmd;
            is >> cmd;
            if (cmd == "quit" || cmd == "exit" || cmd == "stop")
                g_quit = true;
            else if (cmd == "who")
                PrintWho(server.GetSnapshot());
            else if (cmd == "rooms")
                PrintRooms(server.GetSnapshot());
            else if (cmd == "stats")
            {
                const Lobby::Snapshot s = server.GetSnapshot();
                std::cout << "соединений принято " << s.stats.connections << ", входов " << s.stats.logins << ", отказов "
                          << s.stats.loginFailures << ", партий " << s.stats.gamesStarted << ", пакетов in/out "
                          << s.stats.packetsIn << "/" << s.stats.packetsOut << ", байт in/out " << s.stats.bytesIn << "/"
                          << s.stats.bytesOut << ", неизвестных пакетов " << s.stats.unknownPackets << "\n";
            }
            else if (cmd == "kick")
            {
                unsigned id = 0;
                is >> id;
                std::cout << (server.Kick(id) ? "отключён\n" : "нет такого соединения\n");
            }
            else if (cmd == "say")
            {
                std::string text;
                std::getline(is, text);
                if (!text.empty() && text[0] == ' ')
                    text.erase(0, 1);
                server.Broadcast(text);
            }
            else if (cmd == "help" || cmd == "?")
                std::cout << "who, rooms, stats, kick <id>, say <текст>, quit\n";
            else if (!cmd.empty())
                std::cout << "неизвестная команда (help)\n";
        }
    });
    input.detach();

    while (!g_quit)
        Sleep(100);
    std::cout << "Останавливаю...\n";
    server.Stop();
    return 0;
}

#include "pch.h"
#include "LobbyApi.h"
#include "Console.h"
#include "Events.h"
#include "Game.h"
#include "JsonLua.h"
#include "LobbyServer.h"
#include "Overlay.h"
#include "ScriptRunner.h"

#include <winsock2.h>
#include <ws2tcpip.h>

// Lua собран как C++ — заголовки без extern "C".
#include "lua.h"
#include "lauxlib.h"

#include "imgui.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <cstdarg>
#include <future>
#include <sstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace
{
    using Json = JsonLua::Json;

    // ───────────── настройки ─────────────
    struct Settings
    {
        std::string server;               // куда ходит игра: "host[:port]"; пусто — список серверов игры не трогаем
        bool autostart = false;           // поднимать свой сервер при запуске игры
        uint16_t port = 31523;
        std::string bind = "0.0.0.0";
        std::string auth = "open";
        std::string motd;
    };

    Settings g_set;
    Lobby::Server g_server;
    std::mutex g_logMu;
    std::deque<std::string> g_log;
    std::atomic<bool> g_installed{ false };
    std::string g_lastError;

    fs::path GameDir()
    {
        wchar_t buf[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        return fs::path(buf).parent_path();
    }
    fs::path LoaderDir() { return GameDir() / L"modloader"; }
    fs::path ConfigPath() { return LoaderDir() / L"lobby.json"; }
    std::string DataDir() { return (LoaderDir() / L"data" / L"lobby").string(); }

    std::string Stamp()
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        char b[16];
        std::snprintf(b, sizeof(b), "%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond);
        return b;
    }

    void PushLog(const std::string& line)
    {
        std::lock_guard<std::mutex> lock(g_logMu);
        g_log.push_back(Stamp() + " " + line);
        while (g_log.size() > 300)
            g_log.pop_front();
    }

    void OnServerLog(Lobby::LogLevel level, const std::string& msg)
    {
        // Человеку — вход/выход/комнаты (Note), подробности протокола — в подробный журнал.
        switch (level)
        {
        case Lobby::LogLevel::Debug: LOG_DEV("[lobby] %s", msg.c_str()); break;
        case Lobby::LogLevel::Info: Console::Note("[lobby] %s", msg.c_str()); PushLog(msg); break;
        case Lobby::LogLevel::Warn: LOG_WARN("[lobby] %s", msg.c_str()); PushLog("WARN " + msg); break;
        case Lobby::LogLevel::Error: LOG_ERROR("[lobby] %s", msg.c_str()); PushLog("ERROR " + msg); break;
        }
    }

    void LoadSettings()
    {
        g_set = Settings();
        std::ifstream in(ConfigPath(), std::ios::binary);
        if (!in)
            return;
        Json j = Json::parse(in, nullptr, false);
        if (j.is_discarded() || !j.is_object())
            return;
        g_set.server = j.value("server", "");
        if (j.contains("host") && j["host"].is_object())
        {
            const Json& h = j["host"];
            g_set.autostart = h.value("enabled", false);
            const int port = h.value("port", 31523);
            if (port > 0 && port < 65536)
                g_set.port = static_cast<uint16_t>(port);
            g_set.bind = h.value("bind", "0.0.0.0");
            g_set.auth = h.value("auth", "open");
            g_set.motd = h.value("motd", "");
        }
        if (g_set.auth != "open" && g_set.auth != "accounts")
            g_set.auth = "open";
    }

    void SaveSettings()
    {
        Json j;
        j["server"] = g_set.server;
        j["host"] = { { "enabled", g_set.autostart }, { "port", g_set.port }, { "bind", g_set.bind },
                      { "auth", g_set.auth }, { "motd", g_set.motd } };
        std::error_code ec;
        fs::create_directories(LoaderDir(), ec);
        std::ofstream out(ConfigPath(), std::ios::binary | std::ios::trunc);
        out << j.dump(2);
    }

    // ───────────── адреса ─────────────
    // "host[:port]" -> host, port (31523 по умолчанию). false — не похоже на адрес.
    bool SplitAddress(const std::string& s, std::string* host, int* port)
    {
        std::string h = s;
        int p = 31523;
        const size_t colon = h.rfind(':');
        if (colon != std::string::npos)
        {
            const std::string ps = h.substr(colon + 1);
            if (ps.empty() || ps.size() > 5 || ps.find_first_not_of("0123456789") != std::string::npos)
                return false;
            p = std::atoi(ps.c_str());
            h = h.substr(0, colon);
        }
        if (h.empty() || h.size() > 253 || p <= 0 || p > 65535)
            return false;
        for (char c : h)
            if (!(isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_'))
                return false;
        *host = h;
        *port = p;
        return true;
    }

    // IPv4-адреса этого компьютера (не loopback) — что сообщить друзьям.
    std::vector<std::string> LocalAddresses()
    {
        static std::mutex mu;
        static std::vector<std::string> cache;
        static ULONGLONG stamp = 0;
        std::lock_guard<std::mutex> lock(mu);
        const ULONGLONG now = GetTickCount64();
        if (stamp && now - stamp < 5000)
            return cache;
        stamp = now;
        cache.clear();
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0)
            return cache;
        char host[256] = {};
        if (gethostname(host, sizeof(host)) == 0)
        {
            addrinfo hints = {};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* res = nullptr;
            if (getaddrinfo(host, nullptr, &hints, &res) == 0)
            {
                for (addrinfo* a = res; a; a = a->ai_next)
                {
                    char buf[64] = {};
                    const sockaddr_in* sa = reinterpret_cast<const sockaddr_in*>(a->ai_addr);
                    InetNtopA(AF_INET, const_cast<IN_ADDR*>(&sa->sin_addr), buf, sizeof(buf));
                    if (std::strncmp(buf, "127.", 4) != 0 && std::strncmp(buf, "169.254.", 8) != 0)
                        cache.push_back(buf);
                }
                freeaddrinfo(res);
            }
        }
        WSACleanup();
        return cache;
    }

    // ───────────── список серверов игры ─────────────
    // Игра берёт серверы из data/resources/servers.dat при запуске (gConnectIPList). Подставляем свой адрес
    // в этот список — файл править не нужно, а смена адреса действует сразу, без перезапуска игры.
    bool ApplyServerList()
    {
        if (g_set.server.empty())
            return false;
        std::string host;
        int port = 0;
        if (!SplitAddress(g_set.server, &host, &port))
        {
            LOG_WARN("[lobby] bad server address in settings: %s", g_set.server.c_str());
            return false;
        }
        const std::string entry = host + ":" + std::to_string(port);
        std::string result;
        const bool ok = ScriptRunner::Call("gConnectIPList[0] := ML_ARG;\ngConnectIPCount := 1;\ngConnectIPIndex := 0;",
                                           entry, &result);
        if (!ok)
            LOG_WARN("[lobby] cannot set the game's server list: %s", ScriptRunner::LastError().c_str());
        else
            LOG_DEV("[lobby] the game's server list is now: %s", entry.c_str());
        return ok;
    }

    // ───────────── самопроверка ─────────────
    // Подключает ЭТУ игру (настоящий клиент) к серверу на 127.0.0.1 и несколько раз записывает, что клиент видит:
    // сколько игроков и комнат, свой ник и id. Это проверка протокола настоящим клиентом, а не имитацией.
    std::atomic<bool> g_selftestRunning{ false };

    struct SelfTestOptions
    {
        int rounds = 8;          // сколько раз по 2 секунды записывать картину клиента
        bool createRoom = false; // игра сама создаёт комнату (проверка 0x19c/0x19d настоящим клиентом)
        bool chat = false;       // и пишет в общий чат
        bool menu = false;       // открывает меню модлоадера на вкладке Lobby и снимает кадр с ним (modloader/lobby_tab.bmp)
        // Режим «аккаунты»: игра регистрируется нативом LanPublicServerRegister (как форма регистрации), затем
        // входит заново с тем же паролем и, наконец, с неверным. Сервер при этом должен быть в режиме accounts.
        bool accounts = false;
    };

    void RunSelfTest(int port, SelfTestOptions opt = {})
    {
        if (g_selftestRunning.exchange(true))
            return;
        Console::Note("[lobby] self-test: connecting this game to 127.0.0.1:%d", port);
        PushLog("self-test: connecting this game to 127.0.0.1:" + std::to_string(port));
        std::string r;
        const bool ok = ScriptRunner::Call(
            "LanShutdown;\n"
            "LanSetMyEmail('selftest@example.com');\n"
            "LanSetMyPassword('selftest1');\n"
            "LanSetMyCDKey('SelfTest');\n"
            "gint_gui_connectserverstate := 2;\n"
            "LanPublicServerEnter('127.0.0.1', StrToInt(ML_ARG));",
            std::to_string(port), &r);
        if (!ok)
        {
            LOG_WARN("[lobby] self-test: the connect script failed: %s", ScriptRunner::LastError().c_str());
            g_selftestRunning = false;
            return;
        }
        std::thread([opt] {
            for (int round = 0; round < opt.rounds; ++round)
            {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                ScriptRunner::RunOnGameThread([round, opt] {
                    std::string out;
                    if (opt.menu && round == 0)
                        Overlay::OpenMenu("Lobby");
                    if (opt.menu && round == opt.rounds - 2)
                    {
                        RECT rc = {};
                        if (GetClientRect(Overlay::RenderWindow(), &rc))
                        {
                            const std::string shot = (LoaderDir() / L"lobby_tab.bmp").string();
                            Overlay::QueueCaptureWithOverlay(shot, 0, 0, rc.right, rc.bottom);
                            Console::Note("[lobby] self-test: frame with the menu queued -> %s", shot.c_str());
                        }
                    }
                    if (opt.menu && round == opt.rounds - 1)
                        Overlay::CloseMenu();
                    if (opt.accounts && (round == 1 || round == 5 || round == 9))
                    {
                        // 1: регистрация (как форма: ник, страна, сведения о профиле, затем Register);
                        // 5: вход под тем же паролем; 9: вход с неверным паролем.
                        std::string r;
                        const char* script = round == 1
                            ? "LanSetMyNick('RegNick1');\n"
                              "LanSetMyCountry('');\n"
                              "var previnfo, newinfo : String;\n"
                              "_misc_LanCombinePlayerInfo(previnfo, newinfo);\n"
                              "LanSetMyProfInfo(newinfo);\n"
                              "LanPublicServerRegister;"
                            : "LanShutdown;\n"
                              "LanSetMyEmail('selftest@example.com');\n"
                              "LanSetMyPassword(ML_ARG);\n"
                              "LanSetMyCDKey('SelfTest');\n"
                              "gint_gui_connectserverstate := 2;\n"
                              "LanPublicServerEnter('127.0.0.1', 31523);";
                        // порт в нативе — тот же, что у сервера: ML_ARG несёт пароль, порт берём из настроек
                        std::string code = script;
                        if (round != 1)
                        {
                            const std::string needle = "31523";
                            code.replace(code.find(needle), needle.size(), std::to_string(g_set.port));
                        }
                        const bool ok = ScriptRunner::Call(code, round == 9 ? "wrongpass1" : "selftest1", &r);
                        Console::Note("[lobby] self-test: %s %s",
                                      round == 1 ? "register" : round == 5 ? "login again" : "login with a wrong password",
                                      ok ? "called" : "FAILED");
                    }
                    if (opt.createRoom && round == 3)
                    {
                        std::string r;
                        const bool made = ScriptRunner::Call(
                            "LanCreateGame('', #34 + 'E2E room' + #34 + #9 + #34 + #34 + #9 + '008C7', '0', 4);", "", &r);
                        Console::Note("[lobby] self-test: LanCreateGame %s", made ? "called" : "FAILED");
                    }
                    if (opt.chat && round == 5)
                    {
                        std::string r;
                        const bool sent = ScriptRunner::Call("LanPublicServerSendMessage(0, 'hello from the game');", "", &r);
                        Console::Note("[lobby] self-test: chat message %s", sent ? "sent" : "FAILED");
                    }
                    const bool good = ScriptRunner::Call(
                        "var n, i : Integer; var names : String;\n"
                        "names := '';\n"
                        "n := LanPublicServerGetClientsCount;\n"
                        "for i := 0 to n - 1 do\n"
                        "   names := names + LanPublicServerGetClientNickByIndex(i) + ',';\n"
                        "ML_RET('clients=' + IntToStr(n) + ' [' + names + '] sessions=' + IntToStr(LanPublicServerGetSessionsCount)"
                        " + ' me=' + LanMyInfoName + '#' + IntToStr(LanMyInfoID));",
                        "", &out);
                    if (good)
                        Console::Note("[lobby] self-test #%d: %s", round + 1, out.c_str());
                    else
                        LOG_WARN("[lobby] self-test #%d: cannot query the client: %s", round + 1, ScriptRunner::LastError().c_str());
                    if (good)
                        PushLog("self-test: " + out);
                    std::string chat;
                    if (ScriptRunner::Call("ML_RET('chatind=' + IntToStr(gInternetShell.chatind));", "", &chat))
                        Console::Note("[lobby] self-test #%d: %s", round + 1, chat.c_str());
                });
            }
            g_selftestRunning = false;
        }).detach();
    }

    // ───────────── сценарий проверки (несколько экземпляров игры) ─────────────
    // Dev (нужен modloader/dev.txt): переменная окружения C3ML_E2E_SCRIPT — путь к файлу сценария, C3ML_INSTANCE —
    // имя экземпляра (журнал сценария: modloader/e2e_<имя>.log). Так проверяют то, что одним клиентом не проверить:
    // вход нескольких настоящих игр на один сервер, комнату, старт партии. Строки '@команда' управляют драйвером,
    // остальные — код Pascal для машины GUI игры, он исполняется блоком (до следующей команды):
    //   @name <текст>                    заголовок в журнале
    //   @server [порт] [open|accounts]   поднять сервер лобби в этой игре
    //   @connect <host[:порт]>           направить игру на сервер (список серверов игры)
    //   @wait <секунд>
    //   @until <секунд> <выражение>      ждать, пока выражение Pascal истинно (опрос 2 раза в секунду); таймаут — провал
    //   @try <секунд> <выражение>        то же, таймаут — только запись в журнале, сценарий идёт дальше
    //   @log <текст>
    //   @value <выражение>               записать значение выражения (строкой)
    //   @shot <имя>                      кадр игры вместе с меню -> modloader/e2e_<экземпляр>_<имя>.bmp
    //   @end                             успех, конец сценария
    // Итог — строка «E2E RESULT: ok|FAIL» в журнале сценария.
    struct E2eStep
    {
        std::string cmd; // "" — код Pascal
        std::string text;
        double seconds = 0;
        int line = 0;
    };

    bool StartServer(std::string* error); // определена ниже

    std::atomic<bool> g_e2eStop{ false };
    std::atomic<int> g_e2eRunning{ 0 };

    void E2eLog(const std::string& instance, const char* fmt, ...)
    {
        char buf[2048];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        SYSTEMTIME t;
        GetLocalTime(&t);
        char head[32];
        snprintf(head, sizeof(head), "%02d:%02d:%02d.%03d  ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        std::ofstream out(LoaderDir() / (L"e2e_" + std::wstring(instance.begin(), instance.end()) + L".log"),
                          std::ios::binary | std::ios::app);
        out << head << buf << "\r\n";
        Console::Note("[e2e %s] %s", instance.c_str(), buf);
    }

    std::vector<E2eStep> ParseE2eScript(const std::string& text)
    {
        std::vector<E2eStep> steps;
        std::string block;
        int blockLine = 0, lineNo = 0;
        auto flush = [&] {
            if (block.find_first_not_of(" \t\r\n") != std::string::npos)
                steps.push_back({ "", block, 0, blockLine });
            block.clear();
        };
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line))
        {
            ++lineNo;
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const size_t first = line.find_first_not_of(" \t");
            if (first == std::string::npos || line[first] != '@')
            {
                if (block.empty())
                    blockLine = lineNo;
                block += line + "\n";
                continue;
            }
            flush();
            std::istringstream ls(line.substr(first + 1));
            E2eStep s;
            s.line = lineNo;
            ls >> s.cmd;
            if (s.cmd == "wait" || s.cmd == "until" || s.cmd == "try")
                ls >> s.seconds;
            std::getline(ls, s.text);
            const size_t b = s.text.find_first_not_of(" \t");
            s.text = b == std::string::npos ? "" : s.text.substr(b);
            steps.push_back(s);
        }
        flush();
        return steps;
    }

    // Выполнить на главном потоке игры и дождаться (до timeoutMs). false — не дождались.
    bool OnGameThread(std::function<void()> fn, int timeoutMs = 30000)
    {
        auto done = std::make_shared<std::promise<void>>();
        std::future<void> f = done->get_future();
        ScriptRunner::RunOnGameThread([fn, done] {
            fn();
            done->set_value();
        });
        return f.wait_for(std::chrono::milliseconds(timeoutMs)) == std::future_status::ready;
    }

    void RunE2eScript(std::vector<E2eStep> steps, std::string instance)
    {
        ++g_e2eRunning;
        std::thread([steps = std::move(steps), instance] {
            bool failed = false;
            bool ended = false;
            auto fail = [&](const E2eStep& s, const std::string& why) {
                E2eLog(instance, "FAIL (line %d): %s", s.line, why.c_str());
                failed = true;
            };
            for (const E2eStep& s : steps)
            {
                if (g_e2eStop || failed || ended)
                    break;
                if (s.cmd.empty())
                {
                    std::string out;
                    bool ok = false;
                    if (!OnGameThread([&] { ok = ScriptRunner::Call(s.text, "", &out); }))
                    {
                        fail(s, "game thread did not answer");
                        break;
                    }
                    if (!ok)
                    {
                        fail(s, "script failed: " + ScriptRunner::LastError());
                        break;
                    }
                    if (!out.empty())
                        E2eLog(instance, "pascal(line %d) -> %s", s.line, out.c_str());
                }
                else if (s.cmd == "name" || s.cmd == "log")
                    E2eLog(instance, "%s", s.text.c_str());
                else if (s.cmd == "wait")
                    std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(s.seconds * 1000)));
                else if (s.cmd == "server")
                {
                    std::istringstream ls(s.text);
                    int port = 0;
                    std::string auth;
                    ls >> port >> auth;
                    if (port > 0 && port < 65536)
                        g_set.port = static_cast<uint16_t>(port);
                    if (auth == "open" || auth == "accounts")
                        g_set.auth = auth;
                    std::string err;
                    if (g_server.Running() || StartServer(&err))
                        E2eLog(instance, "server listening on %s:%d (%s)", g_set.bind.c_str(), g_set.port, g_set.auth.c_str());
                    else
                        fail(s, "server did not start: " + err);
                }
                else if (s.cmd == "connect")
                {
                    g_set.server = s.text;
                    bool ok = false;
                    OnGameThread([&] { ok = ApplyServerList(); });
                    E2eLog(instance, "game server list -> %s (%s)", s.text.c_str(), ok ? "ok" : "FAILED");
                    if (!ok)
                        fail(s, "cannot apply the server list");
                }
                else if (s.cmd == "until" || s.cmd == "try")
                {
                    const std::string code = "if (" + s.text + ") then ML_RET('1') else ML_RET('0');";
                    const ULONGLONG until = GetTickCount64() + static_cast<ULONGLONG>(s.seconds * 1000);
                    bool truth = false;
                    std::string lastError;
                    while (!g_e2eStop)
                    {
                        std::string out;
                        bool ok = false;
                        OnGameThread([&] { ok = ScriptRunner::Call(code, "", &out); });
                        if (ok && out == "1")
                        {
                            truth = true;
                            break;
                        }
                        if (!ok)
                            lastError = ScriptRunner::LastError();
                        if (GetTickCount64() >= until)
                            break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    }
                    if (truth)
                        E2eLog(instance, "ok: %s", s.text.c_str());
                    else if (s.cmd == "try")
                        E2eLog(instance, "not reached in %.0f s (continuing): %s %s", s.seconds, s.text.c_str(), lastError.c_str());
                    else
                        fail(s, "not reached in " + std::to_string(static_cast<int>(s.seconds)) + " s: " + s.text + " " + lastError);
                }
                else if (s.cmd == "value")
                {
                    std::string out;
                    bool ok = false;
                    OnGameThread([&] { ok = ScriptRunner::Call("ML_RET(" + s.text + ");", "", &out); });
                    E2eLog(instance, "%s = %s", s.text.c_str(), ok ? out.c_str() : ("(error: " + ScriptRunner::LastError() + ")").c_str());
                }
                else if (s.cmd == "shot")
                {
                    OnGameThread([&] {
                        RECT rc = {};
                        if (GetClientRect(Overlay::RenderWindow(), &rc))
                        {
                            const std::wstring name = L"e2e_" + std::wstring(instance.begin(), instance.end()) + L"_" +
                                                      std::wstring(s.text.begin(), s.text.end()) + L".bmp";
                            Overlay::QueueCaptureWithOverlay((LoaderDir() / name).string(), 0, 0, rc.right, rc.bottom);
                        }
                    });
                    std::this_thread::sleep_for(std::chrono::milliseconds(1500)); // кадр снимается в ближайшем SwapBuffers
                    E2eLog(instance, "shot %s", s.text.c_str());
                }
                else if (s.cmd == "stats")
                {
                    const Lobby::Snapshot snap = g_server.GetSnapshot();
                    std::string line;
                    for (const Lobby::CommandStat& c : snap.commands)
                    {
                        char b[96];
                        snprintf(b, sizeof(b), " 0x%03X%s:%llu/%llu", c.cmd, c.known ? "" : "(unknown)",
                                 static_cast<unsigned long long>(c.count), static_cast<unsigned long long>(c.bytes));
                        line += b;
                    }
                    E2eLog(instance, "server packets (count/bytes):%s", line.c_str());
                }
                else if (s.cmd == "end")
                    ended = true;
                else
                    fail(s, "unknown command @" + s.cmd);
            }
            E2eLog(instance, "E2E RESULT: %s", failed ? "FAIL" : (ended || !g_e2eStop ? "ok" : "stopped"));
            --g_e2eRunning;
        }).detach();
    }

    // Запуск по переменным окружения (из события game.menu, один раз).
    void MaybeStartE2eScript()
    {
        wchar_t path[MAX_PATH * 2] = {};
        if (!Console::Dev() || !GetEnvironmentVariableW(L"C3ML_E2E_SCRIPT", path, static_cast<DWORD>(std::size(path))) || !path[0])
            return;
        wchar_t inst[64] = {};
        GetEnvironmentVariableW(L"C3ML_INSTANCE", inst, 64);
        std::string instance;
        for (const wchar_t* p = inst; *p; ++p)
            instance.push_back(static_cast<char>(*p));
        if (instance.empty())
            instance = "main";
        std::ifstream in(fs::path(path), std::ios::binary);
        if (!in)
        {
            E2eLog(instance, "cannot read the script %ls", path);
            return;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        E2eLog(instance, "script started: %ls", path);
        RunE2eScript(ParseE2eScript(ss.str()), instance);
    }

    // ───────────── Json для Lua ─────────────
    Json PlayerJson(const Lobby::PlayerInfo& p)
    {
        return { { "id", p.id }, { "nick", p.nick }, { "address", p.address }, { "status", p.status },
                 { "room", p.room }, { "props", p.props } };
    }

    Json RoomJson(const Lobby::RoomInfo& r)
    {
        Json players = Json::array();
        for (uint32_t id : r.players)
            players.push_back(id);
        return { { "host", r.host }, { "description", r.description }, { "info", r.info }, { "players", players },
                 { "started", r.started } };
    }

    Json StatusJson()
    {
        const Lobby::Snapshot s = g_server.GetSnapshot();
        Json j;
        j["running"] = s.running;
        j["port"] = s.running ? s.port : g_set.port;
        j["bind"] = s.running ? s.bind : g_set.bind;
        j["auth"] = s.running ? s.auth : g_set.auth;
        j["players"] = static_cast<int>(s.players.size());
        j["rooms"] = static_cast<int>(s.rooms.size());
        j["connected"] = s.connected;
        j["accounts"] = s.accounts;
        j["server"] = g_set.server;
        j["autostart"] = g_set.autostart;
        Json addrs = Json::array();
        for (const std::string& a : LocalAddresses())
            addrs.push_back(a + ":" + std::to_string(g_set.port));
        j["addresses"] = addrs;
        j["games"] = s.stats.gamesStarted;
        Json cmds = Json::array();
        for (const Lobby::CommandStat& c : s.commands)
        {
            char hex[16];
            snprintf(hex, sizeof(hex), "0x%03X", c.cmd);
            cmds.push_back({ { "cmd", hex }, { "count", c.count }, { "bytes", c.bytes }, { "known", c.known } });
        }
        j["commands"] = cmds;
        return j;
    }

    // ───────────── запуск/остановка ─────────────
    bool StartServer(std::string* error)
    {
        Lobby::Config c;
        c.port = g_set.port;
        c.bind = g_set.bind;
        c.auth = g_set.auth;
        c.motd = g_set.motd;
        c.dataDir = DataDir();
        wchar_t trace[8] = {};
        c.trace = Console::Dev() && GetEnvironmentVariableW(L"C3ML_LOBBY_TRACE", trace, 8) && trace[0] == L'1';
        g_server.SetLogSink(OnServerLog);
        std::string err;
        const bool ok = g_server.Start(c, &err);
        if (!ok)
        {
            g_lastError = err;
            LOG_WARN("[lobby] cannot start the server: %s", err.c_str());
            PushLog("ERROR cannot start: " + err);
        }
        else
            g_lastError.clear();
        if (error)
            *error = err;
        return ok;
    }

    // ───────────── Lua ─────────────
    int PushJson(lua_State* L, const Json& j)
    {
        JsonLua::ToLua(L, j);
        return 1;
    }

    int l_status(lua_State* L) { return PushJson(L, StatusJson()); }

    int l_players(lua_State* L)
    {
        Json a = Json::array();
        for (const auto& p : g_server.GetSnapshot().players)
            a.push_back(PlayerJson(p));
        return PushJson(L, a);
    }

    int l_rooms(lua_State* L)
    {
        Json a = Json::array();
        for (const auto& r : g_server.GetSnapshot().rooms)
            a.push_back(RoomJson(r));
        return PushJson(L, a);
    }

    int l_start(lua_State* L)
    {
        if (lua_type(L, 1) == LUA_TTABLE)
        {
            Json o = JsonLua::FromLua(L, 1);
            if (o.is_object())
            {
                if (o.contains("port") && o["port"].is_number())
                {
                    const int p = o["port"].get<int>();
                    if (p > 0 && p < 65536)
                        g_set.port = static_cast<uint16_t>(p);
                }
                if (o.contains("bind") && o["bind"].is_string())
                    g_set.bind = o["bind"].get<std::string>();
                if (o.contains("auth") && o["auth"].is_string())
                {
                    const std::string a = o["auth"].get<std::string>();
                    if (a == "open" || a == "accounts")
                        g_set.auth = a;
                }
                if (o.contains("motd") && o["motd"].is_string())
                    g_set.motd = o["motd"].get<std::string>();
            }
        }
        std::string err;
        if (g_server.Running())
        {
            lua_pushboolean(L, 1);
            return 1;
        }
        if (!StartServer(&err))
        {
            lua_pushnil(L);
            lua_pushstring(L, err.c_str());
            return 2;
        }
        lua_pushboolean(L, 1);
        return 1;
    }

    int l_stop(lua_State*)
    {
        g_server.Stop();
        return 0;
    }

    int l_connect(lua_State* L)
    {
        const std::string addr = luaL_optstring(L, 1, "");
        if (!addr.empty())
        {
            std::string h;
            int p = 0;
            if (!SplitAddress(addr, &h, &p))
                return luaL_error(L, "lobby.connect: expected host[:port], got '%s'", addr.c_str());
            g_set.server = h + ":" + std::to_string(p);
        }
        else
            g_set.server.clear();
        SaveSettings();
        lua_pushboolean(L, ApplyServerList() ? 1 : 0);
        return 1;
    }

    int l_config(lua_State* L)
    {
        Json j = { { "server", g_set.server }, { "autostart", g_set.autostart }, { "port", g_set.port },
                   { "bind", g_set.bind }, { "auth", g_set.auth }, { "motd", g_set.motd } };
        return PushJson(L, j);
    }

    int l_setConfig(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        Json o = JsonLua::FromLua(L, 1);
        if (o.is_object())
        {
            if (o.contains("autostart") && o["autostart"].is_boolean())
                g_set.autostart = o["autostart"].get<bool>();
            if (o.contains("port") && o["port"].is_number())
            {
                const int p = o["port"].get<int>();
                if (p > 0 && p < 65536)
                    g_set.port = static_cast<uint16_t>(p);
            }
            if (o.contains("bind") && o["bind"].is_string())
                g_set.bind = o["bind"].get<std::string>();
            if (o.contains("auth") && o["auth"].is_string())
            {
                const std::string a = o["auth"].get<std::string>();
                if (a == "open" || a == "accounts")
                    g_set.auth = a;
            }
            if (o.contains("motd") && o["motd"].is_string())
                g_set.motd = o["motd"].get<std::string>();
            if (o.contains("server") && o["server"].is_string())
                g_set.server = o["server"].get<std::string>();
        }
        SaveSettings();
        return 0;
    }

    int l_kick(lua_State* L)
    {
        lua_pushboolean(L, g_server.Kick(static_cast<uint32_t>(luaL_checkinteger(L, 1))) ? 1 : 0);
        return 1;
    }

    int l_say(lua_State* L)
    {
        g_server.Broadcast(luaL_checkstring(L, 1));
        return 0;
    }

    int l_log(lua_State* L)
    {
        const int n = static_cast<int>(luaL_optinteger(L, 1, 50));
        std::lock_guard<std::mutex> lock(g_logMu);
        lua_newtable(L);
        int i = 1;
        const size_t from = g_log.size() > static_cast<size_t>(std::max(n, 0)) ? g_log.size() - n : 0;
        for (size_t k = from; k < g_log.size(); ++k)
        {
            lua_pushstring(L, g_log[k].c_str());
            lua_rawseti(L, -2, i++);
        }
        return 1;
    }

    int l_selftest(lua_State* L)
    {
        if (!g_server.Running())
        {
            std::string err;
            if (!StartServer(&err))
            {
                lua_pushnil(L);
                lua_pushstring(L, err.c_str());
                return 2;
            }
        }
        SelfTestOptions opt;
        if (lua_type(L, 1) == LUA_TTABLE)
        {
            Json o = JsonLua::FromLua(L, 1);
            if (o.is_object())
            {
                if (o.contains("rounds") && o["rounds"].is_number())
                    opt.rounds = std::max(1, std::min(o["rounds"].get<int>(), 300));
                opt.createRoom = o.value("createRoom", false);
                opt.chat = o.value("chat", false);
            }
        }
        RunSelfTest(g_set.port, opt);
        lua_pushboolean(L, 1);
        return 1;
    }

    // ───────────── вкладка меню ─────────────
    char g_serverBuf[128] = {};
    char g_motdBuf[160] = {};
    int g_portField = 31523;
    int g_bindIndex = 0;
    int g_authIndex = 0;
    bool g_tabInit = false;
    int g_kickId = 0;

    void SyncTabFromSettings()
    {
        std::snprintf(g_serverBuf, sizeof(g_serverBuf), "%s", g_set.server.c_str());
        std::snprintf(g_motdBuf, sizeof(g_motdBuf), "%s", g_set.motd.c_str());
        g_portField = g_set.port;
        g_bindIndex = g_set.bind == "127.0.0.1" ? 1 : 0;
        g_authIndex = g_set.auth == "accounts" ? 1 : 0;
        g_tabInit = true;
    }
}

// ───────────── публичное ─────────────
void LobbyApi::Install()
{
    LoadSettings();
    g_installed = true;
    g_server.SetLogSink(OnServerLog);

    // Меню показано (и список серверов игры уже прочитан) — подставляем наш адрес.
    Events::Subscribe("game.menu", [](const std::string&, const std::string&) {
        ApplyServerList();
        static bool once = false;
        if (once)
            return;
        once = true;
        MaybeStartE2eScript(); // сценарий нескольких экземпляров игры (C3ML_E2E_SCRIPT, dev)
        // Файл-метка для проверки без рук (разработка): lobby_selftest.txt рядом с lobby.json.
        const fs::path marker = LoaderDir() / L"lobby_selftest.txt";
        std::error_code ec;
        if (Console::Dev() && fs::exists(marker, ec))
        {
            SelfTestOptions opt;
            {
                std::ifstream in(marker);
                std::string line;
                while (std::getline(in, line))
                {
                    if (line.rfind("rounds=", 0) == 0)
                        opt.rounds = std::max(1, std::min(std::atoi(line.c_str() + 7), 300));
                    else if (line.rfind("createroom=1", 0) == 0)
                        opt.createRoom = true;
                    else if (line.rfind("chat=1", 0) == 0)
                        opt.chat = true;
                    else if (line.rfind("menu=1", 0) == 0)
                        opt.menu = true;
                    else if (line.rfind("auth=accounts", 0) == 0)
                        opt.accounts = true;
                }
            }
            fs::remove(marker, ec);
            if (opt.accounts)
                g_set.auth = "accounts"; // только на этот запуск: SaveSettings здесь не зовём
            g_set.server = "127.0.0.1:" + std::to_string(g_set.port);
            std::string err;
            if (!g_server.Running())
                StartServer(&err);
            ApplyServerList();
            RunSelfTest(g_set.port, opt);
        }
    });
    Events::Subscribe("gui.DoCreate", [](const std::string&, const std::string&) { ApplyServerList(); });

    if (g_set.autostart)
    {
        std::string err;
        StartServer(&err);
    }
}

void LobbyApi::Shutdown()
{
    if (!g_installed.exchange(false))
        return;
    g_e2eStop = true; // поток сценария исполняет код этой DLL: дождёмся его выхода
    for (int i = 0; i < 100 && g_e2eRunning.load() > 0; ++i)
        Sleep(50);
    g_server.Stop();
}

void LobbyApi::Fill(lua_State* L)
{
    auto set = [&](const char* name, lua_CFunction f) {
        lua_pushcfunction(L, f);
        lua_setfield(L, -2, name);
    };
    set("status", l_status);
    set("players", l_players);
    set("rooms", l_rooms);
    set("start", l_start);
    set("stop", l_stop);
    set("connect", l_connect);
    set("config", l_config);
    set("setConfig", l_setConfig);
    set("kick", l_kick);
    set("say", l_say);
    set("log", l_log);
    set("selftest", l_selftest);
}

void LobbyApi::DrawTab()
{
    if (!g_tabInit)
        SyncTabFromSettings();

    ImGui::TextWrapped("Своё лобби вместо умерших официальных серверов Cossacks 3. "
                       "Хозяин запускает сервер ниже и сообщает друзьям адрес; остальные вписывают его в «Подключение».");
    ImGui::Separator();

    // ── подключение этой игры ──
    ImGui::TextUnformatted("Подключение (куда ходит эта игра)");
    ImGui::SetNextItemWidth(260);
    ImGui::InputText("##server", g_serverBuf, sizeof(g_serverBuf));
    ImGui::SameLine();
    if (ImGui::Button("Применить"))
    {
        std::string h;
        int p = 0;
        if (g_serverBuf[0] == 0)
            g_set.server.clear();
        else if (SplitAddress(g_serverBuf, &h, &p))
            g_set.server = h + ":" + std::to_string(p);
        SaveSettings();
        ApplyServerList();
        SyncTabFromSettings();
    }
    ImGui::SameLine();
    if (ImGui::Button("Этот компьютер"))
    {
        g_set.server = "127.0.0.1:" + std::to_string(g_set.port);
        SaveSettings();
        ApplyServerList();
        SyncTabFromSettings();
    }
    ImGui::SameLine();
    if (ImGui::Button("Как в игре"))
    {
        g_set.server.clear();
        SaveSettings();
        SyncTabFromSettings();
    }
    if (g_set.server.empty())
        ImGui::TextDisabled("Сейчас: список серверов игры не меняется (data/resources/servers.dat).");
    else
        ImGui::Text("Сейчас: игра ходит на %s. Откройте в игре «Сетевая игра».", g_set.server.c_str());
    ImGui::TextDisabled("Формат: адрес[:порт], порт по умолчанию 31523. Применяется сразу, перезапуск игры не нужен.");

    ImGui::Separator();
    // ── сервер ──
    const bool running = g_server.Running();
    ImGui::TextUnformatted("Сервер на этом компьютере");
    ImGui::BeginDisabled(running);
    ImGui::SetNextItemWidth(100);
    ImGui::InputInt("порт", &g_portField, 0, 0);
    if (g_portField < 1) g_portField = 1;
    if (g_portField > 65535) g_portField = 65535;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    const char* binds[] = { "для всех (0.0.0.0)", "только этот компьютер (127.0.0.1)" };
    ImGui::Combo("слушать", &g_bindIndex, binds, 2);
    ImGui::SetNextItemWidth(330);
    const char* auths[] = { "открытый: ник из e-mail (или «ключа»)", "аккаунты: регистрация с паролем" };
    ImGui::Combo("вход", &g_authIndex, auths, 2);
    ImGui::SetNextItemWidth(360);
    ImGui::InputText("сообщение при входе", g_motdBuf, sizeof(g_motdBuf));
    ImGui::EndDisabled();

    if (!running)
    {
        if (ImGui::Button("Запустить сервер"))
        {
            g_set.port = static_cast<uint16_t>(g_portField);
            g_set.bind = g_bindIndex == 1 ? "127.0.0.1" : "0.0.0.0";
            g_set.auth = g_authIndex == 1 ? "accounts" : "open";
            g_set.motd = g_motdBuf;
            std::string err;
            StartServer(&err);
            SaveSettings();
        }
    }
    else if (ImGui::Button("Остановить сервер"))
        g_server.Stop();
    ImGui::SameLine();
    if (ImGui::Checkbox("запускать вместе с игрой", &g_set.autostart))
        SaveSettings();
    if (!g_lastError.empty() && !running)
        ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1.0f), "Не удалось: %s", g_lastError.c_str());

    if (running)
    {
        const Lobby::Snapshot s = g_server.GetSnapshot();
        ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f), "Работает: порт %u, %s. Игроков %zu, комнат %zu, соединений %d.",
                           s.port, s.auth == "accounts" ? "аккаунты" : "открытый вход", s.players.size(), s.rooms.size(),
                           s.connected);
        const std::vector<std::string> addrs = LocalAddresses();
        if (s.bind == "127.0.0.1")
            ImGui::TextUnformatted("Слушает только этот компьютер: 127.0.0.1");
        else if (addrs.empty())
            ImGui::TextUnformatted("Адрес этого компьютера в сети не определён (проверьте подключение).");
        else
        {
            ImGui::TextUnformatted("Сообщите друзьям адрес (локальная сеть / VPN):");
            for (const std::string& a : addrs)
                ImGui::BulletText("%s:%u", a.c_str(), s.port);
            ImGui::TextDisabled("Через интернет — проброс порта %u (TCP) на роутере, либо VPN-сеть (Radmin/ZeroTier/Hamachi).", s.port);
        }

        if (ImGui::BeginTable("players", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("id");
            ImGui::TableSetupColumn("ник");
            ImGui::TableSetupColumn("адрес");
            ImGui::TableSetupColumn("где");
            ImGui::TableSetupColumn("");
            ImGui::TableHeadersRow();
            for (const auto& p : s.players)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::Text("%u", p.id);
                ImGui::TableNextColumn(); ImGui::TextUnformatted(p.nick.c_str());
                ImGui::TableNextColumn(); ImGui::TextUnformatted(p.address.c_str());
                ImGui::TableNextColumn();
                if (p.status == 0x0B || p.status == 0x0F)
                    ImGui::Text("в игре (комната #%u)", p.room);
                else if (p.room)
                    ImGui::Text("в комнате #%u", p.room);
                else
                    ImGui::TextUnformatted("в лобби");
                ImGui::TableNextColumn();
                ImGui::PushID(static_cast<int>(p.id));
                if (ImGui::SmallButton("кик"))
                    g_server.Kick(p.id);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        for (const auto& r : s.rooms)
        {
            const std::string name = r.description.substr(0, r.description.find('\t'));
            ImGui::BulletText("комната #%u «%s»: %zu игр.%s", r.host, name.c_str(), r.players.size(), r.started ? ", идёт игра" : "");
        }
    }

    ImGui::Separator();
    if (ImGui::Button("Проверить этой игрой"))
    {
        if (!g_server.Running())
        {
            g_set.port = static_cast<uint16_t>(g_portField);
            g_set.bind = "127.0.0.1";
            std::string err;
            StartServer(&err);
        }
        g_set.server = "127.0.0.1:" + std::to_string(g_set.port);
        SaveSettings();
        ApplyServerList();
        RunSelfTest(g_set.port);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("подключает эту игру к серверу на этом компьютере; итог — в журнале ([lobby] self-test)");

    if (ImGui::CollapsingHeader("Журнал"))
    {
        std::lock_guard<std::mutex> lock(g_logMu);
        ImGui::BeginChild("lobbylog", ImVec2(0, 140), true);
        for (const std::string& l : g_log)
            ImGui::TextUnformatted(l.c_str());
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4)
            ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();
    }
}

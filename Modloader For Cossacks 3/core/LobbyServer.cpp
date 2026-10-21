#include "pch.h"
#include "LobbyServer.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>

#include "json/json.hpp"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

// Протокол и его происхождение — LOBBY.md. Коротко: формат кадров и раскладки пакетов сверены с разбором клиента
// (cossacks.exe 2.2.3: диспетчер TXLan, коды событий входа/регистрации) и с открытым LAN-сервером Ereb (MIT, 2018),
// чьи раскладки клиентская сторона читает так же. Всё, что здесь не названо, сервер пересылает либо игнорирует.

namespace Lobby
{
    namespace
    {
        using Bytes = std::vector<uint8_t>;
        using BytesPtr = std::shared_ptr<const Bytes>;
        constexpr size_t kHeader = 14;
        constexpr uint32_t kMaxPacket = 16u << 20;   // карта при старте партии идёт кусками, но не больше
        constexpr size_t kMaxOutQueue = 96u << 20;   // отстающий клиент не должен съесть память сервера

        int64_t NowUnix() { return static_cast<int64_t>(std::time(nullptr)); }

        int64_t NowMs()
        {
            using namespace std::chrono;
            return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
        }

        // ───────────── разбор и сборка пакетов ─────────────
        struct Reader
        {
            const uint8_t* p;
            size_t n;
            size_t pos = 0;
            bool ok = true;
            Reader(const uint8_t* data, size_t size) : p(data), n(size) {}

            uint8_t u8()
            {
                if (pos + 1 > n) { ok = false; return 0; }
                return p[pos++];
            }
            uint16_t u16()
            {
                if (pos + 2 > n) { ok = false; pos = n; return 0; }
                uint16_t v = static_cast<uint16_t>(p[pos] | (p[pos + 1] << 8));
                pos += 2;
                return v;
            }
            uint32_t u32()
            {
                if (pos + 4 > n) { ok = false; pos = n; return 0; }
                uint32_t v = static_cast<uint32_t>(p[pos]) | (static_cast<uint32_t>(p[pos + 1]) << 8) |
                             (static_cast<uint32_t>(p[pos + 2]) << 16) | (static_cast<uint32_t>(p[pos + 3]) << 24);
                pos += 4;
                return v;
            }
            std::string take(size_t len)
            {
                if (pos + len > n) { ok = false; pos = n; return {}; }
                std::string s(reinterpret_cast<const char*>(p + pos), len);
                pos += len;
                return s;
            }
            void skip(size_t len)
            {
                if (pos + len > n) { ok = false; pos = n; return; }
                pos += len;
            }
            std::string str8() { return take(u8()); }
        };

        struct Writer
        {
            Bytes b;
            Writer(uint16_t cmd, uint32_t id1, uint32_t id2)
            {
                b.assign(kHeader, 0);
                Put16(4, cmd);
                Put32(6, id1);
                Put32(10, id2);
            }
            void Put16(size_t at, uint16_t v) { b[at] = static_cast<uint8_t>(v); b[at + 1] = static_cast<uint8_t>(v >> 8); }
            void Put32(size_t at, uint32_t v)
            {
                for (int i = 0; i < 4; ++i)
                    b[at + i] = static_cast<uint8_t>(v >> (8 * i));
            }
            Writer& u8(uint8_t v) { b.push_back(v); return *this; }
            Writer& u16(uint16_t v) { b.push_back(static_cast<uint8_t>(v)); b.push_back(static_cast<uint8_t>(v >> 8)); return *this; }
            Writer& u32(uint32_t v)
            {
                for (int i = 0; i < 4; ++i)
                    b.push_back(static_cast<uint8_t>(v >> (8 * i)));
                return *this;
            }
            Writer& zeros(size_t n) { b.insert(b.end(), n, 0); return *this; }
            Writer& raw(const uint8_t* d, size_t n) { b.insert(b.end(), d, d + n); return *this; }
            Writer& str8(const std::string& s)
            {
                const size_t l = std::min<size_t>(s.size(), 255);
                u8(static_cast<uint8_t>(l));
                raw(reinterpret_cast<const uint8_t*>(s.data()), l);
                return *this;
            }
            Writer& str32(const std::string& s)
            {
                u32(static_cast<uint32_t>(s.size()));
                raw(reinterpret_cast<const uint8_t*>(s.data()), s.size());
                return *this;
            }
            BytesPtr done()
            {
                Put32(0, static_cast<uint32_t>(b.size() - kHeader));
                return std::make_shared<const Bytes>(std::move(b));
            }
        };

        // ───────────── ники ─────────────
        const char kNickChars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789()+-_.[]";

        bool NickChar(char c)
        {
            return c != 0 && std::strchr(kNickChars, c) != nullptr;
        }

        std::string Lower(std::string s)
        {
            for (char& c : s)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return s;
        }

        bool ValidEmail(const std::string& e)
        {
            if (e.size() < 5 || e.size() > 64)
                return false;
            const size_t at = e.find('@');
            if (at == std::string::npos || at == 0 || e.find('@', at + 1) != std::string::npos)
                return false;
            if (e.find('.', at) == std::string::npos || e.find(' ') != std::string::npos)
                return false;
            return true;
        }

        // ───────────── хеш пароля (CNG SHA-256, соль, 4000 кругов) ─────────────
        std::string Hex(const uint8_t* d, size_t n)
        {
            static const char* digits = "0123456789abcdef";
            std::string s;
            s.reserve(n * 2);
            for (size_t i = 0; i < n; ++i)
            {
                s.push_back(digits[d[i] >> 4]);
                s.push_back(digits[d[i] & 15]);
            }
            return s;
        }

        bool Unhex(const std::string& s, Bytes* out)
        {
            if (s.size() % 2)
                return false;
            out->clear();
            for (size_t i = 0; i < s.size(); i += 2)
            {
                auto nib = [](char c) -> int {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                    return -1;
                };
                const int a = nib(s[i]), b = nib(s[i + 1]);
                if (a < 0 || b < 0)
                    return false;
                out->push_back(static_cast<uint8_t>(a * 16 + b));
            }
            return true;
        }

        bool Sha256Rounds(const Bytes& salt, const std::string& password, uint8_t out[32])
        {
            BCRYPT_ALG_HANDLE alg = nullptr;
            if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
                return false;
            auto hashOnce = [&](const uint8_t* a, size_t an, const uint8_t* b, size_t bn, uint8_t* digest) -> bool {
                BCRYPT_HASH_HANDLE h = nullptr;
                if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) != 0)
                    return false;
                bool ok = BCryptHashData(h, const_cast<PUCHAR>(a), static_cast<ULONG>(an), 0) == 0;
                if (ok && bn)
                    ok = BCryptHashData(h, const_cast<PUCHAR>(b), static_cast<ULONG>(bn), 0) == 0;
                if (ok)
                    ok = BCryptFinishHash(h, digest, 32, 0) == 0;
                BCryptDestroyHash(h);
                return ok;
            };
            Bytes first = salt;
            first.insert(first.end(), password.begin(), password.end());
            bool ok = hashOnce(first.data(), first.size(), nullptr, 0, out);
            for (int i = 0; ok && i < 4000; ++i)
            {
                uint8_t next[32];
                ok = hashOnce(out, 32, salt.data(), salt.size(), next);
                if (ok)
                    std::memcpy(out, next, 32);
            }
            BCryptCloseAlgorithmProvider(alg, 0);
            return ok;
        }

        bool Random(uint8_t* d, size_t n)
        {
            return BCryptGenRandom(nullptr, d, static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
        }

        // Создать папку вместе с родителями (аккаунты лежат в modloader/data/lobby, которой может ещё не быть).
        void EnsureDir(const std::string& dir)
        {
            for (size_t i = 0; i <= dir.size(); ++i)
                if (i == dir.size() || dir[i] == '\\' || dir[i] == '/')
                {
                    const std::string part = dir.substr(0, i);
                    if (part.size() > 2)
                        CreateDirectoryA(part.c_str(), nullptr);
                }
        }

        // ───────────── аккаунты ─────────────
        struct Account
        {
            std::string email, nick, salt, hash;
            int64_t created = 0;
        };

        class Accounts
        {
        public:
            void Load(const std::string& dir)
            {
                m_list.clear();
                m_path.clear();
                if (dir.empty())
                    return;
                EnsureDir(dir);
                m_path = dir + "\\accounts.json";
                std::ifstream in(m_path, std::ios::binary);
                if (!in)
                    return;
                nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
                if (j.is_discarded() || !j.contains("accounts") || !j["accounts"].is_array())
                    return;
                for (const auto& a : j["accounts"])
                {
                    Account acc;
                    acc.email = a.value("email", "");
                    acc.nick = a.value("nick", "");
                    acc.salt = a.value("salt", "");
                    acc.hash = a.value("hash", "");
                    acc.created = a.value("created", static_cast<int64_t>(0));
                    if (!acc.email.empty() && !acc.nick.empty() && !acc.hash.empty())
                        m_list.push_back(std::move(acc));
                }
            }

            size_t Count() const { return m_list.size(); }

            const Account* ByEmail(const std::string& email) const
            {
                const std::string k = Lower(email);
                for (const Account& a : m_list)
                    if (Lower(a.email) == k)
                        return &a;
                return nullptr;
            }

            const Account* ByNick(const std::string& nick) const
            {
                const std::string k = Lower(nick);
                for (const Account& a : m_list)
                    if (Lower(a.nick) == k)
                        return &a;
                return nullptr;
            }

            bool Add(const std::string& email, const std::string& nick, const std::string& password)
            {
                Bytes salt(16);
                uint8_t digest[32];
                if (!Random(salt.data(), salt.size()) || !Sha256Rounds(salt, password, digest))
                    return false;
                Account a;
                a.email = email;
                a.nick = nick;
                a.salt = Hex(salt.data(), salt.size());
                a.hash = Hex(digest, 32);
                a.created = NowUnix();
                m_list.push_back(std::move(a));
                Save();
                return true;
            }

            bool Verify(const Account& a, const std::string& password) const
            {
                Bytes salt;
                if (!Unhex(a.salt, &salt))
                    return false;
                uint8_t digest[32];
                if (!Sha256Rounds(salt, password, digest))
                    return false;
                const std::string got = Hex(digest, 32);
                unsigned diff = got.size() == a.hash.size() ? 0u : 1u;
                for (size_t i = 0; i < got.size() && i < a.hash.size(); ++i)
                    diff |= static_cast<unsigned>(got[i] ^ a.hash[i]);
                return diff == 0;
            }

            // Смена ника/пароля (профиль). false — ник занят другим.
            bool Update(const std::string& email, const std::string& nick, const std::string& password)
            {
                for (Account& a : m_list)
                {
                    if (Lower(a.email) != Lower(email))
                        continue;
                    if (!nick.empty() && Lower(nick) != Lower(a.nick))
                    {
                        const Account* other = ByNick(nick);
                        if (other && other != &a)
                            return false;
                        a.nick = nick;
                    }
                    if (!password.empty())
                    {
                        Bytes salt(16);
                        uint8_t digest[32];
                        if (Random(salt.data(), salt.size()) && Sha256Rounds(salt, password, digest))
                        {
                            a.salt = Hex(salt.data(), salt.size());
                            a.hash = Hex(digest, 32);
                        }
                    }
                    Save();
                    return true;
                }
                return false;
            }

        private:
            void Save() const
            {
                if (m_path.empty())
                    return;
                nlohmann::json j;
                j["version"] = 1;
                j["accounts"] = nlohmann::json::array();
                for (const Account& a : m_list)
                    j["accounts"].push_back({ { "email", a.email }, { "nick", a.nick }, { "salt", a.salt },
                                              { "hash", a.hash }, { "created", a.created } });
                const std::string tmp = m_path + ".tmp";
                {
                    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                    out << j.dump(2);
                    if (!out)
                        return;
                }
                MoveFileExA(tmp.c_str(), m_path.c_str(), MOVEFILE_REPLACE_EXISTING);
            }

            std::vector<Account> m_list;
            std::string m_path;
        };

        // ───────────── состояние лобби ─────────────
        struct Player
        {
            uint32_t id = 0;
            std::string nick, email, ver1, ver2, props, address;
            uint8_t status = 1;
            uint32_t room = 0;
            int64_t loginAt = 0;
            int64_t chatWindowStart = 0;
            int chatCount = 0;
        };

        struct Room
        {
            uint32_t host = 0;
            std::string description;
            std::string info = "0";
            uint32_t magic = 0;
            std::vector<uint32_t> players;
            bool started = false;
        };

        struct Conn
        {
            std::string address;
            int64_t since = 0;       // NowMs
            bool loggedIn = false;
            std::string ver1 = "1.0.0.7", ver2 = "2.2.3";
        };

        // Коды команд (hex — как в журнале клиента). Клиент -> сервер.
        enum : uint16_t
        {
            C_LanRoomAnnounce = 0x0C8,   // объявление комнаты (LAN-стиль): всем, кроме отправителя
            C_LanRoomInfo = 0x0C9,       // сведения о комнате: адресату id2
            C_Vars = 0x032,              // массив переменных: комната, кроме отправителя
            C_PlayerStatusHost = 0x064,  // статус игрока в комнате: хозяину
            C_PlayerStatusHost2 = 0x065,
            C_PlayerStatusSelf = 0x066,
            C_DataAck = 0x456,           // данные получены: по цепочке хозяин <-> игроки
            C_DataEnd = 0x457,           // конец передачи: комната, кроме отправителя
            C_ToHost = 0x460,            // «загружено»: хозяину
            C_AllLoaded = 0x461,         // «все загрузились»: комната, кроме отправителя
            C_GameData = 0x4B0,          // игровые данные: хозяин -> все, игрок -> хозяин
            C_PlayerInfoReq = 0x192,
            C_RoomMessage = 0x194,
            C_LobbyMessage = 0x196,
            C_Register = 0x198,
            C_Login = 0x19A,
            C_CreateRoom = 0x19C,
            C_JoinRoom = 0x19E,
            C_LeaveRoom = 0x1A0,
            C_StartGame = 0x1A2,
            C_EmailCheck = 0x1A8,
            C_RoomUpdate = 0x1AA,
            C_Status = 0x1AB,
            C_VersionCheck = 0x1AD,
            C_LeaveGame = 0x1AF,
            C_TopUsers = 0x1B1,
            C_SetProfile = 0x1B3,
            C_Kick = 0x1B5,
            C_SetScore = 0x1B7,
            C_ForgotPassword = 0x1B9,
            C_RoomSettings = 0x1BB,
            C_FriendsSelect = 0x1C2,
        };
        // Сервер -> клиент.
        enum : uint16_t
        {
            S_PlayerInfo = 0x193,
            S_RoomMessage = 0x195,
            S_LobbyMessage = 0x197,
            S_RegisterResult = 0x199,
            S_LoginResult = 0x19B,
            S_RoomCreated = 0x19D,
            S_PlayerJoinedRoom = 0x19F,
            S_PlayerLeftRoom = 0x1A1,
            S_GameStarted = 0x1A3,
            S_RoomUpdated = 0x1A5,
            S_PlayerOnline = 0x1A6,
            S_PlayerOffline = 0x1A7,
            S_EmailResult = 0x1A9,
            S_StatusChanged = 0x1AC,
            S_VersionReply = 0x1AE,
            S_ProfileChanged = 0x1B4,
            S_Kicked = 0x1B6,
            S_RoomSettings = 0x1BC,
            S_HostTransfer = 0x1BD,
            S_HostTransferNote = 0x1BE,
            S_TopUsers = 0x1B2,
            S_Friends = 0x1C3,
        };

        // Коды отказа в первом байте ответа входа/регистрации (клиент по ним выбирает сообщение).
        enum : uint8_t
        {
            R_AuthFailed = 1,        // вход: неверный email/пароль; регистрация: уже существует
            R_Banned = 2,
            R_KeyFailed = 3,         // ключ игры
            R_CoreVersion = 4,
            R_DataVersion = 5,
            R_RegData = 6,           // регистрация: некорректные данные
        };

        // ───────────── ядро протокола ─────────────
        class Core
        {
        public:
            struct IO
            {
                virtual ~IO() = default;
                virtual void Send(uint32_t cid, const BytesPtr& data) = 0;
                virtual void Close(uint32_t cid, bool flush) = 0;
            };

            Core(IO& io, const Config& cfg, LogSink log) : m_io(io), m_cfg(cfg), m_log(std::move(log))
            {
                m_open = cfg.auth != "accounts";
                if (!m_open)
                    m_accounts.Load(cfg.dataDir);
            }

            void Connect(uint32_t cid, const std::string& address)
            {
                Conn c;
                c.address = address;
                c.since = NowMs();
                m_conns[cid] = std::move(c);
                ++m_stats.connections;
                Log(LogLevel::Info, "connect #" + std::to_string(cid) + " " + address);
            }

            void Disconnect(uint32_t cid)
            {
                auto cit = m_conns.find(cid);
                if (cit == m_conns.end())
                    return;
                const bool wasIn = cit->second.loggedIn;
                const std::string address = cit->second.address;
                m_conns.erase(cit); // дальше отправка этому соединению молча пропускается
                if (!wasIn)
                {
                    Log(LogLevel::Debug, "disconnect #" + std::to_string(cid) + " (not logged in)");
                    return;
                }
                auto pit = m_players.find(cid);
                if (pit == m_players.end())
                    return;
                const std::string nick = pit->second.nick;
                if (pit->second.room)
                    LeaveRoom(cid);
                m_players.erase(cid);
                Writer w(S_PlayerOffline, cid, 0);
                ToEveryone(w.done());
                Log(LogLevel::Info, "logout " + nick + " #" + std::to_string(cid) + " " + address);
            }

            void OnPacket(uint32_t cid, uint16_t cmd, uint32_t id1, uint32_t id2, const uint8_t* data, size_t n)
            {
                ++m_stats.packetsIn;
                m_stats.bytesIn += n + kHeader;
                {
                    auto& c = m_commands[cmd];
                    ++c.first;
                    c.second += n;
                }
                auto cit = m_conns.find(cid);
                if (cit == m_conns.end())
                    return;
                if (m_cfg.trace)
                {
                    std::string dump;
                    for (size_t i = 0; i < n && i < 24; ++i)
                    {
                        char b[4];
                        std::snprintf(b, sizeof(b), "%02X ", data[i]);
                        dump += b;
                    }
                    auto pit = m_players.find(cid);
                    Log(LogLevel::Debug, "trace 0x" + Hex16(cmd) + " from " + (pit != m_players.end() ? pit->second.nick : "#" + std::to_string(cid)) +
                                             " id1=" + std::to_string(id1) + " id2=" + std::to_string(id2) + " n=" +
                                             std::to_string(n) + (n ? ": " + dump : ""));
                }
                Reader r(data, n);

                // До входа — только вход, регистрация, проверка email и версии.
                if (!cit->second.loggedIn)
                {
                    switch (cmd)
                    {
                    case C_EmailCheck: OnEmailCheck(cid, r); return;
                    case C_Register: OnRegister(cid, r); return;
                    case C_Login: OnLogin(cid, r); return;
                    case C_VersionCheck: OnVersionCheck(cid, r); return;
                    default:
                        Log(LogLevel::Debug, "packet 0x" + Hex16(cmd) + " before login from #" + std::to_string(cid) + " ignored");
                        return;
                    }
                }

                auto pit = m_players.find(cid);
                if (pit == m_players.end())
                    return;
                Player& me = pit->second;

                switch (cmd)
                {
                // игровой трафик комнаты
                case C_GameData:
                case C_DataAck:
                    Propagate(me, Forward(cmd, id1, id2, data, n));
                    break;
                case C_DataEnd:
                case C_AllLoaded:
                case C_Vars:
                    ToRoomButSource(me, Forward(cmd, id1, id2, data, n));
                    break;
                case C_ToHost:
                case C_PlayerStatusHost:
                case C_PlayerStatusHost2:
                    ToRoomHost(me, Forward(cmd, id1, id2, data, n));
                    break;
                case C_PlayerStatusSelf:
                    Send(cid, Forward(cmd, id1, id2, data, n));
                    break;
                case C_RoomSettings:
                    ToRoom(me, Forward(S_RoomSettings, id1, id2, data, n));
                    break;
                case C_LeaveGame:
                    ToEveryone(Forward(cmd, id1, id2, data, n));
                    break;
                case C_LanRoomAnnounce:
                    ToEveryone(Forward(cmd, id1, id2, data, n), cid);
                    break;
                case C_LanRoomInfo:
                    if (m_players.count(id2))
                        Send(id2, Forward(cmd, id1, id2, data, n));
                    break;

                // сведения и статус
                case C_PlayerInfoReq: OnPlayerInfo(me, r); break;
                case C_Status: ToEveryone(Forward(S_StatusChanged, id1, id2, data, n)); break;
                case C_VersionCheck: OnVersionCheck(cid, r); break;
                case C_SetProfile: OnSetProfile(me, r); break;
                case C_SetScore: break; // служебная команда официального сервера: нам не нужна
                case C_ForgotPassword: break; // письма с паролем сервер не шлёт
                case C_TopUsers:
                {
                    Writer w(S_TopUsers, 0, cid);
                    w.u8(0); // пустая таблица лучших игроков: у приватного сервера рейтинга нет
                    Send(cid, w.done());
                    break;
                }
                case C_FriendsSelect:
                {
                    Writer w(S_Friends, 0, cid);
                    w.u32(0).u8(0); // друзей нет (список и «всего»)
                    Send(cid, w.done());
                    break;
                }

                // комнаты
                case C_CreateRoom: OnCreateRoom(me, r); break;
                case C_JoinRoom: OnJoinRoom(me, r); break;
                case C_LeaveRoom: LeaveRoom(cid); break;
                case C_StartGame: OnStartGame(me); break;
                case C_RoomUpdate: OnRoomUpdate(me, r); break;
                case C_Kick: OnKick(me, r, id1, id2, data, n); break;

                // чат
                case C_RoomMessage: ToRoom(me, Forward(S_RoomMessage, id1, id2, data, n)); break;
                case C_LobbyMessage: OnLobbyMessage(me, id1, id2, data, n); break;

                // повторный вход той же сессии и прочее — игнорируем
                case C_Login:
                case C_Register:
                case C_EmailCheck:
                    break;
                default:
                    ++m_stats.unknownPackets;
                {
                    std::string dump;
                    for (size_t i = 0; i < n && i < 48; ++i)
                    {
                        char b[4];
                        std::snprintf(b, sizeof(b), "%02X ", data[i]);
                        dump += b;
                    }
                    Log(LogLevel::Debug, "unknown packet 0x" + Hex16(cmd) + " from " + me.nick + " id1=" +
                                             std::to_string(id1) + " id2=" + std::to_string(id2) + " (" +
                                             std::to_string(n) + " bytes) ignored: " + dump);
                }
                    break;
                }
            }

            // Раз в секунду: закрыть соединения, которые так и не вошли.
            void Housekeeping(int64_t nowMs)
            {
                std::vector<uint32_t> idle;
                for (auto& [cid, c] : m_conns)
                    if (!c.loggedIn && nowMs - c.since > static_cast<int64_t>(m_cfg.idleLoginSeconds) * 1000)
                        idle.push_back(cid);
                for (uint32_t cid : idle)
                {
                    Log(LogLevel::Info, "login timeout #" + std::to_string(cid));
                    m_io.Close(cid, false);
                }
            }

            bool Kick(uint32_t id)
            {
                if (!m_conns.count(id))
                    return false;
                m_io.Close(id, false);
                return true;
            }

            void Broadcast(const std::string& text)
            {
                Writer w(S_LobbyMessage, 0, 0);
                w.str8(text);
                ToEveryone(w.done());
            }

            void Fill(Snapshot& s) const
            {
                s.connected = static_cast<int>(m_conns.size());
                s.accounts = static_cast<int>(m_accounts.Count());
                s.stats = m_stats;
                for (const auto& [cmd, c] : m_commands)
                {
                    CommandStat cs;
                    cs.cmd = cmd;
                    cs.count = c.first;
                    cs.bytes = c.second;
                    cs.known = IsKnownCommand(cmd);
                    s.commands.push_back(cs);
                }
                for (const auto& [id, p] : m_players)
                {
                    PlayerInfo pi;
                    pi.id = id;
                    pi.nick = p.nick;
                    pi.address = p.address;
                    pi.props = p.props;
                    pi.status = p.status;
                    pi.room = p.room;
                    s.players.push_back(std::move(pi));
                }
                for (const auto& [id, r] : m_rooms)
                {
                    RoomInfo ri;
                    ri.host = id;
                    ri.description = r.description;
                    ri.info = r.info;
                    ri.players = r.players;
                    ri.started = r.started;
                    s.rooms.push_back(std::move(ri));
                }
            }

            Stats& Counters() { return m_stats; }

        private:
            static std::string Hex16(uint16_t v)
            {
                char b[8];
                std::snprintf(b, sizeof(b), "%03X", v);
                return b;
            }

            void Log(LogLevel level, const std::string& msg) const
            {
                if (m_log)
                    m_log(level, msg);
            }

            // ── отправка ──
            void Send(uint32_t cid, const BytesPtr& b)
            {
                if (!m_conns.count(cid))
                    return;
                ++m_stats.packetsOut;
                m_stats.bytesOut += b->size();
                m_io.Send(cid, b);
            }

            void ToEveryone(const BytesPtr& b, uint32_t except = 0)
            {
                for (const auto& [id, p] : m_players)
                    if (id != except)
                        Send(id, b);
            }

            Room* RoomOf(const Player& me)
            {
                if (!me.room)
                    return nullptr;
                auto it = m_rooms.find(me.room);
                return it == m_rooms.end() ? nullptr : &it->second;
            }

            void ToRoom(const Player& me, const BytesPtr& b)
            {
                if (Room* r = RoomOf(me))
                    for (uint32_t id : r->players)
                        Send(id, b);
            }

            void ToRoomButSource(const Player& me, const BytesPtr& b)
            {
                if (Room* r = RoomOf(me))
                    for (uint32_t id : r->players)
                        if (id != me.id)
                            Send(id, b);
            }

            void ToRoomHost(const Player& me, const BytesPtr& b)
            {
                if (Room* r = RoomOf(me))
                    Send(r->host, b);
            }

            // Игровые данные: хозяин -> все остальные в комнате, игрок -> хозяину.
            void Propagate(const Player& me, const BytesPtr& b)
            {
                Room* r = RoomOf(me);
                if (!r)
                    return;
                if (me.id == r->host)
                {
                    for (uint32_t id : r->players)
                        if (id != me.id)
                            Send(id, b);
                }
                else
                    Send(r->host, b);
            }

            // Тот же пакет (данные как есть), возможно с другим кодом команды.
            BytesPtr Forward(uint16_t cmd, uint32_t id1, uint32_t id2, const uint8_t* data, size_t n)
            {
                Writer w(cmd, id1, id2);
                w.raw(data, n);
                return w.done();
            }

            // ── вход и регистрация ──
            std::string UniqueNick(std::string nick, uint32_t exceptId = 0) const
            {
                auto taken = [&](const std::string& n) {
                    const std::string k = Lower(n);
                    for (const auto& [id, p] : m_players)
                        if (id != exceptId && Lower(p.nick) == k)
                            return true;
                    return false;
                };
                if (!taken(nick))
                    return nick;
                for (int i = 2; i < 1000; ++i)
                {
                    const std::string suffix = "_" + std::to_string(i);
                    std::string cand = nick.substr(0, 16 - suffix.size()) + suffix;
                    if (!taken(cand))
                        return cand;
                }
                return nick;
            }

            void OnEmailCheck(uint32_t cid, Reader& r)
            {
                const std::string email = r.str8();
                bool known = true; // открытый режим: «такой почтой уже зарегистрированы» — сразу форма входа
                if (!m_open)
                    known = m_accounts.ByEmail(email) != nullptr;
                Writer w(S_EmailResult, 0, 0);
                w.str8(email).u8(known ? 1 : 0);
                Send(cid, w.done());
            }

            void OnVersionCheck(uint32_t cid, Reader&)
            {
                auto cit = m_conns.find(cid);
                if (cit == m_conns.end())
                    return;
                Writer w(S_VersionReply, 0, cid);
                w.str8(cit->second.ver1).str8(cit->second.ver2).u32(0);
                Send(cid, w.done());
            }

            void Fail(uint32_t cid, uint16_t cmd, uint8_t code, const std::string& why)
            {
                ++m_stats.loginFailures;
                Writer w(cmd, 0, 0);
                w.u8(code);
                Send(cid, w.done());
                Log(LogLevel::Info, "login rejected #" + std::to_string(cid) + ": " + why);
            }

            void OnLogin(uint32_t cid, Reader& r)
            {
                const std::string ver1 = r.str8(), ver2 = r.str8(), email = r.str8(), password = r.str8(), key = r.str8();
                if (!r.ok)
                {
                    Fail(cid, S_LoginResult, R_AuthFailed, "malformed login");
                    return;
                }
                std::string nick;
                if (m_open)
                {
                    // Открытый режим: ник — из поля «ключ игры» (оно в форме входа самое нестрогое), иначе из email.
                    std::string raw = key;
                    if (raw.empty())
                    {
                        raw = email.substr(0, email.find('@'));
                    }
                    nick = UniqueNick(MakeNick(raw));
                }
                else
                {
                    const Account* a = m_accounts.ByEmail(email);
                    if (!a || !m_accounts.Verify(*a, password))
                    {
                        Fail(cid, S_LoginResult, R_AuthFailed, "bad email or password (" + email + ")");
                        return;
                    }
                    nick = a->nick;
                    // Тот же аккаунт уже онлайн: старый сеанс закрываем, новый выигрывает (обрыв связи у игрока).
                    uint32_t old = 0;
                    for (const auto& [id, p] : m_players)
                        if (id != cid && Lower(p.nick) == Lower(nick))
                        {
                            old = id;
                            break;
                        }
                    if (old)
                    {
                        m_io.Close(old, false);
                        Disconnect(old);
                    }
                }
                auto cit = m_conns.find(cid);
                if (cit == m_conns.end())
                    return;
                cit->second.ver1 = ver1.empty() ? "1.0.0.7" : ver1;
                cit->second.ver2 = ver2.empty() ? "2.2.3" : ver2;
                Enter(cid, nick, email, S_LoginResult);
            }

            void OnRegister(uint32_t cid, Reader& r)
            {
                const std::string ver1 = r.str8(), ver2 = r.str8(), email = r.str8(), password = r.str8(), key = r.str8(),
                                  nick = r.str8();
                r.str8(); // страна / строка рейтинга
                std::string props = r.str8();
                if (!r.ok)
                {
                    Fail(cid, S_RegisterResult, R_RegData, "malformed registration");
                    return;
                }
                if (!IsValidNick(nick) || password.size() < 5 || password.size() > 16)
                {
                    Fail(cid, S_RegisterResult, R_RegData, "invalid nick or password");
                    return;
                }
                if (!m_open)
                {
                    if (!ValidEmail(email))
                    {
                        Fail(cid, S_RegisterResult, R_RegData, "invalid email");
                        return;
                    }
                    if (m_accounts.ByEmail(email) || m_accounts.ByNick(nick))
                    {
                        Fail(cid, S_RegisterResult, R_AuthFailed, "email or nick already registered");
                        return;
                    }
                    if (!m_accounts.Add(email, nick, password))
                    {
                        Fail(cid, S_RegisterResult, R_RegData, "cannot create account");
                        return;
                    }
                    Log(LogLevel::Info, "registered " + nick + " <" + email + ">");
                }
                auto cit = m_conns.find(cid);
                if (cit == m_conns.end())
                    return;
                cit->second.ver1 = ver1.empty() ? "1.0.0.7" : ver1;
                cit->second.ver2 = ver2.empty() ? "2.2.3" : ver2;
                (void)key;
                Enter(cid, m_open ? UniqueNick(nick) : nick, email, S_RegisterResult, props);
            }

            // Игрок вошёл: ответ с состоянием лобби и оповещение остальных.
            void Enter(uint32_t cid, const std::string& nick, const std::string& email, uint16_t replyCmd,
                       const std::string& props = {})
            {
                auto cit = m_conns.find(cid);
                if (cit == m_conns.end())
                    return;
                Player p;
                p.id = cid;
                p.nick = nick;
                p.email = email;
                p.ver1 = cit->second.ver1;
                p.ver2 = cit->second.ver2;
                p.props = props.empty() ? "pur|0|dlc|0|ram|4|sic|0|si1|0|si2|0|si3|0|snc||sn1||sn2||sn3|" : props;
                p.address = cit->second.address;
                p.loginAt = NowUnix();
                cit->second.loggedIn = true;
                m_players[cid] = p;
                ++m_stats.logins;

                Send(cid, BuildLobbyState(replyCmd, m_players[cid]));

                // «игрок вошёл» — всем, и самому тоже (клиент заводит по нему свою запись)
                Writer w(S_PlayerOnline, cid, 0);
                w.str8(p.nick).u8(0).str8(p.props).u8(p.status);
                w.zeros(3 * 4 + 8 + 8);
                ToEveryone(w.done());

                if (!m_cfg.motd.empty())
                {
                    Writer m(S_LobbyMessage, 0, cid);
                    m.str8(m_cfg.motd);
                    Send(cid, m.done());
                }
                Log(LogLevel::Info, "login " + p.nick + " #" + std::to_string(cid) + " " + p.address);
            }

            // 0x19b / 0x199 при успехе: флаг 0, ник, строка рейтинга, 5 слов, свойства, игроки, комнаты.
            BytesPtr BuildLobbyState(uint16_t cmd, const Player& me) const
            {
                Writer w(cmd, me.id, me.id);
                w.u8(0);
                w.str8(me.nick);
                w.u8(0);        // строка рейтинга ps=..|pw=..|pg=.. — не ведём
                w.zeros(20);    // 3 слова + 8 байт (время)
                w.str8(me.props);
                for (const auto& [id, p] : m_players)
                {
                    w.u32(id);
                    w.u8(p.status);
                    w.str8(p.nick);
                    w.u8(0);
                    w.str8(p.props);
                    w.zeros(28);
                }
                w.u32(0);
                for (auto it = m_rooms.rbegin(); it != m_rooms.rend(); ++it) // комнаты — в обратном порядке
                {
                    const Room& rm = it->second;
                    if (rm.started)
                        continue;
                    w.u32(rm.host);
                    w.u32(8);
                    w.str8(rm.description);
                    w.str8(rm.info);
                    w.u32(0);
                    w.u16(0);
                    w.u32(static_cast<uint32_t>(rm.players.size()));
                    for (size_t i = rm.players.size(); i > 0;)
                        w.u32(rm.players[--i]);
                }
                w.u32(0);
                return w.done();
            }

            // ── профиль, сведения ──
            void OnPlayerInfo(Player& me, Reader& r)
            {
                const uint32_t want = r.u32();
                auto it = m_players.find(want);
                if (!r.ok || it == m_players.end())
                    return;
                const Player& p = it->second;
                Writer w(S_PlayerInfo, want, me.id);
                w.u32(want).u8(p.status).str8(p.nick).u8(0).zeros(20).str8(p.props);
                Send(me.id, w.done());
            }

            void OnSetProfile(Player& me, Reader& r)
            {
                const std::string password = r.str8(), nick = r.str8();
                r.str8(); // рейтинг
                const std::string props = r.str8();
                if (!r.ok)
                    return;
                if (!props.empty())
                    me.props = props;
                if (!m_open && !me.email.empty())
                {
                    bool changed = false;
                    if (IsValidNick(nick) && Lower(nick) != Lower(me.nick) && !NickOnline(nick, me.id))
                        if (m_accounts.Update(me.email, nick, password))
                        {
                            me.nick = nick;
                            changed = true;
                        }
                    if (!password.empty() && Lower(nick) == Lower(me.nick))
                        m_accounts.Update(me.email, std::string(), password);
                    if (changed)
                    {
                        Writer w(S_ProfileChanged, me.id, 0);
                        w.str8(me.nick).u8(0).str8(me.props).u8(me.status).zeros(28);
                        ToEveryone(w.done());
                    }
                }
            }

            bool NickOnline(const std::string& nick, uint32_t except) const
            {
                const std::string k = Lower(nick);
                for (const auto& [id, p] : m_players)
                    if (id != except && Lower(p.nick) == k)
                        return true;
                return false;
            }

            // ── комнаты ──
            void OnCreateRoom(Player& me, Reader& r)
            {
                r.u32();
                r.u8();
                const std::string desc = r.str8(), info = r.str8();
                const uint32_t magic = r.u32();
                if (!r.ok)
                    return;
                if (me.room)
                    LeaveRoom(me.id);
                Room room;
                room.host = me.id;
                room.description = desc;
                room.info = info;
                room.magic = magic;
                room.players.push_back(me.id);
                m_rooms[me.id] = std::move(room);
                me.room = me.id;
                me.status = 5;
                Writer w(S_RoomCreated, me.id, 0);
                w.u8(7).u32(8).str8(desc).str8(info).u32(magic).u16(0);
                ToEveryone(w.done());
                Log(LogLevel::Info, me.nick + " created room \"" + desc.substr(0, desc.find('\t')) + "\"");
            }

            void OnJoinRoom(Player& me, Reader& r)
            {
                const uint32_t hostId = r.u32();
                if (!r.ok)
                    return;
                auto rit = m_rooms.find(hostId);
                if (rit == m_rooms.end() || rit->second.started)
                {
                    Log(LogLevel::Debug, me.nick + " tried to join missing/started room #" + std::to_string(hostId));
                    return;
                }
                if (me.room == hostId)
                    return;
                if (me.room)
                    LeaveRoom(me.id);
                Room& room = rit->second;
                room.players.push_back(me.id);
                me.room = hostId;
                me.status = hostId == me.id ? 5 : 3;
                Writer w(S_PlayerJoinedRoom, me.id, 0);
                w.u32(hostId).u8(me.status);
                ToEveryone(w.done());
            }

            // Выход из комнаты/партии (по команде, при разрыве, при кике). Хозяин уходит — комната закрывается;
            // если партия уже шла и в комнате остались люди, хозяином становится последний вошедший.
            void LeaveRoom(uint32_t pid)
            {
                auto pit = m_players.find(pid);
                if (pit == m_players.end())
                    return;
                Player& me = pit->second;
                if (!me.room)
                    return;
                auto rit = m_rooms.find(me.room);
                if (rit == m_rooms.end())
                {
                    me.room = 0;
                    me.status = 1;
                    return;
                }
                Room room = rit->second; // копия: ниже комната может быть удалена
                const uint32_t roomId = room.host;
                const uint8_t status = me.status;
                const bool hostLeaving = pid == room.host;
                const bool transfer = hostLeaving && (status == 0x0F || room.started) && room.players.size() > 1;
                const uint32_t newHost = room.players.empty() ? 0 : room.players.back();

                Writer w(S_PlayerLeftRoom, pid, 0);
                if (hostLeaving)
                {
                    w.u8(1);
                    w.u32(static_cast<uint32_t>(room.players.size()));
                    for (uint32_t id : room.players)
                    {
                        auto mit = m_players.find(id);
                        uint8_t st = 1;
                        if (mit != m_players.end())
                        {
                            mit->second.room = 0;
                            mit->second.status = 1;
                            st = 1;
                        }
                        w.u32(id).u8(st);
                    }
                }
                else
                {
                    auto& list = rit->second.players;
                    list.erase(std::remove(list.begin(), list.end(), pid), list.end());
                    me.room = 0;
                    me.status = 1;
                    w.u8(0).u32(1).u32(pid).u8(1);
                }
                ToEveryone(w.done());

                if (transfer && newHost && m_players.count(newHost))
                {
                    // Хозяин ушёл посреди партии: новому хозяину — описание комнаты (0x1bd), остальным — уведомление.
                    Writer h(S_HostTransfer, newHost, newHost);
                    h.u32(0); // место под длину
                    h.u32(0).u32(1).u8(0).u32(6);
                    auto pair = [&](const char* key, const std::string& value) {
                        h.str32(key).str32(value).u32(0);
                    };
                    pair("gamename", room.description);
                    pair("mapname", room.info);
                    pair("master", std::to_string(newHost));
                    pair("session", "1337");
                    pair("clients", std::to_string(room.players.size() - 1));
                    h.str32("clientslist").u32(1).u8(0).u32(static_cast<uint32_t>(room.players.size() - 1));
                    for (size_t i = 1; i < room.players.size(); ++i)
                        h.str32("*").str32(std::to_string(room.players[i]));
                    h.u32(0);
                    h.Put32(kHeader, static_cast<uint32_t>(h.b.size() - kHeader - 4)); // длина после себя
                    Send(newHost, h.done());
                    for (size_t i = 1; i < room.players.size(); ++i)
                    {
                        if (room.players[i] == newHost)
                            continue;
                        Writer n(S_HostTransferNote, newHost, room.players[i]);
                        Send(room.players[i], n.done());
                    }
                }
                if (hostLeaving)
                    m_rooms.erase(roomId);
            }

            void OnStartGame(Player& me)
            {
                Room* room = RoomOf(me);
                if (!room || room->host != me.id)
                    return;
                room->started = true;
                ++m_stats.gamesStarted;
                Writer w(S_GameStarted, me.id, 0);
                w.u32(static_cast<uint32_t>(room->players.size()));
                for (size_t i = room->players.size(); i > 0;)
                {
                    const uint32_t id = room->players[--i];
                    auto it = m_players.find(id);
                    uint8_t st = 0x0B;
                    if (it != m_players.end())
                    {
                        st = id == me.id ? 0x0F : 0x0B;
                        it->second.status = st;
                    }
                    w.u32(id).u8(st);
                }
                ToEveryone(w.done());
                Log(LogLevel::Info, "game started in room of " + me.nick + " (" + std::to_string(room->players.size()) + " players)");
            }

            void OnRoomUpdate(Player& me, Reader& r)
            {
                Room* room = RoomOf(me);
                if (!room || room->host != me.id)
                    return;
                const std::string desc = r.str8(), info = r.str8();
                if (!r.ok)
                    return;
                room->description = desc;
                room->info = info;
                Writer w(S_RoomUpdated, me.id, 0);
                w.u32(8).str8(desc).str8(info).u32(0).u16(0);
                w.u32(static_cast<uint32_t>(room->players.size()));
                for (size_t i = room->players.size(); i > 0;)
                {
                    const uint32_t id = room->players[--i];
                    auto it = m_players.find(id);
                    w.u32(id).u8(it == m_players.end() ? 1 : it->second.status);
                }
                ToEveryone(w.done());
            }

            void OnKick(Player& me, Reader& r, uint32_t id1, uint32_t id2, const uint8_t* data, size_t n)
            {
                const uint32_t target = r.u32();
                Room* room = RoomOf(me);
                if (!r.ok || !room || room->host != me.id || target == me.id)
                    return;
                auto it = std::find(room->players.begin(), room->players.end(), target);
                if (it == room->players.end())
                    return;
                ToEveryone(Forward(S_Kicked, id1, id2, data, n));
                room->players.erase(it);
                auto pit = m_players.find(target);
                if (pit != m_players.end())
                {
                    pit->second.room = 0;
                    pit->second.status = 1;
                }
                Writer w(S_PlayerLeftRoom, target, 0);
                w.u8(0).u32(1).u32(target).u8(1);
                ToEveryone(w.done());
                Log(LogLevel::Info, me.nick + " kicked #" + std::to_string(target));
            }

            // ── чат ──
            void OnLobbyMessage(Player& me, uint32_t id1, uint32_t id2, const uint8_t* data, size_t n)
            {
                // Простейшая защита от лавины: не больше 12 сообщений за 6 секунд.
                const int64_t now = NowUnix();
                if (now - me.chatWindowStart >= 6)
                {
                    me.chatWindowStart = now;
                    me.chatCount = 0;
                }
                if (++me.chatCount > 12)
                    return;
                const BytesPtr b = Forward(S_LobbyMessage, id1, id2, data, n);
                if (id2 == 0)
                    ToEveryone(b);
                else if (id1 == id2)
                    Send(me.id, b);
                else
                {
                    Send(me.id, b);
                    if (m_players.count(id2))
                        Send(id2, b);
                }
            }

            IO& m_io;
            Config m_cfg;
            LogSink m_log;
            bool m_open = true;
            Accounts m_accounts;
            std::map<uint32_t, Conn> m_conns;
            std::map<uint32_t, Player> m_players;
            std::map<uint32_t, Room> m_rooms;
            Stats m_stats;
            std::map<uint16_t, std::pair<uint64_t, uint64_t>> m_commands; // код -> (пакетов, байт данных)

            // Команда есть в таблице OnPacket (иначе пакет игнорируется): список ведётся вручную рядом со switch.
            static bool IsKnownCommand(uint16_t cmd)
            {
                switch (cmd)
                {
                case C_LanRoomAnnounce: case C_LanRoomInfo: case C_Vars: case C_PlayerStatusHost: case C_PlayerStatusHost2:
                case C_PlayerStatusSelf: case C_DataAck: case C_DataEnd: case C_ToHost: case C_AllLoaded: case C_GameData:
                case C_PlayerInfoReq: case C_RoomMessage: case C_LobbyMessage: case C_Register: case C_Login:
                case C_CreateRoom: case C_JoinRoom: case C_LeaveRoom: case C_StartGame: case C_EmailCheck:
                case C_RoomUpdate: case C_Status: case C_VersionCheck: case C_LeaveGame: case C_TopUsers:
                case C_SetProfile: case C_Kick: case C_SetScore: case C_ForgotPassword: case C_RoomSettings:
                case C_FriendsSelect:
                    return true;
                default:
                    return false;
                }
            }
        };
    } // namespace

    bool IsValidNick(const std::string& nick)
    {
        if (nick.size() < 4 || nick.size() > 16)
            return false;
        for (char c : nick)
            if (!NickChar(c))
                return false;
        return true;
    }

    std::string MakeNick(const std::string& raw)
    {
        std::string s = raw.substr(0, 16);
        for (char& c : s)
            if (!NickChar(c))
                c = '_';
        while (s.size() < 4)
            s.push_back('_');
        return s;
    }

    // ───────────── сеть ─────────────
    struct Server::Impl : Core::IO
    {
        struct Sock
        {
            SOCKET s = INVALID_SOCKET;
            std::string address;
            Bytes in;
            size_t inOff = 0;
            struct Out { BytesPtr data; size_t sent = 0; };
            std::deque<Out> out;
            size_t outBytes = 0;
            bool closing = false;     // закрыть после отправки очереди
            bool dead = false;
        };

        Config cfg;
        LogSink sink;
        mutable std::mutex mu;        // защищает core и sockets
        std::unique_ptr<Core> core;
        std::map<uint32_t, Sock> socks;
        SOCKET listener = INVALID_SOCKET;
        std::thread thread;
        std::atomic<bool> stop{ false };
        std::atomic<bool> running{ false };
        uint32_t nextId = 1;
        bool wsa = false;

        void Log(LogLevel l, const std::string& m) const
        {
            if (sink)
                sink(l, m);
        }

        // Core::IO — вызывается под mu из потока сервера
        void Send(uint32_t cid, const BytesPtr& data) override
        {
            auto it = socks.find(cid);
            if (it == socks.end() || it->second.dead)
                return;
            Sock& s = it->second;
            if (s.outBytes + data->size() > kMaxOutQueue)
            {
                Log(LogLevel::Warn, "client #" + std::to_string(cid) + " is too slow, dropped");
                s.dead = true;
                return;
            }
            s.out.push_back({ data, 0 });
            s.outBytes += data->size();
        }

        void Close(uint32_t cid, bool flush) override
        {
            auto it = socks.find(cid);
            if (it == socks.end())
                return;
            if (flush)
                it->second.closing = true;
            else
                it->second.dead = true;
        }

        static std::string AddrOf(const sockaddr_in& a)
        {
            char buf[INET_ADDRSTRLEN] = {};
            InetNtopA(AF_INET, const_cast<IN_ADDR*>(&a.sin_addr), buf, sizeof(buf));
            return buf;
        }

        void CloseSock(uint32_t cid)
        {
            auto it = socks.find(cid);
            if (it == socks.end())
                return;
            if (it->second.s != INVALID_SOCKET)
                closesocket(it->second.s);
            socks.erase(it);
            core->Disconnect(cid);
        }

        void Accept()
        {
            for (;;)
            {
                sockaddr_in peer = {};
                int len = sizeof(peer);
                SOCKET c = accept(listener, reinterpret_cast<sockaddr*>(&peer), &len);
                if (c == INVALID_SOCKET)
                    return; // WSAEWOULDBLOCK — больше нет
                const std::string addr = AddrOf(peer);
                int perAddr = 0;
                for (const auto& [id, s] : socks)
                    if (s.address == addr)
                        ++perAddr;
                const bool local = addr == "127.0.0.1";
                if (static_cast<int>(socks.size()) >= cfg.maxClients || (!local && perAddr >= cfg.maxPerAddress))
                {
                    Log(LogLevel::Warn, "connection from " + addr + " refused (limit)");
                    closesocket(c);
                    continue;
                }
                u_long nb = 1;
                ioctlsocket(c, FIONBIO, &nb);
                BOOL on = TRUE;
                setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof(on));
                setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&on), sizeof(on));
                const uint32_t id = nextId++;
                Sock s;
                s.s = c;
                s.address = addr;
                socks.emplace(id, std::move(s));
                core->Connect(id, addr);
            }
        }

        // Разобрать накопленный вход клиента; false — соединение нарушило протокол.
        bool Parse(uint32_t cid, Sock& s)
        {
            for (;;)
            {
                const size_t avail = s.in.size() - s.inOff;
                if (avail < kHeader)
                    break;
                const uint8_t* h = s.in.data() + s.inOff;
                const uint32_t size = static_cast<uint32_t>(h[0]) | (static_cast<uint32_t>(h[1]) << 8) |
                                      (static_cast<uint32_t>(h[2]) << 16) | (static_cast<uint32_t>(h[3]) << 24);
                if (size > kMaxPacket)
                {
                    Log(LogLevel::Warn, "client #" + std::to_string(cid) + ": packet of " + std::to_string(size) + " bytes, dropped");
                    return false;
                }
                if (avail < kHeader + size)
                    break;
                const uint16_t cmd = static_cast<uint16_t>(h[4] | (h[5] << 8));
                const uint32_t id1 = static_cast<uint32_t>(h[6]) | (static_cast<uint32_t>(h[7]) << 8) |
                                     (static_cast<uint32_t>(h[8]) << 16) | (static_cast<uint32_t>(h[9]) << 24);
                const uint32_t id2 = static_cast<uint32_t>(h[10]) | (static_cast<uint32_t>(h[11]) << 8) |
                                     (static_cast<uint32_t>(h[12]) << 16) | (static_cast<uint32_t>(h[13]) << 24);
                core->OnPacket(cid, cmd, id1, id2, h + kHeader, size);
                s.inOff += kHeader + size;
                if (socks.find(cid) == socks.end())
                    return true; // ядро могло закрыть соединение (вход того же аккаунта)
                if (s.dead)
                    return true;
            }
            if (s.inOff > 0 && (s.inOff == s.in.size() || s.inOff > 1u << 16))
            {
                s.in.erase(s.in.begin(), s.in.begin() + static_cast<std::ptrdiff_t>(s.inOff));
                s.inOff = 0;
            }
            return true;
        }

        void Run()
        {
            std::vector<WSAPOLLFD> fds;
            std::vector<uint32_t> ids;
            int64_t lastHouse = NowMs();
            Bytes buf(64 * 1024);
            while (!stop.load())
            {
                fds.clear();
                ids.clear();
                {
                    std::lock_guard<std::mutex> lock(mu);
                    WSAPOLLFD l = {};
                    l.fd = listener;
                    l.events = POLLRDNORM;
                    fds.push_back(l);
                    ids.push_back(0);
                    for (auto& [id, s] : socks)
                    {
                        WSAPOLLFD f = {};
                        f.fd = s.s;
                        f.events = POLLRDNORM | (s.out.empty() ? 0 : POLLWRNORM);
                        fds.push_back(f);
                        ids.push_back(id);
                    }
                }
                const int n = WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), 100);
                if (n == SOCKET_ERROR)
                {
                    Sleep(20);
                    continue;
                }
                std::lock_guard<std::mutex> lock(mu);
                if (n > 0)
                {
                    if (fds[0].revents & POLLRDNORM)
                        Accept();
                    for (size_t i = 1; i < fds.size(); ++i)
                    {
                        const uint32_t id = ids[i];
                        auto it = socks.find(id);
                        if (it == socks.end())
                            continue;
                        Sock& s = it->second;
                        const short ev = fds[i].revents;
                        if (ev & (POLLERR | POLLHUP | POLLNVAL))
                        {
                            s.dead = true;
                            continue;
                        }
                        if (ev & POLLRDNORM)
                        {
                            for (int rounds = 0; rounds < 16 && !s.dead; ++rounds)
                            {
                                const int got = recv(s.s, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0);
                                if (got > 0)
                                {
                                    s.in.insert(s.in.end(), buf.data(), buf.data() + got);
                                    if (!Parse(id, s))
                                    {
                                        s.dead = true;
                                        break;
                                    }
                                    if (socks.find(id) == socks.end())
                                        break;
                                    if (got < static_cast<int>(buf.size()))
                                        break;
                                }
                                else if (got == 0)
                                {
                                    s.dead = true;
                                    break;
                                }
                                else
                                {
                                    if (WSAGetLastError() != WSAEWOULDBLOCK)
                                        s.dead = true;
                                    break;
                                }
                            }
                        }
                    }
                }
                // отправка (и для тех, чьи очереди наполнило ядро в этом проходе)
                std::vector<uint32_t> toClose;
                for (auto& [id, s] : socks)
                {
                    while (!s.dead && !s.out.empty())
                    {
                        auto& o = s.out.front();
                        const int want = static_cast<int>(std::min<size_t>(o.data->size() - o.sent, 1u << 20));
                        const int sent = send(s.s, reinterpret_cast<const char*>(o.data->data() + o.sent), want, 0);
                        if (sent > 0)
                        {
                            o.sent += static_cast<size_t>(sent);
                            s.outBytes -= static_cast<size_t>(sent);
                            if (o.sent >= o.data->size())
                                s.out.pop_front();
                        }
                        else
                        {
                            if (sent == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK)
                                s.dead = true;
                            break;
                        }
                    }
                    if (s.dead || (s.closing && s.out.empty()))
                        toClose.push_back(id);
                }
                for (uint32_t id : toClose)
                    CloseSock(id);
                const int64_t now = NowMs();
                if (now - lastHouse >= 1000)
                {
                    lastHouse = now;
                    core->Housekeeping(now);
                }
            }
        }
    };

    Server::Server() : m(std::make_unique<Impl>()) {}

    Server::~Server()
    {
        Stop();
    }

    void Server::SetLogSink(LogSink sink)
    {
        m->sink = std::move(sink);
    }

    bool Server::Running() const
    {
        return m->running.load();
    }

    bool Server::Start(const Config& config, std::string* error)
    {
        auto fail = [&](const std::string& why) {
            if (error)
                *error = why;
            return false;
        };
        if (m->running.load())
            return fail("already running");
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            return fail("WSAStartup failed");
        m->wsa = true;
        SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (l == INVALID_SOCKET)
        {
            WSACleanup();
            m->wsa = false;
            return fail("cannot create a socket");
        }
        BOOL reuse = TRUE;
        setsockopt(l, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(config.port);
        if (InetPtonA(AF_INET, config.bind.empty() ? "0.0.0.0" : config.bind.c_str(), &addr.sin_addr) != 1)
        {
            closesocket(l);
            WSACleanup();
            m->wsa = false;
            return fail("bad bind address: " + config.bind);
        }
        if (bind(l, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(l, SOMAXCONN) != 0)
        {
            const int code = WSAGetLastError();
            closesocket(l);
            WSACleanup();
            m->wsa = false;
            return fail("cannot listen on " + config.bind + ":" + std::to_string(config.port) + " (WSA error " +
                        std::to_string(code) + (code == WSAEADDRINUSE ? ": port is busy" : "") + ")");
        }
        u_long nb = 1;
        ioctlsocket(l, FIONBIO, &nb);

        m->cfg = config;
        m->listener = l;
        m->stop = false;
        m->nextId = 1;
        m->socks.clear();
        {
            std::lock_guard<std::mutex> lock(m->mu);
            m->core = std::make_unique<Core>(*m, config, m->sink);
        }
        m->running = true;
        m->thread = std::thread([this] { m->Run(); });
        if (m->sink)
            m->sink(LogLevel::Info, "lobby server listening on " + config.bind + ":" + std::to_string(config.port) +
                                        " (auth: " + config.auth + ")");
        return true;
    }

    void Server::Stop()
    {
        if (!m->running.load() && !m->thread.joinable())
            return;
        m->stop = true;
        if (m->thread.joinable())
            m->thread.join();
        {
            std::lock_guard<std::mutex> lock(m->mu);
            for (auto& [id, s] : m->socks)
                if (s.s != INVALID_SOCKET)
                    closesocket(s.s);
            m->socks.clear();
            if (m->listener != INVALID_SOCKET)
                closesocket(m->listener);
            m->listener = INVALID_SOCKET;
        }
        m->running = false;
        if (m->wsa)
        {
            WSACleanup();
            m->wsa = false;
        }
        if (m->sink)
            m->sink(LogLevel::Info, "lobby server stopped");
    }

    Snapshot Server::GetSnapshot() const
    {
        Snapshot s;
        s.running = m->running.load();
        std::lock_guard<std::mutex> lock(m->mu);
        s.port = m->cfg.port;
        s.bind = m->cfg.bind;
        s.auth = m->cfg.auth;
        if (m->core)
            m->core->Fill(s);
        return s;
    }

    bool Server::Kick(uint32_t id)
    {
        std::lock_guard<std::mutex> lock(m->mu);
        return m->core && m->core->Kick(id);
    }

    void Server::Broadcast(const std::string& text)
    {
        std::lock_guard<std::mutex> lock(m->mu);
        if (m->core)
            m->core->Broadcast(text);
    }
}

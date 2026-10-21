#include "pch.h"
#include "Hub.h"
#include "Http.h"
#include "Zip.h"
#include "Console.h"
#include "DetachingThread.h"
#include "JsonLua.h"

#include <windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <thread>

// Lua нужна лишь для чтения manifest.lua в отдельном одноразовом состоянии (как это делает LuaHost: пустое
// окружение, ни одной функции). Собран как C++ — заголовки без extern "C".
#include "lua.h"
#include "lauxlib.h"

#pragma comment(lib, "crypt32.lib")

namespace fs = std::filesystem;

namespace Hub
{
    namespace
    {
        // ======================================================================
        //  Состояние
        // ======================================================================
        struct JobError
        {
            std::string code, message;
        };

        enum class JobState { Queued, Running, Done, Failed, Cancelled };

        struct Job
        {
            int id = 0;
            std::string kind;
            JobState state = JobState::Queued;
            std::string stage;
            double progress = 0.0;
            Json result;
            std::string errCode, errMessage;
            std::vector<std::string> log;
            std::atomic<bool> cancel{ false };
            DetachingThread thread; // Job живёт в статической очереди: см. DetachingThread.h
            bool reported = false; // уже отдан через poll
        };

        struct JobCtx
        {
            Job* job;
            void Stage(const std::string& stage, double progress);
            void Progress(double p);
            void Log(const std::string& line);
            bool Cancelled() const { return job->cancel.load(); }
            void CheckCancel() const
            {
                if (job->cancel.load())
                    throw JobError{ "CANCELLED", "cancelled" };
            }
        };

        struct Prepared
        {
            std::string token;
            fs::path staging;
            Json report;
            Json plan;
            std::chrono::steady_clock::time_point created;
        };

        std::mutex g_mu;
        Env g_env;
        bool g_installed = false;
        std::deque<std::shared_ptr<Job>> g_jobs;
        int g_nextJob = 1;
        std::map<std::string, Prepared> g_prepared;
        Json g_catalog = Json::array();        // записи каталога (без вычисляемых полей установки)
        Json g_latest = Json::object();        // id -> {version, tag, checkedAt} (последняя версия установленного)
        Json g_details = Json::object();       // repo -> {readme, releases}
        Json g_rate = Json::object();          // {remaining, resetAt}
        Json g_config = Json::object();
        std::string g_indexNote;               // что случилось с индексом при последнем обновлении
        std::atomic<bool> g_shuttingDown{ false };
        bool g_restartPending = false;

        const char* kDefaultIndex = "OverlordDev/cossacks3-modhub-index"; // ЗАГЛУШКА: настоящий индекс создаёт владелец
        const char* kDefaultTopic = "cossacks3-mod";

        // ======================================================================
        //  Пути и файлы
        // ======================================================================
        fs::path GameDir()
        {
            if (!g_env.gameDir.empty())
                return fs::path(g_env.gameDir);
            wchar_t buf[MAX_PATH * 2] = {};
            GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
            return fs::path(buf).parent_path();
        }
        fs::path LoaderDir() { return GameDir() / L"modloader"; }
        fs::path ModsDir() { return LoaderDir() / L"mods"; }
        fs::path BuiltinDir() { return LoaderDir() / L"builtin"; }
        fs::path HubDir() { return LoaderDir() / L"hub"; }

        std::string U8(const fs::path& p)
        {
            std::u8string s = p.u8string();
            return std::string(s.begin(), s.end());
        }
        fs::path FromU8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

        bool ReadText(const fs::path& p, std::string* out)
        {
            std::ifstream f(p, std::ios::binary);
            if (!f)
                return false;
            std::stringstream ss;
            ss << f.rdbuf();
            *out = ss.str();
            return true;
        }

        bool WriteText(const fs::path& p, const std::string& text)
        {
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
            fs::path tmp = p;
            tmp += L".tmp";
            {
                std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                if (!f)
                    return false;
                f << text;
                if (!f)
                    return false;
            }
            fs::rename(tmp, p, ec);
            if (ec)
            {
                fs::remove(p, ec);
                ec.clear();
                fs::rename(tmp, p, ec);
            }
            return !ec;
        }

        Json ReadJson(const fs::path& p)
        {
            std::string text;
            if (!ReadText(p, &text))
                return Json();
            Json j = JsonLua::ParseSafe(text, 16u << 20);
            return j.is_discarded() ? Json() : j;
        }

        std::string NowIso()
        {
            SYSTEMTIME st;
            GetSystemTime(&st);
            char buf[40];
            snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", st.wYear, st.wMonth, st.wDay, st.wHour,
                     st.wMinute, st.wSecond);
            return buf;
        }

        std::string StampForPath()
        {
            SYSTEMTIME st;
            GetSystemTime(&st);
            char buf[40];
            snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d%03d", st.wYear, st.wMonth, st.wDay, st.wHour,
                     st.wMinute, st.wSecond, st.wMilliseconds);
            return buf;
        }

        std::string RandomHex(int bytes)
        {
            static std::mutex mu;
            static std::mt19937_64 rng{ std::random_device{}() ^ static_cast<uint64_t>(GetTickCount64()) };
            std::lock_guard<std::mutex> lock(mu);
            static const char* hex = "0123456789abcdef";
            std::string s;
            for (int i = 0; i < bytes; ++i)
            {
                unsigned v = static_cast<unsigned>(rng() & 0xFF);
                s += hex[v >> 4];
                s += hex[v & 15];
            }
            return s;
        }

        // ---- безопасные чтения из JSON (внешние данные: любое поле может быть чем угодно) ----
        std::string Str(const Json& j, const char* key, const std::string& def = "")
        {
            if (!j.is_object())
                return def;
            auto it = j.find(key);
            return (it != j.end() && it->is_string()) ? it->get<std::string>() : def;
        }
        int64_t Int(const Json& j, const char* key, int64_t def = 0)
        {
            if (!j.is_object())
                return def;
            auto it = j.find(key);
            if (it != j.end() && it->is_number_integer())
                return it->get<int64_t>();
            if (it != j.end() && it->is_number())
                return static_cast<int64_t>(it->get<double>());
            return def;
        }
        bool Bool(const Json& j, const char* key, bool def = false)
        {
            if (!j.is_object())
                return def;
            auto it = j.find(key);
            return (it != j.end() && it->is_boolean()) ? it->get<bool>() : def;
        }

        std::string Clip(std::string s, size_t n)
        {
            if (s.size() > n)
                s.resize(n);
            // не оставляем обрезанный многобайтный символ
            while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80)
                s.pop_back();
            return s;
        }

        // ======================================================================
        //  Версии
        // ======================================================================
        std::vector<long> VersionParts(const std::string& v, bool* pre)
        {
            std::vector<long> parts;
            size_t i = 0;
            if (i < v.size() && (v[i] == 'v' || v[i] == 'V'))
                ++i;
            *pre = false;
            while (i < v.size())
            {
                if (isdigit(static_cast<unsigned char>(v[i])))
                {
                    long n = 0;
                    while (i < v.size() && isdigit(static_cast<unsigned char>(v[i])))
                        n = n * 10 + (v[i++] - '0');
                    parts.push_back(n);
                }
                else if (v[i] == '.')
                    ++i;
                else
                {
                    *pre = true; // 1.0.0-beta, 1.0.0rc1
                    break;
                }
            }
            while (parts.size() < 3)
                parts.push_back(0);
            return parts;
        }
    }

    int CompareVersions(const std::string& a, const std::string& b)
    {
        bool pa = false, pb = false;
        std::vector<long> va = VersionParts(a, &pa), vb = VersionParts(b, &pb);
        size_t n = std::max(va.size(), vb.size());
        va.resize(n, 0);
        vb.resize(n, 0);
        for (size_t i = 0; i < n; ++i)
            if (va[i] != vb[i])
                return va[i] < vb[i] ? -1 : 1;
        if (pa != pb)
            return pa ? -1 : 1; // пререлиз младше релиза
        return 0;
    }

    // Ограничения вида ">=0.2", "<1.0", "=0.2.0", ">=0.2,<1" (через запятую — И). Пустое — подходит всё.
    // Для игры допускается маска "2.2.x" (совпадение по указанным числам).
    bool VersionSatisfies(const std::string& version, const std::string& constraintIn)
    {
        std::string constraint = constraintIn;
        constraint.erase(std::remove(constraint.begin(), constraint.end(), ' '), constraint.end());
        if (constraint.empty() || constraint == "*" || version.empty())
            return true;
        std::stringstream ss(constraint);
        std::string term;
        while (std::getline(ss, term, ','))
        {
            if (term.empty())
                continue;
            std::string op;
            size_t i = 0;
            while (i < term.size() && (term[i] == '<' || term[i] == '>' || term[i] == '=' || term[i] == '^' || term[i] == '~'))
                op += term[i++];
            std::string ver = term.substr(i);
            if (ver.find('x') != std::string::npos || ver.find('*') != std::string::npos)
            {
                // маска: 2.2.x
                bool pv = false;
                std::vector<long> have = VersionParts(version, &pv);
                size_t pos = 0, k = 0;
                while (pos < ver.size() && k < 3)
                {
                    size_t dot = ver.find('.', pos);
                    std::string seg = ver.substr(pos, dot == std::string::npos ? std::string::npos : dot - pos);
                    if (seg == "x" || seg == "*" || seg.empty())
                        break;
                    if (have[k] != atol(seg.c_str()))
                        return false;
                    ++k;
                    if (dot == std::string::npos)
                        break;
                    pos = dot + 1;
                }
                continue;
            }
            int c = CompareVersions(version, ver);
            bool ok = true;
            if (op == ">=" || op.empty())
                ok = op.empty() ? c == 0 : c >= 0;
            else if (op == ">")
                ok = c > 0;
            else if (op == "<=")
                ok = c <= 0;
            else if (op == "<")
                ok = c < 0;
            else if (op == "=" || op == "==")
                ok = c == 0;
            else if (op == "^" || op == "~")
            {
                bool pv = false, pw = false;
                std::vector<long> have = VersionParts(version, &pv), want = VersionParts(ver, &pw);
                ok = c >= 0 && have[0] == want[0] && (op == "^" || have[1] == want[1]);
            }
            if (!ok)
                return false;
        }
        return true;
    }

    // "owner/repo", "owner/repo@tag", "https://github.com/owner/repo[/releases/tag/x|/tree/branch][.git]"
    bool ParseRepoSpec(const std::string& textIn, std::string* repo, std::string* ref)
    {
        std::string text = textIn;
        while (!text.empty() && isspace(static_cast<unsigned char>(text.front())))
            text.erase(text.begin());
        while (!text.empty() && isspace(static_cast<unsigned char>(text.back())))
            text.pop_back();
        ref->clear();
        for (const char* prefix : { "https://github.com/", "http://github.com/", "github.com/", "https://www.github.com/" })
        {
            size_t n = strlen(prefix);
            if (text.compare(0, n, prefix) == 0)
            {
                text = text.substr(n);
                break;
            }
        }
        size_t at = text.find('@');
        if (at != std::string::npos)
        {
            *ref = text.substr(at + 1);
            text = text.substr(0, at);
        }
        std::vector<std::string> parts;
        std::stringstream ss(text);
        std::string seg;
        while (std::getline(ss, seg, '/'))
            if (!seg.empty())
                parts.push_back(seg);
        if (parts.size() < 2)
            return false;
        if (parts.size() >= 4 && (parts[2] == "tree" || (parts[2] == "releases" && parts[3] == "tag")))
            *ref = parts.size() > 4 && parts[2] == "releases" ? parts[4] : parts[3];
        std::string name = parts[1];
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".git") == 0)
            name.resize(name.size() - 4);
        static const std::regex ok("^[A-Za-z0-9_.-]{1,100}$");
        if (!std::regex_match(parts[0], ok) || !std::regex_match(name, ok) || parts[0] == "." || parts[0] == ".." ||
            name == "." || name == "..")
            return false;
        if (!ref->empty() && !std::regex_match(*ref, std::regex("^[A-Za-z0-9_.\\-/]{1,100}$")))
            return false;
        *repo = parts[0] + "/" + name;
        return true;
    }

    namespace
    {
        bool ValidModId(const std::string& id)
        {
            if (id.empty() || id.size() > 48)
                return false;
            return std::all_of(id.begin(), id.end(), [](unsigned char c) { return isalnum(c) || c == '_'; });
        }

        std::string LowerStr(std::string s)
        {
            for (char& c : s)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return s;
        }

        // ======================================================================
        //  Журнал задач
        // ======================================================================
        void JobCtx::Stage(const std::string& stage, double progress)
        {
            std::lock_guard<std::mutex> lock(g_mu);
            job->stage = stage;
            job->progress = std::max(0.0, std::min(1.0, progress));
        }
        void JobCtx::Progress(double p)
        {
            std::lock_guard<std::mutex> lock(g_mu);
            job->progress = std::max(0.0, std::min(1.0, p));
        }
        void JobCtx::Log(const std::string& line)
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (job->log.size() < 200)
                job->log.push_back(Clip(line, 300));
        }

        Json ErrorJson(const std::string& code, const std::string& message)
        {
            return Json{ { "error", { { "code", code }, { "message", message } } } };
        }

        Json JobSnapshot(const Job& j)
        {
            static const char* names[] = { "queued", "running", "done", "error", "cancelled" };
            Json o = { { "id", j.id }, { "kind", j.kind }, { "state", names[static_cast<int>(j.state)] },
                       { "stage", j.stage }, { "progress", j.progress }, { "log", j.log } };
            if (j.state == JobState::Done)
                o["result"] = j.result;
            if (j.state == JobState::Failed || j.state == JobState::Cancelled)
                o["error"] = { { "code", j.errCode }, { "message", j.errMessage } };
            return o;
        }

        int StartJob(const std::string& kind, std::function<Json(JobCtx&)> fn)
        {
            auto job = std::make_shared<Job>();
            {
                std::lock_guard<std::mutex> lock(g_mu);
                job->id = g_nextJob++;
                job->kind = kind;
                // старые завершённые задачи не копим
                while (g_jobs.size() > 40)
                {
                    auto& front = g_jobs.front();
                    if (front->state == JobState::Running || front->state == JobState::Queued)
                        break;
                    if (front->thread.joinable())
                        front->thread.join();
                    g_jobs.pop_front();
                }
                g_jobs.push_back(job);
            }
            Job* raw = job.get();
            raw->thread = DetachingThread([raw, fn]() {
                JobCtx ctx{ raw };
                {
                    std::lock_guard<std::mutex> lock(g_mu);
                    raw->state = JobState::Running;
                }
                Json result;
                std::string code, msg;
                bool ok = false, cancelled = false;
                try
                {
                    result = fn(ctx);
                    ok = true;
                }
                catch (const JobError& e)
                {
                    code = e.code;
                    msg = e.message;
                    cancelled = e.code == "CANCELLED";
                }
                catch (const std::exception& e)
                {
                    code = "INTERNAL";
                    msg = e.what();
                }
                catch (...)
                {
                    code = "INTERNAL";
                    msg = "unexpected failure";
                }
                std::lock_guard<std::mutex> lock(g_mu);
                if (ok)
                {
                    raw->state = JobState::Done;
                    raw->progress = 1.0;
                    raw->result = std::move(result);
                }
                else
                {
                    raw->state = cancelled ? JobState::Cancelled : JobState::Failed;
                    raw->errCode = code;
                    raw->errMessage = msg;
                }
            });
            return raw->id;
        }

        std::shared_ptr<Job> FindJob(int id)
        {
            for (auto& j : g_jobs)
                if (j->id == id)
                    return j;
            return nullptr;
        }

        // ======================================================================
        //  Конфиг и токен
        // ======================================================================
        std::string Base64(const std::vector<unsigned char>& data)
        {
            DWORD len = 0;
            CryptBinaryToStringA(data.data(), static_cast<DWORD>(data.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                                 nullptr, &len);
            std::string s(len, '\0');
            CryptBinaryToStringA(data.data(), static_cast<DWORD>(data.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                                 s.data(), &len);
            s.resize(len);
            return s;
        }
        std::vector<unsigned char> FromBase64(const std::string& s)
        {
            DWORD len = 0;
            if (!CryptStringToBinaryA(s.c_str(), static_cast<DWORD>(s.size()), CRYPT_STRING_BASE64, nullptr, &len, nullptr, nullptr))
                return {};
            std::vector<unsigned char> out(len);
            CryptStringToBinaryA(s.c_str(), static_cast<DWORD>(s.size()), CRYPT_STRING_BASE64, out.data(), &len, nullptr, nullptr);
            out.resize(len);
            return out;
        }

        // Токен хранится зашифрованным ключом пользователя Windows (DPAPI) — файл не годится для переноса на другой ПК.
        std::string ProtectToken(const std::string& token)
        {
            if (token.empty())
                return {};
            DATA_BLOB in{ static_cast<DWORD>(token.size()), reinterpret_cast<BYTE*>(const_cast<char*>(token.data())) };
            DATA_BLOB out{};
            if (!CryptProtectData(&in, L"ModHub token", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
                return {};
            std::vector<unsigned char> bytes(out.pbData, out.pbData + out.cbData);
            LocalFree(out.pbData);
            return Base64(bytes);
        }
        std::string UnprotectToken(const std::string& b64)
        {
            if (b64.empty())
                return {};
            std::vector<unsigned char> bytes = FromBase64(b64);
            if (bytes.empty())
                return {};
            DATA_BLOB in{ static_cast<DWORD>(bytes.size()), bytes.data() };
            DATA_BLOB out{};
            if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
                return {};
            std::string t(reinterpret_cast<char*>(out.pbData), out.cbData);
            LocalFree(out.pbData);
            return t;
        }

        std::string Token()
        {
            std::lock_guard<std::mutex> lock(g_mu);
            return UnprotectToken(Str(g_config, "token"));
        }

        void LoadConfig()
        {
            Json c = ReadJson(LoaderDir() / L"hub.json");
            if (!c.is_object())
                c = Json::object();
            std::lock_guard<std::mutex> lock(g_mu);
            g_config = c;
            if (!g_config.contains("index"))
                g_config["index"] = kDefaultIndex;
            if (!g_config.contains("topic"))
                g_config["topic"] = kDefaultTopic;
            if (!g_config.contains("language"))
                g_config["language"] = "";
        }

        void SaveConfig()
        {
            Json c;
            {
                std::lock_guard<std::mutex> lock(g_mu);
                c = g_config;
            }
            WriteText(LoaderDir() / L"hub.json", c.dump(2));
        }

        // ======================================================================
        //  Lock-файл и состояние модов
        // ======================================================================
        std::mutex g_lockMu;

        Json LoadLock()
        {
            Json j = ReadJson(LoaderDir() / L"hub.lock.json");
            if (!j.is_object() || !j.contains("mods") || !j["mods"].is_object())
                return Json{ { "schema", 1 }, { "mods", Json::object() } };
            return j;
        }

        void SaveLock(const Json& j) { WriteText(LoaderDir() / L"hub.lock.json", j.dump(2)); }

        // modstate.txt: "id=1" / "id=0"; прочие строки (комментарии) сохраняем как есть.
        std::map<std::string, bool> LoadModState()
        {
            std::map<std::string, bool> st;
            std::string text;
            if (!ReadText(LoaderDir() / L"modstate.txt", &text))
                return st;
            std::stringstream ss(text);
            std::string line;
            while (std::getline(ss, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line.empty() || line[0] == '#')
                    continue;
                size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                st[line.substr(0, eq)] = line.substr(eq + 1) != "0";
            }
            return st;
        }

        void EditModState(const std::string& id, int value /* -1 — удалить строку */)
        {
            std::string text;
            ReadText(LoaderDir() / L"modstate.txt", &text);
            std::stringstream ss(text);
            std::string line, out;
            bool done = false;
            while (std::getline(ss, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line.compare(0, id.size() + 1, id + "=") == 0)
                {
                    if (value >= 0 && !done)
                        out += id + "=" + (value ? "1" : "0") + "\n";
                    done = true;
                    continue;
                }
                out += line + "\n";
            }
            if (!done && value >= 0)
                out += id + "=" + (value ? "1" : "0") + "\n";
            WriteText(LoaderDir() / L"modstate.txt", out);
        }

        // modorder.txt: строки "id=priority" — порядок загрузки, выбранный игроком в ModHub. Перекрывает priority из
        // manifest.lua; читают LuaHost (порядок Lua-модов) и Assets (порядок замены файлов и патчей).
        fs::path OrderFile() { return LoaderDir() / L"modorder.txt"; }

        std::map<std::string, int> LoadOrderOverrides()
        {
            std::map<std::string, int> ov;
            std::string text;
            if (!ReadText(OrderFile(), &text))
                return ov;
            std::stringstream ss(text);
            std::string line;
            while (std::getline(ss, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                size_t eq = line.find('=');
                if (line.empty() || line[0] == '#' || eq == std::string::npos || eq == 0)
                    continue;
                ov[line.substr(0, eq)] = atoi(line.c_str() + eq + 1);
            }
            return ov;
        }

        bool SaveOrderOverrides(const std::map<std::string, int>& ov)
        {
            if (ov.empty())
            {
                std::error_code ec;
                fs::remove(OrderFile(), ec);
                return true;
            }
            std::string out = "# Cossacks 3 Modloader: mod load order chosen in ModHub (id=priority, smaller loads earlier).\n";
            for (const auto& [id, pr] : ov)
                out += id + "=" + std::to_string(pr) + "\n";
            return WriteText(OrderFile(), out);
        }

        // ======================================================================
        //  Манифест мода (одноразовое состояние Lua, пустое окружение, лимит инструкций)
        // ======================================================================
        struct Manifest
        {
            bool ok = false;
            std::string error;
            std::string id, name, version, author, description, multiplayer = "required";
            std::string client, server, shared, modloader, game, repo;
            std::vector<std::string> files, requires_, tags;
            bool enabled = true;
            int priority = 0; // порядок загрузки из manifest.lua (целое; игрок может перекрыть его в modorder.txt)
            std::map<std::string, bool> permissions;
        };

        void LimitHook(lua_State* L, lua_Debug*) { luaL_error(L, "manifest takes too long to run"); }

        std::string LuaStr(lua_State* L, int t, const char* key)
        {
            lua_getfield(L, t, key);
            std::string s = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
            lua_pop(L, 1);
            return s;
        }

        std::vector<std::string> LuaStrList(lua_State* L, int t, const char* key)
        {
            std::vector<std::string> v;
            lua_getfield(L, t, key);
            if (lua_type(L, -1) == LUA_TSTRING)
                v.push_back(lua_tostring(L, -1));
            else if (lua_istable(L, -1))
                for (lua_Integer i = 1; i <= 256; ++i)
                {
                    lua_rawgeti(L, -1, i);
                    if (lua_type(L, -1) != LUA_TSTRING)
                    {
                        lua_pop(L, 1);
                        break;
                    }
                    v.push_back(lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
            lua_pop(L, 1);
            return v;
        }

        Manifest ReadManifestText(const std::string& code, const std::string& chunkName)
        {
            Manifest m;
            lua_State* L = luaL_newstate(); // без библиотек: в манифесте нет ни одной функции
            if (!L)
            {
                m.error = "out of memory";
                return m;
            }
            struct Closer { lua_State* L; ~Closer() { lua_close(L); } } closer{ L };
            if (luaL_loadbufferx(L, code.data(), code.size(), chunkName.c_str(), "t") != LUA_OK)
            {
                m.error = lua_tostring(L, -1);
                return m;
            }
            lua_newtable(L); // пустое окружение
            lua_setupvalue(L, -2, 1);
            lua_sethook(L, LimitHook, LUA_MASKCOUNT, 2000000);
            if (lua_pcall(L, 0, 1, 0) != LUA_OK)
            {
                m.error = lua_tostring(L, -1);
                return m;
            }
            lua_sethook(L, nullptr, 0, 0);
            if (!lua_istable(L, -1))
            {
                m.error = "manifest.lua must return a table";
                return m;
            }
            int t = lua_gettop(L);
            m.id = LuaStr(L, t, "id");
            m.name = LuaStr(L, t, "name");
            if (m.name.empty())
                m.name = m.id;
            m.version = LuaStr(L, t, "version");
            if (m.version.empty())
                m.version = "0.0.0";
            m.author = LuaStr(L, t, "author");
            m.description = LuaStr(L, t, "description");
            m.client = LuaStr(L, t, "client");
            m.server = LuaStr(L, t, "server");
            m.shared = LuaStr(L, t, "shared");
            std::string mp = LuaStr(L, t, "multiplayer");
            if (!mp.empty())
                m.multiplayer = mp;
            m.modloader = LuaStr(L, t, "modloader");
            m.game = LuaStr(L, t, "game");
            m.repo = LuaStr(L, t, "repo");
            m.files = LuaStrList(L, t, "files");
            m.requires_ = LuaStrList(L, t, "requires");
            m.tags = LuaStrList(L, t, "tags");
            lua_getfield(L, t, "enabled");
            m.enabled = lua_isnil(L, -1) || lua_toboolean(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, t, "priority");
            if (lua_isinteger(L, -1))
                m.priority = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            lua_getfield(L, t, "permissions");
            if (lua_istable(L, -1))
            {
                lua_pushnil(L);
                while (lua_next(L, -2))
                {
                    if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TBOOLEAN)
                        m.permissions[lua_tostring(L, -2)] = lua_toboolean(L, -1) != 0;
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
            m.ok = true;
            return m;
        }

        Manifest ReadManifestFile(const fs::path& dir)
        {
            std::string code;
            if (!ReadText(dir / L"manifest.lua", &code))
            {
                Manifest m;
                m.error = "manifest.lua not found";
                return m;
            }
            if (code.size() >= 3 && static_cast<unsigned char>(code[0]) == 0xEF && static_cast<unsigned char>(code[1]) == 0xBB &&
                static_cast<unsigned char>(code[2]) == 0xBF)
                code.erase(0, 3);
            return ReadManifestText(code, "@" + U8(dir.filename()) + "/manifest.lua");
        }

        // Синтаксис Lua-файла без исполнения.
        bool LuaSyntaxOk(const std::string& code, const std::string& name, std::string* error)
        {
            lua_State* L = luaL_newstate();
            if (!L)
                return true;
            bool ok = luaL_loadbufferx(L, code.data(), code.size(), name.c_str(), "t") == LUA_OK;
            if (!ok)
                *error = lua_tostring(L, -1);
            lua_close(L);
            return ok;
        }

        // ======================================================================
        //  Проверка мода и отчёт о правах
        // ======================================================================
        struct Scan
        {
            const char* needle;
            const char* flag;
        };

        Json BuildReport(const fs::path& dir, const Manifest& m, const Json& plan, const Zip::Result& zr)
        {
            Json report = Json::object();
            report["id"] = m.id;
            report["name"] = Clip(m.name, 80);
            report["version"] = Clip(m.version, 32);
            report["author"] = Clip(m.author, 80);
            report["description"] = Clip(m.description, 600);
            report["multiplayer"] = m.multiplayer;
            report["requires"] = m.requires_;
            report["files"] = zr.files;
            report["size"] = zr.bytes;

            Json sides = Json::array();
            if (!m.client.empty())
                sides.push_back("client");
            if (!m.server.empty())
                sides.push_back("server");
            if (!m.shared.empty())
                sides.push_back("shared");
            report["sides"] = sides;

            bool assets = fs::is_directory(dir / L"assets"), patches = fs::is_directory(dir / L"patches"),
                 content = fs::is_regular_file(dir / L"content.lua"), web = fs::is_directory(dir / L"web");
            report["assets"] = assets;
            report["patches"] = patches;
            report["content"] = content;
            report["web"] = web;
            report["needsRestart"] = assets || patches || content;

            // Построчный разбор: что мод умеет делать сверх обычной игры. Ничего не исполняем.
            static const Scan kScans[] = {
                { "game.exec", "pascal" },      { "game.run", "pascal" },       { "game.command", "pascal" },
                { "CreateFileStream", "files" }, { "FileStream", "files" },      { "SaveToFile", "files" },
                { "DeleteFile", "files" },      { "RemoveDir", "files" },       { "CreateDir", "files" },
                { "net.send", "network" },      { "net.broadcast", "network" }, { "XMLHttpRequest", "internet" },
                { "fetch(", "internet" },       { "WebSocket", "internet" },    { "profile.set", "profile" },
                { "profile.save", "profile" },  { "state.set", "world" },       { "world.destroy", "world" },
            };
            std::set<std::string> flags;
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                if (!it->is_regular_file(ec))
                    continue;
                std::string ext = LowerStr(U8(it->path().extension()));
                if (ext != ".lua" && ext != ".js" && ext != ".html" && ext != ".patch")
                    continue;
                if (it->file_size(ec) > (4u << 20))
                    continue;
                std::string text;
                if (!ReadText(it->path(), &text))
                    continue;
                for (const Scan& s : kScans)
                    if (text.find(s.needle) != std::string::npos)
                        flags.insert(s.flag);
            }
            if (!m.server.empty() || !m.shared.empty())
                flags.insert("rules");
            if (patches)
                flags.insert("patches");
            report["flags"] = Json(flags);

            // Заявленные автором права (permissions в манифесте)
            Json declared = Json::object();
            for (auto& [k, v] : m.permissions)
                declared[Clip(k, 40)] = v;
            report["declared"] = declared;

            Json warnings = Json::array();
            if (m.id.empty())
                warnings.push_back("no id");
            if (flags.count("files"))
                warnings.push_back("touches files through game natives");
            if (flags.count("pascal"))
                warnings.push_back("runs game script code (game.exec)");
            if (flags.count("internet"))
                warnings.push_back("its web page may use the internet");
            report["warnings"] = warnings;
            return report;
        }

        // Структурные проверки распакованного мода; бросают JobError.
        Manifest ValidateStaged(const fs::path& dir)
        {
            Manifest m = ReadManifestFile(dir);
            if (!m.ok)
                throw JobError{ "BAD_MANIFEST", m.error };
            if (!ValidModId(m.id))
                throw JobError{ "BAD_MANIFEST", "mod id must be latin letters, digits and _ (up to 48)" };
            if (!m.shared.empty() && !m.server.empty())
                throw JobError{ "BAD_MANIFEST", "use either server or shared, not both" };
            if (m.multiplayer != "required" && m.multiplayer != "optional")
                throw JobError{ "BAD_MANIFEST", "multiplayer must be \"required\" or \"optional\"" };
            bool data = fs::is_directory(dir / L"assets") || fs::is_directory(dir / L"patches") ||
                        fs::is_regular_file(dir / L"content.lua");
            if (m.client.empty() && m.server.empty() && m.shared.empty() && !data)
                throw JobError{ "BAD_MANIFEST", "the mod has no scripts and no data (assets/patches/content.lua)" };
            std::vector<std::string> listed = m.files;
            for (const std::string& e : { m.client, m.server, m.shared })
                if (!e.empty())
                    listed.push_back(e);
            for (const std::string& f : listed)
            {
                std::string why;
                if (!Zip::IsSafeName(f, &why))
                    throw JobError{ "BAD_MANIFEST", "file '" + f + "': " + why };
                if (!fs::is_regular_file(dir / FromU8(f)))
                    throw JobError{ "BAD_MANIFEST", "file '" + f + "' listed in manifest.lua does not exist" };
            }
            // Синтаксис всех .lua без исполнения
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                if (!it->is_regular_file(ec) || LowerStr(U8(it->path().extension())) != ".lua")
                    continue;
                std::string text, err;
                if (!ReadText(it->path(), &text))
                    continue;
                if (text.size() > 3 && static_cast<unsigned char>(text[0]) == 0xEF)
                    text.erase(0, 3);
                if (!LuaSyntaxOk(text, "@" + U8(fs::relative(it->path(), dir)), &err))
                    throw JobError{ "BAD_LUA", err };
            }
            return m;
        }

        // ======================================================================
        //  Сеть: GitHub
        // ======================================================================
        void NoteRate(const Http::Result& r)
        {
            auto rem = r.headers.find("x-ratelimit-remaining");
            auto reset = r.headers.find("x-ratelimit-reset");
            if (rem == r.headers.end())
                return;
            std::lock_guard<std::mutex> lock(g_mu);
            g_rate["remaining"] = atoi(rem->second.c_str());
            if (reset != r.headers.end())
                g_rate["resetAt"] = _atoi64(reset->second.c_str());
        }

        [[noreturn]] void ThrowHttp(const Http::Result& r, const std::string& what)
        {
            if (!r.error.empty())
                throw JobError{ r.error == "cancelled" ? "CANCELLED" : "NET", what + ": " + r.error };
            if (r.status == 404)
                throw JobError{ "NOT_FOUND", what + ": not found (404)" };
            if (r.status == 403 || r.status == 429)
            {
                auto rem = r.headers.find("x-ratelimit-remaining");
                if (r.status == 429 || (rem != r.headers.end() && rem->second == "0"))
                    throw JobError{ "RATE_LIMIT", "GitHub API rate limit reached; add a token in the Hub settings or wait" };
                throw JobError{ "FORBIDDEN", what + ": access denied (403)" };
            }
            throw JobError{ "NET", what + ": HTTP " + std::to_string(r.status) };
        }

        Json GetJson(const std::string& url, JobCtx* ctx, const std::string& what, Http::Result* raw = nullptr)
        {
            Http::Options o;
            o.token = Token();
            o.maxBytes = 8 << 20;
            o.cancel = ctx ? &ctx->job->cancel : nullptr;
            Http::Result r = Http::Get(url, o);
            NoteRate(r);
            if (raw)
                *raw = r;
            if (!r.Ok())
                ThrowHttp(r, what);
            Json j = JsonLua::ParseSafe(r.body, 16u << 20);
            if (j.is_discarded())
                throw JobError{ "BAD_RESPONSE", what + ": the answer is not valid JSON" };
            return j;
        }

        std::string EnvVar(const char* name)
        {
            char buf[512] = {};
            DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
            return n > 0 && n < sizeof(buf) ? std::string(buf, n) : std::string();
        }

        // Адреса GitHub. Переменные MODHUB_TEST_* нужны только тестам (локальный mock); боевая политика
        // Http::HostAllowed всё равно пропустит лишь GitHub, пока тест явно не разрешит свой хост.
        std::string ApiBase()
        {
            std::string v = EnvVar("MODHUB_TEST_API");
            return v.empty() ? "https://api.github.com" : v;
        }
        std::string RawBase()
        {
            std::string v = EnvVar("MODHUB_TEST_RAW");
            return v.empty() ? "https://raw.githubusercontent.com" : v;
        }
        std::string DownloadBase()
        {
            std::string v = EnvVar("MODHUB_TEST_DL");
            return v.empty() ? "https://github.com" : v;
        }
        std::string CodeloadBase()
        {
            std::string v = EnvVar("MODHUB_TEST_CODELOAD");
            return v.empty() ? "https://codeload.github.com" : v;
        }

        // ======================================================================
        //  Каталог
        // ======================================================================
        std::string RepoKey(const std::string& repo) { return LowerStr(repo); }

        Json* FindCatalogByRepo(Json& cat, const std::string& repo)
        {
            for (auto& e : cat)
                if (RepoKey(Str(e, "repo")) == RepoKey(repo))
                    return &e;
            return nullptr;
        }

        Json CleanVersion(const Json& v)
        {
            Json o = Json::object();
            o["version"] = Clip(Str(v, "version"), 32);
            o["tag"] = Clip(Str(v, "tag"), 100);
            o["asset"] = Clip(Str(v, "asset"), 160);
            o["sha256"] = LowerStr(Clip(Str(v, "sha256"), 64));
            o["size"] = Int(v, "size");
            o["commit"] = Clip(Str(v, "commit"), 64);
            o["modloader"] = Clip(Str(v, "modloader"), 40);
            o["game"] = Clip(Str(v, "game"), 40);
            return o;
        }

        // index.json -> записи verified
        std::vector<Json> ParseIndex(const Json& idx)
        {
            std::vector<Json> out;
            if (!idx.is_object() || !idx.contains("mods") || !idx["mods"].is_array())
                return out;
            for (const Json& m : idx["mods"])
            {
                std::string id = Str(m, "id"), repo, ref;
                if (!ValidModId(id) || !ParseRepoSpec(Str(m, "repo"), &repo, &ref))
                    continue;
                Json e = Json::object();
                e["id"] = id;
                e["repo"] = repo;
                e["name"] = Clip(Str(m, "name", id), 80);
                e["description"] = Clip(Str(m, "description"), 400);
                e["author"] = Clip(Str(m, "author"), 80);
                e["trust"] = "verified";
                e["preview"] = Str(m, "preview").rfind("https://", 0) == 0 ? Clip(Str(m, "preview"), 300) : "";
                Json tags = Json::array();
                if (m.contains("tags") && m["tags"].is_array())
                    for (const Json& t : m["tags"])
                        if (t.is_string() && tags.size() < 12)
                            tags.push_back(Clip(t.get<std::string>(), 30));
                e["tags"] = tags;
                Json reqs = Json::array();
                if (m.contains("requires") && m["requires"].is_array())
                    for (const Json& t : m["requires"])
                        if (t.is_string() && ValidModId(t.get<std::string>()))
                            reqs.push_back(t.get<std::string>());
                e["requires"] = reqs;
                Json versions = Json::array();
                if (m.contains("versions") && m["versions"].is_array())
                    for (const Json& v : m["versions"])
                        if (v.is_object() && !Str(v, "version").empty())
                            versions.push_back(CleanVersion(v));
                std::sort(versions.begin(), versions.end(), [](const Json& a, const Json& b) {
                    return CompareVersions(Str(a, "version"), Str(b, "version")) > 0; // новые первыми
                });
                e["versions"] = versions;
                e["stars"] = Int(m, "stars");
                out.push_back(e);
            }
            return out;
        }

        Json CatalogEntryFromRepo(const Json& r)
        {
            Json e = Json::object();
            std::string full = Str(r, "full_name"), repo, ref;
            if (!ParseRepoSpec(full, &repo, &ref))
                return Json();
            std::string name = repo.substr(repo.find('/') + 1);
            std::string id = name;
            std::replace_if(id.begin(), id.end(), [](unsigned char c) { return !(isalnum(c) || c == '_'); }, '_');
            e["id"] = Clip(id, 48);
            e["repo"] = repo;
            e["name"] = Clip(name, 80);
            e["description"] = Clip(Str(r, "description"), 400);
            e["author"] = Clip(r.contains("owner") ? Str(r["owner"], "login") : "", 80);
            e["trust"] = "community";
            e["stars"] = Int(r, "stargazers_count");
            e["updated"] = Str(r, "pushed_at");
            e["preview"] = "";
            e["versions"] = Json::array();
            e["requires"] = Json::array();
            Json tags = Json::array();
            if (r.contains("topics") && r["topics"].is_array())
                for (const Json& t : r["topics"])
                    if (t.is_string() && tags.size() < 12)
                        tags.push_back(Clip(t.get<std::string>(), 30));
            e["tags"] = tags;
            return e;
        }

        // Обновить каталог из индекса и поиска по topic. Сбой одного источника не мешает другому.
        Json DoRefresh(JobCtx& ctx)
        {
            ctx.Stage("index", 0.05);
            std::string indexRepo, topic;
            {
                std::lock_guard<std::mutex> lock(g_mu);
                indexRepo = Str(g_config, "index");
                topic = Str(g_config, "topic");
            }
            Json catalog = Json::array();
            std::string note;
            fs::path cache = HubDir() / L"cache";

            // 1. индекс (verified)
            std::string repo, branch;
            if (!indexRepo.empty() && ParseRepoSpec(indexRepo, &repo, &branch))
            {
                if (branch.empty())
                    branch = "main";
                std::string url = RawBase() + "/" + repo + "/" + branch + "/index.json";
                Http::Options o;
                o.accept = "application/json";
                o.maxBytes = 4 << 20;
                o.cancel = &ctx.job->cancel;
                Json cached = ReadJson(cache / L"index.json");
                std::string etagText;
                ReadText(cache / L"index.etag", &etagText);
                if (cached.is_object())
                    o.etag = etagText;
                Http::Result r = Http::Get(url, o);
                ctx.CheckCancel();
                Json idx;
                if (r.status == 304 && cached.is_object())
                    idx = cached;
                else if (r.Ok())
                {
                    idx = JsonLua::ParseSafe(r.body, 16u << 20);
                    if (idx.is_discarded())
                    {
                        idx = Json();
                        note = "index is not valid JSON";
                    }
                    else
                    {
                        WriteText(cache / L"index.json", r.body);
                        WriteText(cache / L"index.etag", r.etag);
                    }
                }
                else if (r.status == 404)
                    note = "index repository not found (" + repo + ") - the placeholder is not set up yet";
                else
                {
                    note = r.error.empty() ? "index: HTTP " + std::to_string(r.status) : "index: " + r.error;
                    if (cached.is_object())
                        idx = cached; // офлайн — берём прошлый
                }
                for (Json& e : ParseIndex(idx))
                    catalog.push_back(std::move(e));
            }
            else
                note = "index is not configured";
            ctx.CheckCancel();

            // 2. поиск по topic (community)
            ctx.Stage("search", 0.45);
            static const std::regex topicOk("^[a-z0-9][a-z0-9-]{0,49}$");
            if (!topic.empty() && std::regex_match(topic, topicOk))
            {
                try
                {
                    Json res = GetJson(ApiBase() + "/search/repositories?q=topic%3A" + topic +
                                           "&sort=stars&order=desc&per_page=50",
                                       &ctx, "search");
                    WriteText(cache / L"search.json", res.dump());
                    if (res.contains("items") && res["items"].is_array())
                        for (const Json& item : res["items"])
                        {
                            Json e = CatalogEntryFromRepo(item);
                            if (!e.is_object())
                                continue;
                            if (Json* have = FindCatalogByRepo(catalog, Str(e, "repo")))
                            {
                                // verified-запись дополняем живыми числами GitHub
                                (*have)["stars"] = e["stars"];
                                (*have)["updated"] = e["updated"];
                                continue;
                            }
                            catalog.push_back(std::move(e));
                        }
                }
                catch (const JobError& e)
                {
                    if (e.code == "CANCELLED")
                        throw;
                    note += (note.empty() ? "" : "; ") + std::string("search: ") + e.message;
                    Json cachedSearch = ReadJson(cache / L"search.json");
                    if (cachedSearch.is_object() && cachedSearch.contains("items") && cachedSearch["items"].is_array())
                        for (const Json& item : cachedSearch["items"])
                        {
                            Json c = CatalogEntryFromRepo(item);
                            if (c.is_object() && !FindCatalogByRepo(catalog, Str(c, "repo")))
                                catalog.push_back(std::move(c));
                        }
                }
            }
            ctx.CheckCancel();

            {
                std::lock_guard<std::mutex> lock(g_mu);
                g_catalog = catalog;
                g_indexNote = note;
            }
            WriteText(cache / L"catalog.json", catalog.dump());

            // 3. самая свежая версия у установленных модов
            ctx.Stage("updates", 0.7);
            Json lock;
            {
                std::lock_guard<std::mutex> l(g_lockMu);
                lock = LoadLock();
            }
            int total = static_cast<int>(lock["mods"].size()), done = 0;
            for (auto it = lock["mods"].begin(); it != lock["mods"].end(); ++it, ++done)
            {
                ctx.CheckCancel();
                ctx.Progress(0.7 + 0.28 * done / std::max(1, total));
                std::string id = it.key();
                std::string r2 = Str(it.value(), "repo");
                Json latest = Json::object();
                // verified: из индекса, без запросов
                bool fromIndex = false;
                for (const Json& e : catalog)
                    if (Str(e, "id") == id && Str(e, "trust") == "verified" && e["versions"].is_array() && !e["versions"].empty())
                    {
                        latest = { { "version", Str(e["versions"][0], "version") }, { "tag", Str(e["versions"][0], "tag") },
                                   { "checkedAt", NowIso() } };
                        fromIndex = true;
                    }
                if (!fromIndex && !r2.empty() && Str(it.value(), "source") != "branch")
                {
                    try
                    {
                        Json rel = GetJson(ApiBase() + "/repos/" + r2 + "/releases/latest", &ctx, "release of " + r2);
                        std::string tag = Str(rel, "tag_name");
                        if (!tag.empty())
                            latest = { { "version", tag[0] == 'v' || tag[0] == 'V' ? tag.substr(1) : tag }, { "tag", tag },
                                       { "checkedAt", NowIso() } };
                    }
                    catch (const JobError& e)
                    {
                        if (e.code == "CANCELLED")
                            throw;
                        if (e.code == "RATE_LIMIT")
                            break;
                    }
                }
                if (!latest.empty())
                {
                    std::lock_guard<std::mutex> lk(g_mu);
                    g_latest[id] = latest;
                }
            }
            Json out = { { "count", catalog.size() }, { "note", note } };
            return out;
        }

        // ======================================================================
        //  Установленные моды
        // ======================================================================
        Json ListInstalled()
        {
            Json lock;
            {
                std::lock_guard<std::mutex> l(g_lockMu);
                lock = LoadLock();
            }
            std::map<std::string, bool> state = LoadModState();
            std::map<std::string, int> orderOv = LoadOrderOverrides();
            Json latestAll;
            {
                std::lock_guard<std::mutex> lk(g_mu);
                latestAll = g_latest;
            }
            Json list = Json::array();
            std::error_code ec;
            for (int pass = 0; pass < 2; ++pass)
            {
                fs::path root = pass == 0 ? BuiltinDir() : ModsDir();
                if (!fs::is_directory(root, ec))
                    continue;
                for (const auto& entry : fs::directory_iterator(root, ec))
                {
                    if (!entry.is_directory(ec) || !fs::is_regular_file(entry.path() / L"manifest.lua", ec))
                        continue;
                    Manifest m = ReadManifestFile(entry.path());
                    Json o = Json::object();
                    o["folder"] = U8(entry.path().filename());
                    o["builtin"] = pass == 0;
                    if (!m.ok)
                    {
                        o["id"] = o["folder"];
                        o["name"] = o["folder"];
                        o["error"] = m.error;
                        o["version"] = "";
                        o["source"] = "local";
                        list.push_back(o);
                        continue;
                    }
                    o["id"] = m.id;
                    o["name"] = Clip(m.name, 80);
                    o["version"] = Clip(m.version, 32);
                    o["author"] = Clip(m.author, 80);
                    o["description"] = Clip(m.description, 400);
                    o["multiplayer"] = m.multiplayer;
                    o["requires"] = m.requires_;
                    o["priority"] = m.priority;
                    if (pass == 1 && orderOv.count(m.id))
                        o["priorityOverride"] = orderOv[m.id];
                    auto st = state.find(m.id);
                    o["enabled"] = pass == 0 ? true : (st != state.end() ? st->second : m.enabled);
                    o["source"] = pass == 0 ? "builtin" : "local";
                    o["pinned"] = false;
                    if (pass == 1 && lock["mods"].contains(m.id))
                    {
                        const Json& l = lock["mods"][m.id];
                        o["source"] = Str(l, "source", "manual");
                        o["repo"] = Str(l, "repo");
                        o["tag"] = Str(l, "tag");
                        o["pinned"] = Bool(l, "pinned");
                        o["installedAt"] = Str(l, "installedAt");
                        o["hasBackup"] = l.contains("previous") && l["previous"].is_array() && !l["previous"].empty();
                        if (latestAll.contains(m.id))
                        {
                            std::string lv = Str(latestAll[m.id], "version");
                            o["latest"] = lv;
                            o["updateAvailable"] = !lv.empty() && CompareVersions(lv, m.version) > 0;
                        }
                    }
                    list.push_back(o);
                }
            }
            return list;
        }

        // ======================================================================
        //  Подготовка: выбор версии, скачивание, проверка, распаковка
        // ======================================================================
        struct Plan
        {
            std::string id, repo, tag, version, asset, url, sha256, trust, kind; // kind: asset | zipball | branch
            int64_t size = 0;
            std::string commit;
        };

        Json PlanToJson(const Plan& p)
        {
            return Json{ { "id", p.id }, { "repo", p.repo }, { "tag", p.tag }, { "version", p.version },
                         { "asset", p.asset }, { "url", p.url }, { "sha256", p.sha256 }, { "trust", p.trust },
                         { "kind", p.kind }, { "size", p.size }, { "commit", p.commit } };
        }

        Plan ResolvePlan(JobCtx& ctx, const Json& spec)
        {
            Plan p;
            std::string wantId = Str(spec, "id"), wantVersion = Str(spec, "version"), wantTag = Str(spec, "tag");
            std::string repo, ref;
            Json catalog;
            {
                std::lock_guard<std::mutex> lock(g_mu);
                catalog = g_catalog;
            }
            // 1. запись каталога по id или репозиторию
            const Json* entry = nullptr;
            if (!wantId.empty())
                for (const Json& e : catalog)
                    if (Str(e, "id") == wantId)
                        entry = &e;
            if (Str(spec, "repo").size())
            {
                if (!ParseRepoSpec(Str(spec, "repo"), &repo, &ref))
                    throw JobError{ "BAD_SPEC", "cannot understand the repository: " + Clip(Str(spec, "repo"), 120) };
                if (!entry)
                    for (const Json& e : catalog)
                        if (RepoKey(Str(e, "repo")) == RepoKey(repo))
                            entry = &e;
                if (wantTag.empty())
                    wantTag = ref;
            }
            else if (entry)
                repo = Str(*entry, "repo");
            if (repo.empty())
                throw JobError{ "BAD_SPEC", "specify a mod id from the catalog or a GitHub repository (owner/repo)" };
            p.repo = repo;
            p.id = entry ? Str(*entry, "id") : wantId;
            p.trust = entry ? Str(*entry, "trust", "manual") : "manual";

            // 2. verified: версия с закреплёнными тегом и sha256
            if (entry && Str(*entry, "trust") == "verified")
            {
                const Json& versions = (*entry)["versions"];
                const Json* pick = nullptr;
                for (const Json& v : versions)
                {
                    if (!wantVersion.empty() && Str(v, "version") != wantVersion)
                        continue;
                    if (!wantTag.empty() && Str(v, "tag") != wantTag)
                        continue;
                    if (!VersionSatisfies(kModloaderVersion, Str(v, "modloader")))
                        continue;
                    pick = &v; // версии отсортированы: первая подходящая — самая новая
                    break;
                }
                if (!pick)
                    throw JobError{ "NO_VERSION", "no compatible version of this mod in the index" };
                p.version = Str(*pick, "version");
                p.tag = Str(*pick, "tag");
                p.asset = Str(*pick, "asset");
                p.sha256 = Str(*pick, "sha256");
                p.size = Int(*pick, "size");
                p.commit = Str(*pick, "commit");
                if (p.tag.empty() || p.asset.empty() || p.sha256.size() != 64)
                    throw JobError{ "BAD_INDEX", "the index entry has no pinned tag, asset or sha256" };
                p.kind = "asset";
                p.url = DownloadBase() + "/" + repo + "/releases/download/" + p.tag + "/" + p.asset;
                return p;
            }

            // 3. community / manual: ищем релиз сами
            ctx.Stage("release", 0.06);
            Json rel;
            bool haveRelease = false;
            try
            {
                std::string url = ApiBase() + "/repos/" + repo + "/releases/" +
                                  (wantTag.empty() ? std::string("latest") : "tags/" + wantTag);
                rel = GetJson(url, &ctx, "release of " + repo);
                haveRelease = rel.is_object() && !Str(rel, "tag_name").empty();
            }
            catch (const JobError& e)
            {
                if (e.code != "NOT_FOUND")
                    throw;
            }
            if (haveRelease)
            {
                p.tag = Str(rel, "tag_name");
                p.version = p.tag[0] == 'v' || p.tag[0] == 'V' ? p.tag.substr(1) : p.tag;
                const Json* best = nullptr;
                int bestScore = -1;
                if (rel.contains("assets") && rel["assets"].is_array())
                    for (const Json& a : rel["assets"])
                    {
                        std::string name = Str(a, "name");
                        std::string lower = LowerStr(name);
                        if (lower.size() < 5 || lower.compare(lower.size() - 4, 4, ".zip") != 0)
                            continue;
                        int score = 1;
                        std::string idLower = LowerStr(p.id);
                        if (!idLower.empty() && lower.find(idLower) != std::string::npos)
                            score += 3;
                        if (lower.find(LowerStr(repo.substr(repo.find('/') + 1))) != std::string::npos)
                            score += 2;
                        if (score > bestScore)
                        {
                            bestScore = score;
                            best = &a;
                        }
                    }
                if (best)
                {
                    p.kind = "asset";
                    p.asset = Str(*best, "name");
                    p.size = Int(*best, "size");
                    p.url = DownloadBase() + "/" + repo + "/releases/download/" + p.tag + "/" + p.asset;
                    // Адрес берём из ответа GitHub, если он наш по политике (тесты подменяют базу).
                    std::string direct = Str(*best, "browser_download_url");
                    if (!direct.empty() && EnvVar("MODHUB_TEST_DL").empty())
                        p.url = direct;
                }
                else
                {
                    p.kind = "zipball";
                    p.url = ApiBase() + "/repos/" + repo + "/zipball/" + p.tag;
                }
                return p;
            }

            // 4. релизов нет — ветка по умолчанию (не закреплена: так и помечаем)
            ctx.Stage("branch", 0.07);
            Json info = GetJson(ApiBase() + "/repos/" + repo, &ctx, "repository " + repo);
            std::string branch = Str(info, "default_branch", "main");
            static const std::regex branchOk("^[A-Za-z0-9_.\\-/]{1,100}$");
            if (!std::regex_match(branch, branchOk))
                throw JobError{ "BAD_RESPONSE", "strange default branch name" };
            p.kind = "branch";
            p.tag = branch;
            p.version = "";
            p.url = CodeloadBase() + "/" + repo + "/zip/refs/heads/" + branch;
            return p;
        }

        void CleanDir(const fs::path& p)
        {
            std::error_code ec;
            fs::remove_all(p, ec);
        }

        Json DoPrepare(JobCtx& ctx, const Json& spec)
        {
            if (g_env.inGame && g_env.inGame())
                throw JobError{ "IN_GAME", "mods can be installed only from the main menu, not during a match" };
            Plan plan = ResolvePlan(ctx, spec);
            ctx.CheckCancel();

            std::string token = RandomHex(8);
            fs::path tmp = HubDir() / L"tmp";
            std::error_code ec;
            fs::create_directories(tmp, ec);
            fs::path archive = tmp / FromU8(token + ".zip");
            fs::path staging = HubDir() / L"staging" / FromU8(token);

            struct Cleanup
            {
                fs::path archive, staging;
                bool keepStaging = false;
                ~Cleanup()
                {
                    std::error_code e;
                    fs::remove(archive, e);
                    if (!keepStaging)
                        fs::remove_all(staging, e);
                }
            } cleanup{ archive, staging };

            // скачивание
            ctx.Stage("download", 0.1);
            ctx.Log("download " + plan.url);
            Http::Options o;
            o.accept = "application/octet-stream";
            o.maxBytes = 300LL << 20;
            o.cancel = &ctx.job->cancel;
            o.saveTo = archive.wstring();
            o.token = Token();
            o.progress = [&](int64_t done, int64_t total) {
                if (total > 0)
                    ctx.Progress(0.1 + 0.55 * static_cast<double>(done) / static_cast<double>(total));
            };
            Http::Result dl = Http::Get(plan.url, o);
            ctx.CheckCancel();
            if (!dl.Ok())
                ThrowHttp(dl, "download");

            // проверка
            ctx.Stage("verify", 0.7);
            std::string sha;
            int64_t size = 0;
            if (!Http::Sha256File(archive.wstring(), &sha, &size))
                throw JobError{ "IO", "cannot read the downloaded archive" };
            if (plan.trust == "verified")
            {
                if (plan.size > 0 && size != plan.size)
                    throw JobError{ "HASH_MISMATCH", "the archive size differs from the index (" + std::to_string(size) +
                                                         " instead of " + std::to_string(plan.size) + ")" };
                if (sha != plan.sha256)
                    throw JobError{ "HASH_MISMATCH", "the archive does not match the checksum pinned in the index - the "
                                                     "release was changed or replaced" };
                ctx.Log("sha256 matches the index");
            }
            plan.sha256 = sha;
            plan.size = size;

            // распаковка в карантин
            ctx.Stage("extract", 0.78);
            CleanDir(staging);
            Zip::Result zr = Zip::Extract(archive.wstring(), staging.wstring());
            if (!zr.ok)
                throw JobError{ "UNSAFE_ARCHIVE", zr.error };
            ctx.CheckCancel();

            // Мод может лежать в подпапке (монорепозиторий с modхами или лишний уровень) — ищем manifest.lua.
            fs::path modRoot = staging;
            if (!fs::is_regular_file(staging / L"manifest.lua", ec))
            {
                std::vector<fs::path> found;
                for (auto it = fs::recursive_directory_iterator(staging, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                    if (it->is_regular_file(ec) && it->path().filename() == L"manifest.lua")
                        found.push_back(it->path().parent_path());
                if (found.size() == 1)
                    modRoot = found[0];
                else if (found.empty())
                    throw JobError{ "BAD_MANIFEST", "manifest.lua not found in the archive" };
                else
                    throw JobError{ "BAD_MANIFEST", "the archive contains several mods; install them from separate releases" };
            }

            ctx.Stage("validate", 0.88);
            Manifest m = ValidateStaged(modRoot);
            if (!plan.id.empty() && plan.trust == "verified" && m.id != plan.id)
                throw JobError{ "BAD_MANIFEST", "the mod id in manifest.lua ('" + m.id + "') differs from the index ('" + plan.id + "')" };
            plan.id = m.id;
            if (plan.version.empty())
                plan.version = m.version;

            Json report = BuildReport(modRoot, m, PlanToJson(plan), zr);
            report["trust"] = plan.trust;
            report["repo"] = plan.repo;
            report["tag"] = plan.tag;
            report["sha256"] = plan.sha256;
            report["kind"] = plan.kind;
            report["downloadSize"] = size;
            if (plan.kind == "branch")
                report["warnings"].push_back("installed from the default branch - not a pinned release");
            if (plan.kind == "zipball")
                report["warnings"].push_back("the release has no mod archive; using GitHub's source archive");
            if (plan.trust == "manual")
                report["warnings"].push_back("this mod was not reviewed by anyone");

            // совместимость
            Json compat = { { "ok", true } };
            if (!VersionSatisfies(kModloaderVersion, m.modloader))
                compat = { { "ok", false }, { "reason", "needs modloader " + m.modloader + ", installed " + kModloaderVersion } };
            else if (g_env.gameVersion && !VersionSatisfies(g_env.gameVersion(), m.game))
                compat = { { "ok", false }, { "reason", "needs game " + m.game + ", installed " + g_env.gameVersion() } };
            report["compat"] = compat;

            // зависимости
            Json installed = ListInstalled();
            std::set<std::string> have;
            for (const Json& i : installed)
                have.insert(Str(i, "id"));
            Json missing = Json::array();
            for (const std::string& r : m.requires_)
                if (!have.count(r))
                    missing.push_back(r);
            report["missingRequires"] = missing;

            // не затираем чужую работу
            fs::path target = ModsDir() / FromU8(m.id);
            Json lock;
            {
                std::lock_guard<std::mutex> l(g_lockMu);
                lock = LoadLock();
            }
            bool exists = fs::exists(target, ec);
            bool managed = lock["mods"].contains(m.id);
            report["existing"] = exists;
            report["existingManaged"] = managed;
            if (exists)
            {
                Manifest old = ReadManifestFile(target);
                report["existingVersion"] = old.ok ? old.version : "";
            }
            if (fs::exists(BuiltinDir() / FromU8(m.id), ec))
                throw JobError{ "CONFLICT", "a built-in component with this id exists" };

            ctx.Stage("ready", 0.95);
            Prepared prep;
            prep.token = token;
            prep.staging = modRoot;
            prep.report = report;
            prep.plan = PlanToJson(plan);
            prep.created = std::chrono::steady_clock::now();
            {
                std::lock_guard<std::mutex> lock(g_mu);
                // карантин ждёт решения не дольше часа
                for (auto it = g_prepared.begin(); it != g_prepared.end();)
                {
                    if (std::chrono::steady_clock::now() - it->second.created > std::chrono::hours(1))
                    {
                        CleanDir(HubDir() / L"staging" / FromU8(it->first));
                        it = g_prepared.erase(it);
                    }
                    else
                        ++it;
                }
                g_prepared[token] = prep;
            }
            cleanup.keepStaging = true;
            Json result = { { "token", token }, { "report", report } };
            return result;
        }

        // ======================================================================
        //  Фиксация: перенос в mods/<id>, lock-файл, modstate, перезагрузка
        // ======================================================================
        void TrimTrash(const std::string& id)
        {
            fs::path dir = HubDir() / L"trash" / FromU8(id);
            std::error_code ec;
            if (!fs::is_directory(dir, ec))
                return;
            std::vector<fs::path> kids;
            for (const auto& e : fs::directory_iterator(dir, ec))
                kids.push_back(e.path());
            std::sort(kids.begin(), kids.end());
            while (kids.size() > 3)
            {
                fs::remove_all(kids.front(), ec);
                kids.erase(kids.begin());
            }
        }

        void ReloadSoon()
        {
            if (g_env.runOnMain && g_env.reloadMods)
                g_env.runOnMain([] {
                    if (g_env.reloadMods)
                        g_env.reloadMods();
                });
        }

        // ======================================================================
        //  Порядок загрузки и профили модов
        // ======================================================================
        struct ModRow
        {
            std::string id, folder, name, version, error;
            fs::path dir;
            bool builtin = false, enabled = false, parsed = false, overridden = false;
            int basePriority = 0, priority = 0;
            std::vector<std::string> requires_;
        };

        // Все папки builtin/ и mods/ с manifest.lua в том порядке, в котором их читает LuaHost: сначала builtin, потом
        // mods, внутри — по имени папки. enabled — с учётом modstate.txt; priority — с учётом modorder.txt.
        std::vector<ModRow> ScanMods()
        {
            std::vector<ModRow> rows;
            std::map<std::string, bool> state = LoadModState();
            std::map<std::string, int> ov = LoadOrderOverrides();
            std::error_code ec;
            for (int pass = 0; pass < 2; ++pass)
            {
                fs::path root = pass == 0 ? BuiltinDir() : ModsDir();
                if (!fs::is_directory(root, ec))
                    continue;
                std::vector<fs::path> dirs;
                for (const auto& e : fs::directory_iterator(root, ec))
                    if (e.is_directory(ec) && fs::is_regular_file(e.path() / L"manifest.lua", ec))
                        dirs.push_back(e.path());
                std::sort(dirs.begin(), dirs.end());
                for (const fs::path& d : dirs)
                {
                    Manifest m = ReadManifestFile(d);
                    ModRow r;
                    r.dir = d;
                    r.folder = U8(d.filename());
                    r.builtin = pass == 0;
                    r.parsed = m.ok;
                    if (!m.ok)
                    {
                        r.id = r.folder;
                        r.name = r.folder;
                        r.error = m.error;
                        rows.push_back(std::move(r));
                        continue;
                    }
                    r.id = m.id;
                    r.name = Clip(m.name, 80);
                    r.version = Clip(m.version, 32);
                    r.requires_ = m.requires_;
                    r.basePriority = r.priority = m.priority;
                    if (!r.builtin && ov.count(r.id))
                    {
                        r.priority = ov[r.id];
                        r.overridden = true;
                    }
                    auto st = state.find(r.id);
                    r.enabled = r.builtin ? true : (st != state.end() ? st->second : m.enabled);
                    for (const ModRow& other : rows)
                        if (other.error.empty() && other.id == r.id)
                            r.error = "duplicate id";
                    rows.push_back(std::move(r));
                }
            }
            return rows;
        }

        // Порядок загрузки Lua-модов — копия LuaHost::SortAndCheckDependencies: по priority (стабильно), мод без
        // зависимости получает ошибку, зависимости идут раньше зависящих. Если LuaHost поменяют, менять и здесь.
        std::vector<ModRow> OrderMods(std::vector<ModRow> rows)
        {
            std::stable_sort(rows.begin(), rows.end(), [](const ModRow& a, const ModRow& b) { return a.priority < b.priority; });
            auto find = [&rows](const std::string& id) -> ModRow* {
                for (ModRow& m : rows)
                    if (m.error.empty() && m.id == id)
                        return &m;
                return nullptr;
            };
            for (bool changed = true; changed;)
            {
                changed = false;
                for (ModRow& m : rows)
                {
                    if (!m.error.empty() || !m.enabled)
                        continue;
                    for (const std::string& id : m.requires_)
                    {
                        ModRow* dep = find(id);
                        std::string why = !dep ? "is not installed" : !dep->enabled ? "is disabled" : "";
                        if (why.empty())
                            continue;
                        m.error = "requires mod '" + id + "', which " + why;
                        changed = true;
                        break;
                    }
                }
            }
            std::vector<size_t> order;
            std::vector<int> mark(rows.size(), 0);
            std::function<void(size_t)> visit = [&](size_t i) {
                if (mark[i])
                    return;
                mark[i] = 1;
                for (const std::string& id : rows[i].requires_)
                    for (size_t j = 0; j < rows.size(); ++j)
                        if (rows[j].id == id && rows[j].error.empty())
                            visit(j);
                mark[i] = 2;
                order.push_back(i);
            };
            for (size_t i = 0; i < rows.size(); ++i)
                visit(i);
            std::vector<ModRow> out;
            out.reserve(rows.size());
            for (size_t i : order)
                out.push_back(std::move(rows[i]));
            return out;
        }

        Json OrderJson()
        {
            std::vector<ModRow> ordered = OrderMods(ScanMods());
            Json list = Json::array();
            int index = 0;
            bool anyOv = false;
            for (const ModRow& r : ordered)
            {
                bool loaded = r.enabled && r.error.empty();
                Json o = { { "id", r.id }, { "name", r.name }, { "folder", r.folder }, { "version", r.version },
                           { "builtin", r.builtin }, { "enabled", r.enabled }, { "loaded", loaded },
                           { "index", loaded ? index++ : -1 }, { "priority", r.priority }, { "basePriority", r.basePriority },
                           { "overridden", r.overridden }, { "requires", r.requires_ } };
                if (!r.error.empty())
                    o["error"] = r.error;
                anyOv = anyOv || r.overridden;
                list.push_back(std::move(o));
            }
            return Json{ { "mods", list }, { "hasOverrides", anyOv } };
        }

        // Нужен ли перезапуск игры после смены порядка/набора: замена файлов, патчи и content.lua читаются при старте.
        bool ModTouchesGameFiles(const fs::path& dir)
        {
            std::error_code ec;
            return fs::exists(dir / L"assets", ec) || fs::exists(dir / L"patches", ec) || fs::exists(dir / L"content.lua", ec);
        }

        Json DoSetOrder(const Json& args)
        {
            if (!args.contains("ids") || !args["ids"].is_array() || args["ids"].size() > 256)
                return ErrorJson("BAD_SPEC", "ids must be a list of mod ids");
            std::vector<ModRow> rows = ScanMods();
            std::map<std::string, int> ov;
            std::set<std::string> seen;
            int pos = 0;
            for (const Json& v : args["ids"])
            {
                if (!v.is_string() || !ValidModId(v.get<std::string>()))
                    return ErrorJson("BAD_SPEC", "bad mod id in the list");
                std::string id = v.get<std::string>();
                if (!seen.insert(id).second)
                    continue;
                bool known = std::any_of(rows.begin(), rows.end(), [&](const ModRow& r) { return !r.builtin && r.parsed && r.id == id; });
                if (!known)
                    return ErrorJson("NOT_FOUND", "mod '" + id + "' is not installed");
                ov[id] = (++pos) * 10;
            }
            bool changedFiles = false;
            std::map<std::string, int> before = LoadOrderOverrides();
            if (before == ov)
                return Json{ { "ok", true }, { "changed", false }, { "needsRestart", false }, { "order", OrderJson() } };
            for (const ModRow& r : rows)
                if (!r.builtin && r.parsed && r.enabled && ModTouchesGameFiles(r.dir))
                    changedFiles = true;
            if (!SaveOrderOverrides(ov))
                return ErrorJson("IO", "cannot write modorder.txt");
            if (changedFiles)
            {
                std::lock_guard<std::mutex> lock(g_mu);
                g_restartPending = true;
            }
            ReloadSoon();
            return Json{ { "ok", true }, { "changed", true }, { "needsRestart", changedFiles }, { "order", OrderJson() } };
        }

        // ---- профили: именованные наборы включённых модов (+ их порядок) в modloader/hub.profiles.json ----
        std::mutex g_profMu;
        constexpr size_t kMaxProfiles = 50;

        fs::path ProfilesFile() { return LoaderDir() / L"hub.profiles.json"; }
        fs::path ProfileExportDir() { return HubDir() / L"profiles"; }

        Json LoadProfiles()
        {
            Json j = ReadJson(ProfilesFile());
            if (!j.is_object())
                j = Json::object();
            if (!j.contains("profiles") || !j["profiles"].is_object())
                j["profiles"] = Json::object();
            if (!j.contains("active") || !j["active"].is_string())
                j["active"] = "";
            return j;
        }

        bool SaveProfiles(const Json& j) { return WriteText(ProfilesFile(), j.dump(2)); }

        // Имя профиля: без управляющих символов и крайних пробелов, до 40 байт.
        std::string CleanProfileName(const std::string& in)
        {
            std::string s;
            for (unsigned char c : in)
                if (c >= 0x20 && c != 0x7F && c != '"' && c != '\\')
                    s += static_cast<char>(c);
            size_t a = s.find_first_not_of(' ');
            if (a == std::string::npos)
                return "";
            s = s.substr(a, s.find_last_not_of(' ') - a + 1);
            return Clip(s, 40);
        }

        std::string UniqueProfileName(const Json& profiles, const std::string& want)
        {
            if (!profiles.contains(want))
                return want;
            for (int i = 2; i < 1000; ++i)
            {
                std::string cand = Clip(want, 34) + " (" + std::to_string(i) + ")";
                if (!profiles.contains(cand))
                    return cand;
            }
            return want;
        }

        // Снимок текущего состояния: включённые моды из mods/ (встроенные всегда включены и в профиль не входят) и,
        // если игрок менял порядок, их порядок загрузки.
        Json SnapshotProfile()
        {
            std::vector<ModRow> ordered = OrderMods(ScanMods());
            Json mods = Json::array(), order = Json::array(), versions = Json::object();
            bool anyOv = false;
            for (const ModRow& r : ordered)
            {
                if (r.builtin || !r.parsed || !r.enabled)
                    continue;
                mods.push_back(r.id);
                if (r.overridden)
                    order.push_back(r.id); // порядок хранится только для модов, которым игрок его задал
                versions[r.id] = r.version;
                anyOv = anyOv || r.overridden;
            }
            Json p = { { "mods", mods }, { "versions", versions } };
            if (anyOv)
                p["order"] = order;
            return p;
        }

        Json ProfileListJson(const Json& store)
        {
            std::vector<ModRow> rows = ScanMods();
            std::set<std::string> installed;
            for (const ModRow& r : rows)
                if (!r.builtin && r.parsed)
                    installed.insert(r.id);
            Json list = Json::array();
            for (auto it = store["profiles"].begin(); it != store["profiles"].end(); ++it)
            {
                const Json& p = it.value();
                Json mods = Json::array(), missing = Json::array();
                if (p.is_object() && p.contains("mods") && p["mods"].is_array())
                    for (const Json& v : p["mods"])
                        if (v.is_string())
                        {
                            mods.push_back(v);
                            if (!installed.count(v.get<std::string>()))
                                missing.push_back(v);
                        }
                list.push_back(Json{ { "name", it.key() }, { "mods", mods }, { "count", mods.size() }, { "missing", missing },
                                     { "hasOrder", p.is_object() && p.contains("order") && p["order"].is_array() },
                                     { "created", Str(p, "created") }, { "updated", Str(p, "updated") } });
            }
            return Json{ { "profiles", list }, { "active", Str(store, "active") } };
        }

        Json DoProfileSave(const Json& args)
        {
            std::string name = CleanProfileName(Str(args, "name"));
            if (name.empty())
                return ErrorJson("BAD_SPEC", "the profile needs a name");
            std::lock_guard<std::mutex> lock(g_profMu);
            Json store = LoadProfiles();
            if (!store["profiles"].contains(name) && store["profiles"].size() >= kMaxProfiles)
                return ErrorJson("CONFLICT", "too many profiles (limit " + std::to_string(kMaxProfiles) + ")");
            Json p = SnapshotProfile();
            std::string now = NowIso();
            p["created"] = store["profiles"].contains(name) ? Str(store["profiles"][name], "created", now) : now;
            p["updated"] = now;
            store["profiles"][name] = p;
            store["active"] = name;
            if (!SaveProfiles(store))
                return ErrorJson("IO", "cannot write hub.profiles.json");
            Json out = ProfileListJson(store);
            out["ok"] = true;
            out["name"] = name;
            return out;
        }

        Json DoProfileApply(const Json& args)
        {
            if (g_env.inGame && g_env.inGame())
                return ErrorJson("IN_GAME", "profiles can be switched only from the main menu, not during a match");
            std::string name = Str(args, "name");
            std::lock_guard<std::mutex> lock(g_profMu);
            Json store = LoadProfiles();
            if (!store["profiles"].contains(name) || !store["profiles"][name].is_object())
                return ErrorJson("NOT_FOUND", "no such profile");
            const Json& prof = store["profiles"][name];
            std::set<std::string> want;
            if (prof.contains("mods") && prof["mods"].is_array())
                for (const Json& v : prof["mods"])
                    if (v.is_string() && ValidModId(v.get<std::string>()))
                        want.insert(v.get<std::string>());

            std::vector<ModRow> rows = ScanMods();
            std::set<std::string> installed, builtinIds;
            for (const ModRow& r : rows)
            {
                if (r.builtin)
                    builtinIds.insert(r.id);
                else if (r.parsed)
                    installed.insert(r.id);
            }
            Json enabledNow = Json::array(), disabledNow = Json::array(), missing = Json::array(), warnings = Json::array();
            bool changed = false, filesTouched = false;
            std::set<std::string> done;
            for (const ModRow& r : rows)
            {
                if (r.builtin || !r.parsed || !done.insert(r.id).second)
                    continue;
                bool on = want.count(r.id) > 0;
                if (on != r.enabled)
                {
                    EditModState(r.id, on ? 1 : 0);
                    changed = true;
                    filesTouched = filesTouched || ModTouchesGameFiles(r.dir);
                    (on ? enabledNow : disabledNow).push_back(r.id);
                }
            }
            for (const std::string& id : want)
                if (!installed.count(id))
                    missing.push_back(id);
            // порядок: профиль с порядком задаёт его, профиль без порядка возвращает порядок из манифестов
            std::map<std::string, int> ov;
            if (prof.contains("order") && prof["order"].is_array())
            {
                int pos = 0;
                for (const Json& v : prof["order"])
                    if (v.is_string() && installed.count(v.get<std::string>()) && !ov.count(v.get<std::string>()))
                        ov[v.get<std::string>()] = (++pos) * 10;
            }
            if (ov != LoadOrderOverrides())
            {
                SaveOrderOverrides(ov);
                changed = true;
                for (const ModRow& r : rows)
                    if (!r.builtin && r.parsed && want.count(r.id) && ModTouchesGameFiles(r.dir))
                        filesTouched = true;
            }
            // зависимости, которых не хватит: их мод не загрузится
            for (const ModRow& r : rows)
                if (!r.builtin && r.parsed && want.count(r.id) && installed.count(r.id))
                    for (const std::string& dep : r.requires_)
                        if (!want.count(dep) && !builtinIds.count(dep))
                            warnings.push_back(Json{ { "id", r.id }, { "requires", dep } });
            store["active"] = name;
            SaveProfiles(store);
            if (filesTouched)
            {
                std::lock_guard<std::mutex> l2(g_mu);
                g_restartPending = true;
            }
            if (changed)
                ReloadSoon();
            return Json{ { "ok", true }, { "name", name }, { "changed", changed }, { "enabled", enabledNow }, { "disabled", disabledNow },
                         { "missing", missing }, { "warnings", warnings }, { "needsRestart", filesTouched } };
        }

        Json DoProfileDelete(const Json& args)
        {
            std::string name = Str(args, "name");
            std::lock_guard<std::mutex> lock(g_profMu);
            Json store = LoadProfiles();
            if (!store["profiles"].contains(name))
                return ErrorJson("NOT_FOUND", "no such profile");
            store["profiles"].erase(name);
            if (Str(store, "active") == name)
                store["active"] = "";
            SaveProfiles(store);
            Json out = ProfileListJson(store);
            out["ok"] = true;
            return out;
        }

        Json DoProfileRename(const Json& args)
        {
            std::string from = Str(args, "name"), to = CleanProfileName(Str(args, "newName"));
            if (to.empty())
                return ErrorJson("BAD_SPEC", "the profile needs a name");
            std::lock_guard<std::mutex> lock(g_profMu);
            Json store = LoadProfiles();
            if (!store["profiles"].contains(from))
                return ErrorJson("NOT_FOUND", "no such profile");
            if (from != to && store["profiles"].contains(to))
                return ErrorJson("CONFLICT", "a profile with this name already exists");
            Json p = store["profiles"][from];
            store["profiles"].erase(from);
            store["profiles"][to] = p;
            if (Str(store, "active") == from)
                store["active"] = to;
            SaveProfiles(store);
            Json out = ProfileListJson(store);
            out["ok"] = true;
            return out;
        }

        // Имя файла для экспорта: латиница, цифры, _ и -, остальное — «_».
        std::string SafeFileStem(const std::string& name)
        {
            std::string s;
            for (unsigned char c : name)
                s += (isalnum(c) && c < 0x80) || c == '-' || c == '_' ? static_cast<char>(c) : '_';
            return s.empty() || s.find_first_not_of('_') == std::string::npos ? std::string("profile") : Clip(s, 40);
        }

        Json DoProfileExport(const Json& args)
        {
            std::string name = Str(args, "name");
            std::lock_guard<std::mutex> lock(g_profMu);
            Json store = LoadProfiles();
            if (!store["profiles"].contains(name) || !store["profiles"][name].is_object())
                return ErrorJson("NOT_FOUND", "no such profile");
            const Json& p = store["profiles"][name];
            Json doc = { { "format", "c3-modhub-profile" }, { "version", 1 }, { "name", name }, { "exported", NowIso() },
                         { "modloader", kModloaderVersion },
                         { "mods", p.contains("mods") ? p["mods"] : Json::array() },
                         { "versions", p.contains("versions") ? p["versions"] : Json::object() } };
            if (p.contains("order"))
                doc["order"] = p["order"];
            std::string text = doc.dump(2);
            fs::path file = ProfileExportDir() / FromU8(SafeFileStem(name) + ".c3profile.json");
            if (!WriteText(file, text))
                return ErrorJson("IO", "cannot write the profile file");
            return Json{ { "ok", true }, { "file", U8(file) }, { "dir", U8(ProfileExportDir()) }, { "text", text } };
        }

        Json DoProfileFiles()
        {
            Json files = Json::array();
            std::error_code ec;
            if (fs::is_directory(ProfileExportDir(), ec))
                for (const auto& e : fs::directory_iterator(ProfileExportDir(), ec))
                    if (e.is_regular_file(ec) && e.path().extension() == L".json")
                        files.push_back(U8(e.path().filename()));
            return Json{ { "files", files }, { "dir", U8(ProfileExportDir()) } };
        }

        // Импорт только читает и проверяет: ничего не включает и не скачивает. Чужие id, которых нет у игрока, попадут в
        // «missing» — установить их можно из каталога.
        Json DoProfileImport(const Json& args)
        {
            std::string text = Str(args, "text");
            std::string file = Str(args, "file");
            if (!file.empty())
            {
                if (file.find_first_of("/\\:") != std::string::npos || file.find("..") != std::string::npos)
                    return ErrorJson("BAD_SPEC", "the file must be in the profiles folder");
                if (!ReadText(ProfileExportDir() / FromU8(file), &text))
                    return ErrorJson("NOT_FOUND", "no such file in the profiles folder");
            }
            if (text.empty() || text.size() > 262144)
                return ErrorJson("BAD_SPEC", "the profile text is empty or too big");
            if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF)
                text.erase(0, 3);
            Json doc = JsonLua::ParseSafe(text, 262144);
            if (doc.is_discarded() || !doc.is_object() || Str(doc, "format") != "c3-modhub-profile" || Int(doc, "version") != 1)
                return ErrorJson("BAD_SPEC", "this is not a ModHub profile");
            if (!doc.contains("mods") || !doc["mods"].is_array() || doc["mods"].size() > 256)
                return ErrorJson("BAD_SPEC", "the profile has no valid mod list");
            Json mods = Json::array(), order = Json::array(), versions = Json::object();
            std::set<std::string> seen;
            int skipped = 0;
            for (const Json& v : doc["mods"])
            {
                if (v.is_string() && ValidModId(v.get<std::string>()) && seen.insert(v.get<std::string>()).second)
                    mods.push_back(v);
                else
                    ++skipped;
            }
            if (doc.contains("order") && doc["order"].is_array())
                for (const Json& v : doc["order"])
                    if (v.is_string() && seen.count(v.get<std::string>()))
                        order.push_back(v);
            if (doc.contains("versions") && doc["versions"].is_object())
                for (auto it = doc["versions"].begin(); it != doc["versions"].end(); ++it)
                    if (seen.count(it.key()) && it.value().is_string())
                        versions[it.key()] = Clip(it.value().get<std::string>(), 32);
            std::string name = CleanProfileName(Str(args, "name"));
            if (name.empty())
                name = CleanProfileName(Str(doc, "name"));
            if (name.empty())
                name = "Imported";
            std::lock_guard<std::mutex> lock(g_profMu);
            Json store = LoadProfiles();
            if (store["profiles"].size() >= kMaxProfiles)
                return ErrorJson("CONFLICT", "too many profiles (limit " + std::to_string(kMaxProfiles) + ")");
            name = UniqueProfileName(store["profiles"], name);
            std::string now = NowIso();
            Json p = { { "mods", mods }, { "versions", versions }, { "created", now }, { "updated", now } };
            if (!order.empty())
                p["order"] = order;
            store["profiles"][name] = p;
            if (!SaveProfiles(store))
                return ErrorJson("IO", "cannot write hub.profiles.json");
            Json out = ProfileListJson(store);
            out["ok"] = true;
            out["name"] = name;
            out["skipped"] = skipped;
            for (const Json& pr : out["profiles"])
                if (Str(pr, "name") == name)
                    out["missing"] = pr["missing"];
            return out;
        }

        Json DoCommit(JobCtx& ctx, const std::string& token, bool force)
        {
            if (g_env.inGame && g_env.inGame())
                throw JobError{ "IN_GAME", "mods can be installed only from the main menu, not during a match" };
            Prepared prep;
            {
                std::lock_guard<std::mutex> lock(g_mu);
                auto it = g_prepared.find(token);
                if (it == g_prepared.end())
                    throw JobError{ "NOT_PREPARED", "this installation expired or was already completed" };
                prep = it->second;
            }
            const Json& report = prep.report;
            std::string id = Str(report, "id");
            if (!ValidModId(id))
                throw JobError{ "BAD_MANIFEST", "bad mod id" };
            if (!Bool(report["compat"], "ok", true) && !force)
                throw JobError{ "INCOMPATIBLE", Str(report["compat"], "reason") };
            if (report["missingRequires"].is_array() && !report["missingRequires"].empty() && !force)
                throw JobError{ "MISSING_DEPS", "required mods are not installed: " + report["missingRequires"].dump() };

            std::lock_guard<std::mutex> lockFile(g_lockMu);
            Json lock = LoadLock();
            fs::path target = ModsDir() / FromU8(id);
            std::error_code ec;
            bool exists = fs::exists(target, ec);
            bool managed = lock["mods"].contains(id);
            if (exists && !managed && !force)
                throw JobError{ "CONFLICT", "a mod with this id is already in the mods folder and was not installed by the "
                                            "Hub; remove or rename it first" };
            ctx.Stage("install", 0.96);
            fs::create_directories(ModsDir(), ec);

            std::string backup;
            if (exists)
            {
                std::string oldVersion = "unknown";
                Manifest old = ReadManifestFile(target);
                if (old.ok)
                    oldVersion = old.version;
                backup = StampForPath() + "_" + oldVersion; // время впереди: порядок имён = порядок по времени
                fs::path trash = HubDir() / L"trash" / FromU8(id) / FromU8(backup);
                fs::create_directories(trash.parent_path(), ec);
                fs::rename(target, trash, ec);
                if (ec)
                    throw JobError{ "IO", "cannot move the old version aside: " + ec.message() };
            }
            fs::rename(prep.staging, target, ec);
            if (ec)
            {
                // откат: старая версия на месте
                if (!backup.empty())
                {
                    std::error_code e2;
                    fs::rename(HubDir() / L"trash" / FromU8(id) / FromU8(backup), target, e2);
                }
                throw JobError{ "IO", "cannot move the mod into the mods folder: " + ec.message() };
            }

            Json entry = Json::object();
            entry["repo"] = Str(report, "repo");
            entry["version"] = Str(report, "version");
            entry["tag"] = Str(report, "tag");
            entry["source"] = Str(report, "trust", "manual");
            entry["kind"] = Str(report, "kind");
            entry["sha256"] = Str(report, "sha256");
            entry["installedAt"] = NowIso();
            entry["pinned"] = managed ? Bool(lock["mods"][id], "pinned") : false;
            entry["flags"] = report["flags"];
            entry["needsRestart"] = report["needsRestart"];
            Json previous = managed && lock["mods"][id].contains("previous") ? lock["mods"][id]["previous"] : Json::array();
            if (!backup.empty())
                previous.push_back(backup);
            entry["previous"] = previous;
            lock["mods"][id] = entry;
            SaveLock(lock);
            EditModState(id, 1);
            TrimTrash(id);

            {
                std::lock_guard<std::mutex> lock2(g_mu);
                g_prepared.erase(token);
                if (Bool(report, "needsRestart"))
                    g_restartPending = true;
                g_latest.erase(id);
            }
            // каталог карантина (если staging был подпапкой) убираем
            CleanDir(HubDir() / L"staging" / FromU8(token));
            Console::Note("ModHub: installed %s %s", id.c_str(), Str(report, "version").c_str());
            ReloadSoon();
            Json out = { { "id", id }, { "version", Str(report, "version") }, { "needsRestart", report["needsRestart"] } };
            return out;
        }

        Json DoRemove(const std::string& id)
        {
            if (g_env.inGame && g_env.inGame())
                return ErrorJson("IN_GAME", "mods can be removed only from the main menu");
            if (!ValidModId(id))
                return ErrorJson("BAD_SPEC", "bad mod id");
            std::error_code ec;
            if (fs::exists(BuiltinDir() / FromU8(id), ec) && !fs::exists(ModsDir() / FromU8(id), ec))
                return ErrorJson("BUILTIN", "built-in components cannot be removed");
            fs::path target = ModsDir() / FromU8(id);
            if (!fs::is_directory(target, ec))
                return ErrorJson("NOT_FOUND", "the mod is not installed");
            std::lock_guard<std::mutex> lockFile(g_lockMu);
            Json lock = LoadLock();
            std::string oldVersion = "unknown";
            Manifest old = ReadManifestFile(target);
            if (old.ok)
                oldVersion = old.version;
            std::string backup = StampForPath() + "_" + oldVersion;
            fs::path trash = HubDir() / L"trash" / FromU8(id) / FromU8(backup);
            fs::create_directories(trash.parent_path(), ec);
            fs::rename(target, trash, ec);
            if (ec)
                return ErrorJson("IO", "cannot move the mod to the trash: " + ec.message());
            // запись в lock оставляем для отката, но помечаем удалённой
            if (lock["mods"].contains(id))
            {
                Json e = lock["mods"][id];
                e["removed"] = true;
                Json prev = e.contains("previous") ? e["previous"] : Json::array();
                prev.push_back(backup);
                e["previous"] = prev;
                lock["mods"][id] = e;
                SaveLock(lock);
            }
            EditModState(id, -1);
            TrimTrash(id);
            Console::Note("ModHub: removed %s", id.c_str());
            ReloadSoon();
            return Json{ { "ok", true }, { "id", id }, { "backup", backup } };
        }

        Json DoRollback(const std::string& id)
        {
            if (g_env.inGame && g_env.inGame())
                return ErrorJson("IN_GAME", "mods can be changed only from the main menu");
            if (!ValidModId(id))
                return ErrorJson("BAD_SPEC", "bad mod id");
            std::lock_guard<std::mutex> lockFile(g_lockMu);
            Json lock = LoadLock();
            fs::path trashRoot = HubDir() / L"trash" / FromU8(id);
            std::error_code ec;
            if (!fs::is_directory(trashRoot, ec))
                return ErrorJson("NOT_FOUND", "no previous version to roll back to");
            std::vector<fs::path> kids;
            for (const auto& e : fs::directory_iterator(trashRoot, ec))
                kids.push_back(e.path());
            if (kids.empty())
                return ErrorJson("NOT_FOUND", "no previous version to roll back to");
            std::sort(kids.begin(), kids.end());
            fs::path restore = kids.back();
            fs::path target = ModsDir() / FromU8(id);
            std::string current;
            if (fs::is_directory(target, ec))
            {
                Manifest cur = ReadManifestFile(target);
                std::string swap = StampForPath() + "_" + (cur.ok ? cur.version : std::string("unknown")) + "_swap";
                fs::path to = trashRoot / FromU8(swap);
                fs::rename(target, to, ec);
                if (ec)
                    return ErrorJson("IO", "cannot move the current version aside: " + ec.message());
                current = swap;
            }
            fs::rename(restore, target, ec);
            if (ec)
                return ErrorJson("IO", "cannot restore the previous version: " + ec.message());
            Manifest back = ReadManifestFile(target);
            if (lock["mods"].contains(id))
            {
                Json e = lock["mods"][id];
                e["version"] = back.ok ? back.version : "";
                e["removed"] = false;
                e["rolledBackAt"] = NowIso();
                e["pinned"] = true; // откат — осознанный выбор: не обновляем само
                lock["mods"][id] = e;
                SaveLock(lock);
            }
            EditModState(id, 1);
            Console::Note("ModHub: rolled back %s to %s", id.c_str(), back.ok ? back.version.c_str() : "?");
            ReloadSoon();
            return Json{ { "ok", true }, { "id", id }, { "version", back.ok ? back.version : "" } };
        }

        Json DoDetails(JobCtx& ctx, const std::string& repoText)
        {
            std::string repo, ref;
            if (!ParseRepoSpec(repoText, &repo, &ref))
                throw JobError{ "BAD_SPEC", "bad repository" };
            Json d = Json::object();
            d["repo"] = repo;
            ctx.Stage("readme", 0.2);
            try
            {
                Http::Options o;
                o.accept = "application/vnd.github.raw+json";
                o.token = Token();
                o.maxBytes = 1 << 20;
                o.cancel = &ctx.job->cancel;
                Http::Result r = Http::Get(ApiBase() + "/repos/" + repo + "/readme", o);
                NoteRate(r);
                if (r.Ok())
                    d["readme"] = Clip(r.body, 200000);
                else if (r.status != 404)
                    ThrowHttp(r, "readme");
            }
            catch (const JobError& e)
            {
                if (e.code == "CANCELLED")
                    throw;
                d["readmeError"] = e.message;
            }
            ctx.Stage("releases", 0.6);
            try
            {
                Json rels = GetJson(ApiBase() + "/repos/" + repo + "/releases?per_page=8", &ctx, "releases");
                Json list = Json::array();
                if (rels.is_array())
                    for (const Json& r : rels)
                    {
                        if (Bool(r, "draft"))
                            continue;
                        Json o = { { "tag", Str(r, "tag_name") }, { "name", Clip(Str(r, "name"), 120) },
                                   { "body", Clip(Str(r, "body"), 6000) }, { "published", Str(r, "published_at") },
                                   { "prerelease", Bool(r, "prerelease") } };
                        Json assets = Json::array();
                        if (r.contains("assets") && r["assets"].is_array())
                            for (const Json& a : r["assets"])
                                assets.push_back({ { "name", Clip(Str(a, "name"), 160) }, { "size", Int(a, "size") },
                                                   { "downloads", Int(a, "download_count") } });
                        o["assets"] = assets;
                        list.push_back(o);
                    }
                d["releases"] = list;
            }
            catch (const JobError& e)
            {
                if (e.code == "CANCELLED")
                    throw;
                d["releasesError"] = e.message;
            }
            {
                std::lock_guard<std::mutex> lock(g_mu);
                g_details[repo] = d;
            }
            return d;
        }
    }

    // ==========================================================================
    //  Публичное
    // ==========================================================================
    void SetEnv(Env env)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_env = std::move(env);
    }

    void Install()
    {
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (g_installed)
                return;
            g_installed = true;
            g_shuttingDown = false;
        }
        Http::SetUserAgent(std::string("Cossacks3Modloader/") + kModloaderVersion + " (ModHub)");
        std::error_code ec;
        fs::create_directories(HubDir(), ec);
        // остатки прерванных установок
        CleanDir(HubDir() / L"staging");
        CleanDir(HubDir() / L"tmp");
        LoadConfig();
        Json cached = ReadJson(HubDir() / L"cache" / L"catalog.json");
        std::lock_guard<std::mutex> lock(g_mu);
        if (cached.is_array())
            g_catalog = cached;
    }

    void Shutdown()
    {
        std::vector<std::shared_ptr<Job>> jobs;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (!g_installed)
                return;
            g_shuttingDown = true;
            for (auto& j : g_jobs)
            {
                j->cancel = true;
                jobs.push_back(j);
            }
        }
        for (auto& j : jobs)
            if (j->thread.joinable())
                j->thread.join();
        std::lock_guard<std::mutex> lock(g_mu);
        g_jobs.clear();
        g_prepared.clear();
        g_installed = false;
    }

    Json Call(const std::string& method, const Json& args)
    {
        try
        {
            if (!g_installed)
                Install();
            if (method == "config")
            {
                std::lock_guard<std::mutex> lock(g_mu);
                Json c = { { "index", Str(g_config, "index") }, { "topic", Str(g_config, "topic") },
                           { "language", Str(g_config, "language") }, { "hasToken", !Str(g_config, "token").empty() },
                           { "indexIsPlaceholder", Str(g_config, "index") == kDefaultIndex },
                           { "modloaderVersion", kModloaderVersion }, { "rateLimit", g_rate },
                           { "restartPending", g_restartPending }, { "note", g_indexNote },
                           { "inGame", g_env.inGame ? g_env.inGame() : false },
                           { "gameVersion", g_env.gameVersion ? g_env.gameVersion() : std::string() } };
                return c;
            }
            if (method == "setConfig")
            {
                {
                    std::lock_guard<std::mutex> lock(g_mu);
                    if (args.contains("index") && args["index"].is_string())
                    {
                        std::string repo, ref, text = args["index"].get<std::string>();
                        if (!text.empty() && !ParseRepoSpec(text, &repo, &ref))
                            return ErrorJson("BAD_SPEC", "index must look like owner/repo");
                        g_config["index"] = text.empty() ? repo : (ref.empty() ? repo : repo + "@" + ref);
                    }
                    if (args.contains("topic") && args["topic"].is_string())
                    {
                        std::string t = args["topic"].get<std::string>();
                        if (!t.empty() && !std::regex_match(t, std::regex("^[a-z0-9][a-z0-9-]{0,49}$")))
                            return ErrorJson("BAD_SPEC", "topic: lowercase letters, digits and dashes");
                        g_config["topic"] = t;
                    }
                    if (args.contains("language") && args["language"].is_string())
                        g_config["language"] = Clip(args["language"].get<std::string>(), 8);
                    if (args.contains("token") && args["token"].is_string())
                        g_config["token"] = ProtectToken(args["token"].get<std::string>());
                }
                SaveConfig();
                return Json{ { "ok", true } };
            }
            if (method == "refresh")
            {
                int id = StartJob("refresh", [](JobCtx& ctx) { return DoRefresh(ctx); });
                return Json{ { "job", id } };
            }
            if (method == "catalog")
            {
                Json cat, latest;
                {
                    std::lock_guard<std::mutex> lock(g_mu);
                    cat = g_catalog;
                    latest = g_latest;
                }
                Json installed = ListInstalled();
                std::map<std::string, Json> byId;
                for (const Json& i : installed)
                    byId[Str(i, "id")] = i;
                std::string query = LowerStr(Str(args, "query"));
                std::string tag = LowerStr(Str(args, "tag"));
                std::string trust = Str(args, "trust");
                Json out = Json::array();
                for (Json e : cat)
                {
                    auto it = byId.find(Str(e, "id"));
                    e["installed"] = it != byId.end();
                    if (it != byId.end())
                    {
                        e["installedVersion"] = Str(it->second, "version");
                        e["enabled"] = Bool(it->second, "enabled");
                        std::string newest;
                        if (e["versions"].is_array() && !e["versions"].empty())
                            newest = Str(e["versions"][0], "version");
                        else if (latest.contains(Str(e, "id")))
                            newest = Str(latest[Str(e, "id")], "version");
                        e["latest"] = newest;
                        e["updateAvailable"] = !newest.empty() && CompareVersions(newest, Str(it->second, "version")) > 0;
                    }
                    // совместимость по индексу
                    bool compat = true;
                    std::string why;
                    if (e["versions"].is_array() && !e["versions"].empty())
                    {
                        compat = false;
                        for (const Json& v : e["versions"])
                            if (VersionSatisfies(kModloaderVersion, Str(v, "modloader")))
                                compat = true;
                        if (!compat)
                            why = "no version for modloader " + std::string(kModloaderVersion);
                    }
                    e["compat"] = { { "ok", compat }, { "reason", why } };
                    if (!query.empty())
                    {
                        std::string hay = LowerStr(Str(e, "name") + " " + Str(e, "description") + " " + Str(e, "repo") +
                                                   " " + Str(e, "author") + " " + e["tags"].dump());
                        if (hay.find(query) == std::string::npos)
                            continue;
                    }
                    if (!tag.empty() && e["tags"].dump().find("\"" + tag + "\"") == std::string::npos)
                        continue;
                    if (!trust.empty() && Str(e, "trust") != trust)
                        continue;
                    out.push_back(e);
                }
                std::string sort = Str(args, "sort", "stars");
                std::stable_sort(out.begin(), out.end(), [&](const Json& a, const Json& b) {
                    if (sort == "name")
                        return LowerStr(Str(a, "name")) < LowerStr(Str(b, "name"));
                    if (sort == "updated")
                        return Str(a, "updated") > Str(b, "updated");
                    int ta = Str(a, "trust") == "verified" ? 1 : 0, tb = Str(b, "trust") == "verified" ? 1 : 0;
                    if (ta != tb)
                        return ta > tb;
                    return Int(a, "stars") > Int(b, "stars");
                });
                std::string note;
                {
                    std::lock_guard<std::mutex> lock(g_mu); // g_indexNote пишет поток обновления
                    note = g_indexNote;
                }
                return Json{ { "mods", out }, { "note", note } };
            }
            if (method == "installed")
                return Json{ { "mods", ListInstalled() } };
            if (method == "details")
            {
                std::string repo = Str(args, "repo");
                {
                    std::lock_guard<std::mutex> lock(g_mu);
                    std::string r2, ref;
                    if (ParseRepoSpec(repo, &r2, &ref) && g_details.contains(r2) && !Bool(args, "force"))
                        return Json{ { "cached", g_details[r2] } };
                }
                int id = StartJob("details", [repo](JobCtx& ctx) { return DoDetails(ctx, repo); });
                return Json{ { "job", id } };
            }
            if (method == "prepare")
            {
                Json spec = args;
                int id = StartJob("prepare", [spec](JobCtx& ctx) { return DoPrepare(ctx, spec); });
                return Json{ { "job", id } };
            }
            if (method == "commit")
            {
                std::string token = Str(args, "token");
                bool force = Bool(args, "force");
                int id = StartJob("commit", [token, force](JobCtx& ctx) { return DoCommit(ctx, token, force); });
                return Json{ { "job", id } };
            }
            if (method == "discard")
            {
                std::string token = Str(args, "token");
                std::lock_guard<std::mutex> lock(g_mu);
                if (g_prepared.erase(token))
                    CleanDir(HubDir() / L"staging" / FromU8(token));
                return Json{ { "ok", true } };
            }
            if (method == "remove")
                return DoRemove(Str(args, "id"));
            if (method == "rollback")
                return DoRollback(Str(args, "id"));
            if (method == "pin")
            {
                std::string id = Str(args, "id");
                std::lock_guard<std::mutex> lockFile(g_lockMu);
                Json lock = LoadLock();
                if (!lock["mods"].contains(id))
                    return ErrorJson("NOT_FOUND", "the mod was not installed by the Hub");
                lock["mods"][id]["pinned"] = Bool(args, "pinned", true);
                SaveLock(lock);
                return Json{ { "ok", true } };
            }
            if (method == "setEnabled")
            {
                std::string id = Str(args, "id");
                if (!ValidModId(id))
                    return ErrorJson("BAD_SPEC", "bad mod id");
                std::error_code ec;
                if (fs::exists(BuiltinDir() / FromU8(id), ec) && !fs::exists(ModsDir() / FromU8(id), ec))
                    return ErrorJson("BUILTIN", "built-in components are always on");
                if (!fs::is_directory(ModsDir() / FromU8(id), ec))
                    return ErrorJson("NOT_FOUND", "the mod is not installed");
                EditModState(id, Bool(args, "enabled", true) ? 1 : 0);
                ReloadSoon();
                return Json{ { "ok", true } };
            }
            if (method == "order")
                return OrderJson();
            if (method == "setOrder")
                return DoSetOrder(args);
            if (method == "resetOrder")
                return DoSetOrder(Json{ { "ids", Json::array() } });
            if (method == "profiles")
            {
                std::lock_guard<std::mutex> lock(g_profMu);
                return ProfileListJson(LoadProfiles());
            }
            if (method == "profileSave")
                return DoProfileSave(args);
            if (method == "profileApply")
                return DoProfileApply(args);
            if (method == "profileDelete")
                return DoProfileDelete(args);
            if (method == "profileRename")
                return DoProfileRename(args);
            if (method == "profileExport")
                return DoProfileExport(args);
            if (method == "profileImport")
                return DoProfileImport(args);
            if (method == "profileFiles")
                return DoProfileFiles();
            if (method == "job")
            {
                std::lock_guard<std::mutex> lock(g_mu);
                auto j = FindJob(static_cast<int>(Int(args, "id")));
                if (!j)
                    return ErrorJson("NOT_FOUND", "no such job");
                return JobSnapshot(*j);
            }
            if (method == "cancel")
            {
                std::lock_guard<std::mutex> lock(g_mu);
                auto j = FindJob(static_cast<int>(Int(args, "id")));
                if (j)
                    j->cancel = true;
                return Json{ { "ok", true } };
            }
            if (method == "jobs")
            {
                Json list = Json::array();
                std::lock_guard<std::mutex> lock(g_mu);
                for (auto& j : g_jobs)
                {
                    Json s = JobSnapshot(*j);
                    s.erase("log");
                    list.push_back(s);
                }
                return Json{ { "jobs", list } };
            }
            if (method == "poll")
            {
                // завершившиеся с прошлого вызова задачи (для уведомлений)
                Json list = Json::array();
                std::lock_guard<std::mutex> lock(g_mu);
                for (auto& j : g_jobs)
                    if (!j->reported && j->state != JobState::Queued && j->state != JobState::Running)
                    {
                        j->reported = true;
                        Json s = JobSnapshot(*j);
                        s.erase("log");
                        list.push_back(s);
                    }
                return Json{ { "done", list } };
            }
            if (method == "parse")
            {
                std::string repo, ref;
                if (!ParseRepoSpec(Str(args, "text"), &repo, &ref))
                    return ErrorJson("BAD_SPEC", "cannot understand this as owner/repo or a GitHub URL");
                return Json{ { "repo", repo }, { "ref", ref } };
            }
            return ErrorJson("UNKNOWN_METHOD", "no such method: " + method);
        }
        catch (const JobError& e)
        {
            return ErrorJson(e.code, e.message);
        }
        catch (const std::exception& e)
        {
            return ErrorJson("INTERNAL", e.what());
        }
    }
}

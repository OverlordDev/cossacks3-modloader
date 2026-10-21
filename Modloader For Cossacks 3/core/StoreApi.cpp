#include "pch.h"
#include "StoreApi.h"
#include "JsonLua.h"

// Lua собран как C++ — заголовки без extern "C".
#include "lua.h"
#include "lauxlib.h"

#include <algorithm>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    constexpr size_t kMaxFile = 4u << 20;
    constexpr int kMaxFiles = 500;

    // Для тестов вне игры корень можно подменить переменной окружения MODLOADER_DATA_DIR.
    fs::path DataRoot()
    {
        wchar_t override_[MAX_PATH * 2] = {};
        if (GetEnvironmentVariableW(L"MODLOADER_DATA_DIR", override_, static_cast<DWORD>(std::size(override_))) > 0)
            return fs::path(override_);
        wchar_t exe[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        return fs::path(exe).parent_path() / L"modloader" / L"data";
    }

    bool ValidNs(const std::string& s)
    {
        return !s.empty() && s.size() <= 32 &&
               std::all_of(s.begin(), s.end(), [](unsigned char c) { return isalnum(c) || c == '_'; });
    }

    bool ValidName(const std::string& s)
    {
        if (s.empty() || s.size() > 64 || s[0] == '.')
            return false;
        return std::all_of(s.begin(), s.end(), [](unsigned char c) { return isalnum(c) || c == '_' || c == '.' || c == '-'; });
    }

    int Fail(lua_State* L, const char* msg)
    {
        lua_pushnil(L);
        lua_pushstring(L, msg);
        return 2;
    }

    // store.write(ns, name, text)
    int l_write(lua_State* L)
    {
        std::string ns = luaL_checkstring(L, 1), name = luaL_checkstring(L, 2);
        size_t len = 0;
        const char* text = luaL_checklstring(L, 3, &len);
        if (!ValidNs(ns))
            return Fail(L, "store: bad namespace (latin letters, digits, _)");
        if (!ValidName(name))
            return Fail(L, "store: bad file name (latin letters, digits, _ . -)");
        if (len > kMaxFile)
            return Fail(L, "store: file is larger than 4 MB");
        fs::path dir = DataRoot() / fs::path(ns);
        std::error_code ec;
        fs::create_directories(dir, ec);
        int count = 0;
        for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
            ++count;
        fs::path file = dir / fs::path(name);
        if (count >= kMaxFiles && !fs::exists(file, ec))
            return Fail(L, "store: too many files in this namespace");
        fs::path tmp = file;
        tmp += L".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.write(text, static_cast<std::streamsize>(len));
            if (!out)
                return Fail(L, "store: cannot write the file");
        }
        fs::rename(tmp, file, ec);
        if (ec)
        {
            fs::remove(file, ec);
            ec.clear();
            fs::rename(tmp, file, ec);
            if (ec)
                return Fail(L, "store: cannot replace the file");
        }
        lua_pushboolean(L, 1);
        return 1;
    }

    int l_read(lua_State* L)
    {
        std::string ns = luaL_checkstring(L, 1), name = luaL_checkstring(L, 2);
        if (!ValidNs(ns) || !ValidName(name))
            return Fail(L, "store: bad namespace or file name");
        std::ifstream in(DataRoot() / fs::path(ns) / fs::path(name), std::ios::binary);
        if (!in)
        {
            lua_pushnil(L); // нет файла — nil (а не «ничего»: tostring(store.read(...)) должен работать)
            return 1;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        std::string text = ss.str();
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    }

    int l_list(lua_State* L)
    {
        std::string ns = luaL_checkstring(L, 1);
        if (!ValidNs(ns))
            return Fail(L, "store: bad namespace");
        lua_newtable(L);
        std::error_code ec;
        std::vector<std::string> names;
        for (auto it = fs::directory_iterator(DataRoot() / fs::path(ns), ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        {
            if (!it->is_regular_file(ec))
                continue;
            std::u8string u = it->path().filename().u8string();
            std::string n(u.begin(), u.end());
            if (n.size() > 4 && n.compare(n.size() - 4, 4, ".tmp") == 0)
                continue;
            names.push_back(n);
        }
        std::sort(names.begin(), names.end());
        int i = 1;
        for (const std::string& n : names)
        {
            lua_pushstring(L, n.c_str());
            lua_rawseti(L, -2, i++);
        }
        return 1;
    }

    int l_remove(lua_State* L)
    {
        std::string ns = luaL_checkstring(L, 1), name = luaL_checkstring(L, 2);
        if (!ValidNs(ns) || !ValidName(name))
            return Fail(L, "store: bad namespace or file name");
        std::error_code ec;
        lua_pushboolean(L, fs::remove(DataRoot() / fs::path(ns) / fs::path(name), ec) ? 1 : 0);
        return 1;
    }

    int l_path(lua_State* L)
    {
        std::string ns = luaL_checkstring(L, 1);
        if (!ValidNs(ns))
            return Fail(L, "store: bad namespace");
        fs::path dir = DataRoot() / fs::path(ns);
        std::error_code ec;
        fs::create_directories(dir, ec);
        fs::path p = dir;
        if (!lua_isnoneornil(L, 2))
        {
            std::string name = luaL_checkstring(L, 2);
            if (!ValidName(name))
                return Fail(L, "store: bad file name");
            p /= fs::path(name);
        }
        std::u8string u = p.u8string();
        lua_pushlstring(L, reinterpret_cast<const char*>(u.data()), u.size());
        return 1;
    }

    int l_encode(lua_State* L)
    {
        luaL_checkany(L, 1);
        JsonLua::Json j = JsonLua::FromLua(L, 1);
        std::string s = lua_toboolean(L, 2) ? j.dump(2, ' ', false, JsonLua::Json::error_handler_t::replace)
                                            : j.dump(-1, ' ', false, JsonLua::Json::error_handler_t::replace);
        lua_pushlstring(L, s.data(), s.size());
        return 1;
    }

    int l_decode(lua_State* L)
    {
        size_t len = 0;
        const char* text = luaL_checklstring(L, 1, &len);
        if (len > (16u << 20))
            return Fail(L, "json: text is too large");
        std::string why;
        JsonLua::Json j = JsonLua::ParseSafe(std::string(text, len), 16u << 20, JsonLua::kMaxDepth, &why);
        if (j.is_discarded())
            return Fail(L, ("json: " + why).c_str());
        JsonLua::ToLua(L, j);
        return 1;
    }

    // bridge: очереди сообщений по каналам (страница -> мод). Один поток игры, но замок дёшев и страхует от CEF.
    constexpr size_t kBridgeMsg = 64u << 10;
    constexpr size_t kBridgeQueue = 256;
    std::mutex g_bridgeLock;
    std::map<std::string, std::deque<std::string>> g_bridge;

    int l_bridgePost(lua_State* L)
    {
        std::string ch = luaL_checkstring(L, 1);
        size_t len = 0;
        const char* text = luaL_checklstring(L, 2, &len);
        if (!ValidNs(ch))
            return Fail(L, "bridge: bad channel (latin letters, digits, _)");
        if (len > kBridgeMsg)
            return Fail(L, "bridge: message is larger than 64 KB");
        std::lock_guard<std::mutex> lock(g_bridgeLock);
        auto& q = g_bridge[ch];
        if (q.size() >= kBridgeQueue)
            return Fail(L, "bridge: queue is full");
        q.emplace_back(text, len);
        lua_pushboolean(L, 1);
        return 1;
    }

    int l_bridgePoll(lua_State* L)
    {
        std::string ch = luaL_checkstring(L, 1);
        if (!ValidNs(ch))
            return Fail(L, "bridge: bad channel (latin letters, digits, _)");
        std::lock_guard<std::mutex> lock(g_bridgeLock);
        auto it = g_bridge.find(ch);
        if (it == g_bridge.end() || it->second.empty())
        {
            lua_pushnil(L);
            return 1;
        }
        lua_pushlstring(L, it->second.front().data(), it->second.front().size());
        it->second.pop_front();
        return 1;
    }

    int l_bridgeClear(lua_State* L)
    {
        std::string ch = luaL_checkstring(L, 1);
        if (!ValidNs(ch))
            return Fail(L, "bridge: bad channel (latin letters, digits, _)");
        std::lock_guard<std::mutex> lock(g_bridgeLock);
        auto it = g_bridge.find(ch);
        size_t n = it == g_bridge.end() ? 0 : it->second.size();
        g_bridge.erase(ch);
        lua_pushinteger(L, static_cast<lua_Integer>(n));
        return 1;
    }

    void Set(lua_State* L, const char* name, lua_CFunction fn)
    {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, name);
    }
}

void StoreApi::Fill(lua_State* L)
{
    Set(L, "write", l_write);
    Set(L, "read", l_read);
    Set(L, "list", l_list);
    Set(L, "remove", l_remove);
    Set(L, "path", l_path);
}

void StoreApi::FillBridge(lua_State* L)
{
    Set(L, "post", l_bridgePost);
    Set(L, "poll", l_bridgePoll);
    Set(L, "clear", l_bridgeClear);
}

void StoreApi::FillJson(lua_State* L)
{
    Set(L, "encode", l_encode);
    Set(L, "decode", l_decode);
}

#include "pch.h"
#include "HubApi.h"
#include "Game.h"
#include "Hub.h"
#include "JsonLua.h"
#include "LuaHost.h"
#include "NativeCall.h"
#include "ScriptPatch.h"
#include "ScriptRunner.h"
#include "Text.h"

// Lua собран как C++ — заголовки без extern "C".
#include "lua.h"
#include "lauxlib.h"

#include <atomic>
#include <mutex>
#include <string>

namespace
{
    std::mutex g_versionMu;
    std::string g_gameVersion;

    Hub::Json ToJson(lua_State* L, int idx, int depth) { return JsonLua::FromLua(L, idx, depth); }
    void PushJson(lua_State* L, const Hub::Json& j) { JsonLua::ToLua(L, j); }

    int l_call(lua_State* L)
    {
        std::string method = lua_tostring(L, lua_upvalueindex(1));
        Hub::Json args = Hub::Json::object();
        if (lua_type(L, 1) == LUA_TTABLE)
            args = ToJson(L, 1, 0);
        else if (lua_type(L, 1) == LUA_TSTRING)
        {
            std::string s = lua_tostring(L, 1);
            args = Hub::Json{ { "id", s }, { "repo", s }, { "text", s }, { "query", s } };
        }
        if (!args.is_object())
            args = Hub::Json::object();
        PushJson(L, Hub::Call(method, args));
        return 1;
    }

    // hub.<метод>(...) — любой метод Hub::Call; список методов — в Hub.cpp
    int l_index(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 2);
        static const char* const kMethods[] = { "config", "setConfig", "refresh", "catalog", "installed", "details",
                                                "prepare", "commit", "discard", "remove", "rollback", "pin", "setEnabled", "job",
                                                "cancel", "jobs", "poll", "parse", "order", "setOrder", "resetOrder", "profiles",
                                                "profileSave", "profileApply", "profileDelete", "profileRename", "profileExport",
                                                "profileImport", "profileFiles" };
        for (const char* m : kMethods)
            if (strcmp(m, name) == 0)
            {
                lua_pushstring(L, name);
                lua_pushcclosure(L, l_call, 1);
                lua_pushvalue(L, -1);
                lua_setfield(L, 1, name); // кэш в самой таблице
                return 1;
            }
        return 0;
    }
}

void HubApi::Fill(lua_State* L)
{
    lua_newtable(L);
    lua_pushcfunction(L, l_index);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
}

void HubApi::Install()
{
    Hub::Env env;
    env.runOnMain = [](std::function<void()> fn) { ScriptRunner::RunOnGameThread(std::move(fn)); };
    env.reloadMods = [] { LuaHost::Reload(); };
    env.inGame = [] { return Game::InGame(); };
    env.gameVersion = [] {
        std::lock_guard<std::mutex> lock(g_versionMu);
        return g_gameVersion;
    };
    Hub::SetEnv(std::move(env));
    Hub::Install();

    // Версия игры — нативом GetBuildVersion; читаем в главном потоке (из рабочих потоков натив звать нельзя).
    ScriptRunner::RunOnGameThread([] {
        const NativeCall::Signature* sig = NativeCall::Find("GetBuildVersion");
        if (!sig || !sig->error.empty())
            return;
        NativeCall::Value r;
        std::string error;
        if (NativeCall::Invoke(*sig, {}, &r, &error))
        {
            std::lock_guard<std::mutex> lock(g_versionMu);
            g_gameVersion = Text::AnsiToUtf8(r.s);
            ScriptPatch::NoteGameVersion(g_gameVersion);
        }
    });
}

void HubApi::Shutdown()
{
    Hub::Shutdown();
}

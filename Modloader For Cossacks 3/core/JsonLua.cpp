#include "pch.h"
#include "JsonLua.h"

// Lua собран как C++ — заголовки без extern "C".
#include "lua.h"
#include "lauxlib.h"

#include <algorithm>
#include <cmath>

JsonLua::Json JsonLua::FromLua(lua_State* L, int idx, int depth)
{
    idx = lua_absindex(L, idx);
    if (depth > 24)
        return nullptr;
    switch (lua_type(L, idx))
    {
    case LUA_TBOOLEAN: return lua_toboolean(L, idx) != 0;
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx))
            return static_cast<int64_t>(lua_tointeger(L, idx));
        {
            double v = lua_tonumber(L, idx);
            if (!std::isfinite(v))
                return nullptr; // JSON не знает NaN и бесконечности
            return v;
        }
    case LUA_TSTRING:
    {
        size_t n = 0;
        const char* s = lua_tolstring(L, idx, &n);
        return std::string(s, n);
    }
    case LUA_TTABLE:
    {
        // Каждый уровень вложенности держит на стеке ключ, значение и временные — без запроса места глубокая таблица
        // писала бы за пределы стека Lua (порча кучи, проявлявшаяся только при lua_close).
        luaL_checkstack(L, 8, "json: table is nested too deeply");
        size_t count = 0, maxIndex = 0;
        bool array = true;
        lua_pushnil(L);
        while (lua_next(L, idx))
        {
            ++count;
            if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2) && lua_tointeger(L, -2) >= 1)
                maxIndex = std::max<size_t>(maxIndex, static_cast<size_t>(lua_tointeger(L, -2)));
            else
                array = false;
            lua_pop(L, 1);
        }
        if (count == 0)
            return Json::object();
        if (array && maxIndex == count)
        {
            Json a = Json::array();
            for (size_t i = 1; i <= count; ++i)
            {
                lua_rawgeti(L, idx, static_cast<lua_Integer>(i));
                a.push_back(FromLua(L, -1, depth + 1));
                lua_pop(L, 1);
            }
            return a;
        }
        Json o = Json::object();
        lua_pushnil(L);
        while (lua_next(L, idx))
        {
            if (lua_type(L, -2) == LUA_TSTRING)
                o[lua_tostring(L, -2)] = FromLua(L, -1, depth + 1);
            else if (lua_type(L, -2) == LUA_TNUMBER)
            {
                // смешанная таблица: числовые ключи становятся строками, чтобы ничего не терять
                lua_pushvalue(L, -2);
                o[lua_tostring(L, -1)] = FromLua(L, -2, depth + 1);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        }
        return o;
    }
    default: return nullptr;
    }
}

JsonLua::Json JsonLua::ParseSafe(const std::string& text, size_t maxBytes, int maxDepth, std::string* error)
{
    auto fail = [&](const char* why) {
        if (error)
            *error = why;
        return Json(Json::value_t::discarded);
    };
    if (text.size() > maxBytes)
        return fail("JSON is too large");
    // Глубина считается по скобкам вне строк; битый JSON этот обход пропустит, а разбор отвергнет.
    int depth = 0;
    bool inString = false, escape = false;
    for (char c : text)
    {
        if (inString)
        {
            if (escape)
                escape = false;
            else if (c == '\\')
                escape = true;
            else if (c == '"')
                inString = false;
            continue;
        }
        if (c == '"')
            inString = true;
        else if (c == '[' || c == '{')
        {
            if (++depth > maxDepth)
                return fail("JSON is nested too deeply");
        }
        else if ((c == ']' || c == '}') && depth > 0)
            --depth;
    }
    Json j = Json::parse(text, nullptr, false);
    if (j.is_discarded())
        return fail("invalid JSON");
    return j;
}

bool JsonLua::ToLua(lua_State* L, const Json& j, int depth)
{
    if (depth > kMaxDepth)
    {
        lua_pushnil(L);
        return false;
    }
    luaL_checkstack(L, 4, "json: too deep");
    bool whole = true;
    switch (j.type())
    {
    case Json::value_t::null: lua_pushnil(L); break;
    case Json::value_t::boolean: lua_pushboolean(L, j.get<bool>()); break;
    case Json::value_t::number_integer:
    case Json::value_t::number_unsigned: lua_pushinteger(L, static_cast<lua_Integer>(j.get<int64_t>())); break;
    case Json::value_t::number_float: lua_pushnumber(L, j.get<double>()); break;
    case Json::value_t::string:
    {
        const std::string& s = j.get_ref<const std::string&>();
        lua_pushlstring(L, s.data(), s.size());
        break;
    }
    case Json::value_t::array:
    {
        lua_createtable(L, static_cast<int>(j.size()), 0);
        int i = 1;
        for (const Json& e : j)
        {
            whole &= ToLua(L, e, depth + 1);
            lua_rawseti(L, -2, i++);
        }
        break;
    }
    case Json::value_t::object:
    {
        lua_createtable(L, 0, static_cast<int>(j.size()));
        for (auto it = j.begin(); it != j.end(); ++it)
        {
            whole &= ToLua(L, it.value(), depth + 1);
            lua_setfield(L, -2, it.key().c_str());
        }
        break;
    }
    default: lua_pushnil(L); break;
    }
    return whole;
}

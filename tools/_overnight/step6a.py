import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))

# ---------------- JsonLua.h ----------------
patch('JsonLua.h', '''    // null -> nil, массив/объект -> таблицы. Числа без дробной части приходят целыми.
    void ToLua(lua_State* L, const Json& j);
}''', '''    // Глубже этого JSON не принимаем и в Lua не переносим. Рекурсия в nlohmann (dump, сравнение) и в ToLua идёт по
    // стеку потока, а текст приходит снаружи (страница CEF, сеть, файл): строка из тысяч "[" иначе роняет игру
    // переполнением стека. 32 уровня — с запасом над FromLua (24).
    constexpr int kMaxDepth = 32;
    constexpr size_t kMaxBytes = 1u << 20;

    // Разбор недоверенного текста: сначала дешёвый обход без рекурсии (вложенность вне строк и размер), потом
    // обычный разбор. Любая беда — результат is_discarded(), в *error причина (можно nullptr).
    Json ParseSafe(const std::string& text, size_t maxBytes = kMaxBytes, int maxDepth = kMaxDepth,
                   std::string* error = nullptr);

    // null -> nil, массив/объект -> таблицы. Числа без дробной части приходят целыми.
    // false — JSON глубже kMaxDepth: лишнее заменено на nil (после ParseSafe такого не бывает).
    bool ToLua(lua_State* L, const Json& j, int depth = 0);
}''')

# ---------------- JsonLua.cpp ----------------
f = 'JsonLua.cpp'
patch(f, '''void JsonLua::ToLua(lua_State* L, const Json& j)
{
    luaL_checkstack(L, 4, "json: too deep");
    switch (j.type())''', '''JsonLua::Json JsonLua::ParseSafe(const std::string& text, size_t maxBytes, int maxDepth, std::string* error)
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
            else if (c == '\\\\')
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
    switch (j.type())''')
patch(f, '''        for (const Json& e : j)
        {
            ToLua(L, e);
            lua_rawseti(L, -2, i++);
        }
        break;''', '''        for (const Json& e : j)
        {
            whole &= ToLua(L, e, depth + 1);
            lua_rawseti(L, -2, i++);
        }
        break;''')
patch(f, '''            ToLua(L, it.value());
            lua_setfield(L, -2, it.key().c_str());
        }
        break;
    }
    default: lua_pushnil(L); break;
    }
}''', '''            whole &= ToLua(L, it.value(), depth + 1);
            lua_setfield(L, -2, it.key().c_str());
        }
        break;
    }
    default: lua_pushnil(L); break;
    }
    return whole;
}''')

# ---------------- потребители ----------------
patch('StoreApi.cpp', '''        JsonLua::Json j = JsonLua::Json::parse(text, text + len, nullptr, false);
        if (j.is_discarded())
            return Fail(L, "json: invalid JSON");''', '''        std::string why;
        JsonLua::Json j = JsonLua::ParseSafe(std::string(text, len), 16u << 20, JsonLua::kMaxDepth, &why);
        if (j.is_discarded())
            return Fail(L, ("json: " + why).c_str());''')

patch('Hub.cpp', '#include "Console.h"\n', '#include "Console.h"\n#include "JsonLua.h"\n')
patch('Hub.cpp', '''            Json j = Json::parse(text, nullptr, false);
            return j.is_discarded() ? Json() : j;''', '''            Json j = JsonLua::ParseSafe(text, 16u << 20);
            return j.is_discarded() ? Json() : j;''')
patch('Hub.cpp', '''            Json j = Json::parse(r.body, nullptr, false);''', '''            Json j = JsonLua::ParseSafe(r.body, 16u << 20);''')
patch('Hub.cpp', '''                    idx = Json::parse(r.body, nullptr, false);''', '''                    idx = JsonLua::ParseSafe(r.body, 16u << 20);''')

patch('WebUi.cpp', '''                JsonLua::Json req = JsonLua::Json::parse(arg, nullptr, false);
                if (!req.is_object() || !req.contains("n")''', '''                JsonLua::Json req = JsonLua::ParseSafe(arg, 256 * 1024);
                if (!req.is_object() || !req.contains("n")''')
patch('WebUi.cpp', '''                JsonLua::Json req = JsonLua::Json::parse(arg, nullptr, false);
                if (!req.is_object())
                    return callback->Failure(1, "expected a JSON object"), true;''', '''                JsonLua::Json req = JsonLua::ParseSafe(arg, 256 * 1024);
                if (!req.is_object())
                    return callback->Failure(1, "expected a JSON object (valid, at most 32 levels deep)"), true;''')

# LuaHost: CallApiJson / RpcDispatch (аргументы приходят со страницы)
patch('LuaHost.cpp', '''    JsonLua::Json args;
    try
    {
        args = JsonLua::Json::parse(argsJson.empty() ? "[]" : argsJson);
    }
    catch (const std::exception&)
    {
        return "arguments are not valid JSON";
    }''', '''    JsonLua::Json args = JsonLua::ParseSafe(argsJson.empty() ? "[]" : argsJson, 256 * 1024);
    if (args.is_discarded())
        return "arguments are not valid JSON (or nested deeper than 32 levels)";''')
patch('LuaHost.cpp', '''    JsonLua::Json arg = JsonLua::Json::parse(argJson.empty() ? "null" : argJson, nullptr, false);
    if (arg.is_discarded())
        return "payload is not valid JSON";''', '''    JsonLua::Json arg = JsonLua::ParseSafe(argJson.empty() ? "null" : argJson, 256 * 1024);
    if (arg.is_discarded())
        return "payload is not valid JSON (or nested deeper than 32 levels)";''')
print('ok')

#pragma once

#include "json/json.hpp"

struct lua_State;

// Значение Lua <-> JSON (nlohmann). Общий код для Hub, store/json и страниц.
namespace JsonLua
{
    using Json = nlohmann::json;

    // Таблица с ключами 1..n — массив, иначе объект (пустая — объект). Глубина ограничена, функции и userdata — null.
    Json FromLua(lua_State* L, int idx, int depth = 0);

    // null -> nil, массив/объект -> таблицы. Числа без дробной части приходят целыми.
    void ToLua(lua_State* L, const Json& j);
}

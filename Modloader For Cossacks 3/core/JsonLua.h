#pragma once

#include "json/json.hpp"

struct lua_State;

// Значение Lua <-> JSON (nlohmann). Общий код для Hub, store/json и страниц.
namespace JsonLua
{
    using Json = nlohmann::json;

    // Таблица с ключами 1..n — массив, иначе объект (пустая — объект). Глубина ограничена, функции и userdata — null.
    Json FromLua(lua_State* L, int idx, int depth = 0);

    // Глубже этого JSON не принимаем и в Lua не переносим. Рекурсия в nlohmann (dump, сравнение) и в ToLua идёт по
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
}

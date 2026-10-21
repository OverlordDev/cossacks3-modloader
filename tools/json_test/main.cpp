// Проверки core/JsonLua.cpp вне игры: ParseSafe не даёт глубокому JSON дойти до рекурсивных nlohmann/ToLua
// (строка из тысяч "[" с CEF-страницы раньше роняла игру переполнением стека), ToLua не уходит глубже kMaxDepth.
// Запуск: python tools/json_test/run.py  (нужен Visual Studio, игра не нужна).
#include "pch.h"
#include "JsonLua.h"
#include "SafeRun.h"
#include <functional>
#include <stdexcept>
#include <vector>
#include <functional>
#include <stdexcept>
#include <vector>
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include <cstdio>
#include <string>

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static std::string Repeat(const std::string& s, int n) { std::string out; out.reserve(s.size() * n); for (int i = 0; i < n; ++i) out += s; return out; }

int main()
{
    std::string err;
    // 1. Атака: 100000 открывающих скобок.
    JsonLua::Json j = JsonLua::ParseSafe(Repeat("[", 100000), JsonLua::kMaxBytes, JsonLua::kMaxDepth, &err);
    CHECK(j.is_discarded());
    CHECK(err.find("nested too deeply") != std::string::npos);
    // 2. Корректно закрытая, но глубокая вложенность.
    j = JsonLua::ParseSafe(Repeat("[", 100000) + Repeat("]", 100000), 1u << 20, JsonLua::kMaxDepth, &err);
    CHECK(j.is_discarded());
    // 3. Вложенные объекты.
    j = JsonLua::ParseSafe(Repeat("{\"a\":", 50000) + "1" + Repeat("}", 50000), 1u << 20, JsonLua::kMaxDepth, &err);
    CHECK(j.is_discarded());
    // 4. Граница: 32 уровня можно, 33 нельзя.
    j = JsonLua::ParseSafe(Repeat("[", 32) + Repeat("]", 32));
    CHECK(!j.is_discarded());
    j = JsonLua::ParseSafe(Repeat("[", 33) + Repeat("]", 33), JsonLua::kMaxBytes, JsonLua::kMaxDepth, &err);
    CHECK(j.is_discarded());
    // 5. Скобки в строках не считаются, экранированная кавычка не закрывает строку.
    j = JsonLua::ParseSafe("[\"" + Repeat("[", 100000) + "\"]");
    CHECK(!j.is_discarded() && j.is_array() && j[0].get<std::string>().size() == 100000);
    j = JsonLua::ParseSafe("[\"\\\"" + Repeat("[", 100) + "\"]");
    CHECK(!j.is_discarded());
    // 6. Размер.
    j = JsonLua::ParseSafe(std::string(2000, ' ') + "1", 1000, JsonLua::kMaxDepth, &err);
    CHECK(j.is_discarded() && err.find("too large") != std::string::npos);
    // 7. Мусор и закрывающие без открывающих не ломают обход.
    CHECK(JsonLua::ParseSafe("]]]]}}}}").is_discarded());
    CHECK(JsonLua::ParseSafe("").is_discarded());
    CHECK(JsonLua::ParseSafe("{\"a\":[1,2,{\"b\":null}]}")["a"][2]["b"].is_null());

    // 8. ToLua: нормальные данные идут туда и обратно, слишком глубокий JSON обрезается без падения.
    lua_State* L = luaL_newstate();
    JsonLua::Json ok = JsonLua::ParseSafe("{\"a\":[1,2.5,\"x\",true,null],\"b\":{\"c\":7}}");
    int top = lua_gettop(L);
    CHECK(JsonLua::ToLua(L, ok));
    CHECK(lua_gettop(L) == top + 1 && lua_istable(L, -1));
    lua_getfield(L, -1, "b");
    lua_getfield(L, -1, "c");
    CHECK(lua_tointeger(L, -1) == 7);
    lua_settop(L, top);

    JsonLua::Json deep = 1;
    for (int i = 0; i < 100; ++i)      // 100 уровней, собранных руками (не через разбор)
        deep = JsonLua::Json::array({ deep });
    CHECK(!JsonLua::ToLua(L, deep));
    CHECK(lua_gettop(L) == top + 1 && lua_istable(L, -1));
    lua_settop(L, top);
    JsonLua::Json deepObj = 1;
    for (int i = 0; i < 100; ++i)
        deepObj = JsonLua::Json::object({ { "k", deepObj } });
    CHECK(!JsonLua::ToLua(L, deepObj));
    lua_settop(L, top);
    lua_close(L);

    // 9. RunGuarded (core/SafeRun.h): исключение задания не вылетает наружу. Насос заданий ScriptRunner::Pump
    //    устроен так же, как цикл ниже: флаг "занят" сбрасывается RAII, упавшее задание пропускается, остальные идут.
    {
        std::string why;
        CHECK(RunGuarded([] {}, &why));
        CHECK(!RunGuarded([] { throw std::runtime_error("boom"); }, &why) && why == "boom");
        CHECK(!RunGuarded([] { throw 42; }, &why) && why == "unknown exception");
        struct Fake {};
        CHECK(!RunGuarded([] { throw new Fake(); }));

        bool running = false;
        int ran = 0;
        std::vector<std::function<void()>> queue = {
            [&] { ++ran; }, [] { throw std::runtime_error("job 2 failed"); }, [&] { ++ran; } };
        int reported = 0;
        {
            struct Running { bool& f; Running(bool& x) : f(x) { f = true; } ~Running() { f = false; } } guard(running);
            for (auto& job : queue)
                if (!RunGuarded(job, &why))
                    ++reported;
        }
        CHECK(ran == 2);        // задания до и после упавшего выполнены
        CHECK(reported == 1);
        CHECK(!running);        // флаг сброшен: следующий вызов насоса сработает
    }

    std::printf("json_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

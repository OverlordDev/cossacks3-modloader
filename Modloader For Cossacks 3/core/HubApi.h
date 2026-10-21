#pragma once

struct lua_State;

// Таблица hub для Lua и страниц (core/Hub.cpp): hub.catalog{query=...}, hub.refresh(), hub.prepare{repo=...},
// hub.commit{token=...}, hub.job{id=...}, hub.installed(), hub.remove{id=...}, hub.rollback{id=...} ...
// Каждый метод принимает таблицу (или строку: она ложится в поля id, repo и text) и возвращает таблицу.
// Ошибка: { error = { code = "...", message = "..." } }.
namespace HubApi
{
    // Подключить ModHub к игре: окружение (главный поток, перезагрузка Lua, партия ли идёт, версия игры).
    // После запуска скриптов движка.
    void Install();
    void Shutdown();

    // Заполняет таблицу, лежащую на вершине стека.
    void Fill(lua_State* L);
}

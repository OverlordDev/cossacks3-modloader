#pragma once

struct lua_State;

// Таблицы store и json для Lua (обе стороны, консоль и страницы).
//
//   json.encode(value [, pretty])   -> строка JSON   (таблица с ключами 1..n — массив, иначе объект)
//   json.decode(text)               -> значение | nil, ошибка
//
//   store.write(ns, name, text)     -> true | nil, ошибка   сохранить файл modloader/data/<ns>/<name>
//   store.read(ns, name)            -> текст | nil           (нет файла — nil)
//   store.list(ns)                  -> { "name", ... }
//   store.remove(ns, name)          -> true | false
//   store.path(ns [, name])         -> полный путь (для gfx.capture и подобного); папка создаётся
//
//   bridge.post(channel, text)      -> true | nil, ошибка   положить сообщение в очередь канала
//   bridge.poll(channel)            -> текст | nil           взять следующее сообщение (нет — nil)
//   bridge.clear(channel)           -> число выброшенных
//
// bridge — почтовый ящик между окружениями: страница CEF работает в окружении консоли (server) и не видит client-таблиц
// (cine, gfx, audio), а мод на client читает ящик сам (poll). Канал — латиница/цифры/_ до 32 знаков, сообщение до
// 64 КБ, в очереди до 256 (переполнение — отказ, а не потеря старых).
//
// Мод хранит там свои данные (пути камеры, настройки), не трогая сейвы игры. ns — латиница/цифры/_ (до 32 знаков),
// name — латиница/цифры/_.- (до 64, не с точки). Размер файла до 4 МБ, файлов в папке до 500. Выйти из
// modloader/data нельзя: никаких слэшей и «..», символы проверяются.
namespace StoreApi
{
    void Fill(lua_State* L);     // store
    void FillJson(lua_State* L); // json
    void FillBridge(lua_State* L); // bridge
}

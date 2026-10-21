#pragma once

struct lua_State;

// Лобби внутри игры: свой публичный сервер (core/LobbyServer.cpp) вместо умершего официального.
//
//   * Игрок-хозяин запускает сервер прямо из игры (меню Insert -> Lobby) или таблицей lobby в Lua;
//     остальные вписывают его адрес — и обычный экран «Интернет» в игре работает как раньше.
//   * Адрес сервера для самой игры подставляется в её список серверов (gConnectIPList) при открытии меню, поэтому
//     править data/resources/servers.dat не нужно.
//   * Настройки — modloader/lobby.json.
//
// Lua (обе стороны; страницы ходят через консоль):
//   lobby.status()                          -> { running, port, bind, auth, players, rooms, connected, accounts, server, addresses }
//   lobby.start{ port=31523, bind="0.0.0.0", auth="open"|"accounts", motd="" }  -> true | nil, ошибка
//   lobby.stop()
//   lobby.players() / lobby.rooms()         -> списки
//   lobby.connect("host[:port]" | "")       -> куда ходит игра ("" — не трогать список серверов игры)
//   lobby.config() / lobby.setConfig{...}
//   lobby.kick(id) / lobby.say(text) / lobby.log([n])
//   lobby.selftest()                        -> подключить эту игру к локальному серверу и записать, что она увидела
namespace LobbyApi
{
    // После установки событий игры и до запуска Lua: читает lobby.json, подписывается на меню, при необходимости
    // запускает сервер.
    void Install();
    void Shutdown();

    // Заполняет таблицу lobby, лежащую на вершине стека.
    void Fill(lua_State* L);

    // Вкладка «Lobby» в меню Insert (главный поток игры).
    void DrawTab();
}

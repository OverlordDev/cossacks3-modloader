#pragma once

// ModHub — каталог и установка модов с GitHub (логика; окна и Lua — HubApi.cpp, страница — builtin/modhub).
//
// Откуда берутся моды, по уровню доверия:
//   verified  — запись в курируемом репозитории-индексе (index.json): репозиторий, версии с закреплёнными
//               тегом и sha256 архива. Установка сверяет sha256 и без совпадения не идёт дальше;
//   community — репозитории с GitHub-topic (по умолчанию cossacks3-mod), найденные поиском;
//   manual    — "owner/repo" или адрес GitHub, введённый руками.
//
// Установка в два шага: prepare (выбор версии, скачивание, проверка, распаковка в карантин, отчёт о правах) и
// commit (после согласия игрока: перенос в modloader/mods/<id>, запись в hub.lock.json, перезагрузка Lua).
// Старая версия уходит в modloader/hub/trash — откат одной командой.
//
// Всё тяжёлое идёт в фоновых потоках (Job); главный поток игры лишь запрашивает состояние.
// Метод -> JSON: Call("catalog", {...}). Ошибка — {"error":{"code":"...","message":"..."}}.
#include <functional>
#include <string>
#include <vector>

#include "json/json.hpp"

namespace Hub
{
    using Json = nlohmann::json;

    // Что нужно от окружения. В игре заполняет HubApi.cpp, в тестах — подставные.
    struct Env
    {
        std::wstring gameDir;                                      // папка с cossacks.exe
        std::function<void(std::function<void()>)> runOnMain;      // выполнить в главном потоке игры
        std::function<void()> reloadMods;                          // перезагрузить Lua-моды (в главном потоке)
        std::function<bool()> inGame;                              // идёт партия (ставить моды нельзя)
        std::function<std::string()> gameVersion;                  // версия игры или ""
        std::function<std::vector<std::string>()> loadedModIds;    // для информации (может быть пустой)
    };

    void SetEnv(Env env);
    void Install();    // конфиг, lock-файл, кэш каталога; чистит остатки прерванных установок
    void Shutdown();   // отменяет задачи и ждёт потоки

    Json Call(const std::string& method, const Json& args);

    // Для тестов и проверок.
    bool VersionSatisfies(const std::string& version, const std::string& constraint);
    int CompareVersions(const std::string& a, const std::string& b);
    bool ParseRepoSpec(const std::string& text, std::string* repo, std::string* ref);
    constexpr const char* kModloaderVersion = "0.2.0";
}

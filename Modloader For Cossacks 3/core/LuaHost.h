#pragma once

// Lua-моды: <папка игры>/modloader/mods/<папка мода>/manifest.lua.
// Грузится только то, что перечислено в манифесте (client / server + files).
//
// У мода две стороны со своими окружениями:
//   server — правила игры: ресурсы, характеристики, код игры. Обработчики событий работают только там,
//            где решается игра: в одиночной игре и у хоста. Может рассылать сообщения клиентам.
//   client — у каждого игрока (и у хоста): интерфейс, бинды, эффекты. Только чтение состояния игры,
//            изменения — через сообщение серверу (net.send).
// Весь Lua работает в главном потоке игры.
namespace LuaHost
{
    void Start();                              // загрузить моды (асинхронно, в главном потоке игры)
    void Reload();                             // закрыть Lua и загрузить моды заново
    void Shutdown();                           // синхронно; вызывать из потока модлоадера перед выгрузкой DLL
    void RunConsole(const std::string& code);  // строка Lua из консоли (UTF-8), выполняется с правами server

    // То же, но синхронно и с ответом: результат в JSON ("null", если ничего не вернули).
    // Только из главного потока игры. ok = false — ошибка, тогда в out текст ошибки.
    std::string EvalJson(const std::string& code, bool* ok);

    // Вызов функции api по имени (api_call из api/90_call.lua) с аргументами из JSON-массива — вход для
    // страниц CEF (game.api): исполнять присланный текст как Lua не нужно. Имя уже проверено WebUi по белому
    // списку. Результат — JSON первого значения. Только из главного потока игры; ok = false — ошибка (в out текст).
    std::string CallApiJson(const std::string& name, const std::string& argsJson, bool* ok);

    // ui.rpc (api/83_uirpc.lua): сообщение страницы. kind: "call" — метод, "event" — событие, "reply" — ответ
    // страницы на ui.rpc.call (argJson = {id, ok, v|e}). Зовёт ui.rpc._dispatch; ok = true — результат в JSON,
    // иначе в возврате текст ошибки. Только из главного потока игры.
    std::string RpcDispatch(const std::string& kind, const std::string& name, const std::string& argJson, bool* ok);
    void PrintMods();

    // Сообщение мода из сети (Net::Receiver). Главный поток игры.
    void OnNetMessage(char direction, const std::string& mod, const std::string& event, const std::string& data, int from);

    // Нажатие кнопки, созданной через ui.button (Ui::PressHandler). Главный поток игры.
    void OnUiPress(int element, const std::string& press, int tag);

    // Бинды клиентских скриптов; active — окно игры активно и меню модлоадера закрыто. Каждый кадр.
    void PollInput(bool active);

    // Каждый кадр (не только в партии): зовёт audio._frame(dt) из api/72_audio.lua, если он есть.
    // Нужен для того, что должно жить и в меню: музыка, затухания, события окончания голосов.
    void OnFrame();

    // Для меню модов (главный поток игры).
    enum class ModStatus { Loaded, Error, Disabled };
    struct ModView
    {
        std::string folder, id, name, version, author, description, error;
        std::string sides;       // "client+server" / "client" / "server"
        std::string multiplayer; // "required" / "optional"
        ModStatus status;
    };
    std::vector<ModView> Mods();

    // Моды, которые должны совпадать у всех в сетевой игре: загружены, multiplayer = "required",
    // есть серверная или shared-часть. hash — по содержимому папки мода (кроме web/).
    struct MultiplayerMod { std::string id, version, hash; };
    std::vector<MultiplayerMod> MultiplayerMods();
    // Вкл/выкл мода: сохраняется в modloader/modstate.txt (манифест не меняется), Lua перезагружается.
    void SetModEnabled(const std::string& id, bool enabled);
}

#include "pch.h"
#include "CrashHandler.h"
#include "WebUi.h"
#include "Console.h"
#include "Hooks.h"
#include "JsonLua.h"
#include "LuaHost.h"
#include "ScriptRunner.h"
#include "Ui.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <set>
#include <vector>

#include <windowsx.h>
#include <intrin.h>
#include <gl/GL.h>

// windows.h объявляет GetFirstChild/GetNextSibling макросами, а в CEF это методы классов.
#undef GetFirstChild
#undef GetNextSibling
#undef GetPrevSibling
#undef GetNextWindow

#include "include/cef_app.h"
#include "include/cef_client.h"
#include "include/wrapper/cef_library_loader.h"
#include "include/wrapper/cef_message_router.h"

#pragma comment(lib, "opengl32.lib")

namespace fs = std::filesystem;

namespace
{
    constexpr GLenum kBgra = 0x80E1; // GL_BGRA: CEF отдаёт кадр именно в таком порядке байт

    fs::path GameDir()
    {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        return fs::path(exe).parent_path();
    }

    fs::path CefDir()       { return GameDir() / L"cef"; }
    fs::path SubProcess()   { return GameDir() / L"Cossacks3Cef.exe"; }
    fs::path ModloaderDir() { return GameDir() / L"modloader"; }

    // ---------- состояние ----------

    enum class State { Off, Running, Failed };

    std::atomic<State> g_state{ State::Off };
    std::atomic<bool> g_shutdownRequested{ false };
    HANDLE g_shutdownDone = nullptr;
    // CEF нельзя поднять второй раз в одном процессе: после остановки браузер доступен только
    // после перезапуска игры.
    bool g_spent = false;

    std::mutex g_cmdMutex;
    std::string g_pendingUrl;
    std::vector<std::string> g_pendingEval;
    bool g_pendingOpen = false;
    bool g_pendingClose = false;
    bool g_pendingReload = false;

    // ---------- кадр браузера ----------

    std::mutex g_frameMutex;
    std::vector<uint8_t> g_pixels;
    std::atomic<bool> g_passthrough = false; // режим HUD: прозрачные места пропускают ввод в игру
    std::atomic<bool> g_textFocus = false;   // на странице активно поле ввода (клавиатура — ей)
    std::atomic<bool> g_keyboard = false;    // страница сама попросила клавиатуру (game.keyboard)
    bool g_typedChar = false;                // букву уже отправили сами — WM_CHAR вдогонку пропустить
    int g_frameWidth = 0, g_frameHeight = 0;
    bool g_frameDirty = false;

    GLuint g_texture = 0;
    int g_textureWidth = 0, g_textureHeight = 0;

    // Выпадающие списки <select> CEF рисует отдельным слоем поверх страницы и сообщает,
    // куда его класть. Без этого список раскрывается невидимым.
    std::vector<uint8_t> g_popupPixels;
    int g_popupWidth = 0, g_popupHeight = 0;
    bool g_popupDirty = false;
    bool g_popupVisible = false;
    int g_popupX = 0, g_popupY = 0;
    GLuint g_popupTexture = 0;
    int g_popupTexWidth = 0, g_popupTexHeight = 0;
    int g_viewWidth = 1280, g_viewHeight = 720;

    CefRefPtr<CefBrowser> g_browser;

    // ---------- CEF ----------

    std::atomic<bool> g_reportFrame{ true };
    CefRefPtr<CefMessageRouterBrowserSide> g_router;
    std::atomic<bool> g_pageReady{ false }; // страница догрузилась, в неё можно выполнять код
    DWORD g_cefThread = 0;                  // поток, в котором подняли CEF: только он вправе его дёргать

    // Код, который получает страница: обёртка над cefQuery с промисами.
    constexpr char kBridgeJs[] = R"js(
// Значение JS -> литерал Lua. Строки — в длинных скобках, так экранировать ничего не нужно.
function toLua(v) {
  if (v === null || v === undefined) return 'nil';
  if (typeof v === 'boolean') return v ? 'true' : 'false';
  if (typeof v === 'number') return Number.isFinite(v) ? String(v) : 'nil';
  if (typeof v === 'string') {
    let eq = '';
    // v + ']': строка, оканчивающаяся на ']' (путь состояния gPlayer[0].objbase[5][3]), склеилась бы с закрывающими
    // скобками — '[3]]]' — и закрыла строку раньше времени: код не компилировался.
    while ((v + ']').includes(']' + eq + ']')) eq += '=';
    return '[' + eq + '[' + String.fromCharCode(10) + v + ']' + eq + ']';
  }
  if (Array.isArray(v)) return '{' + v.map(toLua).join(', ') + '}';
  // Ключ таблицы. Обычное имя пишем как есть: name = ..., иначе в скобках.
  // Скобки ОБЯЗАТЕЛЬНО с пробелами: строки идут длинными скобками, и без
  // пробела получалось '[' + '[[key]]' + ']' = '[[[key]]]' — Lua читает начало
  // как длинную строку и спотыкается о лишнюю ']'. Из-за этого ЛЮБАЯ таблица
  // со строковыми ключами, отправленная страницей в game.api, не компилировалась.
  return '{' + Object.entries(v).map(([k, x]) =>
    (/^[A-Za-z_]\w*$/.test(k) ? k : '[ ' + toLua(k) + ' ]') + ' = ' + toLua(x)).join(', ') + '}';
}

window.game = {
  send(request) {
    return new Promise((resolve, reject) => {
      window.cefQuery({
        request: String(request),
        onSuccess: resolve,
        onFailure: (code, message) => reject(new Error(message)),
      });
    });
  },
  // Нажать родную кнопку игры: game.tag('EventMainMenu', 101)
  tag(state, value) { return this.send('tag ' + state + ' ' + value); },
  // Запустить состояние интерфейса игры: game.exec('ShowSettings')
  exec(state) { return this.send('exec ' + state); },
  // Произвольный Lua: game.lua('print(gfx.presets())'). РАЗРЕШЁН ТОЛЬКО встроенным страницам модлоадера
  // (modloader/builtin) в режиме разработчика (dev.txt) — это консоль инспектора. Остальным модлоадер
  // отвечает отказом. Мод, которому нужна логика в Lua, регистрирует метод через ui.rpc (api/83_uirpc.lua).
  lua(code) { return this.send('lua ' + code); },
  // Литерал Lua из значения JS — помощник для game.lua в режиме разработчика.
  toLua,
  log(text) { return this.send('log ' + text); },
  // Библиотека api модлоадера: game.api('saves.list'), game.api('profile.set', 'sndmaster', 0.5).
  // Аргументы уходят JSON-ом (не кодом), вызываются только функции из белого списка (core/WebUi.cpp,
  // kPageApi), ответ возвращается объектом.
  async api(name, ...args) {
    const text = await this.send('api ' + JSON.stringify({ n: String(name), a: args }));
    return JSON.parse(text);
  },
  // Имена файлов в папке рядом со страницей: game.files('../LoadScreen')
  async files(folder) { return JSON.parse(await this.send('files ' + folder)); },
  // Забрать клавиатуру себе или вернуть её игре: game.keyboard(true).
  // В режиме HUD клавиши по умолчанию идут в игру, иначе с открытой панелью
  // нельзя было бы играть. Страница включает захват, когда её поле в фокусе:
  //   addEventListener('focusin',  e => { if (e.target.matches('input,textarea,select')) game.keyboard(true); });
  //   addEventListener('focusout', () => game.keyboard(false));
  keyboard(on) { return this.send('keyboard ' + (on ? '1' : '0')); },
  // Убрать страницу с экрана и вернуть управление игре.
  close() { return this.send('close'); },

  // ui.rpc (api/83_uirpc.lua): методы и события между страницей и Lua мода. По проводу ходят имя и JSON.
  //   const r = await game.rpc('my_mod.getInfo', { id: 5 });   метод, зарегистрированный ui.rpc.handle
  //   game.emit('my_mod.clicked', { x: 1 });                   событие для ui.rpc.on
  //   game.on('my_mod.update', (data) => { ... });             события из ui.rpc.emit
  //   game.expose('my_mod.pageMethod', async (args) => ...);   метод страницы для ui.rpc.call
  async rpc(name, args) {
    const text = await this.send('rpc ' + JSON.stringify({ m: String(name), a: args === undefined ? null : args }));
    return JSON.parse(text);
  },
  emit(name, data) {
    return this.send('emit ' + JSON.stringify({ m: String(name), a: data === undefined ? null : data }));
  },
  on(name, fn) { (this._listeners[name] = this._listeners[name] || []).push(fn); },
  off(name, fn) {
    const list = this._listeners[name];
    if (list) this._listeners[name] = fn ? list.filter((f) => f !== fn) : [];
  },
  expose(name, fn) { this._exposed[name] = fn; },
  _listeners: {},
  _exposed: {},
  // Сюда модлоадер доставляет сообщения Lua (WebUi::PushRpc).
  _rpc(msg) {
    if (msg.t === 'event') {
      for (const fn of (this._listeners[msg.n] || []).slice()) {
        try { fn(msg.d); } catch (e) { console.error('game.on(' + msg.n + ')', e); }
      }
    } else if (msg.t === 'call') {
      const reply = (body) => this.send('rpcreply ' + JSON.stringify(Object.assign({ id: msg.id }, body)));
      Promise.resolve()
        .then(() => {
          const fn = this._exposed[msg.n];
          if (!fn) throw new Error('no such page method: ' + msg.n);
          return fn(msg.d);
        })
        .then((v) => reply({ ok: true, v: v === undefined ? null : v }),
              (e) => reply({ ok: false, e: String((e && e.message) || e) }))
        .catch(() => {});
    }
  },
};
)js";


    // ---------- кому что можно ----------
    //
    // Страница CEF — это чужой код (HTML мода, а то и страница из сети) рядом с игрой. Раньше любая страница с
    // диска могла отправить команду "lua <код>" и исполнить произвольный Lua с полными правами консоли
    // (game.exec, native.*, mem.*, os...). Теперь у страницы есть только то, что ей явно выдано:
    //
    //   Remote  — всё, что не лежит в modloader/builtin, modloader/web или modloader/mods (сеть, чужие папки диска,
    //             about:blank): ничего, кроме log/close/keyboard. Раньше доверялся любой file:// — страница из
    //             Загрузок или с рабочего стола получала те же права, что установленный мод;
    //   Mod     — страница установленного мода (modloader/mods): tag/exec/files, rpc (api/83_uirpc.lua) и
    //             api-функции из kPageApi;
    //   Builtin — страница из modloader/builtin или modloader/web: то же + kBuiltinApi и hub.*; а в режиме
    //             разработчика (dev.txt) ещё и любые api-функции и произвольный Lua (консоль инспектора).
    //
    // Доверие считается по адресу КАДРА, приславшего запрос, а не по главной странице: iframe с чужого
    // адреса внутри локальной страницы получает Remote.
    enum class Trust { Remote, Mod, Builtin };

    std::string PercentDecode(const std::string& s)
    {
        std::string out;
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == '%' && i + 2 < s.size())
            {
                out += static_cast<char>(strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
                i += 2;
            }
            else
                out += s[i];
        }
        return out;
    }

    std::string LowerPath(std::string s)
    {
        for (char& c : s)
        {
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            if (c == '/')
                c = '\\';
        }
        return s;
    }

    bool UnderDir(const std::string& lowPath, const fs::path& dir)
    {
        std::error_code ec;
        std::string root = LowerPath(fs::weakly_canonical(dir, ec).string());
        if (root.empty())
            return false;
        if (root.back() != '\\')
            root += '\\';
        return lowPath.rfind(root, 0) == 0;
    }

    Trust TrustOf(const std::string& url)
    {
        static const std::string prefix = "file:///";
        if (url.rfind(prefix, 0) != 0)
            return Trust::Remote;
        std::string path = url.substr(prefix.size());
        path = path.substr(0, path.find_first_of("?#"));
        std::error_code ec;
        std::string low = LowerPath(fs::weakly_canonical(fs::path(PercentDecode(path)), ec).string());
        if (low.empty())
            return Trust::Remote;
        if (UnderDir(low, ModloaderDir() / L"builtin") || UnderDir(low, ModloaderDir() / L"web"))
            return Trust::Builtin;
        if (UnderDir(low, ModloaderDir() / L"mods"))
            return Trust::Mod;
        return Trust::Remote; // файл на диске вне папок модлоадера — такой же чужой код, как сайт
    }

    // api-функции, которые может звать любая локальная страница: чтение состояния, камера, сохранения,
    // настройки профиля. Ничего, что исполняет код или меняет правила партии (game.*, native.*, mem.*, world.spawn,
    // orders.*, buildings.produce...) — такое мод делает в своём Lua, а странице отдаёт через ui.rpc.
    const char* const kPageApi[] = {
        "profile.get", "profile.all", "profile.set", "profile.save", "options.get", "options.set",
        "saves.list", "saves.load", "saves.replays.list", "saves.replays.load",
        "players.list", "players.me", "players.resources", "map.info", "map.settings",
        "state.get", "state.read", "state.list", "state.type", // только чтение; state.set со страницы нельзя
        "buildings.list", "buildings.selected", "buildings.info", "buildings.canPlace",
        "camera.pos", "camera.gamePos", "camera.target", "camera.position", "camera.moveTo", "camera.stop",
        "camera.follow", "camera.followed", "camera.limits", "camera.getLimits", "camera.height",
        "world.cursor", "world.pos",
        "minimap.isVisible", "minimap.textureSize", "minimap.pos", "minimap.zoom", "minimap.getZoom", "minimap.frustum",
        "minimap.count",
        "bridge.post", // канал страница -> client.lua мода (bridge.poll на стороне Lua)
    };

    // Необратимое для игрока (стирает его файлы) — только встроенным страницам, где такую кнопку делает сам модлоадер.
    // Страница мода получает удаление сохранений через ui.rpc: мод сам решает, что и после какого подтверждения удалять.
    const char* const kBuiltinApi[] = { "saves.delete" };

    // Имя api-функции: идентификаторы через точку. Всё остальное (пробелы, скобки, "..", "[") — отказ.
    bool IsApiName(const std::string& name)
    {
        if (name.empty() || name.size() > 96)
            return false;
        bool segmentStart = true;
        for (char c : name)
        {
            if (c == '.')
            {
                if (segmentStart)
                    return false;
                segmentStart = true;
                continue;
            }
            bool ok = isalnum(static_cast<unsigned char>(c)) || c == '_';
            if (!ok || (segmentStart && isdigit(static_cast<unsigned char>(c))))
                return false;
            segmentStart = false;
        }
        return !segmentStart;
    }

    // Имя метода/события ui.rpc: буквы, цифры, _ . : - до 64 знаков (то же проверяет api/83_uirpc.lua).
    bool IsRpcName(const std::string& name)
    {
        if (name.empty() || name.size() > 64)
            return false;
        for (unsigned char c : name)
            if (!(isalnum(c) && c < 0x80) && c != '_' && c != '.' && c != ':' && c != '-')
                return false;
        return true;
    }

    bool ApiAllowed(const std::string& name, Trust trust)
    {
        if (trust == Trust::Remote || !IsApiName(name))
            return false;
        for (const char* allowed : kPageApi)
            if (name == allowed)
                return true;
        if (trust == Trust::Builtin)
        {
            for (const char* allowed : kBuiltinApi)
                if (name == allowed)
                    return true;
            if (name.rfind("hub.", 0) == 0) // ModHub
                return true;
            if (Console::Dev()) // инспектор: «модуль.функция» любого модуля api
                return true;
        }
        return false;
    }

    // Отказ пишем в лог один раз на (страница, команда): страница в цикле не должна забить журнал.
    void LogDenied(const std::string& url, const std::string& what)
    {
        static std::mutex mutex;
        static std::set<std::string> seen;
        std::lock_guard lock(mutex);
        if (seen.insert(url + "|" + what).second)
            LOG_WARN("[web] denied for page %s: %s (pages get a fixed list of calls — see core/WebUi.cpp; "
                     "for your own logic use ui.rpc)", url.c_str(), what.c_str());
    }

    // "tag EventMainMenu 101" -> ("tag", "EventMainMenu 101")
    std::pair<std::string, std::string> SplitCommand(const std::string& request)
    {
        size_t space = request.find(' ');
        if (space == std::string::npos)
            return { request, {} };
        return { request.substr(0, space), request.substr(space + 1) };
    }

    // Ответ считается в потоке игры, а завершать запрос надо в потоке браузера — переносим через очередь.
    struct Answer
    {
        CefRefPtr<CefMessageRouterBrowserSide::Handler::Callback> callback;
        std::string value;
        bool ok;
    };
    std::mutex g_answerMutex;
    std::vector<Answer> g_answers;

    // "file:///C:/Games/x/page.html" -> "C:' + BS + BS + 'Games' + BS + BS + 'x"
    fs::path PageDirectory(const std::string& url)
    {
        const std::string prefix = "file:///";
        if (url.rfind(prefix, 0) != 0)
            return {};
        std::string path;
        for (size_t i = prefix.size(); i < url.size(); ++i)
        {
            if (url[i] == '%' && i + 2 < url.size())
            {
                path += static_cast<char>(strtol(url.substr(i + 1, 2).c_str(), nullptr, 16));
                i += 2;
            }
            else if (url[i] == '?' || url[i] == '#')
                break;
            else
                path += url[i];
        }
        return fs::path(path).parent_path();
    }

    class Bridge : public CefMessageRouterBrowserSide::Handler
    {
    public:
        bool OnQuery(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int64_t, const CefString& request,
                     bool, CefRefPtr<Callback> callback) override
        {
            auto [cmd, arg] = SplitCommand(request.ToString());
            const std::string frameUrl = frame->GetURL().ToString();
            const Trust trust = TrustOf(frameUrl);

            // Страница из сети (или iframe с чужого адреса) управлять игрой не может.
            if (trust == Trust::Remote && cmd != "log" && cmd != "close" && cmd != "keyboard")
            {
                LogDenied(frameUrl, cmd);
                return callback->Failure(2, cmd + " is only allowed for local pages"), true;
            }

            // Состояния игры трогаем в её потоке, а не в потоке браузера.
            if (cmd == "tag")
            {
                size_t space = arg.rfind(' ');
                if (space == std::string::npos)
                    return callback->Failure(1, "expected: tag <State> <number>"), true;
                std::string state = arg.substr(0, space);
                int value = atoi(arg.c_str() + space + 1);
                ScriptRunner::RunOnGameThread([state, value] { Ui::SendTag(state, value); });
            }
            else if (cmd == "exec")
            {
                std::string state = arg;
                ScriptRunner::RunOnGameThread([state] { Ui::ExecuteState(state); });
            }
            else if (cmd == "api")
            {
                // game.api(name, ...args): имя из белого списка, аргументы — JSON, а не код.
                JsonLua::Json req = JsonLua::ParseSafe(arg, 256 * 1024);
                if (!req.is_object() || !req.contains("n") || !req["n"].is_string() || !req.contains("a"))
                    return callback->Failure(1, "expected: api {\"n\": name, \"a\": [args]}"), true;
                std::string name = req["n"].get<std::string>();
                if (!ApiAllowed(name, trust))
                {
                    LogDenied(frameUrl, "api " + name.substr(0, 60));
                    return callback->Failure(2, "api '" + name.substr(0, 60) + "' is not allowed for this page"), true;
                }
                std::string args = req["a"].dump();
                ScriptRunner::RunOnGameThread([name, args, callback] {
                    bool ok = false;
                    std::string value = LuaHost::CallApiJson(name, args, &ok);
                    std::lock_guard lock(g_answerMutex);
                    g_answers.push_back({ callback, value, ok });
                });
                return true; // ответим, когда игра посчитает
            }
            else if (cmd == "rpc" || cmd == "emit" || cmd == "rpcreply")
            {
                // ui.rpc: странице доступно только то, что мод зарегистрировал в Lua (api/83_uirpc.lua).
                // Из запроса берётся имя и JSON-данные — как код они нигде не исполняются.
                constexpr size_t kMaxRpc = 256 * 1024;
                if (arg.size() > kMaxRpc)
                    return callback->Failure(4, "rpc message is too large (max 256 KB)"), true;
                JsonLua::Json req = JsonLua::ParseSafe(arg, 256 * 1024);
                if (!req.is_object())
                    return callback->Failure(1, "expected a JSON object (valid, at most 32 levels deep)"), true;
                std::string kind, name, payload;
                if (cmd == "rpcreply")
                {
                    kind = "reply";
                    name = "";
                    payload = req.dump();
                }
                else
                {
                    if (!req.contains("m") || !req["m"].is_string())
                        return callback->Failure(1, "expected {\"m\": name, \"a\": data}"), true;
                    name = req["m"].get<std::string>();
                    if (!IsRpcName(name))
                        return callback->Failure(1, "bad rpc name"), true;
                    kind = cmd == "rpc" ? "call" : "event";
                    payload = req.contains("a") ? req["a"].dump() : "null";
                }
                if (cmd == "rpcreply")
                {
                    ScriptRunner::RunOnGameThread([kind, name, payload] {
                        bool ok = false;
                        std::string result = LuaHost::RpcDispatch(kind, name, payload, &ok);
                        if (!ok)
                            LOG_WARN("[web] rpc reply: %s", result.c_str());
                    });
                    callback->Success("ok");
                    return true;
                }
                ScriptRunner::RunOnGameThread([kind, name, payload, callback] {
                    bool ok = false;
                    std::string value = LuaHost::RpcDispatch(kind, name, payload, &ok);
                    if (!ok)
                        LOG_WARN("[web] rpc %s '%s': %s", kind.c_str(), name.c_str(), value.c_str());
                    std::lock_guard lock(g_answerMutex);
                    g_answers.push_back({ callback, ok ? (value.empty() ? "null" : value) : value, ok });
                });
                return true; // ответим, когда Lua посчитает
            }
            else if (cmd == "lua")
            {
                // Произвольный Lua — только встроенным страницам модлоадера и только в режиме разработчика
                // (консоль инспектора). Страницы модов этого не получают: у Lua полные права, и текст, который
                // страница показывает (чат, описание мода, ответ сервера), не должен превращаться в код.
                if (trust != Trust::Builtin || !Console::Dev())
                {
                    LogDenied(frameUrl, "lua " + arg.substr(0, 60));
                    return callback->Failure(2, "arbitrary Lua is not allowed for pages (use game.api with an allowed name, "
                                                "or register a method with ui.rpc)"), true;
                }
                std::string code = arg;
                ScriptRunner::RunOnGameThread([code, callback] {
                    bool ok = false;
                    std::string value = LuaHost::EvalJson(code, &ok);
                    std::lock_guard lock(g_answerMutex);
                    g_answers.push_back({ callback, value, ok });
                });
                return true; // ответим, когда игра посчитает
            }
            else if (cmd == "files")
            {
                // Имена файлов в папке рядом со страницей: каталог она сама прочитать не может.
                std::error_code ec;
                fs::path dir = fs::weakly_canonical(PageDirectory(frame->GetURL().ToString()) / arg, ec);
                std::string gameDir = fs::weakly_canonical(GameDir(), ec).string();
                if (dir.string().rfind(gameDir, 0) != 0) // не выпускаем за пределы папки игры
                    return callback->Failure(5, "path is outside the game folder"), true;

                std::string json = "[";
                for (const auto& entry : fs::directory_iterator(dir, ec))
                {
                    if (!entry.is_regular_file(ec))
                        continue;
                    if (json.size() > 1)
                        json += ',';
                    json += '"';
                    for (char c : entry.path().filename().string())
                    {
                        if (c == '"' || c == '\\')
                            json += '\\';
                        json += c;
                    }
                    json += '"';
                }
                callback->Success(json + "]");
                return true;
            }
            else if (cmd == "close")
            {
                WebUi::RequestClose(); // страница сама убирает себя с экрана
            }
            else if (cmd == "keyboard")
            {
                // Страница берёт клавиатуру себе (или отдаёт обратно игре).
                //
                // В режиме HUD (web.passthrough) клавиши по умолчанию уходят в
                // игру: иначе нельзя было бы играть с открытой панелью. Раньше
                // исключением было только автоопределение поля ввода через
                // OnVirtualKeyboardRequested — оно задумано для сенсорных
                // экранов и при офскрин-отрисовке срабатывает не всегда. Из-за
                // этого в поле на странице попросту не удавалось напечатать.
                //
                // Сама страница знает это наверняка: у неё есть focusin и
                // focusout своих полей. Поэтому решение за ней, а не за
                // догадками движка.
                WebUi::SetKeyboard(arg != "0" && arg != "false");
            }
            else if (cmd == "log")
            {
                LOG_INFO("[36m[web:js][0m %s", arg.c_str());
            }
            else
            {
                return callback->Failure(3, "unknown command: " + cmd), true;
            }

            callback->Success("ok");
            return true;
        }
    };

    Bridge g_bridge;

    class Handler : public CefClient,
                    public CefRenderHandler,
                    public CefLifeSpanHandler,
                    public CefDisplayHandler,
                    public CefLoadHandler,
                    public CefRequestHandler
    {
    public:
        CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
        CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
        CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
        CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
        CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }

        void OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, int status) override
        {
            if (!frame->IsMain())
                return;
            std::string url = frame->GetURL().ToString();
            LOG_INFO("[web] loaded (%d) %s", status, url.c_str());
            frame->ExecuteJavaScript(kBridgeJs, url, 0); // window.game появляется здесь
            g_pageReady = true;
            g_reportFrame = true;
        }

        // Ответы моста приходят из процесса страницы — их разбирает роутер.
        bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                      CefProcessId source, CefRefPtr<CefProcessMessage> message) override
        {
            return g_router && g_router->OnProcessMessageReceived(browser, frame, source, message);
        }

        void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus,
                                       int, const CefString&) override
        {
            if (g_router)
                g_router->OnRenderProcessTerminated(browser);
        }

        void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code,
                         const CefString& text, const CefString& url) override
        {
            if (frame->IsMain())
                LOG_ERROR("[web] load failed (%d %s): %s", code, text.ToString().c_str(),
                          url.ToString().c_str());
        }

        void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override
        {
            rect.Set(0, 0, g_viewWidth, g_viewHeight);
        }

        // CEF сообщает, что фокус попал в поле ввода (или ушёл из него).
        void OnVirtualKeyboardRequested(CefRefPtr<CefBrowser>, TextInputMode mode) override
        {
            g_textFocus = mode != CEF_TEXT_INPUT_MODE_NONE;
        }

        void OnPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList&,
                     const void* buffer, int width, int height) override
        {
            std::lock_guard lock(g_frameMutex);
            size_t bytes = static_cast<size_t>(width) * height * 4;
            if (type == PET_POPUP)
            {
                g_popupPixels.resize(bytes);
                memcpy(g_popupPixels.data(), buffer, bytes);
                g_popupWidth = width;
                g_popupHeight = height;
                g_popupDirty = true;
                return;
            }
            g_pixels.resize(bytes);
            memcpy(g_pixels.data(), buffer, bytes);
            g_frameWidth = width;
            g_frameHeight = height;
            g_frameDirty = true;

            if (g_reportFrame.exchange(false))
            {
                // Кадр приходит как BGRA. Смотрим, не сплошная ли это заливка и не пустой ли он.
                const uint8_t* px = g_pixels.data();
                size_t count = g_pixels.size() / 4, opaque = 0, distinct = 0;
                uint32_t first = count ? reinterpret_cast<const uint32_t*>(px)[0] : 0;
                for (size_t i = 0; i < count; ++i)
                {
                    if (px[i * 4 + 3] != 0)
                        ++opaque;
                    if (reinterpret_cast<const uint32_t*>(px)[i] != first)
                        ++distinct;
                }
                size_t mid = count / 2;
                LOG_DEV("[web] frame %dx%d: first BGRA=%02X %02X %02X %02X, middle BGRA=%02X %02X %02X %02X, "
                         "opaque %zu%%, differing pixels %zu%%",
                         width, height, px[0], px[1], px[2], px[3],
                         px[mid * 4], px[mid * 4 + 1], px[mid * 4 + 2], px[mid * 4 + 3],
                         count ? opaque * 100 / count : 0, count ? distinct * 100 / count : 0);
            }
        }

        void OnPopupShow(CefRefPtr<CefBrowser>, bool show) override
        {
            std::lock_guard lock(g_frameMutex);
            g_popupVisible = show;
            if (!show)
            {
                g_popupPixels.clear();
                g_popupWidth = g_popupHeight = 0;
            }
        }

        void OnPopupSize(CefRefPtr<CefBrowser>, const CefRect& rect) override
        {
            std::lock_guard lock(g_frameMutex);
            g_popupX = rect.x;
            g_popupY = rect.y;
        }

        void OnAfterCreated(CefRefPtr<CefBrowser> browser) override
        {
            g_browser = browser;
            // ВНУТРЕННИЙ фокус браузера — не оконный. Без него страница,
            // отрисованная офскрин, считает, что её никто не смотрит: клик по
            // полю ввода не делает его активным, а клавиши, посланные через
            // SendKeyEvent, уходят в никуда. Именно поэтому в поле на панели
            // не удавалось напечатать ни буквы.
            //
            // Оконный фокус при этом остаётся у игры: невидимое родительское
            // окно браузера возвращает его игре сразу (см. ParentProc).
            browser->GetHost()->SetFocus(true);
            LOG_INFO("[web] browser ready");
        }

        void OnBeforeClose(CefRefPtr<CefBrowser> browser) override
        {
            if (g_router)
                g_router->OnBeforeClose(browser);
            g_browser = nullptr;
            std::lock_guard lock(g_frameMutex);
            g_pixels.clear(); // иначе на экране застынет последний кадр
            g_frameDirty = false;
            g_popupPixels.clear();
            g_popupVisible = false;
        }

        // console.log страницы — в консоль модлоадера
        bool OnConsoleMessage(CefRefPtr<CefBrowser>, cef_log_severity_t, const CefString& message,
                              const CefString& source, int line) override
        {
            std::string where = source.ToString();
            size_t slash = where.find_last_of("/\\");
            if (slash != std::string::npos)
                where = where.substr(slash + 1);
            LOG_INFO("\x1b[36m[web:js]\x1b[0m %s (%s:%d)", message.ToString().c_str(), where.c_str(), line);
            return true;
        }

    private:
        IMPLEMENT_REFCOUNTING(Handler);
    };

    class App : public CefApp, public CefBrowserProcessHandler
    {
    public:
        CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }

        void OnBeforeCommandLineProcessing(const CefString& processType, CefRefPtr<CefCommandLine> cmd) override
        {
            if (!processType.empty())
                return;
            // Софтверная отрисовка: браузер не трогает видеодрайвер игры. Для интерфейса скорости
            // хватает, а совместимость заметно выше — ради неё всё и затевалось.
            cmd->AppendSwitch("disable-gpu");
            cmd->AppendSwitch("disable-gpu-compositing");
            cmd->AppendSwitch("disable-gpu-vsync");
        }

    private:
        IMPLEMENT_REFCOUNTING(App);
    };

    CefRefPtr<Handler> g_handler;
    CefRefPtr<App> g_app;
    CefScopedLibraryLoader* g_loader = nullptr;

    // ---------- запуск ----------

    bool StartCef()
    {
        cef_version_info_t version = {};
        CEF_POPULATE_VERSION_INFO(&version);

        g_loader = new CefScopedLibraryLoader();
        std::wstring dll = (CefDir() / L"libcef.dll").wstring();
        if (!g_loader->LoadInMainAssert(dll.c_str(), nullptr, true, &version))
        {
            LOG_ERROR("[web] libcef.dll failed to load");
            return false;
        }

        std::error_code ec;
        fs::create_directories(ModloaderDir() / L"cefcache", ec);

        CefSettings settings;
        settings.no_sandbox = true;
        settings.windowless_rendering_enabled = true;
        settings.multi_threaded_message_loop = false;
        settings.external_message_pump = false;
        settings.log_severity = LOGSEVERITY_WARNING;
        CefString(&settings.browser_subprocess_path) = SubProcess().wstring();
        CefString(&settings.resources_dir_path) = CefDir().wstring();
        CefString(&settings.locales_dir_path) = (CefDir() / L"locales").wstring();
        CefString(&settings.root_cache_path) = (ModloaderDir() / L"cefcache").wstring();
        CefString(&settings.log_file) = (ModloaderDir() / L"cef.log").wstring();

        CefMainArgs args(GetModuleHandleW(nullptr));
        g_app = new App();
        if (!CefInitialize(args, settings, g_app.get(), nullptr))
        {
            LOG_ERROR("[web] CefInitialize failed — see modloader/cef.log");
            return false;
        }
        CefMessageRouterConfig routerConfig; // в JS это window.cefQuery
        g_router = CefMessageRouterBrowserSide::Create(routerConfig);
        g_router->AddHandler(&g_bridge, false);

        g_cefThread = GetCurrentThreadId();
        LOG_INFO("[web] CEF started (software rendering), thread %lu", g_cefThread);
        return true;
    }

    // Родитель браузера — своё скрытое окно, а не окно игры: игра пересоздаёт окно рендера
    // (при загрузке партии — по нескольку раз), и браузер с уничтоженным родителем роняет CEF.
    // Размер страницы и ввод всё равно берутся из текущего окна игры.
    std::atomic<HWND> g_gameWindow = nullptr; // текущее окно игры (из OnFrame)

    // CEF, получая фокус, ставит клавиатурный фокус на родительское окно браузера. Это окно
    // невидимое: фокус на нём — и нажатия клавиш пропадают для игры. Сразу отдаём фокус игре.
    LRESULT CALLBACK ParentProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_SETFOCUS || msg == WM_ACTIVATE)
        {
            HWND game = g_gameWindow.load();
            if (game && IsWindow(game))
                SetFocus(game);
            return 0;
        }
        if (msg == WM_MOUSEACTIVATE)
            return MA_NOACTIVATE;
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    HWND StableParent()
    {
        static HWND parent = nullptr;
        if (parent && IsWindow(parent))
            return parent;
        WNDCLASSW wc = {};
        wc.lpfnWndProc = ParentProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"Cossacks3ModloaderWebParent";
        RegisterClassW(&wc);
        parent = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1,
                                 nullptr, nullptr, wc.hInstance, nullptr);
        return parent;
    }

    void CreateBrowser(HWND window, const std::string& url)
    {
        RECT rc = {};
        GetClientRect(window, &rc);
        g_viewWidth = (std::max)(16L, rc.right - rc.left);
        g_viewHeight = (std::max)(16L, rc.bottom - rc.top);

        CefWindowInfo info;
        info.SetAsWindowless(StableParent());
        info.shared_texture_enabled = false;

        CefBrowserSettings browser;
        browser.background_color = 0; // прозрачный фон: под страницей видно игру

        g_handler = new Handler();
        CefBrowserHost::CreateBrowser(info, g_handler, url, browser, nullptr, nullptr);
    }

    // ---------- инструменты разработчика ----------

    class DevToolsClient : public CefClient
    {
        IMPLEMENT_REFCOUNTING(DevToolsClient);
    };

    void ShowDevTools()
    {
        if (!g_browser)
            return;
        CefWindowInfo info;
        info.SetAsPopup(nullptr, "Cossacks 3 — DevTools");
        CefBrowserSettings settings;
        g_browser->GetHost()->ShowDevTools(info, new DevToolsClient(), settings, CefPoint());
        LOG_INFO("[web] DevTools opened (F12)");
    }

    // Автоперезагрузка в режиме разработчика: сохранили файл в папке страницы — страница
    // перезагружается сама, без .web reload. Проверка раз в полсекунды по времени изменения.
    void WatchPageFiles()
    {
        static ULONGLONG lastCheck = 0;
        static std::string watchedUrl;
        static fs::file_time_type newest{};
        if (!Console::Dev() || !g_browser || GetTickCount64() - lastCheck < 500)
            return;
        lastCheck = GetTickCount64();

        std::string url = g_browser->GetMainFrame()->GetURL().ToString();
        if (url.rfind("file:///", 0) != 0)
            return;

        std::error_code ec;
        fs::file_time_type latest{};
        for (auto it = fs::recursive_directory_iterator(PageDirectory(url), ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            if (it.depth() > 2)
                it.disable_recursion_pending();
            if (it->is_regular_file(ec))
                latest = (std::max)(latest, it->last_write_time(ec));
        }

        if (url != watchedUrl)
        {
            watchedUrl = url;
            newest = latest;
            return;
        }
        if (latest > newest)
        {
            newest = latest;
            LOG_INFO("[web] page files changed — reloading");
            g_browser->ReloadIgnoreCache();
        }
    }

    // ---------- вывод ----------

    // Общая заливка слоя в текстуру: одинаково для страницы и для выпадающего списка.
    void UploadLayer(const std::vector<uint8_t>& pixels, int width, int height, bool& dirty,
                     GLuint& texture, int& texWidth, int& texHeight)
    {
        if (pixels.empty() || width <= 0 || height <= 0)
            return;
        if (!dirty && texture)
            return;
        dirty = false;

        if (!texture)
        {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
            texWidth = texHeight = 0;
        }
        glBindTexture(GL_TEXTURE_2D, texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (width != texWidth || height != texHeight)
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, kBgra, GL_UNSIGNED_BYTE, pixels.data());
            texWidth = width;
            texHeight = height;
        }
        else
        {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, kBgra, GL_UNSIGNED_BYTE, pixels.data());
        }
    }

    // ---------- остановка ----------

    void ShutdownOnRenderThread()
    {
        if (g_browser)
        {
            g_browser->GetHost()->CloseBrowser(true);
            for (int i = 0; i < 400 && g_browser; ++i) // до ~2 секунд на закрытие вкладки
            {
                CefDoMessageLoopWork();
                Sleep(5);
            }
        }
        if (g_router)
        {
            g_router->RemoveHandler(&g_bridge);
            g_router = nullptr;
        }
        g_handler = nullptr;
        g_app = nullptr;
        if (g_texture)
        {
            glDeleteTextures(1, &g_texture);
            g_texture = 0;
        }
        if (g_popupTexture)
        {
            glDeleteTextures(1, &g_popupTexture);
            g_popupTexture = 0;
        }
        CefShutdown();
        delete g_loader;
        g_loader = nullptr;
        g_state = State::Off;
        g_spent = true;
        LOG_INFO("[web] CEF stopped");
    }

    // ---------- ввод ----------

    uint32_t Modifiers()
    {
        uint32_t m = 0;
        if (GetKeyState(VK_SHIFT) & 0x8000)   m |= EVENTFLAG_SHIFT_DOWN;
        if (GetKeyState(VK_CONTROL) & 0x8000) m |= EVENTFLAG_CONTROL_DOWN;
        if (GetKeyState(VK_MENU) & 0x8000)    m |= EVENTFLAG_ALT_DOWN;
        if (GetKeyState(VK_LBUTTON) & 0x8000) m |= EVENTFLAG_LEFT_MOUSE_BUTTON;
        if (GetKeyState(VK_RBUTTON) & 0x8000) m |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
        return m;
    }
}

bool WebUi::Available()
{
    std::error_code ec;
    return fs::exists(CefDir() / L"libcef.dll", ec) && fs::exists(SubProcess(), ec);
}

bool WebUi::Running()
{
    return g_state.load() == State::Running;
}

bool WebUi::IsOpen()
{
    return g_state.load() == State::Running && g_browser != nullptr;
}

std::string WebUi::Status()
{
    if (!Available())
        return "not installed, expected " + (CefDir() / L"libcef.dll").string();
    switch (g_state.load())
    {
    case State::Running: return g_browser ? "running" : "starting";
    case State::Failed:  return "failed, see modloader/cef.log";
    default:             return g_spent ? "stopped (restart the game to use it again)" : "not started";
    }
}

namespace
{
    // "test" -> file:///C:/.../modloader/web/test.html. Пробелы и скобки в пути игры ломают URL,
    // поэтому кодируем всё, что не буква и не цифра.
    std::string FileUrl(const fs::path& file)
    {
        std::string path = file.generic_string();
        std::string url = "file:///";
        for (unsigned char c : path)
        {
            if (isalnum(c) || strchr("/-_.~:", c))
                url += static_cast<char>(c);
            else
            {
                char hex[4];
                sprintf_s(hex, "%%%02X", c);
                url += hex;
            }
        }
        return url;
    }
}

void WebUi::RequestOpen(const std::string& name)
{
    std::string url = name;
    if (url.find("://") == std::string::npos)
    {
        // Путь к файлу (мод даёт свой) или короткое имя страницы в modloader/web.
        bool absolute = (name.size() > 1 && name[1] == ':') || (!name.empty() && (name[0] == '/' || name[0] == '\\'));
        fs::path file = absolute ? fs::path(name) : ModloaderDir() / L"web" / name;
        if (!file.has_extension())
            file += L".html";
        url = FileUrl(file);
    }
    std::lock_guard lock(g_cmdMutex);
    g_pendingUrl = url;
    g_pendingOpen = true;
    g_pageReady = false;
}

void WebUi::RequestEval(const std::string& javascript)
{
    std::lock_guard lock(g_cmdMutex);
    g_pendingEval.push_back(javascript);
}

bool WebUi::PushRpc(const std::string& json)
{
    if (!IsOpen())
        return false;
    // Данные Lua получает только доверенная страница. Отправка встаёт в очередь и выполняется позже, а за это время
    // страница может смениться (навигация на чужой адрес), поэтому условие едет в самом скрипте: он сверяет адрес
    // страницы (без ?query и #hash) с тем, для которого сообщение предназначалось.
    const std::string url = CurrentUrl();
    if (url.empty() || TrustOf(url) == Trust::Remote)
        return false;
    JsonLua::Json expected = url.substr(0, url.find_first_of("?#"));
    RequestEval("if(location.href.split(/[?#]/)[0]===" + expected.dump(-1, ' ', true) +
                "&&window.game&&window.game._rpc)window.game._rpc(" + json + ");");
    return true;
}

void WebUi::SetKeyboard(bool on)
{
    g_keyboard = on;
}

bool WebUi::Keyboard()
{
    return g_keyboard.load();
}

void WebUi::SetPassthrough(bool on)
{
    g_passthrough = on;
}

bool WebUi::Passthrough()
{
    return g_passthrough.load();
}

std::string WebUi::CurrentUrl()
{
    if (g_state.load() != State::Running || !g_browser)
        return "";
    return g_browser->GetMainFrame()->GetURL().ToString();
}

namespace
{
    // Режим HUD: нарисовано ли что-то страницей в точке окна (альфа пикселя кадра).
    bool PageCovers(int x, int y)
    {
        std::lock_guard lock(g_frameMutex);
        if (g_popupVisible && x >= g_popupX && y >= g_popupY && x < g_popupX + g_popupWidth && y < g_popupY + g_popupHeight)
            return true; // открытый выпадающий список
        if (g_pixels.empty() || x < 0 || y < 0 || x >= g_frameWidth || y >= g_frameHeight)
            return false;
        return g_pixels[(static_cast<size_t>(y) * g_frameWidth + x) * 4 + 3] >= 16; // BGRA, A — четвёртый
    }
}

void WebUi::RequestClose()
{
    g_passthrough = false;
    g_keyboard = false;   // закрыли страницу — клавиатура снова у игры
    std::lock_guard lock(g_cmdMutex);
    g_pendingClose = true;
}

void WebUi::RequestReload()
{
    std::lock_guard lock(g_cmdMutex);
    g_pendingReload = true;
}

void WebUi::OnFrame(HWND window)
{
    g_gameWindow = window;
    CrashHandler::Scope scope("браузер: кадр CEF (сообщения, ввод, ответы страниц)");
    // CEF обязан жить в одном потоке: где подняли, там и качаем сообщения. Во время загрузки карты
    // игра рисует прогресс-бар отдельным потоком, и кадры могут прийти оттуда — это надо видеть.
    static DWORD s_thread = 0;
    DWORD current = GetCurrentThreadId();
    if (current != s_thread)
    {
        if (s_thread != 0)
            LOG_WARN("[web] frames now come from thread %lu instead of %lu", current, s_thread);
        s_thread = current;
    }

    if (g_shutdownRequested.load())
    {
        if (g_state.load() == State::Running)
            ShutdownOnRenderThread();
        g_shutdownRequested = false;
        if (g_shutdownDone)
            SetEvent(g_shutdownDone);
        return;
    }

    std::string url;
    std::vector<std::string> eval;
    bool open = false, close = false, reload = false;
    {
        std::lock_guard lock(g_cmdMutex);
        url.swap(g_pendingUrl);
        if (g_pageReady.load())
            eval.swap(g_pendingEval);
        open = g_pendingOpen;     g_pendingOpen = false;
        close = g_pendingClose;   g_pendingClose = false;
        reload = g_pendingReload; g_pendingReload = false;
    }

    // Закрыть и тут же открыть — значит открыть. Иначе страница, попросившая себя закрыть,
    // отменяет загрузку той, которую игра запросила следом (ERR_ABORTED).
    if (open)
        close = false;

    if (open && g_state.load() == State::Off)
    {
        open = false;
        if (g_spent)
            LOG_WARN("[web] CEF was already stopped in this process — restart the game");
        else if (!Available())
            LOG_ERROR("[web] CEF is not installed: %s", CefDir().string().c_str());
        else if (StartCef())
        {
            g_state = State::Running;
            LOG_INFO("[web] opening %s", url.c_str());
            CreateBrowser(window, url.empty() ? "about:blank" : url);
        }
        else
            g_state = State::Failed;
    }

    if (g_state.load() != State::Running)
        return;

    if (!IsWindow(window))
        return;

    // Весь CEF обязан жить в одном потоке (g_cefThread — где отработал StartCef):
    // CreateBrowser/LoadURL/Reload/CloseBrowser/JS-вызовы с чужого потока — UB
    // внутри libcef. Во время загрузки карты кадры transiently идут с чужого
    // потока — их пропускаем (держим последний кадр), работу продолжает свой.
    if (current != g_cefThread)
    {
        static DWORD lastWarn = 0; // 4 байта: чтение/запись атомарны на x86
        DWORD now = GetTickCount();
        if (now - lastWarn > 5000)
        {
            lastWarn = now;
            LOG_WARN("[web] frame on foreign thread %lu (cef lives on %lu) — CEF calls skipped",
                     current, g_cefThread);
        }
        return;
    }

    if (!g_browser && open) // вкладку закрывали, а CEF остался поднятым — открываем заново
    {
        LOG_INFO("[web] opening %s", url.c_str());
        CreateBrowser(window, url);
        return;
    }

    if (g_browser)
    {
        if (open && !url.empty())
        {
            LOG_INFO("[web] opening %s", url.c_str());
            g_browser->GetMainFrame()->LoadURL(url);
        }
        if (reload)
            g_browser->ReloadIgnoreCache();
        for (const std::string& code : eval)
            g_browser->GetMainFrame()->ExecuteJavaScript(code, g_browser->GetMainFrame()->GetURL(), 0);
        if (close)
            g_browser->GetHost()->CloseBrowser(false);

        // Разрешение могли поменять — браузер должен перерисоваться под новый размер.
        RECT rc = {};
        GetClientRect(window, &rc);
        int w = (std::max)(16L, rc.right - rc.left);
        int h = (std::max)(16L, rc.bottom - rc.top);
        if (w != g_viewWidth || h != g_viewHeight)
        {
            g_viewWidth = w;
            g_viewHeight = h;
            g_browser->GetHost()->WasResized();
        }
    }

    // Ответы на запросы страницы, посчитанные в потоке игры.
    std::vector<Answer> answers;
    {
        std::lock_guard lock(g_answerMutex);
        answers.swap(g_answers);
    }
    for (const Answer& a : answers)
    {
        if (a.ok)
            a.callback->Success(a.value);
        else
            a.callback->Failure(4, a.value);
    }

    WatchPageFiles();

    // CefDoMessageLoopWork крутит свой цикл Windows-сообщений и забирает из очереди потока всё
    // подряд — в том числе клавиши и мышь, адресованные игре, мимо её обработчика клавиатуры
    // (Delphi). Из-за этого в полях ввода игры терялась часть нажатий. Пока в очереди ждёт ввод,
    // браузер не качаем: игра заберёт его своим циклом, а CEF доработает на следующем кадре.
    // Если открыта наша страница и ввод идёт ей, это не мешает: его доставляем мы сами (OnWndProc).
    if (GetCurrentThreadId() == g_cefThread && !(HIWORD(GetQueueStatus(QS_INPUT)) & QS_INPUT))
        CefDoMessageLoopWork();
}

bool WebUi::HasFrame()
{
    if (g_state.load() != State::Running || !g_browser)
        return false;
    std::lock_guard lock(g_frameMutex);
    return !g_pixels.empty();
}

void WebUi::OnContextLost()
{
    std::lock_guard lock(g_frameMutex);
    g_texture = g_popupTexture = 0; // удалять нечего: они принадлежали старому контексту
    g_frameDirty = g_popupDirty = true;
}

unsigned int WebUi::Present(int* width, int* height)
{
    if (!HasFrame())
        return 0;
    std::lock_guard lock(g_frameMutex);
    UploadLayer(g_pixels, g_frameWidth, g_frameHeight, g_frameDirty, g_texture, g_textureWidth, g_textureHeight);
    if (width)  *width = g_textureWidth;
    if (height) *height = g_textureHeight;
    return g_texture;
}

unsigned int WebUi::PresentPopup(int* x, int* y, int* width, int* height)
{
    if (g_state.load() != State::Running || !g_browser)
        return 0;
    std::lock_guard lock(g_frameMutex);
    if (!g_popupVisible || g_popupPixels.empty())
        return 0;
    UploadLayer(g_popupPixels, g_popupWidth, g_popupHeight, g_popupDirty,
                g_popupTexture, g_popupTexWidth, g_popupTexHeight);
    if (x)      *x = g_popupX;
    if (y)      *y = g_popupY;
    if (width)  *width = g_popupTexWidth;
    if (height) *height = g_popupTexHeight;
    return g_popupTexture;
}

bool WebUi::OnWndProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_state.load() != State::Running || !g_browser)
        return false;
    CefRefPtr<CefBrowserHost> host = g_browser->GetHost();

    CefMouseEvent mouse;
    mouse.modifiers = Modifiers();

    // Delphi (VCL) перед обычной доставкой клавиши шлёт ЕЁ КОПИЮ активному элементу формы: CN_BASE ($BC00) + WM_KEYDOWN /
    // WM_KEYUP / WM_CHAR / WM_SYSKEYDOWN / WM_SYSKEYUP / WM_SYSCHAR = $BD00, $BD01, $BD02, $BD04, $BD05, $BD06
    // (TApplication.IsKeyMsg -> Control.Perform(CN_KEYDOWN...)). Форма игры разбирает горячие клавиши именно там, поэтому
    // одного съедания WM_KEYDOWN мало: цифры выбирали группы, а буквы включали команды, пока в поле страницы шёл ввод.
    // Ответ 0 = «не обработано»: тогда VCL пойдёт дальше обычным путём (TranslateMessage/DispatchMessage), и до нашего
    // перехвата дойдёт настоящий WM_KEYDOWN.
    if (msg >= 0xBD00 && msg <= 0xBD06 && msg != 0xBD03 && (!g_passthrough || g_textFocus || g_keyboard))
        return true;

    // HUD: над прозрачным местом ввод уходит в игру. Движение мыши странице всё равно
    // показываем (иначе подсветка кнопок «залипнет»), но игре его тоже отдаём.
    if (g_passthrough)
    {
        bool mouseMsg = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_SETCURSOR;
        bool keyMsg = msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR || msg == WM_SYSKEYDOWN ||
                      msg == WM_SYSKEYUP || msg == WM_SYSCHAR;
        // Клавиши отдаём странице, если она их попросила (game.keyboard) либо
        // CEF сам сообщил про поле ввода. Иначе они принадлежат игре.
        if (keyMsg && !g_textFocus && !g_keyboard)
            return false;
        if (mouseMsg)
        {
            POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (msg == WM_MOUSEWHEEL || msg == WM_SETCURSOR)
            {
                GetCursorPos(&p);
                ScreenToClient(window, &p);
            }
            if (!PageCovers(p.x, p.y))
            {
                if (msg == WM_MOUSEMOVE)
                {
                    mouse.x = p.x;
                    mouse.y = p.y;
                    host->SendMouseMoveEvent(mouse, false);
                }
                return false;
            }
        }
    }

    switch (msg)
    {
    case WM_MOUSEMOVE:
        mouse.x = GET_X_LPARAM(lp);
        mouse.y = GET_Y_LPARAM(lp);
        host->SendMouseMoveEvent(mouse, false);
        return true;

    case WM_LBUTTONDOWN: case WM_LBUTTONUP:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP:
    {
        mouse.x = GET_X_LPARAM(lp);
        mouse.y = GET_Y_LPARAM(lp);
        bool up = (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP);
        CefBrowserHost::MouseButtonType button =
            (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? MBT_LEFT :
            (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? MBT_RIGHT : MBT_MIDDLE;
        host->SendMouseClickEvent(mouse, button, up, 1);
        return true;
    }

    case WM_MOUSEWHEEL:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(window, &p); // у колеса координаты экранные, в отличие от остальных
        mouse.x = p.x;
        mouse.y = p.y;
        host->SendMouseWheelEvent(mouse, 0, GET_WHEEL_DELTA_WPARAM(wp));
        return true;
    }

    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
    case WM_CHAR: case WM_SYSCHAR:
    {
        // F12 в режиме разработчика — инструменты Chromium отдельным окном (ошибки JS, вёрстка, сеть).
        if (msg == WM_KEYDOWN && wp == VK_F12 && Console::Dev())
        {
            ShowDevTools();
            return true;
        }
        CefKeyEvent key;
        key.windows_key_code = static_cast<int>(wp);
        key.native_key_code = static_cast<int>(lp);
        key.is_system_key = (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP || msg == WM_SYSCHAR);
        key.modifiers = Modifiers();
        if (msg == WM_CHAR || msg == WM_SYSCHAR)
        {
            // Букву мы уже сделали сами (см. ниже) — эта пришла вдогонку, второй
            // раз печатать её не надо.
            if (g_typedChar)
            {
                g_typedChar = false;
                return true;
            }
            key.type = KEYEVENT_CHAR;
        }
        else if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)
            key.type = KEYEVENT_RAWKEYDOWN;
        else
            key.type = KEYEVENT_KEYUP;
        host->SendKeyEvent(key);

        // Букву для страницы делаем сами.
        //
        // ЗАЧЕМ. До нас доходит WM_KEYDOWN, а WM_CHAR — нет: в логе игры видно
        // "3s: 7 key(s), 0 char(s)". Обычно WM_CHAR рождает TranslateMessage в
        // цикле сообщений, но игра написана на Delphi, и её TApplication
        // разбирает клавиши своим путём (IsKeyMsg), мимо оконной процедуры.
        // Поэтому в поле на странице не появлялось ни буквы, хотя нажатия
        // до неё доходили и даже отбирались у игры.
        //
        // ToUnicodeEx переводит нажатие в символ по ТЕКУЩЕЙ раскладке, так что
        // русская и английская работают одинаково и разбирать их самим не надо.
        if (key.type == KEYEVENT_RAWKEYDOWN)
        {
            BYTE state[256] = {};
            if (GetKeyboardState(state))
            {
                wchar_t chars[8] = {};
                UINT scan = (static_cast<UINT>(lp) >> 16) & 0xFF;
                int n = ToUnicodeEx(static_cast<UINT>(wp), scan, state, chars,
                                    static_cast<int>(std::size(chars)), 0, GetKeyboardLayout(0));
                for (int i = 0; i < n; ++i)
                {
                    // Управляющие символы страница получает как клавиши, а не
                    // как текст; исключения — табуляция, ввод и забой.
                    if (chars[i] < 0x20 && chars[i] != 0x09 && chars[i] != 0x0D && chars[i] != 0x08)
                        continue;
                    CefKeyEvent ch = key;
                    ch.type = KEYEVENT_CHAR;
                    ch.windows_key_code = chars[i];
                    ch.character = chars[i];
                    ch.unmodified_character = chars[i];
                    host->SendKeyEvent(ch);
                    g_typedChar = true;
                }
            }
        }
        return true;
    }

    case WM_SETCURSOR:
        return true;

    default:
        return false;
    }
}

void WebUi::Shutdown()
{
    if (g_state.load() != State::Running)
        return;

    // CefShutdown обязан отработать в том же потоке, что и CefInitialize, — в потоке рендера.
    g_shutdownDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_shutdownRequested = true;
    if (WaitForSingleObject(g_shutdownDone, 8000) == WAIT_TIMEOUT)
        LOG_WARN("[web] the game is not rendering — CEF was left running");
    CloseHandle(g_shutdownDone);
    g_shutdownDone = nullptr;
}

// ---------- опрос клавиатуры игрой ----------
namespace
{
    using GetAsyncKeyState_t = SHORT(WINAPI*)(int);
    using GetKeyState_t = SHORT(WINAPI*)(int);
    using GetKeyboardState_t = BOOL(WINAPI*)(PBYTE);
    GetAsyncKeyState_t oGetAsyncKeyState = nullptr;
    GetKeyState_t oGetKeyState = nullptr;
    GetKeyboardState_t oGetKeyboardState = nullptr;

    // Мышь (1, 2, 4, 5, 6) не трогаем: клик по панели инспектора и так решает страница, а игре кнопки нужны.
    bool IsMouseVk(int vk)
    {
        return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
    }

    // Клавиатура у страницы: она сама попросила (game.keyboard) или CEF сказал, что в фокусе поле ввода.
    bool PageHoldsKeyboard()
    {
        return g_state.load() == State::Running && (g_keyboard.load() || g_textFocus.load());
    }

    // Вызывает ли эту функцию код самой игры (exe), а не мы, CEF или система.
    bool CalledByGame(void* returnAddress)
    {
        static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        static const uintptr_t size = [] {
            auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            return static_cast<uintptr_t>(nt->OptionalHeader.SizeOfImage);
        }();
        uintptr_t a = reinterpret_cast<uintptr_t>(returnAddress);
        return a >= base && a < base + size;
    }

    SHORT WINAPI hkGetAsyncKeyState(int vk)
    {
        Hooks::InFlight inFlight;
        SHORT r = oGetAsyncKeyState(vk);
        if (r && !IsMouseVk(vk) && PageHoldsKeyboard() && CalledByGame(_ReturnAddress()))
            return 0;
        return r;
    }

    SHORT WINAPI hkGetKeyState(int vk)
    {
        Hooks::InFlight inFlight;
        SHORT r = oGetKeyState(vk);
        if (r && !IsMouseVk(vk) && PageHoldsKeyboard() && CalledByGame(_ReturnAddress()))
            return 0;
        return r;
    }

    BOOL WINAPI hkGetKeyboardState(PBYTE state)
    {
        Hooks::InFlight inFlight;
        BOOL ok = oGetKeyboardState(state);
        if (ok && state && PageHoldsKeyboard() && CalledByGame(_ReturnAddress()))
            for (int vk = 0; vk < 256; ++vk)
                if (!IsMouseVk(vk))
                    state[vk] = 0;
        return ok;
    }
}

bool WebUi::InstallKeyHooks()
{
    bool ok = Hooks::CreateApi(L"user32.dll", "GetAsyncKeyState", &hkGetAsyncKeyState, &oGetAsyncKeyState);
    ok &= Hooks::CreateApi(L"user32.dll", "GetKeyState", &hkGetKeyState, &oGetKeyState);
    ok &= Hooks::CreateApi(L"user32.dll", "GetKeyboardState", &hkGetKeyboardState, &oGetKeyboardState);
    return ok;
}

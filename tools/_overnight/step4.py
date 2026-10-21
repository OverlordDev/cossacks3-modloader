import sys, os, shutil
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
root = os.path.join(os.path.dirname(__file__), '..', '..')
os.chdir(os.path.join(root, 'Modloader For Cossacks 3', 'core'))

# бэкапы
b = os.path.join(root, 'tools', '_overnight', 'step4', 'core')
os.makedirs(b, exist_ok=True)
for f in ('WebUi.cpp', 'WebUi.h', 'LuaHost.cpp', 'LuaHost.h'):
    shutil.copy(f, os.path.join(b, f))

# ---------------- WebUi.h ----------------
patch('WebUi.h', '''    void RequestClose();
    void RequestReload();
''', '''    void RequestClose();
    void RequestReload();

    // ui.rpc (api/83_uirpc.lua): послать странице сообщение Lua -> страница. json — объект
    // {"t":"event"|"call","n":имя,"d":данные,"id":номер}; страница получает его в game._rpc. Выполняется как
    // обычный RequestEval, но без запуска произвольного текста: json собран модлоадером (nlohmann, все не-ASCII
    // экранированы), имя и данные туда попадают только как значения. false — страницы нет на экране.
    bool PushRpc(const std::string& json);
''')

# ---------------- WebUi.cpp ----------------
patch('WebUi.cpp', '''void WebUi::SetKeyboard(bool on)
{''', '''bool WebUi::PushRpc(const std::string& json)
{
    if (!IsOpen())
        return false;
    RequestEval("window.game&&window.game._rpc&&window.game._rpc(" + json + ");");
    return true;
}

void WebUi::SetKeyboard(bool on)
{''')

# JS: методы страницы
patch('WebUi.cpp', '''  // Убрать страницу с экрана и вернуть управление игре.
  close() { return this.send('close'); },
};''', '''  // Убрать страницу с экрана и вернуть управление игре.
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
};''')

# C++: команды rpc / emit / rpcreply
patch('WebUi.cpp', '''            else if (cmd == "lua")
            {
                // Произвольный Lua''', '''            else if (cmd == "rpc" || cmd == "emit" || cmd == "rpcreply")
            {
                // ui.rpc: странице доступно только то, что мод зарегистрировал в Lua (api/83_uirpc.lua).
                // Из запроса берётся имя и JSON-данные — как код они нигде не исполняются.
                constexpr size_t kMaxRpc = 256 * 1024;
                if (arg.size() > kMaxRpc)
                    return callback->Failure(4, "rpc message is too large (max 256 KB)"), true;
                JsonLua::Json req = JsonLua::Json::parse(arg, nullptr, false);
                if (!req.is_object())
                    return callback->Failure(1, "expected a JSON object"), true;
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
                        return callback->Failure(1, "expected {\\"m\\": name, \\"a\\": data}"), true;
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
                // Произвольный Lua''')

# проверка имени
patch('WebUi.cpp', '''    bool ApiAllowed(const std::string& name, Trust trust)''', '''    // Имя метода/события ui.rpc: буквы, цифры, _ . : - до 64 знаков (то же проверяет api/83_uirpc.lua).
    bool IsRpcName(const std::string& name)
    {
        if (name.empty() || name.size() > 64)
            return false;
        for (unsigned char c : name)
            if (!(isalnum(c) && c < 0x80) && c != '_' && c != '.' && c != ':' && c != '-')
                return false;
        return true;
    }

    bool ApiAllowed(const std::string& name, Trust trust)''')

# ---------------- LuaHost ----------------
patch('LuaHost.h', '''    std::string CallApiJson(const std::string& name, const std::string& argsJson, bool* ok);
''', '''    std::string CallApiJson(const std::string& name, const std::string& argsJson, bool* ok);

    // ui.rpc (api/83_uirpc.lua): сообщение страницы. kind: "call" — метод, "event" — событие, "reply" — ответ
    // страницы на ui.rpc.call (argJson = {id, ok, v|e}). Зовёт ui.rpc._dispatch; ok = true — результат в JSON,
    // иначе в возврате текст ошибки. Только из главного потока игры.
    std::string RpcDispatch(const std::string& kind, const std::string& name, const std::string& argJson, bool* ok);
''')

patch('LuaHost.cpp', '''void LuaHost::RunConsole(const std::string& code)
{''', '''std::string LuaHost::RpcDispatch(const std::string& kind, const std::string& name, const std::string& argJson, bool* ok)
{
    if (ok)
        *ok = false;
    if (!L)
        return "lua is not started";
    JsonLua::Json arg = JsonLua::Json::parse(argJson.empty() ? "null" : argJson, nullptr, false);
    if (arg.is_discarded())
        return "payload is not valid JSON";

    // ui.rpc живёт в клиентской таблице ui: консольное окружение держит ту же таблицу (см. Start).
    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, g_console.env[Server].envRef);
    lua_getfield(L, -1, "ui");
    lua_remove(L, -2);
    if (lua_istable(L, -1))
    {
        lua_getfield(L, -1, "rpc");
        lua_remove(L, -2);
    }
    if (!lua_istable(L, -1))
    {
        lua_settop(L, top);
        return "ui.rpc is not available";
    }
    lua_getfield(L, -1, "_dispatch");
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1))
    {
        lua_settop(L, top);
        return "ui.rpc._dispatch is not available";
    }
    lua_pushlstring(L, kind.data(), kind.size());
    lua_pushlstring(L, name.data(), name.size());
    JsonLua::ToLua(L, arg);
    if (!Call(3, 2, "web"))
    {
        lua_settop(L, top);
        return "error in ui.rpc, see the log";
    }
    bool success = lua_toboolean(L, -2) != 0;
    std::string out;
    if (success)
        ToJson(L, -1, out, 0);
    else
        out = lua_tostring(L, -1) ? lua_tostring(L, -1) : "rpc failed";
    lua_settop(L, top);
    if (ok)
        *ok = success;
    return out;
}

void LuaHost::RunConsole(const std::string& code)
{''')

patch('LuaHost.cpp', '''    int l_gameIsAuthority(lua_State* L)''', '''    // ui._rpcPush(kind, name, data [, id]) -> bool. Внутренний вызов api/83_uirpc.lua: сообщение Lua -> страница.
    // kind "event" | "call". Данные становятся JSON (функции -> null), в страницу идёт готовый литерал.
    int l_uiRpcPush(lua_State* L)
    {
        std::string kind = luaL_checkstring(L, 1);
        std::string name = luaL_checkstring(L, 2);
        if (kind != "event" && kind != "call")
            return luaL_error(L, "ui.rpc: bad message kind '%s'", kind.c_str());
        JsonLua::Json msg = JsonLua::Json::object();
        msg["t"] = kind;
        msg["n"] = name; // имя проверено api/83_uirpc.lua: только ASCII
        if (!lua_isnoneornil(L, 3))
            msg["d"] = JsonLua::FromLua(L, 3);
        if (lua_isstring(L, 4))
            msg["id"] = std::string(lua_tostring(L, 4));
        // ensure_ascii: всё не-ASCII становится \\uXXXX, а строка JSON — корректным выражением JavaScript.
        std::string text = msg.dump(-1, ' ', true, JsonLua::Json::error_handler_t::replace);
        constexpr size_t kMaxRpc = 256 * 1024;
        if (text.size() > kMaxRpc)
            return luaL_error(L, "ui.rpc: message is too large (%d bytes, max 256 KB)", static_cast<int>(text.size()));
        lua_pushboolean(L, WebUi::PushRpc(text));
        return 1;
    }

    int l_gameIsAuthority(lua_State* L)''')
patch('LuaHost.cpp', '''            SetPlain("sendTag", l_uiSendTag);
''', '''            SetPlain("sendTag", l_uiSendTag);
            SetPlain("_rpcPush", l_uiRpcPush);
''')
print('ok')

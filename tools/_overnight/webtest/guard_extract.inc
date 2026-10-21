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


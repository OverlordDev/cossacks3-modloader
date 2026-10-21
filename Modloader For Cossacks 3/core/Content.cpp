#include "pch.h"
#include "Content.h"
#include "Console.h"
#include "GameApi.h"
#include "Hooks.h"
#include "ModelConvert.h"
#include "NativeCall.h"
#include "Text.h"

// Lua собран как C++ — заголовки без extern "C" (как в LuaHost.cpp).
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
    // ---------- описания ----------

    using Names = std::map<std::string, std::string>; // язык ("ru", "en", "*") -> текст (UTF-8)

    struct NationDef
    {
        std::string mod, sid, from;
        Names name;
        std::vector<std::string> remove;               // юниты шаблона, которых у нации нет
        std::vector<std::pair<std::string, int>> resources; // прибавка к стартовым ресурсам
        int id = -1;
    };

    // unit { ..., model = { file = "models/x.glb", playercolor = true, scale = 1, texture_size = 512, image = "..." } }
    struct UnitModel
    {
        std::string file, image; // внутри мода
        bool playerColor = false;
        bool directFrames = false; // frames = "direct": обычный кватернион кадров (аварийный переключатель)
        double rotate = 0;         // rotate = градусы: повернуть модель вокруг вертикали (лицо не по -Y)
        bool keepChildren = false; // оставить присоединённые части родителя (лошадь, колёса) — по умолчанию гасим
        double scale = 1.0;
        unsigned maxTexture = 0; // 0 — 512 (у юнитов игры 512x512)
        // Клипы персонажа из чужих анимаций (см. ModelConvert::AnimOptions и CHARACTERS.md):
        std::vector<std::pair<std::string, std::string>> clips; // clips = { walk = "Running" }: роль игры -> анимация файла
        struct ExtraFile { std::string clip, file, animation; };
        std::vector<ExtraFile> animations;                      // animations = { walk = "models/walk.glb" }: анимации из других .glb
        bool guessClips = true; // guess_clips: роль угадывается по имени анимации
        bool inPlace = true;    // in_place: убрать из ходьбы/бега/покоя запечённое движение вперёд
        bool fallDeath = true;  // fall_death: нет клипа смерти — падение назад
    };

    struct UnitDef
    {
        bool dropChildren = false; // выставляет генерация: у родителя есть присоединённые части, а у юнита своя модель
        UnitModel model;
        std::filesystem::path modDir;
        std::string mod, sid, from;
        std::vector<std::string> nations;
        int cellX = -1, cellY = -1;
        std::string actor, mesh, material, animations, icon;
        std::vector<std::pair<std::string, std::string>> base, prop; // поле -> литерал Pascal
        Names name, description;
    };

    std::vector<NationDef> g_nations;
    std::vector<UnitDef> g_units;

    struct BattleDef
    {
        std::string mod, sid, from, map; // map — путь к .map внутри папки мода
        std::filesystem::path modDir;
        int maxPlayers = 0;
        Names name, description;
    };
    std::vector<BattleDef> g_battles;

    // model { file = "models/house.glb", osm = "data/actors/...", texture = "data/materials/....dds" }
    struct ModelDef
    {
        std::string mod, file, osm, texture, image; // file/image — внутри мода; osm/texture — пути в игре
        std::filesystem::path modDir;
        bool playerColor = false;
        unsigned maxTexture = 0; // предел стороны текстуры модели (0 — по умолчанию)
        bool family = true;      // прятать части здания, которых нет в .glb
        bool directFrames = false; // frames = "direct" — см. ModelConvert::SetDirectFrames
        double rotate = 0;         // rotate — см. ModelConvert::SetYaw
    };
    std::vector<ModelDef> g_models;

    // ---------- локализация ----------

    std::mutex g_locMutex;
    std::map<std::string, Names> g_locText;       // ключ (нижний регистр) -> тексты по языкам
    std::map<std::string, std::string> g_locAlias; // sid нового типа -> sid родителя (для названий и подсказок)
    std::map<std::string, GameApi::DelphiString> g_locCache; // готовые строки для движка

    std::string Lower(std::string s)
    {
        for (char& c : s)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return s;
    }

    bool ValidSid(const std::string& s)
    {
        return !s.empty() && s.size() <= 32 && std::all_of(s.begin(), s.end(), [](unsigned char c) {
            return islower(c) || isdigit(c) || c == '_';
        });
    }

    // ---------- чтение content.lua ----------

    std::string FieldString(lua_State* L, int t, const char* name)
    {
        lua_getfield(L, t, name);
        std::string v = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        return v;
    }

    std::vector<std::string> FieldList(lua_State* L, int t, const char* name)
    {
        std::vector<std::string> out;
        lua_getfield(L, t, name);
        if (lua_type(L, -1) == LUA_TSTRING)
            out.push_back(lua_tostring(L, -1));
        else if (lua_istable(L, -1))
            for (lua_Integer i = 1; lua_rawgeti(L, -1, i) == LUA_TSTRING; ++i)
            {
                out.push_back(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        lua_pop(L, lua_istable(L, -1) ? 2 : 1);
        return out;
    }

    Names FieldNames(lua_State* L, int t, const char* name)
    {
        Names out;
        lua_getfield(L, t, name);
        if (lua_type(L, -1) == LUA_TSTRING)
            out["*"] = lua_tostring(L, -1);
        else if (lua_istable(L, -1))
        {
            lua_pushnil(L);
            while (lua_next(L, -2))
            {
                if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING)
                    out[Lower(lua_tostring(L, -2))] = lua_tostring(L, -1);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        return out;
    }

    // Значение Lua -> литерал Pascal. Пусто — тип не подходит.
    std::string PascalLiteral(lua_State* L, int idx)
    {
        switch (lua_type(L, idx))
        {
        case LUA_TBOOLEAN:
            return lua_toboolean(L, idx) ? "True" : "False";
        case LUA_TNUMBER:
            if (lua_isinteger(L, idx))
                return std::to_string(lua_tointeger(L, idx));
            else
            {
                char buf[64];
                snprintf(buf, sizeof(buf), "%.9g", lua_tonumber(L, idx));
                std::string s = buf;
                return s.find_first_of(".e") == std::string::npos ? s + ".0" : s;
            }
        case LUA_TSTRING:
        {
            std::string s = "'";
            for (char c : Text::Utf8ToAnsi(lua_tostring(L, idx)))
                s += c == '\'' ? std::string("''") : std::string(1, c);
            return s + "'";
        }
        default:
            return {};
        }
    }

    bool ValidFieldPath(const std::string& p)
    {
        return !p.empty() && std::all_of(p.begin(), p.end(), [](unsigned char c) {
            return isalnum(c) || c == '_' || c == '.' || c == '[' || c == ']';
        });
    }

    std::vector<std::pair<std::string, std::string>> FieldAssignments(lua_State* L, int t, const char* name, const std::string& who)
    {
        std::vector<std::pair<std::string, std::string>> out;
        lua_getfield(L, t, name);
        if (lua_istable(L, -1))
        {
            lua_pushnil(L);
            while (lua_next(L, -2))
            {
                std::string key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "";
                std::string value = PascalLiteral(L, -1);
                if (!ValidFieldPath(key) || value.empty())
                    LOG_WARN("[content] %s: %s.%s — bad field or value, skipped", who.c_str(), name, key.c_str());
                else
                    out.push_back({ key, value });
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        std::sort(out.begin(), out.end()); // порядок не зависит от обхода таблицы
        return out;
    }

    int l_collect(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_getfield(L, LUA_REGISTRYINDEX, "ml_defs");
        lua_pushvalue(L, lua_upvalueindex(1)); // вид: "unit" / "nation"
        lua_setfield(L, 1, "__kind");
        lua_pushvalue(L, 1);
        lua_rawseti(L, -2, static_cast<lua_Integer>(lua_rawlen(L, -2)) + 1);
        lua_pop(L, 1);
        return 0;
    }

    void ReadModContent(const Content::ModDir& mod)
    {
        fs::path file = mod.dir / L"content.lua";
        std::error_code ec;
        if (!fs::is_regular_file(file, ec))
            return;
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        std::string code = ss.str();

        lua_State* L = luaL_newstate();
        for (auto [name, fn] : { std::pair{ LUA_GNAME, luaopen_base }, std::pair{ LUA_STRLIBNAME, luaopen_string },
                                 std::pair{ LUA_TABLIBNAME, luaopen_table }, std::pair{ LUA_MATHLIBNAME, luaopen_math } })
        {
            luaL_requiref(L, name, fn, 1);
            lua_pop(L, 1);
        }
        // Описание — только данные: без файлов, загрузки кода и окружения.
        for (const char* banned : { "dofile", "loadfile", "load", "require", "collectgarbage" })
        {
            lua_pushnil(L);
            lua_setglobal(L, banned);
        }
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "ml_defs");
        for (const char* kind : { "unit", "nation", "battle", "model" })
        {
            lua_pushstring(L, kind);
            lua_pushcclosure(L, l_collect, 1);
            lua_setglobal(L, kind);
        }

        std::string chunk = "@" + mod.folder + "/content.lua";
        if (luaL_loadbuffer(L, code.data(), code.size(), chunk.c_str()) != LUA_OK || lua_pcall(L, 0, 0, 0) != LUA_OK)
        {
            LOG_ERROR("[content] %s/content.lua: %s", mod.folder.c_str(), lua_tostring(L, -1));
            lua_close(L);
            return;
        }

        lua_getfield(L, LUA_REGISTRYINDEX, "ml_defs");
        int defs = lua_gettop(L);
        for (lua_Integer i = 1; lua_rawgeti(L, defs, i) == LUA_TTABLE; ++i)
        {
            int t = lua_gettop(L);
            std::string kind = FieldString(L, t, "__kind");
            if (kind == "model")
            {
                ModelDef m;
                m.mod = mod.folder;
                m.modDir = mod.dir;
                m.file = FieldString(L, t, "file");
                m.osm = FieldString(L, t, "osm");
                m.texture = FieldString(L, t, "texture");
                m.image = FieldString(L, t, "image");
                lua_getfield(L, t, "playercolor");
                m.playerColor = lua_toboolean(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, t, "texture_size");
                if (lua_isnumber(L, -1))
                    m.maxTexture = static_cast<unsigned>(lua_tointeger(L, -1));
                lua_pop(L, 1);
                lua_getfield(L, t, "family");
                if (!lua_isnil(L, -1))
                    m.family = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
                m.directFrames = FieldString(L, t, "frames") == "direct";
                lua_getfield(L, t, "rotate");
                if (lua_isnumber(L, -1))
                    m.rotate = lua_tonumber(L, -1);
                lua_pop(L, 1);
                auto inside = [](const std::string& p) { return !p.empty() && p.find("..") == std::string::npos && p.find(':') == std::string::npos; };
                if (!inside(m.file) || !inside(m.osm) || (!m.texture.empty() && !inside(m.texture)) || (!m.image.empty() && !inside(m.image)))
                    LOG_ERROR("[content] %s/model '%s': file = \"models/x.glb\" and osm = \"data/actors/....osm\" are required",
                              mod.folder.c_str(), m.file.c_str());
                else
                    g_models.push_back(std::move(m));
                lua_pop(L, 1);
                continue;
            }
            std::string sid = Lower(FieldString(L, t, "sid"));
            std::string from = Lower(FieldString(L, t, "from"));
            std::string who = mod.folder + "/" + kind + " '" + sid + "'";
            if (!ValidSid(sid) || !ValidSid(from))
            {
                LOG_ERROR("[content] %s: sid and from are required (latin lowercase, digits, _)", who.c_str());
                lua_pop(L, 1);
                continue;
            }
            if (kind == "battle")
            {
                BattleDef b;
                b.mod = mod.folder;
                b.modDir = mod.dir;
                b.sid = sid;
                b.from = from;
                b.map = FieldString(L, t, "map");
                lua_getfield(L, t, "maxplayers");
                b.maxPlayers = lua_isinteger(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : 0;
                lua_pop(L, 1);
                b.name = FieldNames(L, t, "name");
                b.description = FieldNames(L, t, "description");
                if (b.map.empty() || b.map.find("..") != std::string::npos || b.map.find(':') != std::string::npos)
                    LOG_ERROR("[content] %s: map = \"path/inside/the/mod.map\" is required", who.c_str());
                else
                    g_battles.push_back(std::move(b));
            }
            else if (kind == "nation")
            {
                if (sid.size() != 3 || from.size() != 3)
                    LOG_ERROR("[content] %s: nation sid and from must be 3 letters", who.c_str());
                else
                {
                    NationDef n{ mod.folder, sid, from, FieldNames(L, t, "name") };
                    for (const std::string& r : FieldList(L, t, "remove"))
                        n.remove.push_back(Lower(r));
                    lua_getfield(L, t, "resources");
                    if (lua_istable(L, -1))
                        for (const char* res : { "food", "wood", "stone", "gold", "iron", "coal" })
                        {
                            lua_getfield(L, -1, res);
                            if (lua_isinteger(L, -1) && lua_tointeger(L, -1) != 0)
                                n.resources.push_back({ res, static_cast<int>(lua_tointeger(L, -1)) });
                            lua_pop(L, 1);
                        }
                    lua_pop(L, 1);
                    g_nations.push_back(std::move(n));
                }
            }
            else
            {
                UnitDef u;
                u.mod = mod.folder;
                u.sid = sid;
                u.from = from;
                for (const std::string& n : FieldList(L, t, "nations"))
                    u.nations.push_back(Lower(n));
                lua_getfield(L, t, "cell");
                if (lua_istable(L, -1))
                {
                    lua_rawgeti(L, -1, 1);
                    lua_rawgeti(L, -2, 2);
                    u.cellX = static_cast<int>(luaL_optinteger(L, -2, -1));
                    u.cellY = static_cast<int>(luaL_optinteger(L, -1, -1));
                    lua_pop(L, 2);
                }
                lua_pop(L, 1);
                u.modDir = mod.dir;
                lua_getfield(L, t, "model");
                if (lua_istable(L, -1))
                {
                    int mt = lua_gettop(L);
                    u.model.file = FieldString(L, mt, "file");
                    u.model.image = FieldString(L, mt, "image");
                    lua_getfield(L, mt, "playercolor");
                    u.model.playerColor = lua_toboolean(L, -1) != 0;
                    lua_pop(L, 1);
                    u.model.directFrames = FieldString(L, mt, "frames") == "direct";
                    lua_getfield(L, mt, "rotate");
                    if (lua_isnumber(L, -1))
                        u.model.rotate = lua_tonumber(L, -1);
                    lua_pop(L, 1);
                    lua_getfield(L, mt, "children");
                    u.model.keepChildren = lua_toboolean(L, -1) != 0;
                    lua_pop(L, 1);
                    lua_getfield(L, mt, "scale");
                    if (lua_isnumber(L, -1) && lua_tonumber(L, -1) > 0)
                        u.model.scale = lua_tonumber(L, -1);
                    lua_pop(L, 1);
                    lua_getfield(L, mt, "texture_size");
                    if (lua_isnumber(L, -1))
                        u.model.maxTexture = static_cast<unsigned>(lua_tointeger(L, -1));
                    lua_pop(L, 1);
                    const std::pair<const char*, bool*> flags[] = { { "guess_clips", &u.model.guessClips },
                                                                    { "in_place", &u.model.inPlace },
                                                                    { "fall_death", &u.model.fallDeath } };
                    for (const auto& f : flags)
                    {
                        lua_getfield(L, mt, f.first);
                        if (lua_isboolean(L, -1))
                            *f.second = lua_toboolean(L, -1) != 0;
                        lua_pop(L, 1);
                    }
                    // clips = { walk = "Running", idle = "Standing" }
                    lua_getfield(L, mt, "clips");
                    if (lua_istable(L, -1))
                    {
                        for (lua_pushnil(L); lua_next(L, -2);)
                        {
                            if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING)
                                u.model.clips.push_back({ lua_tostring(L, -2), lua_tostring(L, -1) });
                            else
                                LOG_ERROR("[content] %s: model.clips: use role = \"animation name\" (strings)", who.c_str());
                            lua_pop(L, 1);
                        }
                        std::sort(u.model.clips.begin(), u.model.clips.end());
                    }
                    lua_pop(L, 1);
                    // animations = { walk = "models/walk.glb", attack = { file = "models/hit.glb", clip = "Slash" } }
                    lua_getfield(L, mt, "animations");
                    if (lua_istable(L, -1))
                    {
                        for (lua_pushnil(L); lua_next(L, -2);)
                        {
                            UnitModel::ExtraFile ex;
                            if (lua_type(L, -2) == LUA_TSTRING)
                                ex.clip = lua_tostring(L, -2);
                            if (lua_type(L, -1) == LUA_TSTRING)
                                ex.file = lua_tostring(L, -1);
                            else if (lua_istable(L, -1))
                            {
                                ex.file = FieldString(L, lua_gettop(L), "file");
                                ex.animation = FieldString(L, lua_gettop(L), "clip");
                            }
                            if (ex.clip.empty() || ex.file.empty())
                                LOG_ERROR("[content] %s: model.animations: use name = \"models/file.glb\" or name = { file = \"...\", clip = \"...\" }", who.c_str());
                            else
                                u.model.animations.push_back(std::move(ex));
                            lua_pop(L, 1);
                        }
                        std::sort(u.model.animations.begin(), u.model.animations.end(),
                                  [](const UnitModel::ExtraFile& a, const UnitModel::ExtraFile& b) { return a.clip < b.clip; });
                    }
                    lua_pop(L, 1);
                    auto inside = [](const std::string& q) { return q.find("..") == std::string::npos && q.find(':') == std::string::npos; };
                    for (const UnitModel::ExtraFile& ex : u.model.animations)
                        if (!inside(ex.file))
                        {
                            LOG_ERROR("[content] %s: model.animations: path inside the mod is required (no '..' and no ':'): %s", who.c_str(), ex.file.c_str());
                            u.model.animations.clear();
                            break;
                        }
                    if (u.model.file.empty() || !inside(u.model.file) || !inside(u.model.image))
                    {
                        LOG_ERROR("[content] %s: model = { file = \"models/x.glb\" } is required (path inside the mod)", who.c_str());
                        u.model = UnitModel();
                    }
                }
                lua_pop(L, 1);
                u.actor = FieldString(L, t, "actor");
                u.mesh = FieldString(L, t, "mesh");
                u.material = FieldString(L, t, "material");
                u.animations = FieldString(L, t, "animations");
                u.icon = FieldString(L, t, "icon");
                u.base = FieldAssignments(L, t, "base", who);
                u.prop = FieldAssignments(L, t, "prop", who);
                u.name = FieldNames(L, t, "name");
                u.description = FieldNames(L, t, "description");
                if (u.nations.empty())
                    LOG_ERROR("[content] %s: nations = { ... } is required", who.c_str());
                else
                    g_units.push_back(std::move(u));
            }
            lua_pop(L, 1);
        }
        lua_close(L);
    }

    // ---------- генерация ----------

    constexpr int kBaseNations = 24; // gc_MaxCountryCount игры

    std::string Condition(const std::vector<std::string>& nations)
    {
        std::string c;
        for (const std::string& n : nations)
            c += (c.empty() ? "" : " or ") + std::string("(csid='") + n + "')";
        return "(" + c + ")";
    }

    // Строка файла, содержащая needle (первая), без перевода строки. Пусто — нет.
    std::string LineWith(const std::string& text, const std::string& needle, size_t* at = nullptr)
    {
        size_t p = text.find(needle);
        if (p == std::string::npos)
            return {};
        size_t b = text.rfind('\n', p);
        b = b == std::string::npos ? 0 : b + 1;
        size_t e = text.find('\n', p);
        std::string line = text.substr(b, (e == std::string::npos ? text.size() : e) - b);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (at)
            *at = e == std::string::npos ? text.size() : e + 1;
        return line;
    }

    std::vector<std::string> LinesWith(const std::string& text, const std::string& needle)
    {
        std::vector<std::string> out;
        std::set<std::string> seen;
        size_t from = 0, next = 0;
        while (from < text.size())
        {
            std::string line = LineWith(text.substr(from), needle, &next);
            if (line.empty())
                break;
            if (seen.insert(line).second)
                out.push_back(line);
            from += next;
        }
        return out;
    }

    // "@find\r\n<a>\r\n@with\r\n<a>\r\n<b>\r\n" — вставить строку b после строки a.
    std::string InsertAfter(const std::string& line, const std::string& added)
    {
        return "@find\r\n" + line + "\r\n@with\r\n" + line + "\r\n" + added + "\r\n\r\n";
    }

    std::string ReplaceText(const std::string& from, const std::string& to)
    {
        return "@find\r\n" + from + "\r\n@with\r\n" + to + "\r\n\r\n";
    }

    // Значение ключа "   Key = value" в тексте .prop заменить (только строки, где значение ровно old).
    std::string ReplacePropValue(std::string text, const std::string& key, const std::string& oldValue, const std::string& newValue)
    {
        std::string out;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line))
        {
            std::string body = line;
            bool cr = !body.empty() && body.back() == '\r';
            if (cr)
                body.pop_back();
            size_t eq = body.find('=');
            if (eq != std::string::npos)
            {
                std::string k = body.substr(0, eq), v = body.substr(eq + 1);
                k.erase(0, k.find_first_not_of(" \t"));
                k.erase(k.find_last_not_of(" \t") + 1);
                v.erase(0, v.find_first_not_of(" \t"));
                v.erase(v.find_last_not_of(" \t") + 1);
                if (k == key && Lower(v) == Lower(oldValue))
                    body = body.substr(0, body.find_first_not_of(" \t")) + key + " = " + newValue;
            }
            out += body + "\r\n";
        }
        return out;
    }

    std::string PropValue(const std::string& text, const std::string& key)
    {
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line))
        {
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            k.erase(0, k.find_first_not_of(" \t"));
            k.erase(k.find_last_not_of(" \t") + 1);
            v.erase(0, v.find_first_not_of(" \t"));
            v.erase(v.find_last_not_of(" \t\r") + 1);
            if (k == key)
                return v;
        }
        return {};
    }

    // В секции ("autochildrenproperty : section.begin ... section.end") первое "Enabled = True" -> False.
    // Дописать "Enabled = False" в начало секции нельзя: значение ниже перекрывает его.
    std::string DisableSection(const std::string& text, const std::string& section)
    {
        size_t b = text.find(section + " : section.begin");
        if (b == std::string::npos)
            return text;
        size_t e = text.find("section.end", b);
        size_t at = text.find("Enabled = True", b);
        if (at == std::string::npos || (e != std::string::npos && at > e))
            return text;
        std::string out = text;
        out.replace(at, 14, "Enabled = False");
        return out;
    }

    // Секция hud.mat с материалом name ("section.begin ... section.end").
    std::string MaterialSection(const std::string& text, const std::string& name)
    {
        size_t p = std::string::npos;
        for (size_t from = 0;;)
        {
            size_t q = text.find("Material.Name = " + name, from);
            if (q == std::string::npos)
                break;
            size_t e = q + 16 + name.size();
            if (e >= text.size() || text[e] == '\r' || text[e] == '\n')
            {
                p = q;
                break;
            }
            from = e;
        }
        if (p == std::string::npos)
            return {};
        size_t b = text.rfind("section.begin", p);
        size_t e = text.find("section.end", p);
        if (b == std::string::npos || e == std::string::npos)
            return {};
        return text.substr(b, e + 11 - b);
    }


    // ---------- модели со скелетом: общие помощники ----------

    // Ключ файла игры: нижний регистр, обратные слэши, без ведущего ".\".
    std::string GameKey(std::string p)
    {
        for (char& c : p)
            c = c == '/' ? '\\' : static_cast<char>(tolower(static_cast<unsigned char>(c)));
        while (p.rfind(".\\", 0) == 0)
            p.erase(0, 2);
        return p;
    }

    std::string TrimBoth(std::string v)
    {
        v.erase(0, v.find_first_not_of(" \t\r"));
        v.erase(v.find_last_not_of(" \t\r") + 1);
        return v;
    }

    // actors.lib: путь к .actor по имени актёра ("LODActorName = x" и рядом "LODActorFileName = ..."). Пусто — нет.
    std::string ActorFileOf(const std::string& actorsLib, const std::string& name)
    {
        std::istringstream in(actorsLib);
        std::string line;
        bool match = false;
        int guard = 0;
        while (std::getline(in, line))
        {
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = TrimBoth(line.substr(0, eq)), v = TrimBoth(line.substr(eq + 1));
            if (k == "LODActorName")
            {
                match = Lower(v) == Lower(name);
                guard = 0;
            }
            else if (match && k == "LODActorFileName")
                return v;
            else if (match && ++guard > 4)
                match = false;
        }
        return {};
    }

    // Шейдер юнита под число костей (MODEL_FORMATS.md §5): наименьший, у которого костей не меньше.
    int ShaderForBones(int bones)
    {
        static const int cap[] = { 1, 3, 5, 16, 18, 20, 22, 24, 27, 42 };
        static const int id[] = { 26, 27, 28, 16, 17, 18, 19, 20, 21, 22 };
        for (int i = 0; i < 10; ++i)
            if (bones <= cap[i])
                return id[i];
        return 22;
    }

    // Значение ключа "   Key = value" заменить на новое во всех строках с этим ключом (если ключа нет — как было).
    std::string SetPropValue(const std::string& text, const std::string& key, const std::string& value)
    {
        std::string out;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line))
        {
            std::string body = line;
            if (!body.empty() && body.back() == '\r')
                body.pop_back();
            size_t eq = body.find('=');
            if (eq != std::string::npos && TrimBoth(body.substr(0, eq)) == key)
                body = body.substr(0, body.find_first_not_of(" \t")) + key + " = " + value;
            out += body + "\r\n";
        }
        return out;
    }

    // Строка списка объектов (*.objects) с файлом свойств <file> (например "ukrcen.prop"). Пусто — нет.
    std::string FindObjectsLine(const std::string& objects, const std::string& file)
    {
        std::istringstream in(objects);
        std::string line;
        while (std::getline(in, line))
        {
            if (Lower(line).find("propertiesfilename") == std::string::npos)
                continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string p = TrimBoth(line.substr(eq + 1));
            size_t sl = p.find_last_of("/\\");
            if (Lower(sl == std::string::npos ? p : p.substr(sl + 1)) == Lower(file))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                return line;
            }
        }
        return {};
    }

    // Запасной шаблон .prop анимированной части здания (data/objects/buildings/attach/eurmilanim.prop игры,
    // сборка 2.2.3): если файла игры нет, берём этот.
    const char* const kAnimPropTemplate = R"PROP({refurl=.\data\objects\ref\refbuildingattach.prop}

mainproperty : section.begin {refurl=.\data\objects\ref\refbuildingattach.prop; refkey=mainproperty}
   CustomName = eurmilanim
   BaseName = eurmilanim
section.end

actorproperty : section.begin {refurl=.\data\objects\ref\refbuildingattach.prop; refkey=actorproperty}
   LODActorName = eurmilanim
   DefaultMeshName = eurmilanim.mesh
   UseableMeshes : struct.begin
      [0] = True
   struct.end
section.end

materialproperty : section.begin {refurl=.\data\objects\ref\refbuildingattach.prop; refkey=materialproperty}
   Mesh[0].DefaultMaterialName = eurmil
   Mesh[0].UseableMaterials[0] = eurmil
   Mesh[0].UseSeasonMaterial = True
   Mesh[0].UseableSummerMaterials[0] = eurmil
   Mesh[0].UseableWinterMaterials[0] = eurmilw
section.end

frameanimationproperty : section.begin {refurl=.\data\objects\ref\refbuildingattach.prop; refkey=frameanimationproperty}
   Enabled = True
   Static = True
   ClassName = FrameAnimationProperty
   DefaultFrameAnimationName = idle
   DefaultFrameAnimationMode = aamLoop
   FrameAnimationSynchronizeOption = fasoNone
   FrameAnimationSwitchChildren = False
   DefaultFrameAnimationCycles =
   FrameAnimationCyclesLibName =
   RandomOffsetFrameAnimationCycles = acsaDefault
   RandomOffsetFrameAnimation = acsaDefault
section.end

designproperty : section.begin {refurl=.\data\objects\ref\refbuildingattach.prop; refkey=designproperty}
   Enabled = True
   Static = True
   ClassName = DesignProperty
   VisibleAtDesignTime = True
section.end
)PROP";

    std::string ClipList(const std::vector<ModelConvert::Clip>& clips)
    {
        std::string s;
        for (const ModelConvert::Clip& c : clips)
            s += (s.empty() ? "" : ", ") + c.name + " " + std::to_string(c.first) + ".." + std::to_string(c.last);
        return s;
    }

    void AddNames(const std::string& key, const Names& names)
    {
        if (!names.empty())
            g_locText[Lower(key)] = names;
    }
}

Content::Result Content::Generate(const std::vector<ModDir>& mods, const std::function<std::string(const std::string&)>& readBase,
                                  const std::function<std::vector<std::string>(const std::string&)>& listGameDir)
{
    g_nations.clear();
    g_battles.clear();
    g_units.clear();
    g_models.clear();
    for (const ModDir& m : mods)
        ReadModContent(m);

    Result r;
    // Модели: .glb мода -> .osm (и текстура .dds) по пути в игре.
    for (const ModelDef& m : g_models)
    {
        auto key = [](std::string p) {
            for (char& c : p)
                c = c == '/' ? '\\' : static_cast<char>(tolower(static_cast<unsigned char>(c)));
            while (p.rfind(".\\", 0) == 0)
                p.erase(0, 2);
            return p;
        };
        auto readMod = [&](const std::string& rel, std::string* out) {
            std::ifstream in(m.modDir / std::filesystem::path(std::u8string(rel.begin(), rel.end())), std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            *out = ss.str();
            return in.good() || !out->empty();
        };
        std::string who = m.mod + "/model '" + m.file + "'";
        std::string glb, osm, error;
        ModelConvert::Atlas atlas; // текстура модели: куски картинок материалов
        ModelConvert::Stats st;
        if (!readMod(m.file, &glb))
        {
            LOG_ERROR("[content] %s: file not found", who.c_str());
            continue;
        }
        // Одна модель или здание со стадиями: верхние объекты stage1..4 / stage1a..4a / death1..2 в .glb
        // становятся <osm без .osm>1.osm ... / _death1.osm — как у зданий игры (building.inc/ontagstates.inc).
        std::string base = m.osm;
        if (base.size() > 4 && Lower(base.substr(base.size() - 4)) == ".osm")
            base.resize(base.size() - 4);
        bool any = false;
        std::set<std::string> made; // что мод дал сам — остальное семейство прячем
        std::vector<std::string> animParts; // "anim"/"anim2": анимированные части — делаем .oss, а не .osm
        ModelConvert::SetYaw(m.rotate);     // rotate действует на все части модели: иначе дом и его лопасти смотрели бы в разные стороны
        for (const std::string& part : ModelConvert::GlbParts(glb))
        {
            if (part == "anim" || part == "anim2")
            {
                animParts.push_back(part);
                continue;
            }
            // Пристройка (леса, лестница, обломки) — отдельный объект игры <имя>a в подпапке attach/:
            // attach -> attach/<имя>a.osm, stage2a -> attach/<имя>2a.osm, death1a -> attach/<имя>_death1a.osm.
            size_t slash = base.find_last_of("/\\");
            std::string dir = slash == std::string::npos ? std::string() : base.substr(0, slash + 1);
            std::string name = base.substr(slash == std::string::npos ? 0 : slash + 1);
            bool attach = part == "attach" || (!part.empty() && part.back() == 'a');
            std::string suffix = part.empty() || part == "attach" ? ""
                               : part.rfind("death", 0) == 0 ? "_" + part.substr(0, 6)
                               : part.substr(5, 1);
            std::string out = part.empty() ? m.osm
                            : attach ? dir + "attach/" + name + suffix + "a.osm"
                            : base + suffix + ".osm";
            ModelConvert::Atlas partAtlas;
            if (!ModelConvert::GlbToOsm(glb, part, &osm, &partAtlas, m.maxTexture, &st, &error))
            {
                LOG_ERROR("[content] %s: %s", who.c_str(), error.c_str());
                continue;
            }
            if (atlas.images.empty())
                atlas = std::move(partAtlas); // раскладка одна на весь файл
            made.insert(key(out));
            r.files.push_back({ key(out), m.mod, std::move(osm) });
            any = true;
            LOG_INFO("[content] model %s%s -> %s: %d vertices, %d triangles, %d mesh(es)", who.c_str(),
                     part.empty() ? "" : (" [" + part + "]").c_str(), out.c_str(), st.verts, st.tris, st.meshes);
        }
        ModelConvert::SetYaw(0);
        // ---- анимированные части: <здание>anim / <здание>anim2 ----
        // Отдельный объект игры со своим .oss (кости) и .aaf с клипом idle в цикле; скрипт building.inc цепляет его
        // к зданию по имени (GetGameObjectMyLODActorName + 'anim'). Если у здания в игре уже есть такой объект,
        // подменяем его файлы; если нет — заводим объект целиком (.prop, .actor, записи в списках).
        std::set<std::string> animMade;
        auto makeAnim = [&](const std::string& part) -> bool {
            size_t slash = base.find_last_of("/\\");
            std::string dir = slash == std::string::npos ? std::string() : base.substr(0, slash + 1);
            std::string name = Lower(base.substr(slash == std::string::npos ? 0 : slash + 1));
            std::string obj = name + part; // ukrcenanim / ukrcenanim2
            std::string aerr;
            std::string oss;
            std::vector<ModelConvert::Clip> clips;
            std::vector<std::string> notes;
            ModelConvert::SkelStats sst;
            ModelConvert::Atlas animAtlas;
            ModelConvert::SetDirectFrames(m.directFrames);
            ModelConvert::SetYaw(m.rotate);
            bool convertedOk = ModelConvert::GlbToOss(glb, part, &oss, &clips, &animAtlas, m.maxTexture, 1.0f, &sst, &notes, &aerr);
            ModelConvert::SetDirectFrames(false);
            ModelConvert::SetYaw(0);
            if (!convertedOk)
            {
                LOG_ERROR("[content] %s [%s]: %s", who.c_str(), part.c_str(), aerr.c_str());
                return false;
            }
            for (const std::string& n : notes)
                LOG_WARN("[content] %s [%s]: %s", who.c_str(), part.c_str(), n.c_str());
            if (atlas.images.empty())
                atlas = std::move(animAtlas); // glb без статичных частей: раскладка текстуры — по анимированной
            bool hasIdle = false;
            for (const ModelConvert::Clip& c : clips)
                hasIdle = hasIdle || c.name == "idle";
            if (!hasIdle && !clips.empty())
                clips.push_back({ "idle", clips.front().first, clips.front().last }); // игра играет клип idle
            std::string aaf = ModelConvert::ClipsToAaf(clips);

            const std::string kActorsLib = "data\\actors\\actors.lib";
            std::string actorsLib = readBase(kActorsLib);
            std::string existing = ActorFileOf(actorsLib, obj);
            int shader = ShaderForBones(sst.bones);
            if (!existing.empty())
            {
                // У здания в игре уже есть такая часть (мельница, башня...): кладём свои файлы по её путям.
                std::string actorText = readBase(GameKey(existing));
                std::string ossPath = PropValue(actorText, "LODList.Items[0].MeshObjects.LoadFromFile");
                std::string aafPath = PropValue(actorText, "Animations.LoadFromFile");
                if (!ossPath.empty() && !aafPath.empty())
                {
                    r.files.push_back({ GameKey(ossPath), m.mod, std::move(oss) });
                    r.files.push_back({ GameKey(aafPath), m.mod, std::move(aaf) });
                    if (sst.bones > 27) // шейдер по умолчанию (refunit) — до 27 костей
                    {
                        std::string fixed = actorText.find("ShaderLODList.List[0].ShaderID") != std::string::npos
                                                ? SetPropValue(actorText, "ShaderLODList.List[0].ShaderID", std::to_string(shader))
                                                : actorText;
                        if (fixed == actorText)
                        {
                            size_t eol = actorText.find('\n');
                            fixed = actorText.substr(0, eol + 1) + "   ShaderLODList.List[0].ShaderID = " + std::to_string(shader) + "\r\n" +
                                    actorText.substr(eol + 1);
                        }
                        r.files.push_back({ GameKey(existing), m.mod, std::move(fixed) });
                    }
                    LOG_INFO("[content] %s [%s]: replaces the game's %s: %d vertices, %d bones, %d frames (%s)", who.c_str(), part.c_str(),
                             obj.c_str(), sst.verts, sst.bones, sst.frames, ClipList(clips).c_str());
                    return true;
                }
                LOG_WARN("[content] %s [%s]: game's %s has an unexpected .actor layout — creating a new object", who.c_str(), part.c_str(), obj.c_str());
            }

            // Новый объект целиком.
            const std::string kBuildingsObjects = "data\\objects\\buildings\\buildings.objects";
            std::string objects = readBase(kBuildingsObjects);
            std::string baseLine = FindObjectsLine(objects, name + ".prop");
            if (baseLine.empty())
            {
                LOG_ERROR("[content] %s [%s]: building '%s' is not in buildings.objects — cannot attach an animated part", who.c_str(), part.c_str(), name.c_str());
                return false;
            }
            std::string basePropPath = TrimBoth(baseLine.substr(baseLine.find('=') + 1));
            std::string baseProp = readBase(GameKey(basePropPath));
            std::string summer = PropValue(baseProp, "Mesh[0].UseableSummerMaterials[0]");
            std::string mat = PropValue(baseProp, "Mesh[0].DefaultMaterialName");
            if (mat.empty())
                mat = name;
            if (summer.empty())
                summer = mat;
            std::string winter = PropValue(baseProp, "Mesh[0].UseableWinterMaterials[0]");
            if (winter.empty())
                winter = summer;

            std::string dotted = ".\\";
            std::string ossKey = GameKey(dir + "attach/" + obj + ".oss"), actorKey = GameKey(dir + "attach/" + obj + ".actor"),
                        aafKey = GameKey("data/animations/aaf/" + obj + ".aaf"),
                        propKey = GameKey("data/objects/buildings/attach/" + obj + ".prop");
            std::string actorText = "section.begin {refurl=.\\data\\actors\\ref\\refunit.actor}\r\n";
            if (sst.bones > 27)
                actorText += "   ShaderLODList.List[0].ShaderID = " + std::to_string(shader) + "\r\n";
            actorText += "   Animations.LoadFromFile = " + dotted + aafKey + "\r\n" +
                         "   ActorList.Items : struct.begin\r\n      [0] : struct.begin\r\n" +
                         "         Name = " + obj + ".mesh\r\n" +
                         "         LODList.Items[0].MeshObjects.LoadFromFile = " + dotted + ossKey + "\r\n" +
                         "      struct.end\r\n   struct.end\r\nsection.end\r\n";

            std::string prop = readBase("data\\objects\\buildings\\attach\\eurmilanim.prop");
            if (prop.empty())
                prop = kAnimPropTemplate;
            prop = SetPropValue(prop, "CustomName", obj);
            prop = SetPropValue(prop, "BaseName", obj);
            prop = SetPropValue(prop, "LODActorName", obj);
            prop = SetPropValue(prop, "DefaultMeshName", obj + ".mesh");
            prop = SetPropValue(prop, "Mesh[0].DefaultMaterialName", mat);
            prop = SetPropValue(prop, "Mesh[0].UseableMaterials[0]", mat);
            prop = SetPropValue(prop, "Mesh[0].UseableSummerMaterials[0]", summer);
            prop = SetPropValue(prop, "Mesh[0].UseableWinterMaterials[0]", winter);

            std::string added = baseLine;
            size_t at = Lower(added).rfind(name + ".prop");
            added.replace(at, name.size() + 5, "attach\\" + obj + ".prop");

            r.files.push_back({ ossKey, m.mod, std::move(oss) });
            r.files.push_back({ aafKey, m.mod, std::move(aaf) });
            r.files.push_back({ actorKey, m.mod, std::move(actorText) });
            r.files.push_back({ propKey, m.mod, std::move(prop) });
            const std::string head = "@@ generated from content.lua\r\n";
            r.patches.push_back({ kActorsLib, m.mod, head + "@append\r\nsection.begin {refurl=.\\data\\actors\\ref\\refactors.lib; refkey=buildings}\r\n   LODActorName = " +
                                                            obj + "\r\n   LODActorFileName = " + dotted + actorKey + "\r\nsection.end\r\n\r\n" });
            r.patches.push_back({ kBuildingsObjects, m.mod, head + InsertAfter(baseLine, added) });
            LOG_INFO("[content] %s [%s]: new animated part %s attached to '%s': %d vertices, %d bones, %d frames (%s)", who.c_str(), part.c_str(),
                     obj.c_str(), name.c_str(), sst.verts, sst.bones, sst.frames, ClipList(clips).c_str());
            return true;
        };
        for (const std::string& part : animParts)
            if (makeAnim(part))
                animMade.insert(part);

        if (!any && !(animMade.size() && !m.family))
        {
            LOG_ERROR("[content] %s: no meshes converted%s", who.c_str(),
                      animMade.empty() ? "" : " (only animated parts: set family = false to add them to a game building)");
            continue;
        }

        // ---- остальное семейство здания ----
        // Здание в игре — это не один меш. Кроме готового вида есть стадии стройки и руины (отдельные
        // .osm, перечисленные в .actor), леса на каждую стадию (дети autochildrenproperty в .prop,
        // лежат в attach/) и анимированная деталь <имя>anim / <имя>anim2 — отдельный объект, который
        // скрипт building.inc цепляет к зданию ПО ИМЕНИ, у любого здания.
        // Мододел заменил одно здание — значит в игре не должно остаться кусков старого. Всё, чего нет
        // в .glb, гасим: меши — пустым .osm, anim — своим объектом с выключенным актёром.
        // Отключается ключом family = false в content.lua.
        if (m.family)
        {
            size_t slash = base.find_last_of("/\\");
            std::string dir = slash == std::string::npos ? std::string() : base.substr(0, slash + 1);
            std::string name = base.substr(slash == std::string::npos ? 0 : slash + 1);
            std::vector<std::string> members;
            for (const char* s : { "1", "2", "3", "4", "_death1", "_death2" })
                members.push_back(base + s + ".osm");
            for (const char* s : { "a", "1a", "2a", "3a", "4a", "_death1a", "_death2a" })
                members.push_back(dir + "attach/" + name + s + ".osm");
            int hidden = 0;
            for (const std::string& member : members)
            {
                std::string k = key(member);
                if (made.count(k) || readBase(k).empty()) // мод дал сам / в игре такого нет
                    continue;
                r.files.push_back({ k, m.mod, ModelConvert::EmptyOsm() });
                ++hidden;
                LOG_INFO("[content] %s: hiding %s (not in the .glb)", who.c_str(), member.c_str());
            }

            // anim/anim2: отдельные объекты, модель у них .oss со своей анимацией — пустым мешем не
            // обойтись, гасим сам объект (actorproperty Enabled = False, как у misc/collision2x2).
            std::string objects = readBase("data\\objects\\buildings\\buildings.objects");
            for (const char* suffix : { "anim", "anim2" })
            {
                if (animMade.count(suffix))
                    continue; // свою анимированную часть мод дал — гасить нечего
                std::string want = Lower(name) + suffix + ".prop";
                std::istringstream in(objects);
                std::string line, propPath;
                while (std::getline(in, line))
                {
                    std::string low = Lower(line);
                    if (low.find("propertiesfilename") == std::string::npos)
                        continue;
                    size_t eq = line.find('=');
                    if (eq == std::string::npos)
                        continue;
                    std::string p = line.substr(eq + 1);
                    while (!p.empty() && (p.back() == '\r' || p.back() == ' ' || p.back() == '\t'))
                        p.pop_back();
                    size_t sl = p.find_last_of("/\\");
                    if (Lower(sl == std::string::npos ? p : p.substr(sl + 1)) == want)
                    {
                        propPath = p;
                        break;
                    }
                }
                if (propPath.empty())
                    continue;
                std::string text = readBase(key(propPath));
                if (text.empty())
                    continue;
                // Дописываем Enabled = False сразу после начала секции актёра: значение после refurl
                // перекрывает унаследованное.
                size_t at = Lower(text).find("actorproperty : section.begin");
                size_t eol = at == std::string::npos ? std::string::npos : text.find('\n', at);
                if (eol == std::string::npos)
                {
                    LOG_WARN("[content] %s: cannot disable %s (unexpected .prop layout)", who.c_str(), propPath.c_str());
                    continue;
                }
                const std::string animActorName = PropValue(text, "LODActorName");
                text.insert(eol + 1, "   Enabled = False\n");
                r.files.push_back({ key(propPath), m.mod, std::move(text) });
                // Правка .prop колёса шахты не убрала (проверено в игре 2026-09-30), а скрипты building.inc игра
                // через файловый слой не читает (патч не строился). Работает лишь подмена файла модели, как у
                // .osm: кладём вместо родного .oss копию с вырожденным треугольником (кости и кадры целы).
                {
                    std::string animActor = ActorFileOf(readBase("data\\actors\\actors.lib"), animActorName);
                    std::string animOss = animActor.empty() ? std::string()
                                                            : PropValue(readBase(GameKey(animActor)), "LODList.Items[0].MeshObjects.LoadFromFile");
                    std::string hiddenOss = animOss.empty() ? std::string() : ModelConvert::HideOss(readBase(GameKey(animOss)));
                    if (hiddenOss.empty())
                        LOG_WARN("[content] %s: cannot blank the model of %s%s", who.c_str(), name.c_str(), suffix);
                    else
                    {
                        if (Lower(animActorName) != Lower(name) + suffix)
                            LOG_WARN("[content] %s: %s%s uses the actor '%s' shared with other buildings — their animated part disappears too",
                                     who.c_str(), name.c_str(), suffix, animActorName.c_str());
                        r.files.push_back({ GameKey(animOss), m.mod, std::move(hiddenOss) });
                    }
                }
                ++hidden;
                LOG_INFO("[content] %s: hiding animated part %s%s (needs a .oss, which mods cannot build yet)",
                         who.c_str(), name.c_str(), suffix);
            }
            if (hidden > 0)
                LOG_INFO("[content] %s: %d part(s) of the building hidden - add them to the .glb (stage1..stage4, "
                         "death1, death2, attach, stage1a..stage4a, death1a, death2a) or set family = false",
                         who.c_str(), hidden);
        }

        if (st.colors > 0)
            LOG_INFO("[content] %s: %d material colour(s) without a texture -> palette", who.c_str(), st.colors);
        if (atlas.images.size() > 1)
        {
            LOG_INFO("[content] %s: %zu material texture(s) -> atlas %ux%u (%d cropped to the used UV, %d with "
                     "repeats baked in)", who.c_str(), atlas.images.size(), atlas.w, atlas.h, st.cropped, st.tiled);
            for (size_t i = 0; i < atlas.images.size(); ++i)
                LOG_INFO("[content] %s: texture %zu -> %ux%u at %u,%u", who.c_str(), i + 1, atlas.images[i].rw,
                         atlas.images[i].rh, atlas.images[i].x, atlas.images[i].y);
        }
        // Текстура не указана — ищем её сами: материал игры с именем модели (ukrcen.osm -> материал
        // ukrcen -> Material.Texture.image), как у зданий и юнитов игры.
        std::string texture = m.texture;
        if (texture.empty() && (!atlas.images.empty() || !m.image.empty()))
        {
            std::string name = Lower(fs::path(m.osm).stem().string());
            for (const char* lib : { "data\\materials\\buildings\\buildings.mat", "data\\materials\\units\\units.mat",
                                     "data\\materials\\env\\env.mat", "data\\materials\\misc\\misc.mat" })
            {
                std::string text = readBase(lib);
                std::istringstream in(text);
                std::string line;
                bool ours = false;
                while (std::getline(in, line) && texture.empty())
                {
                    size_t eq = line.find('=');
                    if (eq == std::string::npos)
                        continue;
                    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                    auto trim = [](std::string& t) {
                        t.erase(0, t.find_first_not_of(" \t\r"));
                        t.erase(t.find_last_not_of(" \t\r") + 1);
                    };
                    trim(k);
                    trim(v);
                    if (k == "Material.Name")
                        ours = Lower(v) == name;
                    else if (ours && k == "Material.Texture.image")
                        texture = v;
                }
                if (!texture.empty())
                    break;
            }
            if (texture.empty())
                LOG_ERROR("[content] %s: no game material '%s' found for the texture - set texture = \"data/materials/....dds\"",
                          who.c_str(), name.c_str());
            else
                LOG_INFO("[content] %s: texture -> %s (material '%s')", who.c_str(), texture.c_str(), name.c_str());
        }
        if (texture.empty())
            continue;
        std::string dds;
        if (!m.image.empty())
        {
            // Своя картинка вместо картинок .glb. Развёртка модели при этом остаётся та, что в .glb, —
            // это имеет смысл, когда у модели один материал (иначе UV разложены по атласу и не совпадут).
            std::string one;
            if (!readMod(m.image, &one))
            {
                LOG_ERROR("[content] %s: image %s not found", who.c_str(), m.image.c_str());
                continue;
            }
            if (atlas.images.size() > 1)
                LOG_WARN("[content] %s: image = replaces %zu material textures with one, but the UV of the model "
                         "are laid out for the atlas - they will not match", who.c_str(), atlas.images.size());
            if (!ModelConvert::ImageToDds(one, m.playerColor, &dds, &error))
            {
                LOG_ERROR("[content] %s: %s", who.c_str(), error.c_str());
                continue;
            }
            r.files.push_back({ key(texture), m.mod, std::move(dds) });
            continue;
        }
        if (atlas.images.empty() || (atlas.images[0].file.empty() && atlas.images[0].raw.empty()))
            LOG_ERROR("[content] %s: no texture in the .glb (give the material an image or a Base Color, or set image = \"...png\")", who.c_str());
        else if (!ModelConvert::AtlasToDds(atlas, m.playerColor, &dds, &error))
            LOG_ERROR("[content] %s: %s", who.c_str(), error.c_str());
        else
            r.files.push_back({ key(texture), m.mod, std::move(dds) });
    }
    if (g_nations.empty() && g_units.empty() && g_battles.empty())
        return r; // модели уже в r
    const std::string me = "content";
    std::map<std::string, std::string> patch; // ключ файла -> текст патча
    auto add = [&](const std::string& key, const std::string& text) { patch[key] += text; };

    const std::string kCountry = "data\\scripts\\lib\\country.script";
    const std::string kMap = "data\\scripts\\lib\\map.script";
    const std::string kUnit = "data\\scripts\\lib\\unit.script";
    const std::string kGlobal = "data\\scripts\\dmscript.global";
    const std::string kUnitsObjects = "data\\objects\\units\\units.objects";
    const std::string kBuildingsObjects = "data\\objects\\buildings\\buildings.objects";
    const std::string kHud = "data\\hud\\hud.mat";

    std::string country = readBase(kCountry), mapScript = readBase(kMap), hud = readBase(kHud);

    // ---- нации ----
    std::set<std::string> known = { "aus", "fra", "eng", "spa", "rus", "ukr", "pol", "swe", "pru", "ven", "tur", "alg",
                                     "mis", "net", "den", "por", "pie", "sax", "bav", "hun", "swi", "sco", "tat", "lit" };
    std::vector<NationDef> nations;
    for (NationDef n : g_nations)
    {
        if (known.count(n.sid))
        {
            LOG_ERROR("[content] %s: nation '%s' already exists", n.mod.c_str(), n.sid.c_str());
            continue;
        }
        if (!known.count(n.from) || n.from == "mis")
        {
            LOG_ERROR("[content] %s: nation '%s': unknown template nation '%s'", n.mod.c_str(), n.sid.c_str(), n.from.c_str());
            continue;
        }
        // tat, lit — пустые слоты игры: ни зданий, ни юнитов. Шаблоном годится только нация со зданиями.
        bool hasBuildings = false;
        for (const std::string& f : listGameDir("data\\objects\\buildings"))
            if (Lower(f).rfind(n.from, 0) == 0)
            {
                hasBuildings = true;
                break;
            }
        if (!hasBuildings)
        {
            LOG_ERROR("[content] %s: nation '%s': template '%s' has no buildings in the game (tat and lit are empty slots)",
                      n.mod.c_str(), n.sid.c_str(), n.from.c_str());
            continue;
        }
        n.id = kBaseNations + static_cast<int>(nations.size());
        known.insert(n.sid);
        nations.push_back(n);
    }
    if (!nations.empty())
    {
        int total = kBaseNations + static_cast<int>(nations.size());
        add(kGlobal, ReplaceText("gc_MaxCountryCount = 24;", "gc_MaxCountryCount = " + std::to_string(total) + ";"));

        std::string idToSid = "23 : sid := 'lit';", sidToId = "'lit' : id := 23;", flags = "_lit : lit := True;";
        std::string available = "'net', 'den' : bPlayable := True;";
        std::string addIdToSid, addSidToId, addFlags, availableList = "'net', 'den'";
        for (const NationDef& n : nations)
        {
            std::string id = std::to_string(n.id);
            addIdToSid += " " + id + " : sid := '" + n.sid + "';";
            addSidToId += " '" + n.sid + "' : id := " + id + ";";
            addFlags += " " + id + " : " + n.from + " := True;"; // новая нация ведёт себя как шаблон
            availableList += ", '" + n.sid + "'";
        }
        for (const auto& [key, text] : { std::pair{ kCountry, &country }, std::pair{ kMap, &mapScript } })
        {
            if (text->find(idToSid) != std::string::npos)
                add(key, ReplaceText(idToSid, idToSid + addIdToSid));
            if (text->find(sidToId) != std::string::npos)
                add(key, ReplaceText(sidToId, sidToId + addSidToId));
            if (text->find(flags) != std::string::npos)
                add(key, ReplaceText(flags, flags + addFlags));
            if (text->find(available) != std::string::npos)
                add(key, ReplaceText(available, availableList + " : bPlayable := True;"));
        }

        // Здания нации: каждое <шаблон>xxx.prop -> <нация>xxx.prop (та же модель, свой sid).
        std::string buildingsObjects = readBase(kBuildingsObjects);
        // Точки зданий (куда крестьяне сдают ресурсы, где стоят строители, откуда выходят юниты, декаль)
        // игра берёт из objcustom.cfg по sid (_country_InitObjCustom). Без блока у клона все точки
        // нулевые: ресурсы несут в центр здания ("resourcepoint on collision"), выход из здания ломается.
        const std::string kObjCustom = "data\\game\\var\\objcustom.cfg";
        std::string objCustom = readBase(kObjCustom);
        std::string newObjCustom;
        auto cloneObjCustom = [&](const std::string& oldSid, const std::string& newSid) {
            size_t at = objCustom.find("      sid = " + oldSid + "\r\n");
            if (at == std::string::npos)
                at = objCustom.find("      sid = " + oldSid + "\n");
            if (at == std::string::npos)
                return; // у здания нет своих точек и в оригинале
            size_t begin = objCustom.rfind("   [*] : struct.begin", at);
            size_t end = objCustom.find("\n   struct.end", at);
            if (begin == std::string::npos || end == std::string::npos)
                return;
            end = objCustom.find('\n', end + 1);
            std::string block = objCustom.substr(begin, (end == std::string::npos ? objCustom.size() : end) - begin);
            block = ReplacePropValue(block, "sid", oldSid, newSid);
            while (!block.empty() && (block.back() == '\n' || block.back() == '\r'))
                block.pop_back();
            newObjCustom += block + "\r\n";
        };
        for (const NationDef& n : nations)
        {
            int count = 0;
            for (const std::string& file : listGameDir("data\\objects\\buildings"))
            {
                std::string lower = Lower(file);
                if (lower.rfind(n.from, 0) != 0 || lower.size() < 9 || lower.compare(lower.size() - 5, 5, ".prop") != 0)
                    continue;
                std::string oldSid = lower.substr(0, lower.size() - 5);
                std::string newSid = n.sid + oldSid.substr(3);
                std::string text = readBase("data\\objects\\buildings\\" + lower);
                text = ReplacePropValue(text, "CustomName", oldSid, newSid);
                text = ReplacePropValue(text, "BaseName", oldSid, newSid);
                r.files.push_back({ "data\\objects\\buildings\\" + newSid + ".prop", n.mod, text });
                std::string entry = "\\data\\objects\\buildings\\" + oldSid + ".prop";
                std::string line = LineWith(buildingsObjects, entry);
                if (!line.empty())
                {
                    std::string added = line;
                    added.replace(added.find(entry), entry.size(), "\\data\\objects\\buildings\\" + newSid + ".prop");
                    add(kBuildingsObjects, InsertAfter(line, added));
                }
                cloneObjCustom(oldSid, newSid);
                g_locAlias[newSid] = oldSid;
                ++count;
            }
            AddNames(n.sid, n.name);
            if (n.name.empty())
                g_locAlias[n.sid] = n.from;
            LOG_INFO("[content] nation %s (id %d, like %s) from %s: %d building(s)", n.sid.c_str(), n.id, n.from.c_str(),
                     n.mod.c_str(), count);
        }
        if (!newObjCustom.empty())
            add(kObjCustom, "@find\r\nsection.begin\r\n@with\r\nsection.begin\r\n" + newObjCustom + "\r\n");
    }

    if (!nations.empty())
    {
        // Особые режимы старта (армия, пушки...) раздают юнитов по startingsettings.cfg — только нациям
        // из allowedcountries. Новая нация стоит везде, где стоит её шаблон.
        const std::string kStarting = "data\\game\\var\\startingsettings.cfg";
        std::string starting = readBase(kStarting);
        for (const NationDef& n : nations)
            for (const std::string& line : LinesWith(starting, "[*] = " + n.from))
            {
                std::string t = line;
                t.erase(t.find_last_not_of(" \t") + 1);
                if (t.size() < n.from.size() || t.compare(t.size() - n.from.size(), n.from.size(), n.from) != 0 ||
                    t.find("[*] = " + n.from) + 6 + n.from.size() != t.size())
                    continue; // "[*] = ukrXXX" и т.п.
                std::string added = line;
                added.replace(added.find("[*] = " + n.from), 6 + n.from.size(), "[*] = " + n.sid);
                add(kStarting, InsertAfter(line, added));
            }

        // remove: у нации нет этих юнитов — не нанимаются нигде, ИИ их не заказывает.
        std::string removeCalls;
        for (const NationDef& n : nations)
            for (const std::string& r : n.remove)
                removeCalls += "   if (csid='" + n.sid + "') then _ml_RemoveUnit(country, '" + r + "');\r\n";
        if (!removeCalls.empty())
        {
            add(kCountry,
                "@before _country_Init\r\n"
                "// modloader content.lua: убрать юнит у нации (найм и роль ИИ)\r\n"
                "procedure _ml_RemoveUnit(var country : TCountry; const sid : String);\r\n"
                "begin\r\n"
                "   var i, k : Integer;\r\n"
                "   for i:=0 to gc_country_maxfixedproduce-1 do\r\n"
                "   for k:=0 to gc_country_fixedproduce_maxcount-1 do\r\n"
                "   if (country.fixedproduce[i].build[k].id=sid) then\r\n"
                "   country.fixedproduce[i].build[k].id := '';\r\n"
                "   for i:=0 to gc_country_maxmembers-1 do\r\n"
                "   if (country.members[i]=sid) then\r\n"
                "   country.membersairole[i] := gc_ai_unit_none;\r\n"
                "end;\r\n\r\n"
                "@end _country_Init\r\n" + removeCalls + "\r\n");
        }

        // resources: прибавка к стартовым ресурсам нации в любом режиме старта (после раздачи юнитов).
        std::string give;
        for (const NationDef& n : nations)
            for (const auto& [res, amount] : n.resources)
                give += " if (gMap.players[i].csid='" + n.sid + "') then _res_AddResToPlayerByIndex(i, gc_resource_type_" + res +
                        ", " + std::to_string(amount) + ");";
        if (!give.empty())
        {
            const std::string kGenerate = "data\\scripts\\common.inc\\dogenerate.inc";
            std::string line = LineWith(readBase(kGenerate), "CreateStartPointPeasants(i, gMap.players[i].startx, gMap.players[i].starty);");
            if (line.empty())
                LOG_WARN("[content] start resources: CreateStartPointPeasants not found in dogenerate.inc — skipped");
            else
                add(kGenerate, InsertAfter(line, "      [*] = ;     " + give));
        }
    }
    g_nations = nations; // с номерами — для .content

    // ---- юниты ----
    std::string unitsObjects = readBase(kUnitsObjects);
    std::string mapping, restore, overrides;

    // Свой скелетный юнит: .glb -> .oss + .aaf + .actor + текстура, записи в actors.lib и units.mat.
    // Логика (.acl), а с ней и имена клипов, — родителя: недостающие клипы дописываются по правилам FillClips.
    auto MakeUnitModel = [&](UnitDef& u, const std::string& parentProp, const std::string& who) -> bool {
        const std::string kActorsLib = "data\\actors\\actors.lib", kUnitsMat = "data\\materials\\units\\units.mat";
        std::ifstream in(u.modDir / std::filesystem::path(std::u8string(u.model.file.begin(), u.model.file.end())), std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string glb = ss.str(), oss, err;
        if (glb.empty())
        {
            LOG_ERROR("[content] %s: model file %s not found", who.c_str(), u.model.file.c_str());
            return false;
        }
        std::vector<ModelConvert::Clip> clips;
        std::vector<std::string> notes;
        ModelConvert::SkelStats sst;
        ModelConvert::Atlas atlas;
        // Клипы персонажа: роли из content.lua, анимации из других .glb, угадывание, «на месте», падение при смерти.
        ModelConvert::AnimOptions anim;
        anim.roles = u.model.clips;
        anim.guessRoles = u.model.guessClips;
        anim.inPlace = u.model.inPlace;
        anim.fallDeath = u.model.fallDeath;
        for (const UnitModel::ExtraFile& ex : u.model.animations)
        {
            std::ifstream af(u.modDir / std::filesystem::path(std::u8string(ex.file.begin(), ex.file.end())), std::ios::binary);
            std::ostringstream as;
            as << af.rdbuf();
            if (as.str().empty())
            {
                LOG_ERROR("[content] %s: animation file %s (animations.%s) not found", who.c_str(), ex.file.c_str(), ex.clip.c_str());
                return false;
            }
            anim.extra.push_back({ ex.clip, as.str(), ex.animation, ex.file });
        }
        ModelConvert::SetDirectFrames(u.model.directFrames);
        ModelConvert::SetYaw(u.model.rotate);
        bool convertedOk = ModelConvert::GlbToOss(glb, "", &oss, &clips, &atlas, u.model.maxTexture ? u.model.maxTexture : 512,
                                                  static_cast<float>(u.model.scale), &sst, &notes, &err, &anim);
        ModelConvert::SetDirectFrames(false);
        ModelConvert::SetYaw(0);
        if (!convertedOk)
        {
            LOG_ERROR("[content] %s: %s", who.c_str(), err.c_str());
            return false;
        }
        for (const std::string& n : notes)
            LOG_WARN("[content] %s: %s", who.c_str(), n.c_str());
        for (const std::string& i : anim.info) // что сделано с клипами (роли, снос, падение) — автору персонажа, в modloader.log
            Console::Note("[content] %s: %s", who.c_str(), i.c_str());

        // Какие имена анимаций ждёт логика родителя: из его .aaf.
        std::string actorsLib = readBase(kActorsLib);
        std::string parentActor = ActorFileOf(actorsLib, PropValue(parentProp, "LODActorName"));
        std::string parentAafPath = PropValue(readBase(GameKey(parentActor)), "Animations.LoadFromFile");
        std::vector<std::string> required = ModelConvert::AafNames(readBase(GameKey(parentAafPath)));
        if (required.empty())
            LOG_WARN("[content] %s: cannot read the parent's animation names (%s) — the model's own clips are used as they are", who.c_str(), parentAafPath.c_str());
        std::vector<std::string> filled;
        ModelConvert::FillClips(&clips, required, &filled);
        for (const std::string& f : filled)
            LOG_INFO("[content] %s: clip %s", who.c_str(), f.c_str());

        // Текстура: картинка мода или картинки материалов .glb; альфа — маска цвета игрока при playercolor = true.
        std::string dds;
        if (!u.model.image.empty())
        {
            std::ifstream im(u.modDir / std::filesystem::path(std::u8string(u.model.image.begin(), u.model.image.end())), std::ios::binary);
            std::ostringstream is;
            is << im.rdbuf();
            if (is.str().empty() || !ModelConvert::ImageToDds(is.str(), u.model.playerColor, &dds, &err))
            {
                LOG_ERROR("[content] %s: image %s: %s", who.c_str(), u.model.image.c_str(), err.empty() ? "not found" : err.c_str());
                return false;
            }
        }
        else if (atlas.images.empty() || !ModelConvert::AtlasToDds(atlas, u.model.playerColor, &dds, &err))
        {
            LOG_ERROR("[content] %s: no texture in the .glb (give the material an image or a Base Color, or set image = \"...png\"): %s", who.c_str(), err.c_str());
            return false;
        }

        std::string sid = u.sid;
        std::string ossKey = "data\\actors\\units\\" + sid + ".oss", actorKey = "data\\actors\\units\\" + sid + ".actor",
                    aafKey = "data\\animations\\aaf\\" + sid + ".aaf", ddsKey = "data\\materials\\units\\" + sid + ".dds";
        std::string actorText = "section.begin {refurl=.\\data\\actors\\ref\\refunit.actor}\r\n   ShaderLODList.List[0].ShaderID = " +
                                std::to_string(ShaderForBones(sst.bones)) + "\r\n   Animations.LoadFromFile = .\\" + aafKey +
                                "\r\n   ActorList.Items[0].Name = " + sid + ".mesh\r\n   ActorList.Items[0].LODList.Items[0].MeshObjects.LoadFromFile = .\\" +
                                ossKey + "\r\nsection.end\r\n";
        r.files.push_back({ ossKey, u.mod, std::move(oss) });
        r.files.push_back({ aafKey, u.mod, ModelConvert::ClipsToAaf(clips) });
        r.files.push_back({ actorKey, u.mod, std::move(actorText) });
        r.files.push_back({ ddsKey, u.mod, std::move(dds) });
        add(kActorsLib, "@append\r\nsection.begin {refurl=.\\data\\actors\\ref\\refactors.lib; refkey=units}\r\n   LODActorName = " + sid +
                            "\r\n   LODActorFileName = .\\" + actorKey + "\r\nsection.end\r\n\r\n");
        add(kUnitsMat, "@append\r\nsection.begin {refurl=.\\data\\materials\\ref\\refunit.mat}\r\n   Material.Name = " + sid +
                           "\r\n   Material.Texture.image = .\\" + ddsKey + "\r\nsection.end\r\n\r\n");
        u.actor = sid;
        u.mesh = sid + ".mesh";
        u.material = sid;
        // Присоединённые части родителя (лошадь у драгуна, колёса у пушки, ...) нарисовались бы поверх своей модели.
        if (Lower(parentProp).find("autochildrenproperty") != std::string::npos && !u.model.keepChildren)
        {
            u.dropChildren = true;
            LOG_INFO("[content] %s: the parent has attached parts (horse, wheels...) — switched off, put them into your model "
                     "(children = true in model{} keeps them; not verified in the game)", who.c_str());
        }
        LOG_INFO("[content] %s: model %s -> %d vertices, %d triangles, %d bones, %d frames; clips: %s", who.c_str(), u.model.file.c_str(),
                 sst.verts, sst.tris, sst.bones, sst.frames, ClipList(clips).c_str());
        return true;
    };

    for (UnitDef u : g_units)
    {
        std::string who = u.mod + "/unit '" + u.sid + "'";
        std::string parentProp = readBase("data\\objects\\units\\" + u.from + ".prop");
        if (parentProp.empty())
        {
            LOG_ERROR("[content] %s: parent '%s' not found (data/objects/units/%s.prop)", who.c_str(), u.from.c_str(), u.from.c_str());
            continue;
        }
        bool badNation = false;
        for (const std::string& n : u.nations)
            if (!known.count(n))
            {
                LOG_ERROR("[content] %s: unknown nation '%s'", who.c_str(), n.c_str());
                badNation = true;
            }
        if (badNation)
            continue;
        if (!u.model.file.empty() && u.actor.empty() && !MakeUnitModel(u, parentProp, who))
            continue;

        // .prop — копия родителя со своим sid; модель, материал, анимации — родителя или свои.
        std::string text = parentProp;
        text = ReplacePropValue(text, "CustomName", u.from, u.sid);
        text = ReplacePropValue(text, "BaseName", u.from, u.sid);
        if (!u.actor.empty())
        {
            text = ReplacePropValue(text, "LODActorName", PropValue(parentProp, "LODActorName"), u.actor);
            text = ReplacePropValue(text, "DefaultMeshName", PropValue(parentProp, "DefaultMeshName"), u.mesh.empty() ? u.actor + ".mesh" : u.mesh);
        }
        if (!u.material.empty())
        {
            std::string old = PropValue(parentProp, "Mesh[0].DefaultMaterialName");
            text = ReplacePropValue(text, "Mesh[0].DefaultMaterialName", old, u.material);
            text = ReplacePropValue(text, "Mesh[0].UseableMaterials[0]", old, u.material);
        }
        if (!u.animations.empty())
            text = ReplacePropValue(text, "FrameAnimationCyclesLibName", PropValue(parentProp, "FrameAnimationCyclesLibName"), u.animations);
        if (u.dropChildren)
            text = DisableSection(text, "autochildrenproperty");
        r.files.push_back({ "data\\objects\\units\\" + u.sid + ".prop", u.mod, text });

        std::string entry = "\\data\\objects\\units\\" + u.from + ".prop";
        std::string line = LineWith(unitsObjects, entry);
        if (line.empty())
        {
            LOG_ERROR("[content] %s: parent is not in units.objects", who.c_str());
            continue;
        }
        std::string added = line;
        added.replace(added.find(entry), entry.size(), "\\data\\objects\\units\\" + u.sid + ".prop");
        add(kUnitsObjects, InsertAfter(line, added));

        // Иконка кнопки — копия иконки родителя (или указанного материала hud).
        std::string section = MaterialSection(hud, u.icon.empty() ? "icons.unit." + u.from : u.icon);
        if (section.empty())
            LOG_WARN("[content] %s: icon of '%s' not found in hud.mat — the button will have no picture", who.c_str(), u.from.c_str());
        else
        {
            size_t p = section.find("Material.Name = ");
            size_t e = section.find_first_of("\r\n", p);
            section.replace(p, e - p, "Material.Name = icons.unit." + u.sid);
            add(kHud, "@append\r\n" + section + "\r\n\r\n");
        }

        // Член нации: строка родителя _country_AddMember с другим sid и условием по нациям.
        std::string cond = Condition(u.nations);
        std::string memberLine = LineWith(country, "_country_AddMember(country, '" + u.from + "',");
        if (memberLine.empty())
        {
            LOG_ERROR("[content] %s: parent '%s' is not a nation member in country.script", who.c_str(), u.from.c_str());
            continue;
        }
        std::string call = memberLine.substr(memberLine.find("_country_AddMember("));
        call.replace(call.find("'" + u.from + "'"), u.from.size() + 2, "'" + u.sid + "'");
        add(kCountry, InsertAfter(memberLine, "      if " + cond + " then " + call));

        // Найм: везде, где нанимают родителя, — там же (клетка — своя или родителя).
        int produce = 0;
        for (const std::string& fp : LinesWith(country, "member, '" + u.from + "', "))
        {
            size_t c = fp.find("_country_AddFixedProduceWithAccessControl(");
            if (c == std::string::npos)
                continue;
            std::string call = fp.substr(c);
            size_t s = call.find("'" + u.from + "', ");
            std::string rest = call.substr(s + u.from.size() + 4); // "X, Y, ind, ..."
            size_t c1 = rest.find(','), c2 = rest.find(',', c1 + 1);
            std::string x = rest.substr(0, c1), y = rest.substr(c1 + 1, c2 - c1 - 1);
            if (u.cellX >= 0)
                x = std::to_string(u.cellX), y = " " + std::to_string(u.cellY);
            call = call.substr(0, s) + "'" + u.sid + "', " + x + "," + y + rest.substr(c2);
            add(kCountry, InsertAfter(fp, "      if " + cond + " then " + call));
            ++produce;
        }
        if (!produce)
            LOG_WARN("[content] %s: parent '%s' is not produced anywhere — '%s' can only be spawned by scripts", who.c_str(),
                     u.from.c_str(), u.sid.c_str());

        // Характеристики: _unit_InitBase считает новый тип как родителя, потом правки мода.
        mapping += " if (sid='" + u.sid + "') then begin sid := '" + u.from + "'; objprop.sid := sid; end;";
        std::string set;
        for (const auto& [f, v] : u.base)
            set += " objbase." + f + " := " + v + ";";
        for (const auto& [f, v] : u.prop)
            set += " objprop." + f + " := " + v + ";";
        if (!set.empty())
            overrides += "   if (objprop.sid='" + u.sid + "') then begin" + set + " end;\r\n";

        g_locAlias[u.sid] = u.from;
        AddNames(u.sid, u.name);
        AddNames(u.sid + ".ext", u.description);
        LOG_INFO("[content] unit %s (like %s) from %s: nations %zu, produced in %d place(s)", u.sid.c_str(), u.from.c_str(),
                 u.mod.c_str(), u.nations.size(), produce);
    }
    // ---- исторические сражения: копия блока сражения-шаблона в battles.cfg со своей картой ----
    const std::string kBattles = "data\\game\\var\\battles.cfg";
    std::string battles = g_battles.empty() ? std::string() : readBase(kBattles);
    std::string newBattles;
    for (const BattleDef& b : g_battles)
    {
        std::string who = b.mod + "/battle '" + b.sid + "'";
        std::error_code ec;
        fs::path mapFile = b.modDir / fs::path(std::u8string(b.map.begin(), b.map.end()));
        if (!fs::is_regular_file(mapFile, ec))
        {
            LOG_ERROR("[content] %s: map file not found: %s", who.c_str(), mapFile.string().c_str());
            continue;
        }
        size_t at = battles.find("      Name = " + b.from + "\r\n");
        if (at == std::string::npos)
            at = battles.find("      Name = " + b.from + "\n");
        size_t begin = at == std::string::npos ? at : battles.rfind("   [*] : struct.begin", at);
        size_t end = at == std::string::npos ? at : battles.find("\n   struct.end", at);
        if (begin == std::string::npos || end == std::string::npos)
        {
            LOG_ERROR("[content] %s: template battle '%s' not found in battles.cfg", who.c_str(), b.from.c_str());
            continue;
        }
        end = battles.find('\n', end + 1);
        std::string block = battles.substr(begin, (end == std::string::npos ? battles.size() : end) - begin);
        std::string key = "data\\maps\\missions\\" + b.sid + ".map";
        block = ReplacePropValue(block, "Name", b.from, b.sid);
        block = ReplacePropValue(block, "LocaleName", b.from + ".name", b.sid + ".name");
        block = ReplacePropValue(block, "LocaleDescr", b.from + ".description", b.sid + ".description");
        block = ReplacePropValue(block, "MapPath", PropValue(block, "MapPath"), ".\\" + key);
        if (b.maxPlayers > 0)
            block = ReplacePropValue(block, "MaxPlayers", PropValue(block, "MaxPlayers"), std::to_string(b.maxPlayers));
        while (!block.empty() && (block.back() == '\n' || block.back() == '\r'))
            block.pop_back();
        newBattles += block + "\r\n";
        r.links.push_back({ key, b.mod, mapFile.string() });
        AddNames(b.sid + ".name", b.name);
        AddNames(b.sid + ".description", b.description);
        if (b.name.empty())
            g_locAlias[b.sid] = b.from;
        LOG_INFO("[content] battle %s (like %s) from %s: %s", b.sid.c_str(), b.from.c_str(), b.mod.c_str(), b.map.c_str());
    }
    if (!newBattles.empty())
        add(kBattles, "@find\r\nbattles : section.begin\r\n@with\r\nbattles : section.begin\r\n" + newBattles + "\r\n");

    if (!mapping.empty())
    {
        add(kUnit, "@begin _unit_InitBase\r\n   var mlContentSid : String;\r\n\r\n");
        add(kUnit, ReplaceText("      objprop.id := id;", "      objprop.id := id;\r\n      mlContentSid := sid;" + mapping));
        add(kUnit, "@end _unit_InitBase\r\n   if (mlContentSid<>'') and (mlContentSid<>objprop.sid) then begin objprop.sid := mlContentSid; objbase.sid := mlContentSid; end;\r\n" +
                       overrides + "\r\n");
    }

    for (auto& [key, text] : patch)
        r.patches.push_back({ key, me, "@@ generated from content.lua\r\n" + text });
    return r;
}

// ---------- перехват локализации ----------

namespace
{
    // sub_5DE22C(eax = таблицы, edx = id таблицы, ecx = ключ, [esp+4] = var Result, [esp+8] = флаг), ret 8.
    // Её зовут GetLocaleTableListItemByID и сам движок (подсказки, %include%).
    constexpr uintptr_t VaLocaleItem = 0x5DE22C;
    constexpr uintptr_t VaLStrAsg = 0x405454;
    void* oLocaleItem = nullptr;
    void* g_lstrAsg = nullptr;

    struct Decision { int text; const char* value; };
    thread_local Decision g_decision; // хук возвращает указатель — у каждого потока свой
    // Язык читают/обновляют разные потоки (хук локализации + фоновые): всё под мьютексом.
    // Вызов натива игры оставлен ВНЕ лока (он сам может читать локализацию через этот же хук),
    // под локом — только счётчик, чтение и запись кэша.
    std::mutex g_langMutex;
    std::string g_lang;
    int g_langCheck = 0;

    std::string CurrentLang()
    {
        {
            std::lock_guard lock(g_langMutex);
            if (!g_lang.empty() && ++g_langCheck % 500 != 0)
                return g_lang;
        }
        std::string fresh;
        if (const NativeCall::Signature* sig = NativeCall::Find("GetLocaleTableListFileName"))
        {
            NativeCall::Value v;
            std::string error;
            if (NativeCall::Invoke(*sig, {}, &v, &error))
            {
                std::string p = Lower(v.s);
                size_t e = p.find_last_of("\\/");
                size_t b = e == std::string::npos ? std::string::npos : p.find_last_of("\\/", e - 1);
                if (b != std::string::npos)
                    fresh = p.substr(b + 1, e - b - 1);
            }
        }
        std::lock_guard lock(g_langMutex);
        ++g_langCheck;
        if (!fresh.empty())
            g_lang = fresh;
        return g_lang;
    }

    const char* Pick(const std::string& key, const Names& names, const std::string& lang)
    {
        auto it = names.find(lang);
        if (it == names.end()) it = names.find("*");
        if (it == names.end()) it = names.find("en");
        if (it == names.end()) it = names.begin();
        std::string cacheKey = key + "|" + it->first;
        auto c = g_locCache.find(cacheKey);
        if (c == g_locCache.end())
            c = g_locCache.emplace(cacheKey, GameApi::DelphiString(Text::Utf8ToAnsi(it->second))).first;
        return c->second.get();
    }

    // null — как есть; text=1 — вернуть value; text=0 — искать по ключу value (родитель).
    Decision* __cdecl DecideLocale(const char* table, const char* key)
    {
        Hooks::InFlight inFlight; // naked-хук выше считает здесь
        if (!key || !*key)
            return nullptr;
        thread_local bool inside = false; // натив языка сам может читать локализацию
        if (inside)
            return nullptr;
        inside = true;
        std::string lang = CurrentLang(); // вне лока: зовёт натив игры
        inside = false;
        std::lock_guard lock(g_locMutex);
        std::string k = Lower(key);
        if (auto t = g_locText.find(k); t != g_locText.end())
        {
            g_decision = { 1, Pick(k, t->second, lang) };
            return &g_decision;
        }
        // "mlserdiuk" / "mlserdiuk.ext" -> "serdiuk" / "serdiuk.ext"
        size_t dot = k.find('.');
        std::string head = k.substr(0, dot);
        if (auto a = g_locAlias.find(head); a != g_locAlias.end())
        {
            std::string alias = a->second + (dot == std::string::npos ? "" : k.substr(dot));
            auto c = g_locCache.find("@" + alias);
            if (c == g_locCache.end())
                c = g_locCache.emplace("@" + alias, GameApi::DelphiString(alias)).first;
            g_decision = { 0, c->second.get() };
            return &g_decision;
        }
        (void)table;
        return nullptr;
    }

    __declspec(naked) void hkLocaleItem()
    {
        __asm
        {
            push eax
            push edx
            push ecx
            push ecx
            push edx
            call DecideLocale
            add esp, 8
            pop ecx
            pop edx
            test eax, eax
            jz passthrough
            cmp dword ptr [eax], 0
            je alias
            // своя строка: Result := value; ret 8
            mov edx, [eax+4]
            pop eax
            mov eax, [esp+4]
            call g_lstrAsg
            ret 8
        alias:
            mov ecx, [eax+4]
        passthrough:
            pop eax
            jmp oLocaleItem
        }
    }
}

bool Content::InstallLocale()
{
    {
        std::lock_guard lock(g_locMutex);
        if (g_locText.empty() && g_locAlias.empty())
            return true;
    }
    g_lstrAsg = GameApi::Addr(VaLStrAsg);
    return Hooks::CreateRaw("Locale item", GameApi::Addr(VaLocaleItem), reinterpret_cast<void*>(hkLocaleItem), &oLocaleItem);
}

void Content::Print()
{
    if (g_nations.empty() && g_units.empty() && g_battles.empty() && g_models.empty())
    {
        Console::Print("No content.lua definitions. A mod can add nations and unit types: see MODDING.md");
        return;
    }
    for (const NationDef& n : g_nations)
        Console::Print("  nation %-10s id %-3d like %-4s  (%s)", n.sid.c_str(), n.id, n.from.c_str(), n.mod.c_str());
    for (const ModelDef& m : g_models)
        Console::Print("  model  %-24s -> %s  (%s)", m.file.c_str(), m.osm.c_str(), m.mod.c_str());
    for (const BattleDef& b : g_battles)
        Console::Print("  battle %-14s like %-14s map %s  (%s)", b.sid.c_str(), b.from.c_str(), b.map.c_str(), b.mod.c_str());
    for (const UnitDef& u : g_units)
    {
        std::string ns;
        for (const std::string& n : u.nations)
            ns += (ns.empty() ? "" : ",") + n;
        Console::Print("  unit   %-14s like %-14s nations %s%s  (%s)", u.sid.c_str(), u.from.c_str(), ns.c_str(),
                       u.model.file.empty() ? "" : ("  model " + u.model.file).c_str(), u.mod.c_str());
    }
}

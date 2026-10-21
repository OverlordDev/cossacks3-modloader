#include "pch.h"
#include "EnvColors.h"
#include "Engine.h"
#include "GameApi.h"

namespace
{
    constexpr uintptr_t VaGetRenderTree = 0x7101F0; // (eax = проект) -> дерево рендера

    constexpr uintptr_t OffProject      = 0x4C;  // движок скриптов -> проект
    constexpr uintptr_t OffTreeHolder   = 0xB8;  // дерево рендера -> объект-хозяин (sub_705E08)
    constexpr uintptr_t OffHolderColors = 0xA8;  // хозяин -> TXColorTableInterface (как в нативе SetCurrentColorTableIndex)
    constexpr uintptr_t OffIfaceTables  = 0x38;  // интерфейс -> TXStaticColorTables
    constexpr uintptr_t OffIfaceCurrent = 0x40;  // интерфейс -> номер текущей таблицы
    constexpr uintptr_t OffTablesList   = 0x04;  // коллекция -> TList
    constexpr uintptr_t OffListItems    = 0x08;  // список -> массив указателей
    constexpr uintptr_t OffListCount    = 0x0C;  // список -> количество

    struct Layout
    {
        const char* name;
        uint16_t offset;
        EnvColors::Kind kind;
    };

    // Порядок и имена — как в colors.lib (statictables). FogBack лежит по нечётному адресу (+41h):
    // движок читает его так же, поэтому копируем побайтно.
    const Layout kLayout[] = {
        { "SkyDomeHorizon",         0x04, EnvColors::Kind::Color },
        { "SkyDomeTop",             0x08, EnvColors::Kind::Color },
        { "Fog",                    0x0C, EnvColors::Kind::Color },
        { "Ambient",                0x10, EnvColors::Kind::Color },
        { "CloudFogColor",          0x14, EnvColors::Kind::Color },
        { "CloudColor",             0x18, EnvColors::Kind::Color },
        { "LSAmbient",              0x1C, EnvColors::Kind::Color },
        { "LSDiffuse",              0x20, EnvColors::Kind::Color },
        { "LSSpecular",             0x24, EnvColors::Kind::Color },
        { "MoonAmbient",            0x28, EnvColors::Kind::Color },
        { "MoonDiffuse",            0x2C, EnvColors::Kind::Color },
        { "MoonSpecular",           0x30, EnvColors::Kind::Color },
        { "ShadowBlendingDiffuse",  0x34, EnvColors::Kind::Color },
        { "FogStart",               0x38, EnvColors::Kind::U16 },
        { "FogEnd",                 0x3A, EnvColors::Kind::U16 },
        { "FogMode",                0x3C, EnvColors::Kind::U8 },
        { "HFogStart",              0x3E, EnvColors::Kind::U16 },
        { "HFogMode",               0x40, EnvColors::Kind::U8 },
        { "FogBack",                0x41, EnvColors::Kind::Color },
        { "CloudFogBackColor",      0x4C, EnvColors::Kind::Color },
    };

    const Layout* Find(const std::string& name)
    {
        for (const Layout& f : kLayout)
            if (name == f.name)
                return &f;
        return nullptr;
    }

    uint8_t* Interface()
    {
        uint8_t* engine = Engine::ScriptEngine();
        if (!engine)
            return nullptr;
        uint8_t* project = *reinterpret_cast<uint8_t**>(engine + OffProject);
        if (!project)
            return nullptr;

        void* fn = GameApi::Addr(VaGetRenderTree);
        uint8_t* tree;
        __asm
        {
            mov eax, project
            call fn
            mov tree, eax
        }
        uint8_t* holder = tree ? *reinterpret_cast<uint8_t**>(tree + OffTreeHolder) : nullptr;
        return holder ? *reinterpret_cast<uint8_t**>(holder + OffHolderColors) : nullptr;
    }

    uint8_t* TablesList()
    {
        uint8_t* iface = Interface();
        if (!iface)
            return nullptr;
        uint8_t* tables = *reinterpret_cast<uint8_t**>(iface + OffIfaceTables);
        return tables ? *reinterpret_cast<uint8_t**>(tables + OffTablesList) : nullptr;
    }

    // Таблица с проверками: номер < 0 означает текущую.
    uint8_t* Resolve(int index, std::string* error)
    {
        uint8_t* iface = Interface();
        uint8_t* list = TablesList();
        if (!iface || !list)
        {
            if (error) *error = "colour tables are not loaded yet (no scene)";
            return nullptr;
        }
        if (index < 0)
        {
            index = *reinterpret_cast<int*>(iface + OffIfaceCurrent);
            if (index < 0)
            {
                if (error) *error = "no static colour table is selected (colour comes from the time-of-day palette); "
                                    "select one with gfx.light{ table = N } or pass the table number";
                return nullptr;
            }
        }
        int count = *reinterpret_cast<int*>(list + OffListCount);
        if (index >= count)
        {
            if (error) *error = "no colour table #" + std::to_string(index) + " (there are " + std::to_string(count) + ")";
            return nullptr;
        }
        uint8_t** items = *reinterpret_cast<uint8_t***>(list + OffListItems);
        return items ? items[index] : nullptr;
    }

    double Clamp255(double v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
}

const std::vector<EnvColors::Field>& EnvColors::Fields()
{
    static const std::vector<Field> fields = [] {
        std::vector<Field> v;
        for (const Layout& f : kLayout)
            v.push_back({ f.name, f.kind });
        return v;
    }();
    return fields;
}

bool EnvColors::Available()
{
    return Count() > 0;
}

int EnvColors::Count()
{
    uint8_t* list = TablesList();
    return list ? *reinterpret_cast<int*>(list + OffListCount) : 0;
}

int EnvColors::Current()
{
    uint8_t* iface = Interface();
    return iface ? *reinterpret_cast<int*>(iface + OffIfaceCurrent) : -1;
}

bool EnvColors::Get(int table, const std::string& field, std::vector<double>* out, std::string* error)
{
    const Layout* f = Find(field);
    if (!f)
    {
        if (error) *error = "unknown colour-table field '" + field + "'";
        return false;
    }
    uint8_t* item = Resolve(table, error);
    if (!item)
        return false;

    const uint8_t* p = item + f->offset;
    out->clear();
    switch (f->kind)
    {
    case Kind::Color: for (int i = 0; i < 4; ++i) out->push_back(p[i]); break;
    case Kind::U16:   { uint16_t v; memcpy(&v, p, sizeof v); out->push_back(v); break; }
    case Kind::U8:    out->push_back(*p); break;
    }
    return true;
}

bool EnvColors::Set(int table, const std::string& field, const std::vector<double>& value, std::string* error)
{
    const Layout* f = Find(field);
    if (!f)
    {
        if (error) *error = "unknown colour-table field '" + field + "'";
        return false;
    }
    uint8_t* item = Resolve(table, error);
    if (!item)
        return false;

    uint8_t* p = item + f->offset;
    switch (f->kind)
    {
    case Kind::Color:
        // {r, g, b} или {r, g, b, a}: альфу, если не указана, оставляем как есть.
        if (value.size() != 3 && value.size() != 4)
        {
            if (error) *error = field + " needs 3 or 4 numbers (r, g, b[, a]) in 0..255";
            return false;
        }
        for (size_t i = 0; i < value.size(); ++i)
            p[i] = static_cast<uint8_t>(Clamp255(value[i]) + 0.5);
        break;
    case Kind::U16:
    {
        if (value.size() != 1) { if (error) *error = field + " needs one number"; return false; }
        double v = value[0] < 0 ? 0 : (value[0] > 65535 ? 65535 : value[0]);
        uint16_t w = static_cast<uint16_t>(v);
        memcpy(p, &w, sizeof w);
        break;
    }
    case Kind::U8:
        if (value.size() != 1) { if (error) *error = field + " needs one number"; return false; }
        *p = static_cast<uint8_t>(Clamp255(value[0]));
        break;
    }
    return true;
}

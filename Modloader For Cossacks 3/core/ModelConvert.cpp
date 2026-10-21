#include "pch.h"
#include "ModelConvert.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <vector>
#include <wincodec.h>

#pragma comment(lib, "windowscodecs.lib")

bool EncodeDds(const std::vector<uint8_t>& px, UINT w, UINT h, std::string* dds);

namespace
{
    constexpr float kGutter = 1.0f / 32; // поле клетки атласа (доля её стороны)

    // ---------- маленький JSON: хватает для glTF ----------

    struct Json
    {
        enum Type { Null, Bool, Number, String, Array, Object } type = Null;
        double number = 0;
        bool boolean = false;
        std::string string;
        std::vector<Json> array;
        std::vector<std::pair<std::string, Json>> object;

        const Json* Get(const char* key) const
        {
            for (const auto& [k, v] : object)
                if (k == key)
                    return &v;
            return nullptr;
        }
        const Json* At(size_t i) const { return type == Array && i < array.size() ? &array[i] : nullptr; }
        double Num(const char* key, double def) const
        {
            const Json* v = Get(key);
            return v && v->type == Number ? v->number : def;
        }
        int Int(const char* key, int def) const { return static_cast<int>(Num(key, def)); }
        std::string Str(const char* key) const
        {
            const Json* v = Get(key);
            return v && v->type == String ? v->string : std::string();
        }
    };

    class JsonParser
    {
    public:
        explicit JsonParser(const std::string& s) : m_s(s) {}

        bool Parse(Json* out)
        {
            if (!Value(out, 0))
                return false;
            Skip();
            return m_i == m_s.size() || m_s[m_i] == '\0' || m_s[m_i] == ' ';
        }

    private:
        const std::string& m_s;
        size_t m_i = 0;

        void Skip()
        {
            while (m_i < m_s.size() && (m_s[m_i] == ' ' || m_s[m_i] == '\t' || m_s[m_i] == '\n' || m_s[m_i] == '\r'))
                ++m_i;
        }

        bool Literal(const char* word)
        {
            size_t n = strlen(word);
            if (m_s.compare(m_i, n, word) != 0)
                return false;
            m_i += n;
            return true;
        }

        bool Str(std::string* out)
        {
            if (m_i >= m_s.size() || m_s[m_i] != '"')
                return false;
            ++m_i;
            while (m_i < m_s.size() && m_s[m_i] != '"')
            {
                char c = m_s[m_i++];
                if (c != '\\')
                {
                    *out += c;
                    continue;
                }
                if (m_i >= m_s.size())
                    return false;
                char e = m_s[m_i++];
                switch (e)
                {
                case 'n': *out += '\n'; break;
                case 't': *out += '\t'; break;
                case 'r': *out += '\r'; break;
                case 'b': *out += '\b'; break;
                case 'f': *out += '\f'; break;
                case 'u':
                {
                    if (m_i + 4 > m_s.size())
                        return false;
                    unsigned cp = strtoul(m_s.substr(m_i, 4).c_str(), nullptr, 16);
                    m_i += 4;
                    if (cp < 0x80)
                        *out += static_cast<char>(cp);
                    else if (cp < 0x800)
                    {
                        *out += static_cast<char>(0xC0 | (cp >> 6));
                        *out += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                    else
                    {
                        *out += static_cast<char>(0xE0 | (cp >> 12));
                        *out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        *out += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                    break;
                }
                default: *out += e; break; // \" \\ \/
                }
            }
            if (m_i >= m_s.size())
                return false;
            ++m_i;
            return true;
        }

        bool Value(Json* out, int depth)
        {
            if (depth > 64)
                return false;
            Skip();
            if (m_i >= m_s.size())
                return false;
            char c = m_s[m_i];
            if (c == '{')
            {
                out->type = Json::Object;
                ++m_i;
                Skip();
                if (m_i < m_s.size() && m_s[m_i] == '}')
                    return ++m_i, true;
                for (;;)
                {
                    Skip();
                    std::string key;
                    if (!Str(&key))
                        return false;
                    Skip();
                    if (m_i >= m_s.size() || m_s[m_i++] != ':')
                        return false;
                    Json v;
                    if (!Value(&v, depth + 1))
                        return false;
                    out->object.emplace_back(std::move(key), std::move(v));
                    Skip();
                    if (m_i < m_s.size() && m_s[m_i] == ',')
                    {
                        ++m_i;
                        continue;
                    }
                    return m_i < m_s.size() && m_s[m_i++] == '}';
                }
            }
            if (c == '[')
            {
                out->type = Json::Array;
                ++m_i;
                Skip();
                if (m_i < m_s.size() && m_s[m_i] == ']')
                    return ++m_i, true;
                for (;;)
                {
                    Json v;
                    if (!Value(&v, depth + 1))
                        return false;
                    out->array.push_back(std::move(v));
                    Skip();
                    if (m_i < m_s.size() && m_s[m_i] == ',')
                    {
                        ++m_i;
                        continue;
                    }
                    return m_i < m_s.size() && m_s[m_i++] == ']';
                }
            }
            if (c == '"')
            {
                out->type = Json::String;
                return Str(&out->string);
            }
            if (Literal("true"))
                return out->type = Json::Bool, out->boolean = true, true;
            if (Literal("false"))
                return out->type = Json::Bool, true;
            if (Literal("null"))
                return true;
            char* end = nullptr;
            out->number = strtod(m_s.c_str() + m_i, &end);
            if (end == m_s.c_str() + m_i)
                return false;
            out->type = Json::Number;
            m_i = end - m_s.c_str();
            return true;
        }
    };

    // ---------- матрицы glTF (по столбцам) ----------

    struct Mat { double m[16]; };

    Mat Identity()
    {
        Mat r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
        return r;
    }

    Mat Mul(const Mat& a, const Mat& b)
    {
        Mat r{};
        for (int c = 0; c < 4; ++c)
            for (int row = 0; row < 4; ++row)
                for (int k = 0; k < 4; ++k)
                    r.m[c * 4 + row] += a.m[k * 4 + row] * b.m[c * 4 + k];
        return r;
    }

    Mat NodeMatrix(const Json& node)
    {
        if (const Json* mj = node.Get("matrix"); mj && mj->type == Json::Array && mj->array.size() == 16)
        {
            Mat r;
            for (int i = 0; i < 16; ++i)
                r.m[i] = mj->array[i].number;
            return r;
        }
        double t[3] = { 0, 0, 0 }, q[4] = { 0, 0, 0, 1 }, s[3] = { 1, 1, 1 };
        auto read = [&](const char* key, double* dst, size_t n) {
            if (const Json* v = node.Get(key); v && v->type == Json::Array && v->array.size() == n)
                for (size_t i = 0; i < n; ++i)
                    dst[i] = v->array[i].number;
        };
        read("translation", t, 3);
        read("rotation", q, 4);
        read("scale", s, 3);
        double x = q[0], y = q[1], z = q[2], w = q[3];
        double r[9] = {
            1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),     // столбец 0
            2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),     // столбец 1
            2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y),     // столбец 2
        };
        Mat m = Identity();
        for (int c = 0; c < 3; ++c)
            for (int row = 0; row < 3; ++row)
                m.m[c * 4 + row] = r[c * 3 + row] * s[c];
        m.m[12] = t[0];
        m.m[13] = t[1];
        m.m[14] = t[2];
        return m;
    }

    double Det3(const Mat& a)
    {
        const double* m = a.m;
        return m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);
    }

    // ---------- чтение данных glTF ----------

    struct Glb
    {
        Json json;
        const char* bin = nullptr;
        size_t binSize = 0;
    };

    int Components(const std::string& type)
    {
        return type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : type == "MAT4" ? 16 : 0;
    }

    int ComponentBytes(int ct)
    {
        return ct == 5126 || ct == 5125 ? 4 : ct == 5123 || ct == 5122 ? 2 : ct == 5121 || ct == 5120 ? 1 : 0;
    }

    // Любой accessor -> числа (float или целые, нормализованные — в 0..1).
    bool ReadAccessor(const Glb& g, int index, std::vector<double>* out, int* comps, std::string* error)
    {
        const Json* acc = g.json.Get("accessors") ? g.json.Get("accessors")->At(index) : nullptr;
        if (!acc)
            return *error = "accessor " + std::to_string(index) + " not found", false;
        int n = Components(acc->Str("type"));
        int ct = acc->Int("componentType", 0);
        int cb = ComponentBytes(ct);
        int count = acc->Int("count", 0);
        if (!n || !cb)
            return *error = "unsupported accessor type", false;
        if (acc->Get("sparse"))
            return *error = "sparse accessors are not supported (apply modifiers/shape keys before export)", false;
        const Json* bv = g.json.Get("bufferViews") ? g.json.Get("bufferViews")->At(acc->Int("bufferView", -1)) : nullptr;
        if (!bv)
            return *error = "accessor without bufferView", false;
        if (bv->Int("buffer", 0) != 0)
            return *error = "only one embedded buffer is supported: export as .glb", false;
        size_t stride = bv->Int("byteStride", 0) ? bv->Int("byteStride", 0) : static_cast<size_t>(n) * cb;
        size_t base = static_cast<size_t>(bv->Int("byteOffset", 0)) + acc->Int("byteOffset", 0);
        if (count > 0 && base + stride * (count - 1) + static_cast<size_t>(n) * cb > g.binSize)
            return *error = "accessor goes past the end of the binary chunk", false;
        bool normalized = acc->Get("normalized") && acc->Get("normalized")->boolean;
        out->resize(static_cast<size_t>(count) * n);
        for (int i = 0; i < count; ++i)
            for (int c = 0; c < n; ++c)
            {
                const char* p = g.bin + base + stride * i + static_cast<size_t>(c) * cb;
                double v = 0;
                switch (ct)
                {
                case 5126: { float f; memcpy(&f, p, 4); v = f; break; }
                case 5125: { uint32_t u; memcpy(&u, p, 4); v = u; break; }
                case 5123: { uint16_t u; memcpy(&u, p, 2); v = normalized ? u / 65535.0 : u; break; }
                case 5122: { int16_t u; memcpy(&u, p, 2); v = normalized ? std::max(u / 32767.0, -1.0) : u; break; }
                case 5121: { uint8_t u = static_cast<uint8_t>(*p); v = normalized ? u / 255.0 : u; break; }
                case 5120: { int8_t u = static_cast<int8_t>(*p); v = normalized ? std::max(u / 127.0, -1.0) : u; break; }
                }
                (*out)[static_cast<size_t>(i) * n + c] = v;
            }
        *comps = n;
        return true;
    }

    bool ParseGlb(const std::string& data, Glb* g, std::string* error)
    {
        auto u32 = [&](size_t at) { uint32_t v; memcpy(&v, data.data() + at, 4); return v; };
        if (data.size() < 20 || u32(0) != 0x46546C67) // "glTF"
            return *error = "not a .glb file (export glTF Binary from Blender)", false;
        if (u32(4) != 2)
            return *error = "only glTF 2.0 is supported", false;
        size_t at = 12;
        std::string json;
        while (at + 8 <= data.size())
        {
            uint32_t len = u32(at), type = u32(at + 4);
            if (at + 8 + len > data.size())
                return *error = "truncated .glb", false;
            if (type == 0x4E4F534A)
                json.assign(data.data() + at + 8, len);
            else if (type == 0x004E4942)
            {
                g->bin = data.data() + at + 8;
                g->binSize = len;
            }
            at += 8 + ((len + 3) & ~3u);
        }
        if (json.empty() || !JsonParser(json).Parse(&g->json))
            return *error = "cannot read the JSON part of the .glb", false;
        return true;
    }

    // Номер картинки (glTF images[]) базового цвета материала primitive, -1 — нет.
    // ---------- материалы: раскладка текстур ----------

    struct Rgba { uint8_t v[4] = { 255, 255, 255, 255 }; }; // BGRA, как отдаёт WIC

    // Куда попал материал: клетка атласа и, у материала без картинки, номер его цвета в палитре.
    struct MatSlot { int cell = -1, color = -1; bool set = false; };

    // sRGB <-> линейный свет. Цвета в glTF линейные, в текстуре — sRGB; усреднять пиксели (атлас,
    // мип-уровни) тоже надо в линейном, иначе картинка меняет яркость.
    const float* Linear()
    {
        static float t[256];
        static const bool once = [] {
            for (int i = 0; i < 256; ++i)
            {
                double c = i / 255.0;
                t[i] = static_cast<float>(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
            }
            return true;
        }();
        (void)once;
        return t;
    }

    uint8_t ToSrgb(double v)
    {
        v = std::clamp(v, 0.0, 1.0);
        double s = v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
        return static_cast<uint8_t>(s * 255.0 + 0.5);
    }

    int BaseColorImage(const Glb& g, const Json& mat)
    {
        const Json* pbr = mat.Get("pbrMetallicRoughness");
        const Json* tex = pbr ? pbr->Get("baseColorTexture") : nullptr;
        const Json* textures = g.json.Get("textures");
        const Json* t = tex && textures ? textures->At(tex->Int("index", -1)) : nullptr;
        return t ? t->Int("source", -1) : -1;
    }

    // Цвет материала без картинки: baseColorFactor (линейный) -> sRGB. Альфа в игре — маска цвета игрока,
    // а не прозрачность, поэтому у сплошного цвета она 0: такой материал не перекрашивается.
    Rgba BaseColorFactor(const Json& mat)
    {
        double f[3] = { 1, 1, 1 };
        const Json* pbr = mat.Get("pbrMetallicRoughness");
        if (const Json* v = pbr ? pbr->Get("baseColorFactor") : nullptr)
            for (size_t i = 0; i < 3 && i < v->array.size(); ++i)
                f[i] = v->array[i].number;
        Rgba c;
        c.v[0] = ToSrgb(f[2]);
        c.v[1] = ToSrgb(f[1]);
        c.v[2] = ToSrgb(f[0]);
        c.v[3] = 0;
        return c;
    }

    std::string ImageBytes(const Glb& g, int index)
    {
        const Json* images = g.json.Get("images");
        const Json* img = images ? images->At(index) : nullptr;
        const Json* views = g.json.Get("bufferViews");
        const Json* bv = img && views ? views->At(img->Int("bufferView", -1)) : nullptr;
        if (!bv)
            return {};
        size_t off = bv->Int("byteOffset", 0), len = bv->Int("byteLength", 0);
        return off + len <= g.binSize ? std::string(g.bin + off, len) : std::string();
    }

    // Раскладка текстур на весь .glb (у всех частей здания она одна, чтобы совпала): по куску атласа на
    // каждый материал с картинкой плюс один кусок-палитра на все материалы без картинки. Порядок — как
    // материалы встречаются в файле. slotOf[номер материала], последний элемент — материал по умолчанию
    // (primitive без material: по glTF это белый).
    // Кусок — на материал, а не на картинку: два материала на одной картинке берут из неё разные места
    // (и по-разному её повторяют), в атласе это разные куски.
    // baseColorFactor у материала с картинкой не учитывается — Blender пишет туда 1 (окраска картинки
    // цветом в игре всё равно делается маской цвета игрока).
    void MaterialSlots(const Glb& g, std::vector<MatSlot>* slotOf, std::vector<int>* images, std::vector<Rgba>* palette)
    {
        const Json* mats = g.json.Get("materials");
        size_t n = mats ? mats->array.size() : 0;
        slotOf->assign(n + 1, MatSlot{});
        auto use = [&](int mi) {
            size_t k = mi >= 0 && mi < static_cast<int>(n) ? static_cast<size_t>(mi) : n;
            MatSlot& s = (*slotOf)[k];
            if (s.set)
                return;
            s.set = true;
            int img = k < n ? BaseColorImage(g, *mats->At(k)) : -1;
            if (img >= 0)
            {
                s.cell = static_cast<int>(images->size());
                images->push_back(img);
                return;
            }
            Rgba c = k < n ? BaseColorFactor(*mats->At(k)) : Rgba{};
            for (size_t i = 0; i < palette->size(); ++i)
                if (memcmp((*palette)[i].v, c.v, 4) == 0)
                {
                    s.color = static_cast<int>(i);
                    return;
                }
            s.color = static_cast<int>(palette->size());
            palette->push_back(c);
        };
        if (const Json* meshes = g.json.Get("meshes"))
            for (const Json& m : meshes->array)
                if (const Json* prims = m.Get("primitives"))
                    for (const Json& p : prims->array)
                        if (p.Int("mode", 4) == 4)
                            use(p.Int("material", -1));
        if (!palette->empty()) // палитра — последний кусок атласа
            for (MatSlot& s : *slotOf)
                if (s.color >= 0)
                    s.cell = static_cast<int>(images->size());
    }

    // Какой кусок своей картинки использует каждый материал: границы UV по всем мешам файла (не только
    // конвертируемой части — раскладка одна на весь .glb). UV здесь уже игровые: v снизу.
    struct Box { float u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f; };

    double TriArea(const double* a, const double* b, const double* c)
    {
        double u[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
        double v[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
        double n[3] = { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
        return 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    }

    bool MaterialBoxes(const Glb& g, const std::vector<MatSlot>& slotOf, size_t cells, std::vector<Box>* boxes)
    {
        boxes->assign(cells, Box{});
        const Json* meshes = g.json.Get("meshes");
        if (!meshes)
            return true;
        for (const Json& m : meshes->array)
        {
            const Json* prims = m.Get("primitives");
            if (!prims)
                continue;
            for (const Json& p : prims->array)
            {
                const Json* attrs = p.Get("attributes");
                if (p.Int("mode", 4) != 4 || !attrs || !attrs->Get("TEXCOORD_0"))
                    continue;
                int mi = p.Int("material", -1);
                const MatSlot& s = slotOf[mi >= 0 && mi + 1 < static_cast<int>(slotOf.size()) ? mi : slotOf.size() - 1];
                if (s.cell < 0 || s.color >= 0) // цвет: развёртка не нужна
                    continue;
                std::vector<double> t;
                int tc = 0;
                std::string ignore;
                if (!ReadAccessor(g, attrs->Int("TEXCOORD_0", -1), &t, &tc, &ignore) || tc != 2)
                    continue;
                Box& b = (*boxes)[s.cell];
                for (size_t i = 0; i + 1 < t.size(); i += 2)
                {
                    float u = static_cast<float>(t[i]), v = static_cast<float>(1.0 - t[i + 1]);
                    b.u0 = std::min(b.u0, u);
                    b.u1 = std::max(b.u1, u);
                    b.v0 = std::min(b.v0, v);
                    b.v1 = std::max(b.v1, v);
                }
            }
        }
        return true;
    }

    // Палитра цветов материалов как картинка: квадратная сетка сплошных клеток, UV таких вершин —
    // центр своей клетки. Сторона клетки кратна 4 (блок DXT), лишние клетки — последним цветом.
    constexpr unsigned kPaletteBlock = 8;

    ModelConvert::Tex PaletteTex(const std::vector<Rgba>& palette, int cols)
    {
        ModelConvert::Tex t;
        t.w = t.h = static_cast<unsigned>(cols) * kPaletteBlock;
        t.raw.assign(static_cast<size_t>(t.w) * t.h * 4, 0);
        for (unsigned y = 0; y < t.h; ++y)
            for (unsigned x = 0; x < t.w; ++x)
            {
                size_t i = static_cast<size_t>(y / kPaletteBlock) * cols + x / kPaletteBlock;
                const Rgba& c = palette[std::min(i, palette.size() - 1)];
                memcpy(&t.raw[(static_cast<size_t>(y) * t.w + x) * 4], c.v, 4);
            }
        return t;
    }

    // Часть здания по имени верхнего объекта сцены: stage1..stage4 (стадии стройки), death1/death2 (руины),
    // attach, stage1a..stage4a, death1a/death2a — пристройка (леса, лестница, обломки). Остальное — готовое здание (""). ".001" от Blender отбрасывается.
    std::string PartOf(std::string name)
    {
        for (char& c : name)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (size_t dot = name.find('.'); dot != std::string::npos)
            name.erase(dot);
        static const char* const kParts[] = { "stage1", "stage2", "stage3", "stage4", "death1", "death2", "attach",
                                              "stage1a", "stage2a", "stage3a", "stage4a", "death1a", "death2a",
                                              "anim", "anim2" };
        for (const char* p : kParts)
            if (name == p)
                return name;
        return {};
    }

    std::vector<int> SceneRoots(const Glb& g)
    {
        std::vector<int> roots;
        const Json* scenes = g.json.Get("scenes");
        const Json* scene = scenes ? scenes->At(g.json.Int("scene", 0)) : nullptr;
        if (scene && scene->Get("nodes"))
            for (const Json& r : scene->Get("nodes")->array)
                roots.push_back(static_cast<int>(r.number));
        return roots;
    }

    std::string NodeName(const Glb& g, int i)
    {
        const Json* nodes = g.json.Get("nodes");
        const Json* n = nodes ? nodes->At(i) : nullptr;
        return n ? n->Str("name") : std::string();
    }

    void Put32(std::string& s, uint32_t v) { s.append(reinterpret_cast<const char*>(&v), 4); }
    void PutF(std::string& s, float v) { s.append(reinterpret_cast<const char*>(&v), 4); }

    // Площадь поверхности каждого материала в мире (по всем частям .glb, с трансформациями узлов —
    // масштаб объекта в Blender обязателен: он решает, насколько крупно материал виден в игре).
    void MaterialAreas(const Glb& g, const std::vector<MatSlot>& slotOf, size_t cells, std::vector<double>* areas)
    {
        areas->assign(cells, 0.0);
        const Json* nodes = g.json.Get("nodes");
        const Json* meshList = g.json.Get("meshes");
        if (!nodes || !meshList)
            return;
        std::function<void(int, const Mat&, int)> visit = [&](int ni, const Mat& parent, int depth) {
            const Json* node = nodes->At(ni);
            if (!node || depth > 64)
                return;
            Mat world = Mul(parent, NodeMatrix(*node));
            if (const Json* mesh = meshList->At(node->Int("mesh", -1)))
                if (const Json* prims = mesh->Get("primitives"))
                    for (const Json& p : prims->array)
                    {
                        const Json* attrs = p.Get("attributes");
                        if (p.Int("mode", 4) != 4 || !attrs || !attrs->Get("POSITION"))
                            continue;
                        int mi = p.Int("material", -1);
                        const MatSlot& s =
                            slotOf[mi >= 0 && mi + 1 < static_cast<int>(slotOf.size()) ? mi : slotOf.size() - 1];
                        if (s.cell < 0)
                            continue;
                        std::vector<double> pos, idx;
                        int pc = 0, ic = 0;
                        std::string ignore;
                        if (!ReadAccessor(g, attrs->Int("POSITION", -1), &pos, &pc, &ignore) || pc != 3)
                            continue;
                        size_t n = pos.size() / 3;
                        if (p.Get("indices") && !ReadAccessor(g, p.Int("indices", -1), &idx, &ic, &ignore))
                            continue;
                        if (idx.empty())
                            for (size_t i = 0; i < n; ++i)
                                idx.push_back(static_cast<double>(i));
                        std::vector<double> world3(n * 3);
                        for (size_t i = 0; i < n; ++i)
                        {
                            const double* m = world.m;
                            double x = pos[i * 3], y = pos[i * 3 + 1], z = pos[i * 3 + 2];
                            world3[i * 3] = m[0] * x + m[4] * y + m[8] * z + m[12];
                            world3[i * 3 + 1] = m[1] * x + m[5] * y + m[9] * z + m[13];
                            world3[i * 3 + 2] = m[2] * x + m[6] * y + m[10] * z + m[14];
                        }
                        for (size_t i = 0; i + 2 < idx.size(); i += 3)
                        {
                            size_t a = static_cast<size_t>(idx[i]), b = static_cast<size_t>(idx[i + 1]),
                                   c = static_cast<size_t>(idx[i + 2]);
                            if (a < n && b < n && c < n)
                                (*areas)[s.cell] += TriArea(&world3[a * 3], &world3[b * 3], &world3[c * 3]);
                        }
                    }
            if (const Json* children = node->Get("children"))
                for (const Json& c : children->array)
                    visit(static_cast<int>(c.number), world, depth + 1);
        };
        for (int r : SceneRoots(g))
            visit(r, Identity(), 0);
    }

    // ---------- укладка кусков в атлас ----------

    constexpr unsigned kPad = 4;         // поле вокруг куска (кратно блоку DXT), заполняется его краем
    constexpr unsigned kMaxSide = 4096;  // предел стороны атласа по умолчанию (texture_size в content.lua)

    bool ImageSize(const std::string& image, unsigned* w, unsigned* h); // ниже, через WIC

    unsigned Align4(unsigned v) { return (v + 3) & ~3u; }

    struct Rect { unsigned x = 0, y = 0, w = 0, h = 0; };

    // Полки: куски по убыванию высоты, ряд за рядом. Позиции и размеры кратны 4, чтобы блок DXT не
    // попадал на границу двух материалов (иначе их цвета смешались бы в одном блоке).
    bool Shelf(const std::vector<Rect>& size, unsigned aw, unsigned ah, std::vector<Rect>* out)
    {
        std::vector<size_t> order(size.size());
        for (size_t i = 0; i < order.size(); ++i)
            order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return size[a].h > size[b].h; });
        *out = size;
        unsigned x = 0, y = 0, rowH = 0;
        for (size_t i : order)
        {
            if (x + size[i].w > aw)
            {
                y += rowH;
                x = 0;
                rowH = 0;
            }
            if (size[i].w > aw || y + size[i].h > ah)
                return false;
            (*out)[i].x = x;
            (*out)[i].y = y;
            x += size[i].w;
            rowH = std::max(rowH, size[i].h);
        }
        return true;
    }

    // Размер атласа и место каждого куска.
    // want — сколько пикселей у материала есть (его часть картинки; повтор больше пикселей не добавляет).
    // area — площадь поверхности модели с этим материалом: место делим по ней, чтобы плотность текселей
    // была у всех одинаковая. Иначе мелкая деталь на 80 вершин забирает столько же, сколько весь корпус.
    // Ищем самое большое k (пикселей на единицу площади), при котором всё ещё влезает; кусок не берёт
    // больше, чем есть в картинке, поэтому при запасе места все получают своё разрешение целиком.
    bool PackAtlas(const std::vector<Rect>& want, const std::vector<double>& area, unsigned maxSide, unsigned* aw,
                   unsigned* ah, std::vector<Rect>* out, float* worst)
    {
        std::vector<Rect> cands; // размеры атласа — степени двойки, по возрастанию площади
        for (unsigned w = 64; w <= maxSide; w *= 2)
            for (unsigned h = 64; h <= w; h *= 2)
                if (w <= 2 * h)
                    cands.push_back({ 0, 0, w, h });
        std::stable_sort(cands.begin(), cands.end(), [](const Rect& a, const Rect& b) {
            return static_cast<uint64_t>(a.w) * a.h < static_cast<uint64_t>(b.w) * b.h;
        });
        if (cands.empty())
            return false;

        // Доля разрешения куска при данном k: sqrt, потому что k — пиксели на площадь, а сторона — корень.
        auto sizesFor = [&](double k, std::vector<Rect>* size, float* low) {
            size->assign(want.size(), Rect{});
            *low = 1.f;
            for (size_t i = 0; i < want.size(); ++i)
            {
                double native = std::max(1.0, static_cast<double>(want[i].w) * want[i].h);
                double f = area[i] > 0 ? std::min(1.0, std::sqrt(k * area[i] / native)) : 1.0;
                *low = std::min(*low, static_cast<float>(f));
                (*size)[i].w = Align4(std::clamp(static_cast<unsigned>(want[i].w * f + 0.5), 4u, maxSide)) + 2 * kPad;
                (*size)[i].h = Align4(std::clamp(static_cast<unsigned>(want[i].h * f + 0.5), 4u, maxSide)) + 2 * kPad;
            }
        };

        std::vector<Rect> best;
        unsigned bw = 0, bh = 0;
        float bestLow = 0, low = 1.f;
        bool full = false; // все куски уже в своём разрешении — больше k ничего не даст
        auto fits = [&](double k) {
            std::vector<Rect> size;
            sizesFor(k, &size, &low);
            full = low >= 1.f;
            for (const Rect& c : cands)
                if (Shelf(size, c.w, c.h, out))
                {
                    best = *out;
                    bw = c.w;
                    bh = c.h;
                    bestLow = low;
                    return true;
                }
            return false;
        };

        // Наибольшее k: от «поместилось бы без урезания» удваиваем вверх, пока влезает (куски упираются
        // в своё разрешение, поэтому нужное k может быть намного больше этой оценки), потом делим отрезок.
        double total = 0;
        for (double a : area)
            total += a;
        if (total <= 0)
            return false;
        double good = 0, bad = 0, k = std::max(1e-12, static_cast<double>(maxSide) * maxSide / total);
        for (int i = 0; i < 64; ++i)
        {
            if (!fits(k))
            {
                bad = k;
                break;
            }
            good = k;
            if (full)
                break;
            k *= 2;
        }
        for (int i = 0; i < 64 && good == 0; ++i) // даже начальная оценка не влезла — вниз
        {
            k /= 2;
            if (fits(k))
                good = k;
            else
                bad = k;
        }
        for (int it = 0; it < 20 && bad > good && good > 0; ++it)
        {
            double mid = (good + bad) / 2;
            if (fits(mid))
                good = mid;
            else
                bad = mid;
        }
        if (best.empty() || good == 0)
            return false;
        if (bestLow < 1.f && good > 0) // последняя удачная раскладка могла быть не при good — повторим
            fits(good);
        *out = best;
        for (Rect& r : *out) // из места с полем — в сам кусок
        {
            r.x += kPad;
            r.y += kPad;
            r.w -= 2 * kPad;
            r.h -= 2 * kPad;
        }
        *aw = bw;
        *ah = bh;
        *worst = bestLow;
        return true;
    }
}

namespace
{
    // Всё, что даёт раскладка материалов .glb по одной текстуре модели: куски атласа, палитра цветов без картинки.
    // Раскладка одна на весь .glb (все части здания, все меши), поэтому её строят и статичные, и скелетные части
    // одним и тем же кодом — UV у них совпадают.
    struct AtlasBuild
    {
        std::vector<MatSlot> slotOf;
        std::vector<int> imageList;
        std::vector<Rgba> palette;
        std::vector<ModelConvert::Tex> texs;
        size_t cells = 0;
        int pcols = 1;
        bool single = false;
        int tiled = 0, cropped = 0;
    };

    bool BuildAtlas(const Glb& g, unsigned maxTexture, ModelConvert::Atlas* atlas, AtlasBuild* ab, std::string* error)
    {
        using ModelConvert::Tex;
    std::vector<MatSlot>& slotOf = ab->slotOf;
    std::vector<int>& imageList = ab->imageList;
    std::vector<Rgba>& palette = ab->palette;
    MaterialSlots(g, &slotOf, &imageList, &palette);

    // Куски атласа: по одному на материал с картинкой плюс палитра цветов последним.
    size_t cells = imageList.size() + (palette.empty() ? 0 : 1);
    int pcols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(std::max<size_t>(palette.size(), 1)))));
    std::vector<Box> boxes;
    MaterialBoxes(g, slotOf, cells, &boxes);
    std::vector<double> areas;
    MaterialAreas(g, slotOf, cells, &areas);

    // Один материал с картинкой и без палитры — картинка идёт как есть: UV не трогаем, повтор текстуры
    // в игре работает, пока текстура одна. Иначе строим атлас.
    unsigned asked = maxTexture ? std::clamp(maxTexture, 64u, kMaxSide) : kMaxSide;
    unsigned maxSide = 64;
    for (unsigned p2 = 64; p2 <= kMaxSide; p2 *= 2) // округляем вниз до степени двойки
        if (asked >= p2)
            maxSide = p2;
    bool single = imageList.size() == 1 && palette.empty();
    // Одна картинка идёт «как есть» только если она укладывается в предел. Раньше предел (texture_size, 512 у юнитов) тут
    // не действовал: модель с одной текстурой 8192x8192 давала DDS в 85 МБ (юнит игры — 512x512), и это адресное
    // пространство 32-битной игры. Слишком большую картинку ведём тем же путём, что атлас: он масштабирует её до предела.
    if (single)
    {
        unsigned iw = 0, ih = 0;
        if (ImageSize(ImageBytes(g, imageList[0]), &iw, &ih) && (iw > maxSide || ih > maxSide))
            single = false;
    }
    ab->single = single;
    ab->pcols = pcols;
    ab->cells = cells;
    std::vector<Tex>& texs = ab->texs;
    texs.assign(cells, Tex());
    std::vector<Rect> rects;
    int& tiled = ab->tiled;
    int& cropped = ab->cropped;
    if (!single)
    {
        std::vector<Rect> want(cells);
        for (size_t i = 0; i < cells; ++i)
        {
            Tex& t = texs[i];
            unsigned iw = 0, ih = 0;
            if (i < imageList.size())
            {
                t.file = ImageBytes(g, imageList[i]);
                if (!ImageSize(t.file, &iw, &ih))
                    iw = ih = 256; // размер не прочитался — место дадим, картинку потом не декодируем
                Box b = boxes[i];
                if (b.u1 < b.u0) // материал есть, а развёртки нет
                    b = { 0, 1, 0, 1 };
                t.u0 = b.u0;
                t.v0 = b.v0;
                t.du = std::max(b.u1 - b.u0, 1e-4f);
                t.dv = std::max(b.v1 - b.v0, 1e-4f);
                if (t.du > 1.001f || t.dv > 1.001f)
                    ++tiled;
                else if (t.du < 0.95f || t.dv < 0.95f)
                    ++cropped;
            }
            else
            {
                t = PaletteTex(palette, pcols); // палитра: нужна как есть, целиком
                iw = t.w;
                ih = t.h;
            }
            // Сколько в картинке уникальных пикселей на этот материал. Повтор (du > 1) новых пикселей не
            // добавляет: запечём его из одной копии, плотность упадёт — больше информации в картинке нет.
            want[i].w = std::max(4u, static_cast<unsigned>(iw * std::min(t.du, 1.f) + 0.5f));
            want[i].h = std::max(4u, static_cast<unsigned>(ih * std::min(t.dv, 1.f) + 0.5f));
            if (areas[i] <= 0)
                areas[i] = 1e-6; // материал есть в файле, но не в геометрии — место даём минимальное
        }
        float worst = 1;
        unsigned aw = 0, ah = 0;
        if (!PackAtlas(want, areas, maxSide, &aw, &ah, &rects, &worst))
            return *error = "cannot fit the material textures into one atlas", false;
        atlas->w = aw;
        atlas->h = ah;
        for (size_t i = 0; i < cells; ++i)
        {
            texs[i].x = rects[i].x;
            texs[i].y = rects[i].y;
            texs[i].rw = rects[i].w;
            texs[i].rh = rects[i].h;
        }
    }
    else
    {
        Tex& t = texs[0];
        t.file = ImageBytes(g, imageList[0]);
        unsigned iw = 0, ih = 0;
        if (!ImageSize(t.file, &iw, &ih))
            iw = ih = 0;
        atlas->w = iw;
        atlas->h = ih;
        t.rw = iw;
        t.rh = ih;
    }

        return true;
    }

    // UV вершин (из glTF, v вверх) -> UV в атласе игры. Обрезка и повтор тут одно и то же: кусок изображает
    // диапазон UV [u0, u0 + du), а сами пиксели по нему соберёт AtlasToDds.
    void RemapUv(const AtlasBuild& ab, const ModelConvert::Atlas& atlas, const std::vector<int>& vcell,
                 const std::vector<int>& vcolor, std::vector<float>* uvs)
    {
        if (ab.single)
            return;
        for (size_t v = 0; v < vcell.size(); ++v)
        {
            const ModelConvert::Tex& t = ab.texs[std::max(0, vcell[v])];
            float& u = (*uvs)[v * 2];
            float& w = (*uvs)[v * 2 + 1];
            float lu, lv;
            if (vcolor[v] >= 0)
            {
                // Сплошной цвет: развёртка не нужна, UV — центр своей клетки палитры.
                int pc = vcolor[v] % ab.pcols, pr = vcolor[v] / ab.pcols;
                lu = (pc + 0.5f) / ab.pcols;
                lv = (ab.pcols - 1 - pr + 0.5f) / ab.pcols; // v растёт вверх, клетки палитры — сверху вниз
            }
            else
            {
                lu = (u - t.u0) / t.du;
                lv = (w - t.v0) / t.dv;
            }
            u = (t.x + lu * t.rw) / atlas.w;
            w = 1.f - (t.y + (1.f - lv) * t.rh) / atlas.h; // y куска — сверху вниз, v игры — снизу вверх
        }
    }
}

std::vector<std::string> ModelConvert::GlbParts(const std::string& glb)
{
    Glb g;
    std::string error;
    std::vector<std::string> parts;
    if (!ParseGlb(glb, &g, &error))
        return parts;
    for (int r : SceneRoots(g))
    {
        std::string p = PartOf(NodeName(g, r));
        if (std::find(parts.begin(), parts.end(), p) == parts.end())
            parts.push_back(p);
    }
    return parts;
}

std::string ModelConvert::HideOss(const std::string& oss)
{
    // Раскладка — MODEL_FORMATS.md §2. Кадры лежат в самом конце файла: n_frames * n_bones * 28 байт.
    if (oss.size() < 24)
        return {};
    auto get = [&](size_t at) {
        int32_t v;
        memcpy(&v, oss.data() + at, 4);
        return v;
    };
    const int32_t nFrames = get(0), nBones = get(8);
    const size_t framesSize = static_cast<size_t>(nFrames) * nBones * 28;
    if (nFrames <= 0 || nBones <= 0 || framesSize + 24 > oss.size())
        return {};
    std::string out;
    for (int v : { nFrames, get(4), nBones, 3, 1, 1 })
        Put32(out, static_cast<uint32_t>(v));
    for (int i = 0; i < 9; ++i)
        PutF(out, 0.f); // 3 вершины в одной точке
    for (int k : { 0, 1, 2 })
        Put32(out, k); // треугольник нулевой площади
    PutF(out, 0.f);
    PutF(out, 0.f); // одна UV
    for (int k = 0; k < 3; ++k)
        Put32(out, 0); // UV треугольника
    for (int v = 0; v < 3; ++v)
    {
        Put32(out, 1); // один вес
        Put32(out, 0); // кость 0
        PutF(out, 1.f);
    }
    out.append(oss, oss.size() - framesSize, framesSize);
    return out;
}

std::string ModelConvert::EmptyOsm()
{
    // Тот же MD2, что и обычный .osm (§3 MODEL_FORMATS.md), но три вершины в одной точке: треугольник
    // нулевой площади не даёт ни одного пикселя. Движку файл при этом полностью корректен.
    const int nv = 3, nt = 1;
    const int ofsSkins = 68, ofsUV = ofsSkins + 64, ofsTris = ofsUV + nv * 8, frameSize = 16 + 16 * nv,
              ofsFrames = ofsTris + nt * 24, ofsEnd = ofsFrames + frameSize;
    std::string out;
    out.reserve(ofsEnd);
    for (int v : { 844121161, 8, 256, 256, frameSize, 1, nv, nv, nt, 0, 1, ofsSkins, ofsUV, ofsTris, ofsFrames, ofsEnd, ofsEnd })
        Put32(out, static_cast<uint32_t>(v));
    std::string skin = "SkinBitMap";
    skin.resize(63, ':');
    out += skin;
    out += '\0';
    for (int i = 0; i < nv * 2; ++i)
        PutF(out, 0.f);
    for (int k = 0; k < 3; ++k)
        Put32(out, k); // треугольник 0,1,2
    for (int k = 0; k < 3; ++k)
        Put32(out, k); // и те же индексы UV
    out += std::string("FRAME 000......", 15) + '\0';
    for (int i = 0; i < nv; ++i)
    {
        PutF(out, 0.f);
        PutF(out, 0.f);
        PutF(out, 0.f);
        Put32(out, 1);
    }
    return out;
}

namespace
{
    // Поворот модели вокруг вертикали, градусы (ModelConvert::SetYaw): один и для статичных (.osm), и для скелетных (.oss).
    double g_yawDeg = 0;
}

bool ModelConvert::GlbToOsm(const std::string& glb, const std::string& part, std::string* osm,
                            Atlas* atlas, unsigned maxTexture, Stats* stats, std::string* error)
{
    Glb g;
    if (!ParseGlb(glb, &g, error))
        return false;
    // При нуле не трогаем вершины вовсе: умножение на cos=1/sin=0 меняет знак нуля (-0.0 -> 0.0) и ломает хеши.
    const bool yawed = g_yawDeg != 0;
    const double yawRad = g_yawDeg * 3.14159265358979323846 / 180.0, yawCos = std::cos(yawRad), yawSin = std::sin(yawRad);

    std::vector<float> pos, uv; // игровые координаты и UV — по вершине
    std::vector<int> tris;      // уже в порядке игры
    std::vector<int> vcell;     // кусок атласа вершины
    std::vector<int> vcolor;    // номер цвета в палитре (-1 — у материала есть картинка)
    int meshes = 0;
    AtlasBuild ab;
    if (!BuildAtlas(g, maxTexture, atlas, &ab, error))
        return false;
    const std::vector<MatSlot>& slotOf = ab.slotOf;
    const std::vector<int>& imageList = ab.imageList;
    const std::vector<Rgba>& palette = ab.palette;
    const bool single = ab.single;
    std::vector<Tex>& texs = ab.texs;
    const int tiled = ab.tiled, cropped = ab.cropped;

    const Json* nodes = g.json.Get("nodes");
    const Json* meshList = g.json.Get("meshes");
    std::function<bool(int, const Mat&, int)> visit = [&](int ni, const Mat& parent, int depth) -> bool {
        const Json* node = nodes ? nodes->At(ni) : nullptr;
        if (!node || depth > 64)
            return true;
        Mat world = Mul(parent, NodeMatrix(*node));
        const Json* mesh = meshList ? meshList->At(node->Int("mesh", -1)) : nullptr;
        if (mesh && mesh->Get("primitives"))
        {
            ++meshes;
            bool mirrored = Det3(world) < 0; // зеркальный масштаб меняет обход треугольников
            for (const Json& prim : mesh->Get("primitives")->array)
            {
                if (prim.Int("mode", 4) != 4)
                    continue; // линии и точки в модель не идут
                const Json* attrs = prim.Get("attributes");
                if (!attrs || !attrs->Get("POSITION"))
                    continue;
                std::vector<double> p, t, idx;
                int pc = 0, tc = 0, ic = 0;
                if (!ReadAccessor(g, attrs->Int("POSITION", -1), &p, &pc, error) || pc != 3)
                    return false;
                size_t n = p.size() / 3;
                if (attrs->Get("TEXCOORD_0") && (!ReadAccessor(g, attrs->Int("TEXCOORD_0", -1), &t, &tc, error) || tc != 2))
                    return false;
                if (prim.Get("indices") && !ReadAccessor(g, prim.Int("indices", -1), &idx, &ic, error))
                    return false;
                if (idx.empty())
                    for (size_t i = 0; i < n; ++i)
                        idx.push_back(static_cast<double>(i));

                int first = static_cast<int>(pos.size() / 3);
                int mi = prim.Int("material", -1);
                const MatSlot& ms = slotOf[mi >= 0 && mi + 1 < static_cast<int>(slotOf.size()) ? mi : slotOf.size() - 1];
                vcell.insert(vcell.end(), n, ms.cell);
                vcolor.insert(vcolor.end(), n, ms.color);
                for (size_t i = 0; i < n; ++i)
                {
                    const double* m = world.m;
                    double x = p[i * 3], y = p[i * 3 + 1], z = p[i * 3 + 2];
                    double wx = m[0] * x + m[4] * y + m[8] * z + m[12];
                    double wy = m[1] * x + m[5] * y + m[9] * z + m[13];
                    double wz = m[2] * x + m[6] * y + m[10] * z + m[14];
                    // glTF (Y вверх, лицом +Z) -> игра (Z вверх, лицом -Y): (x, -z, y) — ровно оси Blender.
                    double gx = wx, gy = -wz;
                    if (yawed) // поворот вокруг вертикали (rotate в content.lua): против часовой, если смотреть сверху
                    {
                        const double rx = yawCos * gx - yawSin * gy;
                        gy = yawSin * gx + yawCos * gy;
                        gx = rx;
                    }
                    pos.push_back(static_cast<float>(gx));
                    pos.push_back(static_cast<float>(gy));
                    pos.push_back(static_cast<float>(wy));
                    uv.push_back(t.empty() ? 0.f : static_cast<float>(t[i * 2]));
                    uv.push_back(t.empty() ? 0.f : static_cast<float>(1.0 - t[i * 2 + 1])); // v=0 внизу, как в игре
                }
                for (size_t i = 0; i + 2 < idx.size(); i += 3)
                {
                    int a = first + static_cast<int>(idx[i]), b = first + static_cast<int>(idx[i + 1]),
                        c = first + static_cast<int>(idx[i + 2]);
                    if (idx[i] >= n || idx[i + 1] >= n || idx[i + 2] >= n)
                        return *error = "triangle index out of range", false;
                    // glTF — против часовой, игра — по часовой (проверено по объёму моделей игры).
                    tris.insert(tris.end(), mirrored ? std::initializer_list<int>{ a, b, c } : std::initializer_list<int>{ a, c, b });
                }
            }
        }
        if (const Json* children = node->Get("children"))
            for (const Json& c : children->array)
                if (!visit(static_cast<int>(c.number), world, depth + 1))
                    return false;
        return true;
    };

    std::vector<int> roots = SceneRoots(g);
    if (roots.empty() && nodes) // без сцены: корни — узлы, которые ничьи не дети
    {
        std::vector<bool> child(nodes->array.size());
        for (const Json& n : nodes->array)
            if (const Json* c = n.Get("children"))
                for (const Json& k : c->array)
                    if (k.number >= 0 && k.number < child.size())
                        child[static_cast<size_t>(k.number)] = true;
        for (size_t i = 0; i < child.size(); ++i)
            if (!child[i])
                roots.push_back(static_cast<int>(i));
    }
    for (int root : roots)
        if (PartOf(NodeName(g, root)) == part && !visit(root, Identity(), 0))
            return false;

    RemapUv(ab, *atlas, vcell, vcolor, &uv);

    int nv = static_cast<int>(pos.size() / 3), nt = static_cast<int>(tris.size() / 3);
    if (nv == 0 || nt == 0)
        return *error = part.empty() ? "no triangle meshes in the .glb" : "part '" + part + "' has no triangle meshes", false;

    // .osm = MD2 (IDP2 v8) с float-вершинами и 32-битными индексами. UV — по одной на вершину.
    const int ofsSkins = 68, ofsUV = ofsSkins + 64, ofsTris = ofsUV + nv * 8, frameSize = 16 + 16 * nv,
              ofsFrames = ofsTris + nt * 24, ofsEnd = ofsFrames + frameSize;
    std::string out;
    out.reserve(ofsEnd);
    for (int v : { 844121161, 8, 256, 256, frameSize, 1, nv, nv, nt, 0, 1, ofsSkins, ofsUV, ofsTris, ofsFrames, ofsEnd, ofsEnd })
        Put32(out, static_cast<uint32_t>(v));
    std::string skin = "SkinBitMap";
    skin.resize(63, ':');
    out += skin;
    out += '\0';
    for (float f : uv)
        PutF(out, f);
    for (int i = 0; i < nt; ++i)
    {
        for (int k = 0; k < 3; ++k)
            Put32(out, tris[i * 3 + k]);
        for (int k = 0; k < 3; ++k)
            Put32(out, tris[i * 3 + k]); // UV-индекс = индекс вершины
    }
    out += std::string("FRAME 000......", 15) + '\0';
    for (int i = 0; i < nv; ++i)
    {
        PutF(out, pos[i * 3]);
        PutF(out, pos[i * 3 + 1]);
        PutF(out, pos[i * 3 + 2]);
        Put32(out, 1); // во всех моделях игры здесь 1
    }
    *osm = std::move(out);
    atlas->images = std::move(texs);
    if (stats)
        *stats = { nv, nt, meshes, static_cast<int>(imageList.size()), static_cast<int>(palette.size()), tiled, cropped };
    return true;
}

// ============================================================================================================
// Скелетные и анимированные модели: .glb -> .oss (MODEL_FORMATS.md §2) и .aaf (§4)
//
// Кости берутся двумя путями, и оба могут быть в одном файле:
//  - скин glTF (Blender: Armature + меш с Armature-модификатором): вершина едет за своим суставом;
//  - анимированный узел без скина (Blender: анимация ОБЪЕКТА — лопасти мельницы, дверь, ворот): все меши под узлом
//    едут за ним; меч в руке, приделанный к суставу как обычный объект, — тоже так.
// Игра держит на вершину ОДНУ кость (шейдер юнитов учитывает только первую, MODEL_FORMATS.md §2/§5), поэтому у
// вершины с несколькими весами берём самый сильный сустав. Кадр кости — готовая матрица скиннинга в игровых осях.
//
// Конвенция кадра выведена из данных: по 335 родным .oss (вершины с двумя весами и рёбра между костями) верно
// p' = R(q)ᵀ·p + t — кватернион в файле сопряжённый, сдвиг после поворота.
// ============================================================================================================
namespace
{
    struct Trs
    {
        double t[3] = { 0, 0, 0 }, q[4] = { 0, 0, 0, 1 }, s[3] = { 1, 1, 1 };
    };

    void QuatNormalize(double* q)
    {
        double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        if (n < 1e-12)
        {
            q[0] = q[1] = q[2] = 0;
            q[3] = 1;
            return;
        }
        for (int i = 0; i < 4; ++i)
            q[i] /= n;
    }

    double QuatDot(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; }

    void Slerp(const double* a, const double* b, double u, double* out)
    {
        double bb[4] = { b[0], b[1], b[2], b[3] };
        double d = QuatDot(a, bb);
        if (d < 0)
        {
            d = -d;
            for (double& v : bb)
                v = -v;
        }
        double ka, kb;
        if (d > 0.9995)
        {
            ka = 1 - u;
            kb = u;
        }
        else
        {
            double th = std::acos(std::min(1.0, d)), sn = std::sin(th);
            ka = std::sin((1 - u) * th) / sn;
            kb = std::sin(u * th) / sn;
        }
        for (int i = 0; i < 4; ++i)
            out[i] = ka * a[i] + kb * bb[i];
        QuatNormalize(out);
    }

    // Поворот (столбцы 3x3, как в glTF) -> кватернион.
    void QuatFromColumns(const double* R, double* q)
    {
        double r00 = R[0], r10 = R[1], r20 = R[2], r01 = R[3], r11 = R[4], r21 = R[5], r02 = R[6], r12 = R[7], r22 = R[8];
        double tr = r00 + r11 + r22, x, y, z, w;
        if (tr > 0)
        {
            double s = 0.5 / std::sqrt(tr + 1);
            w = 0.25 / s;
            x = (r21 - r12) * s;
            y = (r02 - r20) * s;
            z = (r10 - r01) * s;
        }
        else if (r00 > r11 && r00 > r22)
        {
            double s = 2 * std::sqrt(1 + r00 - r11 - r22);
            w = (r21 - r12) / s;
            x = 0.25 * s;
            y = (r01 + r10) / s;
            z = (r02 + r20) / s;
        }
        else if (r11 > r22)
        {
            double s = 2 * std::sqrt(1 + r11 - r00 - r22);
            w = (r02 - r20) / s;
            x = (r01 + r10) / s;
            y = 0.25 * s;
            z = (r12 + r21) / s;
        }
        else
        {
            double s = 2 * std::sqrt(1 + r22 - r00 - r11);
            w = (r10 - r01) / s;
            x = (r02 + r20) / s;
            y = (r12 + r21) / s;
            z = 0.25 * s;
        }
        q[0] = x;
        q[1] = y;
        q[2] = z;
        q[3] = w;
        QuatNormalize(q);
    }

    // TRS узла: из translation/rotation/scale или разложением matrix.
    Trs TrsOfNode(const Json& node)
    {
        Trs r;
        if (const Json* mj = node.Get("matrix"); mj && mj->type == Json::Array && mj->array.size() == 16)
        {
            double m[16];
            for (int i = 0; i < 16; ++i)
                m[i] = mj->array[i].number;
            r.t[0] = m[12];
            r.t[1] = m[13];
            r.t[2] = m[14];
            double R[9];
            for (int c = 0; c < 3; ++c)
            {
                double len = std::sqrt(m[c * 4] * m[c * 4] + m[c * 4 + 1] * m[c * 4 + 1] + m[c * 4 + 2] * m[c * 4 + 2]);
                r.s[c] = len;
                for (int row = 0; row < 3; ++row)
                    R[c * 3 + row] = len > 1e-12 ? m[c * 4 + row] / len : (c == row ? 1 : 0);
            }
            QuatFromColumns(R, r.q);
            return r;
        }
        auto read = [&](const char* key, double* dst, size_t n) {
            if (const Json* v = node.Get(key); v && v->type == Json::Array && v->array.size() == n)
                for (size_t i = 0; i < n; ++i)
                    dst[i] = v->array[i].number;
        };
        read("translation", r.t, 3);
        read("rotation", r.q, 4);
        read("scale", r.s, 3);
        QuatNormalize(r.q);
        return r;
    }

    Mat MatOfTrs(const Trs& x)
    {
        double qx = x.q[0], qy = x.q[1], qz = x.q[2], qw = x.q[3];
        double r[9] = {
            1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy + qz * qw), 2 * (qx * qz - qy * qw),
            2 * (qx * qy - qz * qw), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz + qx * qw),
            2 * (qx * qz + qy * qw), 2 * (qy * qz - qx * qw), 1 - 2 * (qx * qx + qy * qy),
        };
        Mat m = Identity();
        for (int c = 0; c < 3; ++c)
            for (int row = 0; row < 3; ++row)
                m.m[c * 4 + row] = r[c * 3 + row] * x.s[c];
        m.m[12] = x.t[0];
        m.m[13] = x.t[1];
        m.m[14] = x.t[2];
        return m;
    }

    // Обратная к аффинной матрице (последняя строка 0 0 0 1), по столбцам.
    bool InvertAffine(const Mat& a, Mat* out)
    {
        double A[3][3];
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 3; ++r)
                A[r][c] = a.m[c * 4 + r];
        double det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                     A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
        if (std::fabs(det) < 1e-12)
            return false;
        double I[3][3];
        I[0][0] = (A[1][1] * A[2][2] - A[1][2] * A[2][1]) / det;
        I[0][1] = (A[0][2] * A[2][1] - A[0][1] * A[2][2]) / det;
        I[0][2] = (A[0][1] * A[1][2] - A[0][2] * A[1][1]) / det;
        I[1][0] = (A[1][2] * A[2][0] - A[1][0] * A[2][2]) / det;
        I[1][1] = (A[0][0] * A[2][2] - A[0][2] * A[2][0]) / det;
        I[1][2] = (A[0][2] * A[1][0] - A[0][0] * A[1][2]) / det;
        I[2][0] = (A[1][0] * A[2][1] - A[1][1] * A[2][0]) / det;
        I[2][1] = (A[0][1] * A[2][0] - A[0][0] * A[2][1]) / det;
        I[2][2] = (A[0][0] * A[1][1] - A[0][1] * A[1][0]) / det;
        Mat r = Identity();
        for (int c = 0; c < 3; ++c)
            for (int row = 0; row < 3; ++row)
                r.m[c * 4 + row] = I[row][c];
        for (int row = 0; row < 3; ++row)
            r.m[12 + row] = -(I[row][0] * a.m[12] + I[row][1] * a.m[13] + I[row][2] * a.m[14]);
        *out = r;
        return true;
    }

    // ---------- анимации glTF ----------

    struct Channel
    {
        int node = -1;
        int path = 0;   // 0 translation, 1 rotation, 2 scale
        int interp = 0; // 0 LINEAR, 1 STEP, 2 CUBICSPLINE
        std::vector<double> times, values;
    };

    struct Anim
    {
        std::string name;
        std::vector<Channel> ch;
        bool fixed = false; // имя клипа задал мододел (анимация из отдельного файла) — не угадывать и не переименовывать
    };

    bool ReadAnimations(const Glb& g, std::vector<Anim>* out, std::vector<std::string>* notes, std::string* error)
    {
        const Json* list = g.json.Get("animations");
        if (!list)
            return true;
        int index = 0;
        for (const Json& a : list->array)
        {
            Anim anim;
            anim.name = a.Str("name");
            if (anim.name.empty())
                anim.name = "clip" + std::to_string(index);
            ++index;
            const Json* samplers = a.Get("samplers");
            const Json* channels = a.Get("channels");
            if (!samplers || !channels)
                continue;
            for (const Json& c : channels->array)
            {
                const Json* target = c.Get("target");
                const Json* sampler = samplers->At(c.Int("sampler", -1));
                if (!target || !sampler || target->Int("node", -1) < 0)
                    continue;
                std::string path = target->Str("path");
                Channel ch;
                ch.node = target->Int("node", -1);
                if (path == "translation")
                    ch.path = 0;
                else if (path == "rotation")
                    ch.path = 1;
                else if (path == "scale")
                    ch.path = 2;
                else
                {
                    if (notes)
                        notes->push_back("animation '" + anim.name + "': channel '" + path + "' is not supported (shape keys: apply them or bake into bones) — ignored");
                    continue;
                }
                std::string interp = sampler->Str("interpolation");
                ch.interp = interp == "STEP" ? 1 : interp == "CUBICSPLINE" ? 2 : 0;
                int tc = 0, vc = 0;
                if (!ReadAccessor(g, sampler->Int("input", -1), &ch.times, &tc, error) || tc != 1)
                    return *error = "animation '" + anim.name + "': bad keyframe times", false;
                if (!ReadAccessor(g, sampler->Int("output", -1), &ch.values, &vc, error) || vc != (ch.path == 1 ? 4 : 3))
                    return *error = "animation '" + anim.name + "': bad keyframe values", false;
                size_t need = ch.times.size() * (ch.interp == 2 ? 3 : 1);
                if (ch.times.empty() || ch.values.size() < need * vc)
                    return *error = "animation '" + anim.name + "': keyframe arrays do not match", false;
                anim.ch.push_back(std::move(ch));
            }
            out->push_back(std::move(anim));
        }
        return true;
    }

    // period > 0 — клип зациклен с таким периодом: после последнего ключа канал не замирает, а плавно идёт к ПЕРВОМУ ключу
    // следующего оборота (он наступает через period после первого). Так склеен цикл ходьбы, у которого нет замыкающего
    // дубля: Blender пишет кадры 1..32, а кадр 33 — это снова кадр 1.
    void SampleChannel(const Channel& c, double t, double* out, double period = 0)
    {
        int comps = c.path == 1 ? 4 : 3;
        size_t n = c.times.size();
        auto val = [&](size_t i, int which) { return &c.values[(c.interp == 2 ? i * 3 + which : i) * comps]; };
        auto copy = [&](const double* p) { for (int i = 0; i < comps; ++i) out[i] = p[i]; };
        if (period > 0 && n >= 2)
        {
            const double first = c.times[0], last = c.times[n - 1];
            if (t < first)
                t += period; // до первого ключа канала — продолжение прошлого оборота
            if (t > last)
            {
                const double span = first + period - last;
                const double u = span > 1e-12 ? std::min(1.0, (t - last) / span) : 0.0;
                const double *a = val(n - 1, 1), *b = val(0, 1);
                if (c.interp == 1)
                    copy(a); // STEP: держим последнее значение до следующего оборота
                else if (comps == 4)
                    Slerp(a, b, u, out);
                else
                    for (int i = 0; i < comps; ++i)
                        out[i] = a[i] + (b[i] - a[i]) * u;
                if (comps == 4)
                    QuatNormalize(out);
                return;
            }
        }
        if (t <= c.times[0] || n == 1)
        {
            copy(val(0, 1));
            if (comps == 4)
                QuatNormalize(out);
            return;
        }
        if (t >= c.times[n - 1])
        {
            copy(val(n - 1, 1));
            if (comps == 4)
                QuatNormalize(out);
            return;
        }
        size_t k = 0;
        while (k + 2 < n && c.times[k + 1] <= t)
            ++k;
        double dt = c.times[k + 1] - c.times[k];
        double u = dt > 1e-12 ? (t - c.times[k]) / dt : 0;
        if (c.interp == 1)
        {
            copy(val(k, 1));
        }
        else if (c.interp == 2)
        {
            const double *p0 = val(k, 1), *m0 = val(k, 2), *p1 = val(k + 1, 1), *m1 = val(k + 1, 0);
            double u2 = u * u, u3 = u2 * u;
            double h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
            for (int i = 0; i < comps; ++i)
                out[i] = h00 * p0[i] + h10 * dt * m0[i] + h01 * p1[i] + h11 * dt * m1[i];
        }
        else if (comps == 4)
        {
            Slerp(val(k, 1), val(k + 1, 1), u, out);
            return;
        }
        else
        {
            const double *a = val(k, 1), *b = val(k + 1, 1);
            for (int i = 0; i < comps; ++i)
                out[i] = a[i] + (b[i] - a[i]) * u;
        }
        if (comps == 4)
            QuatNormalize(out);
    }

    // Дерево узлов сцены и положения покоя.
    struct Graph
    {
        int n = 0;
        std::vector<int> parent;
        std::vector<Trs> rest;
        std::vector<int> roots;
    };

    Graph BuildGraph(const Glb& g)
    {
        Graph gr;
        const Json* nodes = g.json.Get("nodes");
        gr.n = nodes ? static_cast<int>(nodes->array.size()) : 0;
        gr.parent.assign(gr.n, -1);
        gr.rest.resize(gr.n);
        for (int i = 0; i < gr.n; ++i)
        {
            const Json& node = nodes->array[i];
            gr.rest[i] = TrsOfNode(node);
            if (const Json* c = node.Get("children"))
                for (const Json& k : c->array)
                    if (k.number >= 0 && k.number < gr.n)
                        gr.parent[static_cast<int>(k.number)] = i;
        }
        gr.roots = SceneRoots(g);
        if (gr.roots.empty())
            for (int i = 0; i < gr.n; ++i)
                if (gr.parent[i] < 0)
                    gr.roots.push_back(i);
        return gr;
    }

    // Мировые матрицы всех узлов в момент t (anim == nullptr — поза покоя).
    void EvalWorld(const Graph& gr, const Anim* anim, double t, std::vector<Mat>* world, double period = 0)
    {
        std::vector<Trs> local = gr.rest;
        if (anim)
            for (const Channel& c : anim->ch)
            {
                if (c.node < 0 || c.node >= gr.n)
                    continue;
                double v[4];
                SampleChannel(c, t, v, period);
                Trs& x = local[c.node];
                double* dst = c.path == 0 ? x.t : c.path == 1 ? x.q : x.s;
                for (int i = 0; i < (c.path == 1 ? 4 : 3); ++i)
                    dst[i] = v[i];
            }
        world->assign(gr.n, Identity());
        std::vector<char> done(gr.n, 0);
        std::function<void(int)> resolve = [&](int i) {
            if (done[i])
                return;
            done[i] = 1;
            Mat m = MatOfTrs(local[i]);
            if (gr.parent[i] >= 0)
            {
                resolve(gr.parent[i]);
                m = Mul((*world)[gr.parent[i]], m);
            }
            (*world)[i] = m;
        };
        for (int i = 0; i < gr.n; ++i)
            resolve(i);
    }

    // Игровые оси: glTF (Y вверх, лицом +Z) -> (x, -z, y), как у статичных моделей.
    // Поворот вокруг вертикали (SetYaw, g_yawDeg объявлен выше, у GlbToOsm): применяется и к вершинам (ToGame),
    // и к матрицам кадров (GameAxes).

    // C = Rz(yaw) * (x, -z, y): матрица перехода glTF -> игра с поворотом.
    void GameAxes(double c[3][3])
    {
        const double a = g_yawDeg * 3.14159265358979323846 / 180.0, cs = std::cos(a), sn = std::sin(a);
        const double base[3][3] = { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } };
        const double rz[3][3] = { { cs, -sn, 0 }, { sn, cs, 0 }, { 0, 0, 1 } };
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                c[i][j] = rz[i][0] * base[0][j] + rz[i][1] * base[1][j] + rz[i][2] * base[2][j];
    }

    void ToGame(const double* v, double* o)
    {
        double c[3][3];
        GameAxes(c);
        for (int i = 0; i < 3; ++i)
            o[i] = c[i][0] * v[0] + c[i][1] * v[1] + c[i][2] * v[2];
    }

    std::string ClipName(std::string n)
    {
        if (size_t bar = n.rfind('|'); bar != std::string::npos)
            n.erase(0, bar + 1); // Blender: "Armature|Walk"
        if (size_t dot = n.find('.'); dot != std::string::npos && dot > 0)
            n.erase(dot);        // ".001"
        for (char& c : n)
        {
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            if (c == ' ' || c == '"' || c == ',')
                c = '_';
        }
        return n;
    }
}

namespace
{
    // Имя без «Armature|» и «.001», с сохранением регистра: по нему режем слова (WalkForward -> walk, forward).
    std::string ClipRaw(std::string n)
    {
        if (size_t bar = n.rfind('|'); bar != std::string::npos)
            n.erase(0, bar + 1);
        if (size_t dot = n.find('.'); dot != std::string::npos && dot > 0)
            n.erase(dot);
        return n;
    }

    // Слова имени: границы — не буква/цифра и переход строчная -> Заглавная. Всё в нижнем регистре.
    std::vector<std::string> NameWords(const std::string& raw)
    {
        std::vector<std::string> words;
        std::string cur;
        auto flush = [&] {
            if (!cur.empty())
                words.push_back(cur);
            cur.clear();
        };
        for (size_t i = 0; i < raw.size(); ++i)
        {
            unsigned char c = static_cast<unsigned char>(raw[i]);
            if (!isalnum(c))
            {
                flush();
                continue;
            }
            if (isupper(c) && i > 0 && islower(static_cast<unsigned char>(raw[i - 1])))
                flush();
            cur += static_cast<char>(tolower(c));
        }
        flush();
        return words;
    }

    // Какая анимация файла годится на роль игры: слово имени начинается с ключевого слова (running -> run -> walk).
    // Ключевые слова по убыванию приоритета; уже занятые анимации не берём. -1 — не нашлось.
    int GuessAnim(const std::string& role, const std::vector<std::string>& raw, const std::vector<char>& taken)
    {
        static const std::map<std::string, std::vector<std::string>> kWords = {
            { "walk", { "walk", "run", "jog", "sprint", "march", "locomotion", "stride", "move" } },
            { "idle", { "idle", "stand", "breath", "rest", "wait", "relax" } },
            { "attack", { "attack", "shoot", "shot", "fire", "firing", "slash", "strike", "punch", "kick", "swing", "stab", "fight", "melee", "cast", "throw" } },
            { "death", { "death", "die", "dying", "dead", "killed", "defeat", "fall" } },
        };
        auto it = kWords.find(role);
        if (it == kWords.end())
            return -1;
        for (const std::string& key : it->second)
            for (size_t i = 0; i < raw.size(); ++i)
            {
                if (taken[i])
                    continue;
                for (const std::string& w : NameWords(raw[i]))
                    if (w.rfind(key, 0) == 0)
                        return static_cast<int>(i);
            }
        return -1;
    }

    // Имя кости для сопоставления между файлами: без регистра и без пространства имён ("mixamorig:Hips",
    // "mixamorig1:Hips", "mixamorig_Hips" -> "hips"), чтобы анимацию из другого экспорта узнать на нашем скелете.
    std::string BoneKey(std::string n)
    {
        for (char& c : n)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (size_t colon = n.rfind(':'); colon != std::string::npos)
            n.erase(0, colon + 1);
        else if (n.rfind("mixamorig", 0) == 0)
        {
            size_t p = 9;
            while (p < n.size() && isdigit(static_cast<unsigned char>(n[p])))
                ++p;
            if (p < n.size() && (n[p] == '_' || n[p] == '.'))
                ++p;
            n.erase(0, p);
        }
        return n;
    }
}

static bool g_directFrames = false;
void ModelConvert::SetDirectFrames(bool direct) { g_directFrames = direct; }
void ModelConvert::SetYaw(double degrees) { g_yawDeg = degrees; }

bool ModelConvert::GlbToOss(const std::string& glb, const std::string& part, std::string* oss, std::vector<Clip>* clips,
                            Atlas* atlas, unsigned maxTexture, float scale, SkelStats* stats,
                            std::vector<std::string>* notes, std::string* error, AnimOptions* opt)
{
    Glb g;
    if (!ParseGlb(glb, &g, error))
        return false;
    AtlasBuild ab;
    if (!BuildAtlas(g, maxTexture, atlas, &ab, error))
        return false;

    const Json* nodes = g.json.Get("nodes");
    const Json* meshList = g.json.Get("meshes");
    const Json* skinList = g.json.Get("skins");
    Graph gr = BuildGraph(g);
    std::vector<Anim> anims;
    if (!ReadAnimations(g, &anims, notes, error))
        return false;

    // Анимации из других файлов (Mixamo: персонаж отдельно, каждая анимация отдельным .glb). Каналы переносятся на кости
    // персонажа по именам узлов; клип получает имя, которое задал мододел. Скелет в файле анимации должен быть тот же.
    if (opt)
        for (const AnimOptions::Extra& ex : opt->extra)
        {
            Glb eg;
            std::string perr;
            if (!ParseGlb(ex.glb, &eg, &perr))
                return *error = "animation file " + ex.label + ": " + perr, false;
            std::vector<Anim> ea;
            if (!ReadAnimations(eg, &ea, notes, &perr))
                return *error = "animation file " + ex.label + ": " + perr, false;
            if (ea.empty())
                return *error = "animation file " + ex.label + " has no animations (Blender: File > Export > glTF, enable Animation)", false;
            const Anim* pick = &ea.front();
            if (!ex.animation.empty())
            {
                pick = nullptr;
                const std::string want = ClipName(ex.animation);
                for (const Anim& a : ea)
                    if (!pick && ClipName(a.name) == want)
                        pick = &a;
                for (const Anim& a : ea)
                    if (!pick && ClipName(a.name).find(want) != std::string::npos)
                        pick = &a;
                if (!pick)
                {
                    std::string have;
                    for (const Anim& a : ea)
                        have += (have.empty() ? "'" : ", '") + a.name + "'";
                    return *error = "animation '" + ex.animation + "' is not in " + ex.label + " (it has: " + have + ")", false;
                }
            }
            std::map<std::string, int> baseNode; // ключ имени кости -> узел персонажа (первый из одинаковых)
            for (int i = 0; i < gr.n; ++i)
                baseNode.emplace(BoneKey(NodeName(g, i)), i);
            Anim moved;
            moved.name = ex.clip;
            moved.fixed = true;
            size_t dropped = 0;
            std::vector<std::string> lost;
            for (const Channel& c : pick->ch)
            {
                auto it = baseNode.find(BoneKey(NodeName(eg, c.node)));
                if (it == baseNode.end())
                {
                    ++dropped;
                    std::string nm = NodeName(eg, c.node);
                    if (lost.size() < 4 && std::find(lost.begin(), lost.end(), nm) == lost.end())
                        lost.push_back(nm);
                    continue;
                }
                Channel cc = c;
                cc.node = it->second;
                moved.ch.push_back(std::move(cc));
            }
            if (moved.ch.empty() || moved.ch.size() < dropped)
            {
                std::string names;
                for (const std::string& n : lost)
                    names += (names.empty() ? "'" : ", '") + n + "'";
                return *error = "animation file " + ex.label + ": bone names do not match the character (" + std::to_string(dropped) +
                                " of " + std::to_string(pick->ch.size()) + " channels have no bone, e.g. " + names +
                                "). The animation must be exported for the SAME skeleton as the character (Mixamo: the same character)",
                       false;
            }
            if (dropped && notes)
                notes->push_back("animation file " + ex.label + ": " + std::to_string(dropped) + " of " + std::to_string(pick->ch.size()) +
                                 " channels have no bone in the character and are ignored");
            if (opt->info.size() < 200)
                opt->info.push_back("clip '" + ex.clip + "' taken from " + ex.label + " ('" + pick->name + "'), " +
                                    std::to_string(moved.ch.size()) + " channels matched by bone names");
            anims.push_back(std::move(moved));
        }

    // Узлы этой части: поддеревья корней сцены с нужным именем.
    std::vector<char> inPart(gr.n, 0);
    std::vector<int> partRoots;
    for (int r : gr.roots)
        if (PartOf(NodeName(g, r)) == part)
            partRoots.push_back(r);
    std::function<void(int, int)> mark = [&](int i, int depth) {
        if (i < 0 || i >= gr.n || depth > 64 || inPart[i])
            return;
        inPart[i] = 1;
        if (const Json* c = nodes->array[i].Get("children"))
            for (const Json& k : c->array)
                mark(static_cast<int>(k.number), depth + 1);
    };
    for (int r : partRoots)
        mark(r, 0);

    // Клипы этой части: анимации, у которых есть каналы на узлы части.
    std::vector<const Anim*> partAnims;
    std::vector<char> animated(gr.n, 0);
    for (const Anim& a : anims)
    {
        bool any = false;
        for (const Channel& c : a.ch)
            if (c.node >= 0 && c.node < gr.n && inPart[c.node])
            {
                animated[c.node] = 1;
                any = true;
            }
        if (any)
            partAnims.push_back(&a);
    }
    std::vector<char> isJoint(gr.n, 0);
    if (skinList)
        for (const Json& sk : skinList->array)
            if (const Json* j = sk.Get("joints"))
                for (const Json& n : j->array)
                    if (n.number >= 0 && n.number < gr.n)
                        isJoint[static_cast<int>(n.number)] = 1;

    std::vector<Mat> restWorld;
    EvalWorld(gr, nullptr, 0, &restWorld);

    // Кости: номер по узлу, -1 — статичная (единичная) кость для неподвижных деталей.
    std::vector<int> boneNode;
    std::map<int, int> boneOf;
    auto boneFor = [&](int node) {
        auto it = boneOf.find(node);
        if (it != boneOf.end())
            return it->second;
        boneNode.push_back(node);
        return boneOf[node] = static_cast<int>(boneNode.size()) - 1;
    };

    std::vector<float> pos, uv;
    std::vector<int> tris, vcell, vcolor, vbone;
    int meshes = 0, blended = 0, skinnedMeshes = 0;

    std::function<bool(int, int)> visit = [&](int ni, int depth) -> bool {
        if (ni < 0 || ni >= gr.n || depth > 64)
            return true;
        const Json& node = nodes->array[ni];
        const Json* mesh = meshList ? meshList->At(node.Int("mesh", -1)) : nullptr;
        if (mesh && mesh->Get("primitives"))
        {
            ++meshes;
            const Mat& world = restWorld[ni];
            bool mirrored = Det3(world) < 0;
            int skinIndex = node.Int("skin", -1);
            const Json* skin = skinList && skinIndex >= 0 ? skinList->At(skinIndex) : nullptr;
            std::vector<int> jointNode;
            std::vector<Mat> ibm;
            if (skin)
            {
                ++skinnedMeshes;
                if (const Json* j = skin->Get("joints"))
                    for (const Json& n : j->array)
                        jointNode.push_back(static_cast<int>(n.number));
                std::vector<double> m;
                int mc = 0;
                if (skin->Get("inverseBindMatrices"))
                {
                    if (!ReadAccessor(g, skin->Int("inverseBindMatrices", -1), &m, &mc, error) || mc != 16)
                        return *error = "skin: bad inverseBindMatrices", false;
                }
                for (size_t k = 0; k < jointNode.size(); ++k)
                {
                    Mat b = Identity();
                    if ((k + 1) * 16 <= m.size())
                        for (int i = 0; i < 16; ++i)
                            b.m[i] = m[k * 16 + i];
                    ibm.push_back(b);
                }
            }
            // Жёсткая деталь: кость — ближайший предок (или сам узел), который анимирован или является суставом.
            int rigidBone = -1;
            if (!skin)
            {
                int cur = ni;
                while (cur >= 0 && !(animated[cur] || isJoint[cur]))
                    cur = gr.parent[cur];
                rigidBone = boneFor(cur); // cur == -1 — статичная кость
            }
            for (const Json& prim : mesh->Get("primitives")->array)
            {
                if (prim.Int("mode", 4) != 4)
                    continue;
                const Json* attrs = prim.Get("attributes");
                if (!attrs || !attrs->Get("POSITION"))
                    continue;
                std::vector<double> p, t, idx, jn, wt;
                int pc = 0, tc = 0, ic = 0, jc = 0, wc = 0;
                if (!ReadAccessor(g, attrs->Int("POSITION", -1), &p, &pc, error) || pc != 3)
                    return false;
                size_t n = p.size() / 3;
                if (attrs->Get("TEXCOORD_0") && (!ReadAccessor(g, attrs->Int("TEXCOORD_0", -1), &t, &tc, error) || tc != 2))
                    return false;
                if (prim.Get("indices") && !ReadAccessor(g, prim.Int("indices", -1), &idx, &ic, error))
                    return false;
                if (skin)
                {
                    if (!attrs->Get("JOINTS_0") || !attrs->Get("WEIGHTS_0"))
                        return *error = "skinned mesh without JOINTS_0/WEIGHTS_0 (export with skinning enabled)", false;
                    if (attrs->Get("JOINTS_1"))
                        if (notes)
                            notes->push_back("mesh '" + node.Str("name") + "': more than 4 bone influences per vertex — only the first 4 are read");
                    if (!ReadAccessor(g, attrs->Int("JOINTS_0", -1), &jn, &jc, error) || jc != 4 ||
                        !ReadAccessor(g, attrs->Int("WEIGHTS_0", -1), &wt, &wc, error) || wc != 4 || jn.size() != n * 4 || wt.size() != n * 4)
                        return *error = "skinned mesh: bad JOINTS_0/WEIGHTS_0", false;
                }
                if (idx.empty())
                    for (size_t i = 0; i < n; ++i)
                        idx.push_back(static_cast<double>(i));

                int first = static_cast<int>(pos.size() / 3);
                int mi = prim.Int("material", -1);
                const MatSlot& ms = ab.slotOf[mi >= 0 && mi + 1 < static_cast<int>(ab.slotOf.size()) ? mi : ab.slotOf.size() - 1];
                vcell.insert(vcell.end(), n, ms.cell);
                vcolor.insert(vcolor.end(), n, ms.color);
                for (size_t i = 0; i < n; ++i)
                {
                    double v[3] = { p[i * 3], p[i * 3 + 1], p[i * 3 + 2] }, w[3];
                    int bone;
                    if (!skin)
                    {
                        const double* m = world.m;
                        w[0] = m[0] * v[0] + m[4] * v[1] + m[8] * v[2] + m[12];
                        w[1] = m[1] * v[0] + m[5] * v[1] + m[9] * v[2] + m[13];
                        w[2] = m[2] * v[0] + m[6] * v[1] + m[10] * v[2] + m[14];
                        bone = rigidBone;
                    }
                    else
                    {
                        // Поза покоя вершины: сумма по влияниям (сустав в покое * обратная матрица привязки) * v.
                        double acc[3] = { 0, 0, 0 }, total = 0, best = -1, second = 0;
                        int bestJoint = -1;
                        for (int k = 0; k < 4; ++k)
                        {
                            double wk = wt[i * 4 + k];
                            int jk = static_cast<int>(jn[i * 4 + k]);
                            if (wk <= 0 || jk < 0 || jk >= static_cast<int>(jointNode.size()) || jointNode[jk] < 0 || jointNode[jk] >= gr.n)
                                continue;
                            Mat s = Mul(restWorld[jointNode[jk]], ibm[jk]);
                            const double* m = s.m;
                            acc[0] += wk * (m[0] * v[0] + m[4] * v[1] + m[8] * v[2] + m[12]);
                            acc[1] += wk * (m[1] * v[0] + m[5] * v[1] + m[9] * v[2] + m[13]);
                            acc[2] += wk * (m[2] * v[0] + m[6] * v[1] + m[10] * v[2] + m[14]);
                            total += wk;
                            if (wk > best)
                            {
                                second = std::max(second, best);
                                best = wk;
                                bestJoint = jk;
                            }
                            else
                                second = std::max(second, wk);
                        }
                        if (total <= 1e-9 || bestJoint < 0)
                        {
                            // Вершина без весов: остаётся на месте, привязана к статичной кости.
                            const double* m = world.m;
                            w[0] = m[0] * v[0] + m[4] * v[1] + m[8] * v[2] + m[12];
                            w[1] = m[1] * v[0] + m[5] * v[1] + m[9] * v[2] + m[13];
                            w[2] = m[2] * v[0] + m[6] * v[1] + m[10] * v[2] + m[14];
                            bone = boneFor(-1);
                        }
                        else
                        {
                            for (int c = 0; c < 3; ++c)
                                w[c] = acc[c] / total;
                            bone = boneFor(jointNode[bestJoint]);
                            if (second / total > 0.3)
                                ++blended;
                        }
                    }
                    double o[3];
                    ToGame(w, o);
                    pos.push_back(static_cast<float>(o[0] * scale));
                    pos.push_back(static_cast<float>(o[1] * scale));
                    pos.push_back(static_cast<float>(o[2] * scale));
                    vbone.push_back(bone);
                    uv.push_back(t.empty() ? 0.f : static_cast<float>(t[i * 2]));
                    uv.push_back(t.empty() ? 0.f : static_cast<float>(1.0 - t[i * 2 + 1]));
                }
                for (size_t i = 0; i + 2 < idx.size(); i += 3)
                {
                    int a = first + static_cast<int>(idx[i]), b = first + static_cast<int>(idx[i + 1]), c = first + static_cast<int>(idx[i + 2]);
                    if (idx[i] >= n || idx[i + 1] >= n || idx[i + 2] >= n)
                        return *error = "triangle index out of range", false;
                    // Обход у .oss ПРОТИВ часовой (родные модели: юниты 126 из 126, части зданий 38 из 39, эффекты 52 из 52; по знаку
                    // объёма) — в отличие от .osm, где по часовой. glTF тоже против часовой, оси не отражают: порядок как есть.
                    tris.insert(tris.end(), mirrored ? std::initializer_list<int>{ a, c, b } : std::initializer_list<int>{ a, b, c });
                }
            }
        }
        if (const Json* children = node.Get("children"))
            for (const Json& c : children->array)
                if (!visit(static_cast<int>(c.number), depth + 1))
                    return false;
        return true;
    };
    for (int r : partRoots)
        if (!visit(r, 0))
            return false;

    RemapUv(ab, *atlas, vcell, vcolor, &uv);
    int nv = static_cast<int>(pos.size() / 3), nt = static_cast<int>(tris.size() / 3);
    if (nv == 0 || nt == 0)
        return *error = part.empty() ? "no triangle meshes in the .glb" : "part '" + part + "' has no triangle meshes", false;
    // Костей больше, чем держит игра (42): готовые модели (Mixamo и подобные) несут 50-65 с пальцами и скручивающими
    // костями. Сливаем малозначимые кости в ближайшую кость-предка: берём «лист» (среди костей у него нет потомков) с
    // наименьшим числом вершин, и его вершины едут вместе с предком. Поза покоя вершин не меняется, теряется только
    // независимое движение слитой кости (пальцы сжимаются вместе с кистью). Жёсткие анимированные детали (не суставы
    // скина: лопасти, створки) не сливаем — они двигаются сами по себе; статичная кость остаётся как есть.
    int nb = static_cast<int>(boneNode.size());
    if (nb > 42)
    {
        const int before = nb;
        std::vector<int> count(nb, 0);
        for (int b : vbone)
            ++count[b];
        std::vector<char> alive(nb, 1);
        std::vector<std::string> mergedNames;
        int live = nb;
        auto isDescendant = [&](int node, int ancestor) {
            for (int a = gr.parent[node], d = 0; a >= 0 && d < 256; a = gr.parent[a], ++d)
                if (a == ancestor)
                    return true;
            return false;
        };
        while (live > 42)
        {
            int pick = -1;
            for (int b = 0; b < nb; ++b)
            {
                if (!alive[b] || boneNode[b] < 0 || !isJoint[boneNode[b]])
                    continue;
                bool hasChild = false;
                for (int c = 0; c < nb && !hasChild; ++c)
                    hasChild = c != b && alive[c] && boneNode[c] >= 0 && isDescendant(boneNode[c], boneNode[b]);
                if (!hasChild && (pick < 0 || count[b] < count[pick]))
                    pick = b;
            }
            if (pick < 0)
                break;
            int target = -1;
            for (int a = gr.parent[boneNode[pick]], d = 0; a >= 0 && target < 0 && d < 256; a = gr.parent[a], ++d)
                for (int c = 0; c < nb; ++c)
                    if (alive[c] && c != pick && boneNode[c] == a)
                    {
                        target = c;
                        break;
                    }
            if (target < 0)
            {
                // Предка-кости нет (корневая кость без вершин выше): в кость с наибольшим числом вершин среди суставов.
                for (int c = 0; c < nb; ++c)
                    if (alive[c] && c != pick && boneNode[c] >= 0 && isJoint[boneNode[c]] && (target < 0 || count[c] > count[target]))
                        target = c;
            }
            if (target < 0)
                break;
            for (int& vb : vbone)
                if (vb == pick)
                    vb = target;
            count[target] += count[pick];
            count[pick] = 0;
            alive[pick] = 0;
            --live;
            mergedNames.push_back(NodeName(g, boneNode[pick]));
        }
        if (live > 42)
            return *error = std::to_string(before) + " bones move vertices and only " + std::to_string(before - live) +
                            " could be merged automatically, the game allows at most 42 (the rest are animated parts or unrelated bones: merge twist/helper bones in Blender)",
                   false;
        std::vector<int> newIndex(nb, -1), newNode;
        for (int b = 0; b < nb; ++b)
            if (alive[b])
            {
                newIndex[b] = static_cast<int>(newNode.size());
                newNode.push_back(boneNode[b]);
            }
        for (int& vb : vbone)
            vb = newIndex[vb];
        boneNode = newNode;
        nb = static_cast<int>(boneNode.size());
        if (notes)
        {
            std::string list;
            for (size_t i = 0; i < mergedNames.size() && i < 6; ++i)
                list += (i ? ", " : "") + mergedNames[i];
            notes->push_back(std::to_string(before) + " bones in the .glb, the game allows 42: merged " + std::to_string(mergedNames.size()) +
                             " minor bones into their parents (" + list + (mergedNames.size() > 6 ? ", ..." : "") +
                             "); they now move together with the parent bone");
        }
    }

    // ---- клипы и кадры ----
    std::vector<Mat> invRest(nb, Identity());
    for (int b = 0; b < nb; ++b)
        if (boneNode[b] >= 0 && !InvertAffine(restWorld[boneNode[b]], &invRest[b]))
            return *error = "bone '" + NodeName(g, boneNode[b]) + "' has a degenerate rest matrix (zero scale)", false;
    // Время клипа. Клип идёт от begin до end (секунды glTF), кадр k — в момент begin + k/30, у зацикленного без замыкающего
    // дубля (period > 0) — begin + k*period/count с оборотом после последнего ключа.
    //  * begin — первый ключ анимированных каналов (3+ ключа), а не 0: Blender с «Always Sample Animations» пишет кадры
    //    1..N, и до первого ключа поза держится — это 1-2 одинаковых кадра в начале каждого цикла (запинка шага);
    //    каналы «константа» (2 ключа: начало и конец) начало не двигают.
    //  * ходьба/покой/бег (имя walk*, idle*, run*) без замыкающего дубля: период = (последний - первый ключ) + шаг между ключами,
    //    кадры по кругу. Родные клипы так и устроены: все кадры разные, после последнего снова первый.
    struct ClipFrames
    {
        std::string name;
        const Anim* anim;
        double begin;
        double end;
        double period; // 0 — не зациклен без дубля
        int count;
        int proc = 0;  // 1 — достроенное падение назад (смерть по умолчанию), анимации у такого клипа нет
        bool closed = false; // последний кадр равен первому (с точностью до сдвига) — повторный кадр отброшен
        std::vector<double> times; // момент (секунды glTF) каждого кадра клипа: по ним убирается дрейф
    };
    std::vector<ClipFrames> cf;

    // Имена клипов. Как называется клип, решает не только файл: мододел может назвать анимацию ролью игры
    // (clips = { walk = "Running" }), а без явного указания роль walk/idle/attack/death угадывается по имени
    // (Running -> walk, Standing -> idle, Slash -> attack, Dying -> death), если анимации с таким именем нет.
    std::vector<std::string> clipNames(partAnims.size());
    {
        std::vector<std::string> raw(partAnims.size()), base(partAnims.size());
        std::vector<char> assigned(partAnims.size(), 0);
        for (size_t i = 0; i < partAnims.size(); ++i)
        {
            raw[i] = ClipRaw(partAnims[i]->name);
            base[i] = ClipName(partAnims[i]->name);
            if (base[i].empty())
                base[i] = "clip";
        }
        auto filesHave = [&] {
            std::string s;
            for (size_t i = 0; i < raw.size(); ++i)
                s += (s.empty() ? "'" : ", '") + raw[i] + "'";
            return s;
        };
        if (opt)
        {
            for (const auto& r : opt->roles) // явные роли из content.lua
            {
                const std::string role = ClipName(r.first), want = ClipName(r.second);
                int pick = -1;
                for (size_t i = 0; i < base.size() && pick < 0; ++i)
                    if (!assigned[i] && !partAnims[i]->fixed && base[i] == want)
                        pick = static_cast<int>(i);
                for (size_t i = 0; i < base.size() && pick < 0; ++i)
                    if (!assigned[i] && !partAnims[i]->fixed && base[i].find(want) != std::string::npos)
                        pick = static_cast<int>(i);
                if (pick < 0)
                {
                    if (notes)
                        notes->push_back("clips: no animation like '" + r.second + "' for '" + r.first + "' (the file has: " + filesHave() + ")");
                    continue;
                }
                clipNames[pick] = role;
                assigned[pick] = 1;
                opt->info.push_back("clip '" + raw[pick] + "' is used as '" + role + "' (set in content.lua)");
            }
            for (size_t i = 0; i < partAnims.size(); ++i) // клипы из отдельных файлов уже названы мододелом
                if (partAnims[i]->fixed && !assigned[i])
                {
                    clipNames[i] = base[i];
                    assigned[i] = 1;
                }
            if (opt->guessRoles)
                for (const char* role : { "walk", "idle", "attack", "death" })
                {
                    bool have = false;
                    for (size_t i = 0; i < base.size(); ++i)
                        if ((assigned[i] ? clipNames[i] : base[i]).rfind(role, 0) == 0)
                            have = true;
                    if (have)
                        continue;
                    int pick = GuessAnim(role, raw, assigned);
                    if (pick < 0)
                        continue;
                    clipNames[pick] = role;
                    assigned[pick] = 1;
                    opt->info.push_back("clip '" + raw[pick] + "' is used as '" + role + "' (guessed by the name; to choose another: clips = { " +
                                        role + " = \"...\" })");
                }
        }
        // Имена должны быть разными. Назначенные (роль, отдельный файл) занимают имя первыми — «_2» достаётся остальным.
        std::set<std::string> used;
        for (int pass = 0; pass < 2; ++pass)
            for (size_t i = 0; i < partAnims.size(); ++i)
            {
                if ((pass == 0) != static_cast<bool>(assigned[i]))
                    continue;
                std::string name = assigned[i] ? clipNames[i] : base[i];
                std::string stem = name;
                for (int k = 2; !used.insert(name).second; ++k)
                    name = stem + "_" + std::to_string(k);
                clipNames[i] = name;
            }
    }
    const bool trimDrift = opt && opt->inPlace; // у ходьбы/бега/покоя убираем смещение вперёд, запечённое в анимацию
    auto isLoopName = [](const std::string& n) { return n.rfind("walk", 0) == 0 || n.rfind("idle", 0) == 0 || n.rfind("run", 0) == 0; };
    for (size_t ai = 0; ai < partAnims.size(); ++ai)
    {
        const Anim* a = partAnims[ai];
        double end = 0, firstAny = 1e30, firstAnimated = 1e30;
        std::vector<double> gaps;
        for (const Channel& c : a->ch)
            if (c.node >= 0 && c.node < gr.n && inPart[c.node])
            {
                end = std::max(end, c.times.back());
                firstAny = std::min(firstAny, c.times.front());
                if (c.times.size() >= 3)
                {
                    firstAnimated = std::min(firstAnimated, c.times.front());
                    gaps.push_back(c.times[1] - c.times[0]);
                }
            }
        const double begin = firstAnimated < 1e29 ? firstAnimated : firstAny < 1e29 ? firstAny : 0.0;
        const std::string name = clipNames[ai];
        const bool loopName = isLoopName(name);
        const double span = std::max(0.0, end - begin);
        // Допуск 1e-3 кадра: времена ключей в .glb — float32 (1.3333334 вместо 1.3333333), и ровные 40 кадров иначе
        // превращаются в 41 с лишним кадром, повторяющим первый.
        int steps = static_cast<int>(std::ceil(span * 30.0 - 1e-3));
        int count = std::max(0, steps) + 1;
        double period = 0;
        // Цикл, у которого последний кадр равен первому (оборот лопастей, шаг): в игре клип играется по кругу, и
        // повторный кадр даёт запинку — отбрасываем его. У ходьбы с запечённым движением вперёд (Mixamo без «In Place»)
        // последний кадр отличается от первого только сдвигом по горизонтали — его убирает дрейф ниже, поэтому в сравнении
        // горизонтальный сдвиг кости (x и z в осях glTF) не участвует.
        const bool skipSlide = trimDrift && loopName;
        bool closed = false;
        if (steps >= 2)
        {
            std::vector<Mat> w0, w1;
            EvalWorld(gr, a, begin, &w0);
            EvalWorld(gr, a, end, &w1);
            closed = true;
            for (int b = 0; b < nb && closed; ++b)
                if (boneNode[b] >= 0)
                {
                    Mat m0 = Mul(w0[boneNode[b]], invRest[b]), m1 = Mul(w1[boneNode[b]], invRest[b]);
                    for (int i = 0; i < 16; ++i)
                        if (std::fabs(m0.m[i] - m1.m[i]) > 1e-5 && !(skipSlide && (i == 12 || i == 14)))
                            closed = false;
                }
            if (closed)
                --count;
        }
        if (!closed && loopName && steps >= 2)
        {
            std::sort(gaps.begin(), gaps.end());
            const double gap = gaps.empty() ? 1.0 / 30.0 : std::clamp(gaps[gaps.size() / 2], 1.0 / 120.0, 1.0);
            period = span + gap;
            count = std::max(2, static_cast<int>(std::lround(period * 30.0)));
        }
        cf.push_back({ name, a, begin, end, period, count });
        cf.back().closed = closed;
    }
    if (cf.empty())
    {
        cf.push_back({ "idle", nullptr, 0, 0, 0, 1 }); // без анимации — одна поза покоя как клип idle
        if (notes && nb > 1)
            notes->push_back("no animation in the .glb: the model is exported as a still pose (clip 'idle')");
    }
    // Нет клипа смерти (ни свой, ни угаданный, ни из отдельного файла): строим падение назад из позы покоя. Иначе
    // FillClips подставил бы idle, и убитый юнит стоял бы столбом, пока не исчезнет.
    constexpr int kFallFrames = 30, kFallHold = 15;
    if (opt && opt->fallDeath)
    {
        bool hasDeath = false;
        for (const ClipFrames& c : cf)
            hasDeath = hasDeath || c.name.rfind("death", 0) == 0;
        if (!hasDeath)
        {
            ClipFrames fall{ "death", nullptr, 0, 0, 0, kFallFrames + kFallHold };
            fall.proc = 1;
            cf.push_back(std::move(fall));
            opt->info.push_back("no death animation: the unit falls backwards (own animation: clips = { death = \"...\" } or animations = { death = \"models/die.glb\" })");
        }
    }
    long long totalFrames = 2;
    for (const ClipFrames& c : cf)
        totalFrames += c.count;
    if (totalFrames * std::max(nb, 1) * 28 > 64ll * 1024 * 1024)
        return *error = "animation is too long: " + std::to_string(totalFrames) + " frames x " + std::to_string(nb) + " bones", false;

    // Кадр 0 — поза покоя (единичные матрицы), дальше клипы подряд, в конце запасной кадр — как у моделей игры.
    std::vector<float> frames(static_cast<size_t>(totalFrames) * nb * 7, 0.f);
    auto slot = [&](int f, int b) { return &frames[(static_cast<size_t>(f) * nb + b) * 7]; };
    for (int f = 0; f < totalFrames; ++f)
        for (int b = 0; b < nb; ++b)
            slot(f, b)[6] = 1.f;

    double Cm[3][3]; // оси glTF -> игра с поворотом (SetYaw); та же матрица, что у вершин
    GameAxes(Cm);
    std::vector<Clip> outClips;
    int frame = 1;
    bool scaleWarned = false;

    // Запись кости кадра <-> матрица: вершина p' = A·p + t. В файле кватернион сопряжённый (A = R(q)ᵀ); при frames = "direct" — обычный.
    auto quatToMat = [](const double q[4], double R[3][3]) {
        const double x = q[0], y = q[1], z = q[2], w = q[3];
        R[0][0] = 1 - 2 * (y * y + z * z); R[0][1] = 2 * (x * y - z * w);     R[0][2] = 2 * (x * z + y * w);
        R[1][0] = 2 * (x * y + z * w);     R[1][1] = 1 - 2 * (x * x + z * z); R[1][2] = 2 * (y * z - x * w);
        R[2][0] = 2 * (x * z - y * w);     R[2][1] = 2 * (y * z + x * w);     R[2][2] = 1 - 2 * (x * x + y * y);
    };
    auto decodeRecord = [&](const float* r, double A[3][3], double t[3]) {
        double q[4] = { r[3], r[4], r[5], r[6] };
        if (!g_directFrames)
            q[0] = -q[0], q[1] = -q[1], q[2] = -q[2];
        quatToMat(q, A);
        t[0] = r[0], t[1] = r[1], t[2] = r[2];
    };
    auto encodeRecord = [&](float* out, const double A[3][3], const double t[3], const float* prev) {
        double cols[9], q[4];
        for (int cc = 0; cc < 3; ++cc)
            for (int r = 0; r < 3; ++r)
                cols[cc * 3 + r] = A[r][cc];
        QuatFromColumns(cols, q);
        double qs[4] = { g_directFrames ? q[0] : -q[0], g_directFrames ? q[1] : -q[1], g_directFrames ? q[2] : -q[2], q[3] };
        const double pq[4] = { prev ? prev[3] : 0, prev ? prev[4] : 0, prev ? prev[5] : 0, prev ? prev[6] : 1 };
        if ((prev && QuatDot(qs, pq) < 0) || (!prev && qs[3] < 0))
            for (double& v : qs)
                v = -v;
        out[0] = static_cast<float>(t[0]), out[1] = static_cast<float>(t[1]), out[2] = static_cast<float>(t[2]);
        for (int i = 0; i < 4; ++i)
            out[3 + i] = static_cast<float>(qs[i]);
    };

    // Падение назад (смерть по умолчанию). Основа — поза первого кадра idle (или покоя). Всё тело поворачивается вокруг боковой
    // оси игры X через ступни на 90° (голова к +Y: у игры «вперёд» — −Y), по закону падения (ускоряясь), и поднимается ровно
    // настолько, чтобы самая низкая точка тела осталась на уровне земли, а не ушла под неё. Последние кадры держат позу.
    std::vector<std::array<double, 3>> fallBase; // вершины в базовой позе
    int fallBaseFrame = 0;
    double fallFloor = 0; // самая низкая точка базовой позы
    auto prepareFall = [&]() {
        for (const Clip& oc : outClips)
            if (oc.name.rfind("idle", 0) == 0)
            {
                fallBaseFrame = oc.first;
                break;
            }
        std::vector<std::array<std::array<double, 4>, 3>> mats(nb); // строки [A | t] каждой кости
        for (int b = 0; b < nb; ++b)
        {
            double A[3][3], t[3];
            decodeRecord(slot(fallBaseFrame, b), A, t);
            for (int i = 0; i < 3; ++i)
                mats[b][i] = { A[i][0], A[i][1], A[i][2], t[i] };
        }
        fallBase.clear();
        fallFloor = 1e30;
        for (size_t v = 0; v < vbone.size(); ++v)
        {
            const auto& m = mats[vbone[v]];
            std::array<double, 3> p{};
            for (int i = 0; i < 3; ++i)
                p[i] = m[i][0] * pos[v * 3] + m[i][1] * pos[v * 3 + 1] + m[i][2] * pos[v * 3 + 2] + m[i][3];
            fallFloor = std::min(fallFloor, p[2]);
            fallBase.push_back(p);
        }
    };
    auto writeFall = [&](int f, int k) {
        double e = std::min(1.0, k / static_cast<double>(kFallFrames - 1));
        e *= e;
        const double th = -1.5707963267948966 * e, cs = std::cos(th), sn = std::sin(th);
        double lowest = 1e30;
        for (const auto& p : fallBase)
            lowest = std::min(lowest, sn * p[1] + cs * p[2]);
        const double lift = fallBase.empty() ? 0.0 : fallFloor - lowest;
        const double Rf[3][3] = { { 1, 0, 0 }, { 0, cs, -sn }, { 0, sn, cs } };
        for (int b = 0; b < nb; ++b)
        {
            double A[3][3], t[3], An[3][3], tn[3];
            decodeRecord(slot(fallBaseFrame, b), A, t);
            for (int i = 0; i < 3; ++i)
            {
                for (int j = 0; j < 3; ++j)
                    An[i][j] = Rf[i][0] * A[0][j] + Rf[i][1] * A[1][j] + Rf[i][2] * A[2][j];
                tn[i] = Rf[i][0] * t[0] + Rf[i][1] * t[1] + Rf[i][2] * t[2] + (i == 2 ? lift : 0.0);
            }
            encodeRecord(slot(f, b), An, tn, k > 0 ? slot(f - 1, b) : nullptr);
        }
    };

    // Кадр кости для всех костей в момент time: dst — nb записей по 7 float (запись неподвижной кости не трогается, там уже
    // единичная), prev — запись предыдущего кадра клипа того же вида (nullptr у первого кадра): по нему выбирается знак кватерниона.
    auto bake = [&](const Anim* anim, double time, double period, float* dst, const float* prev) {
        std::vector<Mat> world;
        EvalWorld(gr, anim, time, &world, period);
        for (int b = 0; b < nb; ++b)
        {
            float* out = dst + static_cast<size_t>(b) * 7;
            if (boneNode[b] < 0)
                continue; // статичная кость: единичная
            Mat M = Mul(world[boneNode[b]], invRest[b]); // сустав сейчас * сустав в покое^-1, оси glTF
            // Сопряжение осями: R' = C R Cᵀ, t' = C t (C: (x, -z, y), поворот без отражения).
            double R[3][3], Rg[3][3], t[3] = { M.m[12], M.m[13], M.m[14] }, tg[3];
            for (int cc = 0; cc < 3; ++cc)
                for (int r = 0; r < 3; ++r)
                    R[r][cc] = M.m[cc * 4 + r];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                {
                    double s = 0;
                    for (int a = 0; a < 3; ++a)
                        for (int bb = 0; bb < 3; ++bb)
                            s += Cm[i][a] * R[a][bb] * Cm[j][bb];
                    Rg[i][j] = s;
                }
            for (int i = 0; i < 3; ++i)
                tg[i] = Cm[i][0] * t[0] + Cm[i][1] * t[1] + Cm[i][2] * t[2];
            // Масштаб в анимации кадр кости не хранит (только поворот и сдвиг).
            double colLen = 0;
            for (int cc = 0; cc < 3; ++cc)
                colLen += std::fabs(std::sqrt(Rg[0][cc] * Rg[0][cc] + Rg[1][cc] * Rg[1][cc] + Rg[2][cc] * Rg[2][cc]) - 1);
            if (colLen > 0.02 && !scaleWarned)
            {
                scaleWarned = true;
                if (notes)
                    notes->push_back("bone '" + NodeName(g, boneNode[b]) + "' changes scale in the animation — the game stores rotation and offset only, scale is dropped");
            }
            double cols[9], q[4];
            for (int cc = 0; cc < 3; ++cc)
            {
                double len = std::sqrt(Rg[0][cc] * Rg[0][cc] + Rg[1][cc] * Rg[1][cc] + Rg[2][cc] * Rg[2][cc]);
                for (int r = 0; r < 3; ++r)
                    cols[cc * 3 + r] = len > 1e-9 ? Rg[r][cc] / len : (r == cc ? 1 : 0);
            }
            QuatFromColumns(cols, q);
            // В файле игры кватернион сопряжённый: p' = R(q)ᵀ·p + t.
            double qs[4] = { g_directFrames ? q[0] : -q[0], g_directFrames ? q[1] : -q[1], g_directFrames ? q[2] : -q[2], q[3] };
            const float* pv = prev ? prev + static_cast<size_t>(b) * 7 : nullptr;
            const double pq[4] = { pv ? pv[3] : 0, pv ? pv[4] : 0, pv ? pv[5] : 0, pv ? pv[6] : 1 };
            if ((pv && QuatDot(qs, pq) < 0) || (!pv && qs[3] < 0)) // знак как у соседнего кадра — без «перелёта» при интерполяции
                for (double& v : qs)
                    v = -v;
            out[0] = static_cast<float>(tg[0] * scale);
            out[1] = static_cast<float>(tg[1] * scale);
            out[2] = static_cast<float>(tg[2] * scale);
            for (int i = 0; i < 4; ++i)
                out[3 + i] = static_cast<float>(qs[i]);
        }
    };

    for (ClipFrames& c : cf)
    {
        Clip clip;
        clip.name = c.name;
        clip.first = frame;
        if (c.proc == 1)
            prepareFall();
        for (int k = 0; k < c.count; ++k, ++frame)
        {
            if (c.proc == 1)
            {
                writeFall(frame, k);
                c.times.push_back(0.0);
                continue;
            }
            double time = c.period > 0 ? c.begin + k * c.period / c.count : std::min(c.begin + k / 30.0, c.end);
            c.times.push_back(time);
            bake(c.anim, time, c.period, slot(frame, 0), k > 0 ? slot(frame - 1, 0) : nullptr);
        }
        clip.last = frame - 1;
        outClips.push_back(clip);
    }

    // Движение вперёд, запечённое в анимацию (Mixamo без «In Place», root motion): игра двигает юнита сама, и если ходьба ещё
    // и уезжает вперёд, юнит едет, а в конце цикла отскакивает назад — «дёргается». Сдвиг за цикл — это разность центра модели
    // (среднее по вершинам, мир игры) между концом и началом клипа: позы там одинаковы с точностью до этого сдвига (клип
    // «замкнут», проверено выше), поэтому качание вбок и подпрыгивание в разность не попадают. Сдвиг растёт по прямой, и его
    // кадр за кадром вычитают из сдвига всех костей. Меньше 5 см за цикл — не снос, не трогаем. Клипы без замыкающего ключа
    // (кадры 1..N без повторного первого) оценить нельзя — оставляем как есть.
    if (trimDrift)
    {
        std::vector<std::array<std::array<double, 4>, 3>> mats(nb);
        const size_t nv = vbone.size();
        const size_t stride = std::max<size_t>(1, nv / 1500);
        auto centre = [&](const float* rec, double* cx, double* cy) { // центр модели в позе записей rec (nb записей)
            for (int b = 0; b < nb; ++b)
            {
                double A[3][3], t[3];
                decodeRecord(rec + static_cast<size_t>(b) * 7, A, t);
                for (int i = 0; i < 3; ++i)
                    mats[b][i] = { A[i][0], A[i][1], A[i][2], t[i] };
            }
            double sx = 0, sy = 0;
            size_t cnt = 0;
            for (size_t v = 0; v < nv; v += stride, ++cnt)
            {
                const auto& m = mats[vbone[v]];
                const double px = pos[v * 3], py = pos[v * 3 + 1], pz = pos[v * 3 + 2];
                sx += m[0][0] * px + m[0][1] * py + m[0][2] * pz + m[0][3];
                sy += m[1][0] * px + m[1][1] * py + m[1][2] * pz + m[1][3];
            }
            *cx = cnt ? sx / cnt : 0;
            *cy = cnt ? sy / cnt : 0;
        };
        std::vector<float> atEnd(static_cast<size_t>(nb) * 7);
        for (size_t ci = 0; ci < cf.size() && ci < outClips.size(); ++ci)
        {
            const ClipFrames& c = cf[ci];
            const Clip& oc = outClips[ci];
            if (c.proc != 0 || !c.closed || !isLoopName(c.name) || c.end - c.begin < 1e-6)
                continue;
            for (int b = 0; b < nb; ++b) // запись неподвижной кости — единичная, как в кадрах клипа
                for (int i = 0; i < 7; ++i)
                    atEnd[static_cast<size_t>(b) * 7 + i] = i == 6 ? 1.f : 0.f;
            bake(c.anim, c.end, 0.0, atEnd.data(), nullptr);
            double x0, y0, x1, y1;
            centre(slot(oc.first, 0), &x0, &y0);
            centre(atEnd.data(), &x1, &y1);
            const double dx = x1 - x0, dy = y1 - y0, total = std::hypot(dx, dy);
            if (total < 0.05)
                continue;
            for (size_t k = 0; k < c.times.size(); ++k)
            {
                const double f = (c.times[k] - c.begin) / (c.end - c.begin); // доля цикла: сдвиг растёт по прямой
                for (int b = 0; b < nb; ++b)
                    if (boneNode[b] >= 0)
                    {
                        float* r = slot(oc.first + static_cast<int>(k), b);
                        r[0] -= static_cast<float>(dx * f);
                        r[1] -= static_cast<float>(dy * f);
                    }
            }
            if (opt)
            {
                char metres[32];
                std::snprintf(metres, sizeof(metres), "%.2f", total);
                opt->info.push_back("clip '" + c.name + "': the animation moves the model " + metres +
                                    " m per cycle; that movement is removed (the game moves the unit itself; in_place = false keeps it)");
            }
        }
    }
    for (int b = 0; b < nb; ++b) // запасной кадр = последний
        std::memcpy(slot(frame, b), slot(frame - 1, b), 7 * sizeof(float));

    // ---- .oss ----
    std::string out;
    out.reserve(24 + nv * 12 + nt * 24 + nv * 8 + nv * 12 + frames.size() * 4);
    for (int v : { static_cast<int>(totalFrames), 30, nb, nv, nt, nv })
        Put32(out, static_cast<uint32_t>(v));
    for (float f : pos)
        PutF(out, f);
    for (int t : tris)
        Put32(out, static_cast<uint32_t>(t));
    for (float f : uv)
        PutF(out, f);
    for (int t : tris)
        Put32(out, static_cast<uint32_t>(t)); // индекс UV = индекс вершины
    for (int v = 0; v < nv; ++v)
    {
        Put32(out, 1); // одна кость на вершину
        Put32(out, static_cast<uint32_t>(vbone[v]));
        PutF(out, 1.f);
    }
    // Кадры в файле лежат ПО КОСТЯМ: все кадры кости 0, затем все кадры кости 1 и т.д. (индекс записи = кость * n_frames + кадр).
    // Не «по кадрам»: так у 153 из 153 родных моделей с 2+ костями кадр 0 даёт единичные матрицы у всех костей (по кадрам — у 35).
    // Игра читает именно так; запись по кадрам давала кашу из чужих поворотов, у моделей с одной костью раскладки совпадают.
    // Внутри конвертера кадры хранятся по кадрам (slot), переставляем только при записи.
    for (int b = 0; b < nb; ++b)
        for (int f = 0; f < totalFrames; ++f)
            for (int i = 0; i < 7; ++i)
                PutF(out, frames[(static_cast<size_t>(f) * nb + b) * 7 + i]);

    *oss = std::move(out);
    *clips = std::move(outClips);
    atlas->images = std::move(ab.texs);
    if (stats)
    {
        stats->verts = nv;
        stats->tris = nt;
        stats->bones = nb;
        stats->frames = static_cast<int>(totalFrames);
        stats->clips = static_cast<int>(clips->size());
        stats->blended = blended;
        stats->skinnedMeshes = skinnedMeshes;
        stats->meshes = meshes;
        stats->images = static_cast<int>(ab.imageList.size());
        stats->colors = static_cast<int>(ab.palette.size());
    }
    if (blended > 0 && notes)
        notes->push_back(std::to_string(blended) + " vertices are shared between bones by weights; the game moves a vertex with ONE bone (the strongest), "
                         "so joints will look harder than in Blender");
    return true;
}

std::string ModelConvert::ClipsToAaf(const std::vector<Clip>& clips)
{
    std::string out = "AAF\r\n" + std::to_string(clips.size()) + "\r\n";
    for (const Clip& c : clips)
        out += "\"" + c.name + "\"," + std::to_string(c.first) + "," + std::to_string(c.last) + ",morph\r\n";
    return out;
}

std::vector<std::string> ModelConvert::AafNames(const std::string& aaf)
{
    std::vector<std::string> names;
    std::istringstream in(aaf);
    std::string line;
    std::getline(in, line); // "AAF"
    std::getline(in, line); // число записей
    while (std::getline(in, line))
    {
        size_t a = line.find('"');
        size_t b = a == std::string::npos ? a : line.find('"', a + 1);
        if (b != std::string::npos)
            names.push_back(line.substr(a + 1, b - a - 1));
    }
    return names;
}

void ModelConvert::FillClips(std::vector<Clip>* clips, const std::vector<std::string>& required, std::vector<std::string>* filled)
{
    // Имена анимаций игры складываются в семейства (по 194 родным .aaf): walk, walk0, walk2, walkprepare0...;
    // death, death0, death1...; idle, idle0/1/2, idle_rest; attackN и attackNbefore/after; prepareN/unprepareN;
    // transXY. Чего нет в модели — берём из семейства, а не из первого попавшегося клипа: иначе солдат при ходьбе
    // "стоял" бы, а при смерти "стоял бы" тоже.
    auto find = [&](const std::string& name) -> const Clip* {
        for (const Clip& c : *clips)
            if (c.name == name)
                return &c;
        return nullptr;
    };
    auto starts = [](const std::string& s, const char* p) { return s.rfind(p, 0) == 0; };
    auto ends = [](const std::string& s, const char* p) {
        size_t n = strlen(p);
        return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
    };
    // mode: 0 весь клип, 1 первые кадры, 2 последние кадры, 3 первая часть (до удара), 4 вторая часть (после).
    struct Src { Clip c; std::string how; int mode = 0; };
    auto sourceOf = [&](const std::string& r, Src* out) {
        auto take = [&](const Clip* c, int mode, const std::string& how) {
            if (!c)
                return false;
            *out = { *c, how, mode };
            return true;
        };
        if (starts(r, "walk"))
            return take(find("walk"), 0, "walk");
        if (starts(r, "death"))
            return take(find("death"), 0, "death");
        if (starts(r, "attack"))
        {
            std::string b = r;
            int mode = 0;
            if (ends(b, "before"))
                b.resize(b.size() - 6), mode = 3;
            else if (ends(b, "after"))
                b.resize(b.size() - 5), mode = 4;
            const Clip* c = find(b);
            if (!c)
                c = find("attack0");
            if (!c)
                c = find("attack");
            return take(c, mode, c ? c->name : "");
        }
        if (starts(r, "idle"))
            return take(find("idle"), 0, "idle");
        if (starts(r, "prepare") || starts(r, "unprepare"))
            return take(find("idle"), 1, "first frames of idle");
        if (starts(r, "trans"))
            return take(find("idle"), 2, "last frames of idle");
        return false;
    };
    auto put = [&](const std::string& name, const Src& s) {
        Clip c = s.c;
        int len = c.last - c.first + 1;
        int cut = c.first + std::max(0, static_cast<int>(len * 0.64) - 1); // у юнитов игры before/after ~ 64 % / 36 %
        int first = c.first, last = c.last;
        std::string how = s.how;
        switch (s.mode)
        {
        case 1: last = std::min(c.first + 1, c.last); break;
        case 2: first = std::max(c.first, c.last - 1); break;
        case 3: last = cut; how += " (first part)"; break;
        case 4: first = std::min(cut + 1, c.last); how += " (second part)"; break;
        }
        clips->push_back({ name, first, last });
        if (filled)
            filled->push_back(name + " <- " + how);
    };

    std::vector<std::string> pending;
    for (const std::string& r : required)
        if (!find(r) && std::find(pending.begin(), pending.end(), r) == pending.end())
            pending.push_back(r);
    // Несколько проходов: attack1 берёт attack0, который сам достроен из attack, и т. п.
    for (int pass = 0; pass < 4 && !pending.empty(); ++pass)
    {
        std::vector<std::string> left;
        for (const std::string& r : pending)
        {
            Src src;
            if (sourceOf(r, &src))
                put(r, src);
            else
                left.push_back(r);
        }
        if (left.size() == pending.size())
            break;
        pending = left;
    }
    // Что осталось (в модели нет даже нужного семейства): первый клип — лучше, чем вылет игры на неизвестной анимации.
    for (const std::string& r : pending)
    {
        const Clip* fallback = find("idle");
        if (!fallback && !clips->empty())
            fallback = &clips->front();
        if (!fallback)
            continue;
        put(r, { *fallback, fallback->name + " (the model has nothing for '" + r + "')", 0 });
    }
}

namespace
{
    bool Decode(const std::string& image, std::vector<uint8_t>* out, UINT* ow, UINT* oh, std::string* error);
}

// Альфа текстуры в игре — маска цвета игрока, а не прозрачность. Непрозрачная картинка (альфа везде 255)
// значит, что маски нет: тогда альфа 0 — не красить.
static void PlayerColorAlpha(std::vector<uint8_t>* px, bool playerColor)
{
    bool hasMask = false;
    for (size_t k = 3; k < px->size() && !hasMask; k += 4)
        hasMask = (*px)[k] != 255;
    if (!playerColor || !hasMask)
        for (size_t k = 3; k < px->size(); k += 4)
            (*px)[k] = 0;
}

bool ModelConvert::ImageToDds(const std::string& image, bool playerColor, std::string* dds, std::string* error)
{
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!Decode(image, &px, &w, &h, error))
        return false;
    PlayerColorAlpha(&px, playerColor);
    return EncodeDds(px, w, h, dds);
}

bool ModelConvert::AtlasToDds(const Atlas& atlas, bool playerColor, std::string* dds, std::string* error)
{
    if (atlas.images.empty() || atlas.w == 0 || atlas.h == 0)
        return *error = "no textures", false;

    // Один кусок на всю текстуру — картинка идёт как есть, без пересчёта пикселей.
    const Tex& one = atlas.images[0];
    if (atlas.images.size() == 1 && one.x == 0 && one.y == 0 && one.rw == atlas.w && one.rh == atlas.h &&
        one.du >= 0.999f && one.dv >= 0.999f && one.u0 == 0 && one.v0 == 0)
    {
        if (one.raw.empty())
            return ImageToDds(one.file, playerColor, dds, error);
        std::vector<uint8_t> px = one.raw;
        PlayerColorAlpha(&px, playerColor);
        return EncodeDds(px, atlas.w, atlas.h, dds);
    }

    std::vector<uint8_t> px(static_cast<size_t>(atlas.w) * atlas.h * 4, 0);
    const float* lin = Linear();
    for (size_t i = 0; i < atlas.images.size(); ++i)
    {
        const Tex& t = atlas.images[i];
        if (t.rw == 0 || t.rh == 0)
            continue;
        std::vector<uint8_t> src;
        UINT sw = 0, sh = 0;
        if (!t.raw.empty())
        {
            src = t.raw;
            sw = t.w;
            sh = t.h;
        }
        else if (!Decode(t.file, &src, &sw, &sh, error))
            return *error = "texture " + std::to_string(i + 1) + ": " + *error, false;
        PlayerColorAlpha(&src, playerColor);

        // Сколько пикселей картинки приходится на один пиксель куска: столько и усредняем (при
        // уменьшении — без алиасинга). Выборка с заворотом: кусок может изображать диапазон UV шире
        // 0..1 — тогда картинка в него запекается с повтором.
        int nu = std::clamp(static_cast<int>(t.du * sw / t.rw + 0.5f), 1, 16);
        int nv = std::clamp(static_cast<int>(t.dv * sh / t.rh + 0.5f), 1, 16);
        auto wrap = [](float v) { return v - std::floor(v); };
        for (unsigned y = 0; y < t.rh; ++y)
            for (unsigned x = 0; x < t.rw; ++x)
            {
                double sum[4] = { 0, 0, 0, 0 };
                for (int sy = 0; sy < nv; ++sy)
                    for (int sx = 0; sx < nu; ++sx)
                    {
                        float lu = (x + (sx + 0.5f) / nu) / t.rw;
                        float lv = 1.f - (y + (sy + 0.5f) / nv) / t.rh; // y сверху вниз, v снизу вверх
                        UINT ix = std::min(static_cast<UINT>(wrap(t.u0 + lu * t.du) * sw), sw - 1);
                        UINT iy = std::min(static_cast<UINT>((1.f - wrap(t.v0 + lv * t.dv)) * sh), sh - 1);
                        const uint8_t* p = &src[(static_cast<size_t>(iy) * sw + ix) * 4];
                        for (int c = 0; c < 3; ++c)
                            sum[c] += lin[p[c]];
                        sum[3] += p[3];
                    }
                double n = static_cast<double>(nu) * nv;
                uint8_t* dst = &px[((static_cast<size_t>(t.y) + y) * atlas.w + t.x + x) * 4];
                for (int c = 0; c < 3; ++c)
                    dst[c] = ToSrgb(sum[c] / n);
                dst[3] = static_cast<uint8_t>(sum[3] / n + 0.5);
            }

        // Поле вокруг куска — его краем, чтобы мип-уровни не смешивали соседей по атласу.
        for (int side = 0; side < 4; ++side)
            for (unsigned k = 0; k < (side < 2 ? t.rw + 2 * kPad : t.rh); ++k)
                for (unsigned d = 1; d <= kPad; ++d)
                {
                    long long sxp, syp, dxp, dyp;
                    if (side < 2) // сверху и снизу (вместе с углами)
                    {
                        long long cx = static_cast<long long>(t.x) + k - kPad;
                        sxp = std::clamp(cx, static_cast<long long>(t.x), static_cast<long long>(t.x + t.rw - 1));
                        dxp = cx;
                        syp = side == 0 ? t.y : t.y + t.rh - 1;
                        dyp = side == 0 ? static_cast<long long>(t.y) - d : static_cast<long long>(t.y + t.rh - 1) + d;
                    }
                    else // слева и справа
                    {
                        syp = dyp = static_cast<long long>(t.y) + k;
                        sxp = side == 2 ? t.x : t.x + t.rw - 1;
                        dxp = side == 2 ? static_cast<long long>(t.x) - d : static_cast<long long>(t.x + t.rw - 1) + d;
                    }
                    if (dxp < 0 || dyp < 0 || dxp >= static_cast<long long>(atlas.w) ||
                        dyp >= static_cast<long long>(atlas.h))
                        continue;
                    memcpy(&px[(static_cast<size_t>(dyp) * atlas.w + static_cast<size_t>(dxp)) * 4],
                           &px[(static_cast<size_t>(syp) * atlas.w + static_cast<size_t>(sxp)) * 4], 4);
                }
    }
    return EncodeDds(px, atlas.w, atlas.h, dds);
}

namespace
{
// Только размер картинки: раскладка атласа считается до того, как картинки декодированы (их в .glb
// бывает на десятки мегабайт, а место кускам надо дать по разрешению).
bool ImageSize(const std::string& image, unsigned* w, unsigned* h)
{
    if (image.empty())
        return false;
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool uninit = SUCCEEDED(init);
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr))
        hr = stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(image.data())),
                                          static_cast<DWORD>(image.size()));
    if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = frame->GetSize(w, h);
    for (IUnknown* u : std::initializer_list<IUnknown*>{ frame, decoder, stream, factory })
        if (u)
            u->Release();
    if (uninit)
        CoUninitialize();
    return SUCCEEDED(hr) && *w > 0 && *h > 0;
}

bool Decode(const std::string& image, std::vector<uint8_t>* out, UINT* ow, UINT* oh, std::string* error)
{
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool uninit = SUCCEEDED(init);
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    {
        IWICImagingFactory* factory = nullptr;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICBitmapSource* bgra = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr)) hr = factory->CreateStream(&stream);
        if (SUCCEEDED(hr))
            hr = stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(image.data())), static_cast<DWORD>(image.size()));
        if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
        if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
        if (SUCCEEDED(hr)) hr = WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, frame, &bgra);
        if (SUCCEEDED(hr)) hr = bgra->GetSize(&w, &h);
        if (SUCCEEDED(hr) && (w == 0 || h == 0 || w > 8192 || h > 8192))
            hr = E_INVALIDARG;
        if (SUCCEEDED(hr))
        {
            px.resize(static_cast<size_t>(w) * h * 4);
            hr = bgra->CopyPixels(nullptr, w * 4, static_cast<UINT>(px.size()), px.data());
        }
        for (IUnknown* u : std::initializer_list<IUnknown*>{ bgra, frame, decoder, stream, factory })
            if (u)
                u->Release();
        if (FAILED(hr))
        {
            if (uninit)
                CoUninitialize();
            char buf[80];
            sprintf_s(buf, "cannot decode the texture (HRESULT 0x%08lX)", static_cast<unsigned long>(hr));
            return *error = buf, false;
        }
    }
    if (uninit)
        CoUninitialize();
    *out = std::move(px);
    *ow = w;
    *oh = h;
    return true;
}
}

namespace
{
    // ---------- цветная половина блока DXT: два конца 565 + по 2 бита на пиксель ----------

    // Как разворачивает 565 видеокарта: старшие биты копируются в младшие. Считать палитру
    // в других значениях (например c * 255 / 31) — систематическая ошибка выбора индексов.
    void Expand565(uint16_t c, int bgr[3])
    {
        int b = c & 31, g = (c >> 5) & 63, r = (c >> 11) & 31;
        bgr[0] = (b << 3) | (b >> 2);
        bgr[1] = (g << 2) | (g >> 4);
        bgr[2] = (r << 3) | (r >> 2);
    }

    uint16_t Quant565(const double bgr[3])
    {
        int b = std::clamp(static_cast<int>(bgr[0] * 31.0 / 255.0 + 0.5), 0, 31);
        int g = std::clamp(static_cast<int>(bgr[1] * 63.0 / 255.0 + 0.5), 0, 63);
        int r = std::clamp(static_cast<int>(bgr[2] * 31.0 / 255.0 + 0.5), 0, 31);
        return static_cast<uint16_t>((r << 11) | (g << 5) | b);
    }

    // Индексы под данную пару концов; возвращает сумму квадратов ошибки блока.
    long long FitBlock(const uint8_t (&px4)[16][4], uint16_t c0, uint16_t c1, uint32_t* bits)
    {
        int pal[4][3];
        Expand565(c0, pal[0]);
        Expand565(c1, pal[1]);
        for (int c = 0; c < 3; ++c)
        {
            pal[2][c] = (2 * pal[0][c] + pal[1][c] + 1) / 3;
            pal[3][c] = (pal[0][c] + 2 * pal[1][c] + 1) / 3;
        }
        long long total = 0;
        uint32_t out = 0;
        for (int i = 0; i < 16; ++i)
        {
            int best = 0;
            long long bestErr = 1LL << 40;
            for (int k = 0; k < 4; ++k)
            {
                long long e = 0;
                for (int c = 0; c < 3; ++c)
                {
                    long long d = pal[k][c] - px4[i][c];
                    e += d * d;
                }
                if (e < bestErr)
                {
                    bestErr = e;
                    best = k;
                }
            }
            out |= static_cast<uint32_t>(best) << (2 * i);
            total += bestErr;
        }
        *bits = out;
        return total;
    }

    // Концы блока: по главной оси облака цветов (степенной метод), затем уточнение наименьшими
    // квадратами по выбранным индексам; для сравнения — покомпонентный min/max. Берём лучшее.
    void EncodeColorBlock(const uint8_t (&px4)[16][4], uint16_t* oc0, uint16_t* oc1, uint32_t* obits)
    {
        uint16_t bestC0 = 0, bestC1 = 0;
        uint32_t bestBits = 0;
        long long bestErr = -1;
        auto tryEnds = [&](const double a[3], const double b[3]) {
            uint16_t c0 = Quant565(a), c1 = Quant565(b);
            if (c0 < c1)
                std::swap(c0, c1); // 4 цвета на блок — только при c0 > c1
            uint32_t bits = 0;
            long long err = FitBlock(px4, c0, c1, &bits);
            if (bestErr >= 0 && err >= bestErr)
                return false;
            bestErr = err;
            bestC0 = c0;
            bestC1 = c1;
            bestBits = bits;
            return true;
        };

        double mean[3] = { 0, 0, 0 };
        for (auto& p : px4)
            for (int c = 0; c < 3; ++c)
                mean[c] += p[c] / 16.0;
        double cov[3][3] = {};
        for (auto& p : px4)
        {
            double d[3] = { p[0] - mean[0], p[1] - mean[1], p[2] - mean[2] };
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    cov[a][b] += d[a] * d[b];
        }
        double axis[3] = { 1, 1, 1 };
        for (int it = 0; it < 12; ++it)
        {
            double n[3] = {};
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    n[a] += cov[a][b] * axis[b];
            double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len < 1e-9)
                break;
            for (int a = 0; a < 3; ++a)
                axis[a] = n[a] / len;
        }
        double lo = 1e30, hi = -1e30;
        for (auto& p : px4)
        {
            double t = 0;
            for (int c = 0; c < 3; ++c)
                t += (p[c] - mean[c]) * axis[c];
            lo = std::min(lo, t);
            hi = std::max(hi, t);
        }
        double a[3], b[3];
        for (int c = 0; c < 3; ++c)
        {
            a[c] = mean[c] + axis[c] * hi;
            b[c] = mean[c] + axis[c] * lo;
        }
        tryEnds(a, b);

        double amin[3] = { 255, 255, 255 }, amax[3] = { 0, 0, 0 };
        for (auto& p : px4)
            for (int c = 0; c < 3; ++c)
            {
                amin[c] = std::min<double>(amin[c], p[c]);
                amax[c] = std::max<double>(amax[c], p[c]);
            }
        tryEnds(amax, amin);

        // Уточнение: при известных индексах оптимальные концы — решение системы 2x2 (одна матрица
        // на все три канала). Индекс k даёт вес второго конца 0, 1, 1/3, 2/3.
        static const double wOf[4] = { 0.0, 1.0, 1.0 / 3, 2.0 / 3 };
        for (int it = 0; it < 2; ++it)
        {
            double m00 = 0, m01 = 0, m11 = 0, ra[3] = {}, rb[3] = {};
            for (int i = 0; i < 16; ++i)
            {
                double wv = wOf[(bestBits >> (2 * i)) & 3], iv = 1 - wv;
                m00 += iv * iv;
                m01 += iv * wv;
                m11 += wv * wv;
                for (int c = 0; c < 3; ++c)
                {
                    ra[c] += iv * px4[i][c];
                    rb[c] += wv * px4[i][c];
                }
            }
            double det = m00 * m11 - m01 * m01;
            if (std::abs(det) < 1e-6)
                break;
            double na[3], nb[3];
            for (int c = 0; c < 3; ++c)
            {
                na[c] = (m11 * ra[c] - m01 * rb[c]) / det;
                nb[c] = (m00 * rb[c] - m01 * ra[c]) / det;
            }
            if (!tryEnds(na, nb))
                break;
        }

        *oc0 = bestC0;
        *oc1 = bestC1;
        *obits = bestC0 == bestC1 ? 0 : bestBits;
    }
}

// Пиксели BGRA -> DDS DXT5 с мип-уровнями.
bool EncodeDds(const std::vector<uint8_t>& px, UINT w, UINT h, std::string* dds)
{
    // Мип-уровни: среднее по 2x2 до 1x1. Цвет усредняется в линейном свете (в sRGB картинка на
    // дистанции меняет яркость), альфа — как есть: это маска цвета игрока, а не цвет.
    const float* lin = Linear();
    std::vector<std::vector<uint8_t>> levels{ px };
    UINT lw = w, lh = h;
    while (lw > 1 || lh > 1)
    {
        UINT nw = std::max(1u, lw / 2), nh = std::max(1u, lh / 2);
        const std::vector<uint8_t>& src = levels.back();
        std::vector<uint8_t> dst(static_cast<size_t>(nw) * nh * 4);
        for (UINT y = 0; y < nh; ++y)
            for (UINT x = 0; x < nw; ++x)
            {
                UINT x0 = std::min(x * 2, lw - 1), x1 = std::min(x * 2 + 1, lw - 1);
                UINT y0 = std::min(y * 2, lh - 1), y1 = std::min(y * 2 + 1, lh - 1);
                const uint8_t* p[4] = { &src[(y0 * lw + x0) * 4], &src[(y0 * lw + x1) * 4],
                                        &src[(y1 * lw + x0) * 4], &src[(y1 * lw + x1) * 4] };
                uint8_t* d = &dst[(static_cast<size_t>(y) * nw + x) * 4];
                for (int c = 0; c < 3; ++c)
                    d[c] = ToSrgb((lin[p[0][c]] + lin[p[1][c]] + lin[p[2][c]] + lin[p[3][c]]) / 4.0);
                d[3] = static_cast<uint8_t>((p[0][3] + p[1][3] + p[2][3] + p[3][3] + 2) / 4);
            }
        levels.push_back(std::move(dst));
        lw = nw;
        lh = nh;
    }

    // DXT5, как все текстуры игры: несжатую DDS движок не рисует (кадр молча пропускается).
    std::vector<std::pair<UINT, UINT>> sizes;
    for (UINT sw = w, sh = h;; sw = std::max(1u, sw / 2), sh = std::max(1u, sh / 2))
    {
        sizes.push_back({ sw, sh });
        if (sw == 1 && sh == 1)
            break;
    }
    auto blocksOf = [](UINT sw, UINT sh) { return static_cast<uint32_t>(std::max(1u, (sw + 3) / 4) * std::max(1u, (sh + 3) / 4) * 16); };

    std::string out = "DDS ";
    uint32_t header[31] = {};
    header[0] = 124;                                                   // dwSize
    header[1] = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000;          // CAPS HEIGHT WIDTH PIXELFORMAT MIPMAPCOUNT LINEARSIZE
    header[2] = h;
    header[3] = w;
    header[4] = blocksOf(w, h);                                        // размер верхнего уровня
    header[6] = static_cast<uint32_t>(levels.size());
    header[18] = 32;                                                   // pixel format size
    header[19] = 0x4;                                                  // FOURCC
    header[20] = 0x35545844;                                           // "DXT5"
    header[26] = 0x1000 | 0x400000 | 0x8;                              // TEXTURE | MIPMAP | COMPLEX
    out.append(reinterpret_cast<const char*>(header), sizeof(header));

    for (size_t li = 0; li < levels.size(); ++li)
    {
        const std::vector<uint8_t>& img = levels[li];
        UINT sw = sizes[li].first, sh = sizes[li].second;
        for (UINT by = 0; by < std::max(1u, (sh + 3) / 4); ++by)
            for (UINT bx = 0; bx < std::max(1u, (sw + 3) / 4); ++bx)
            {
                uint8_t px4[16][4]; // BGRA, края повторяются
                for (int i = 0; i < 16; ++i)
                {
                    UINT x = std::min(bx * 4 + i % 4, sw - 1), y = std::min(by * 4 + i / 4, sh - 1);
                    memcpy(px4[i], &img[(static_cast<size_t>(y) * sw + x) * 4], 4);
                }
                // альфа: 8 уровней между max и min
                uint8_t a0 = 0, a1 = 255;
                for (auto& p : px4) { a0 = std::max(a0, p[3]); a1 = std::min(a1, p[3]); }
                uint64_t abits = 0;
                if (a0 != a1)
                    for (int i = 0; i < 16; ++i)
                    {
                        int best = 0, bestErr = 1 << 30;
                        for (int k = 0; k < 8; ++k)
                        {
                            int v = k == 0 ? a0 : k == 1 ? a1 : ((8 - k) * a0 + (k - 1) * a1) / 7;
                            int e = std::abs(v - px4[i][3]);
                            if (e < bestErr) { bestErr = e; best = k; }
                        }
                        abits |= static_cast<uint64_t>(best) << (3 * i);
                    }
                out += static_cast<char>(a0);
                out += static_cast<char>(a1);
                for (int k = 0; k < 6; ++k)
                    out += static_cast<char>((abits >> (8 * k)) & 0xFF);
                uint16_t c0 = 0, c1 = 0;
                uint32_t cbits = 0;
                EncodeColorBlock(px4, &c0, &c1, &cbits);
                out.append(reinterpret_cast<const char*>(&c0), 2);
                out.append(reinterpret_cast<const char*>(&c1), 2);
                out.append(reinterpret_cast<const char*>(&cbits), 4);
            }
    }
    *dds = std::move(out);
    return true;
}

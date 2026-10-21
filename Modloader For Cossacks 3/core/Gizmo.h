#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct ImDrawList;

// Гизмо: контурные фигуры поверх 3D-сцены — радиус света, collision radius, bounding sphere, рамки объектов,
// свои линии/окружности/стрелки из Lua. Нужны, чтобы ВИДЕТЬ то, что в игре невидимо.
//
// Как это устроено.
//  * Рисуем внутри кадра игры, в проходе bloom (sub_5D1FA4, тот же хук, что у самодельного света): сцена уже
//    нарисована, стоят матрицы главной камеры, а цвет и глубина лежат в FBO TXPHDR+30h. Свой FBO с этим цветом и
//    этой глубиной даёт честное перекрытие рельефом и зданиями: видимая часть — ярко, скрытая — бледно (x-ray,
//    настраивается). Работает только при включённом HDR-конвейере (вкладка Graphics -> Turn on HDR).
//  * Только фиксированный конвейер (glBegin/glEnd), без своих шейдеров; всё, что трогаем, возвращаем
//    (PushAttrib/PopAttrib + программа, активные текстурные блоки, MRT-буферы): у движка есть свой кэш
//    состояний GL, он не должен заметить вмешательства.
//  * Данные о мире собираются раз в пару десятков кадров (Update, из Overlay): объекты в радиусе вокруг точки,
//    куда смотрит камера (GetGameObjectsInRadius), позиции читаются из самих объектов (handle в этой игре —
//    указатель на TXGameObject, положение лежит по [obj+44h]+1Ch..24h, направление по [obj+48h]+1Ch..24h),
//    постоянные свойства (радиусы, рамка) — нативами и с кэшем.
//  * Подписи (имена, радиусы) рисует ImGui поверх кадра в экранных координатах: матрицы запоминаются в хуке.
//
// Родные оверлеи движка (TXWorldViewer: сетка коллизий и топология поиска пути) включаются отсюда же, но
// только после проверки, что объект в дереве рендера на месте.
//
// Всё — только из главного потока игры. В игре не проверено (см. GAME_API.md, раздел gfx.gizmo).
namespace Gizmo
{
    struct Color
    {
        float r = 1, g = 1, b = 1, a = 0.9f;
    };

    enum class Kind { Line, Circle, Sphere, Box, Cross, Arrow, Text };

    // Фигура, которую задаёт Lua (или любой код): живёт, пока её не удалят или не истечёт ttl.
    struct Shape
    {
        int id = 0;
        Kind kind = Kind::Line;
        float a[3] = { 0, 0, 0 };  // Line/Arrow: откуда; Circle/Sphere/Cross/Text: центр; Box: минимум
        float b[3] = { 0, 0, 0 };  // Line/Arrow: куда; Box: максимум
        float radius = 1.0f;       // Circle/Sphere: радиус; Cross: размер
        int axis = 1;              // Circle: нормаль — 0 = X, 1 = Y (вверх, круг лежит на земле), 2 = Z
        Color color;
        double ttl = 0;            // секунд; 0 — пока не удалят
        std::string label;         // подпись у фигуры (для Text — сам текст)
    };

    struct Settings
    {
        bool enabled = true;

        // Что рисовать
        bool lights = true;         // радиус и центр самодельных источников света (core/Lights)
        bool lightRings = true;     // + круг на земле, кольцо на половине радиуса, отвес до земли
        bool lightLabels = true;
        bool collision = false;     // collision radius объектов — круг на земле
        bool bounding = false;      // bounding sphere
        bool selection = false;     // размер выделения (selection size) — круг
        bool boxes = false;         // собственный AABB объекта (CustomBoundingAABB), повёрнутый вместе с ним
        bool origins = false;       // крестик в точке объекта
        bool names = false;         // подписи с именем объекта

        // Каких объектов и как часто
        float range = 45.0f;        // радиус поиска вокруг точки, куда смотрит камера
        int maxObjects = 250;       // ближайших к ней
        float refresh = 0.15f;      // секунд между обновлениями

        // Вид
        float lineWidth = 1.6f;
        float xray = 0.25f;         // непрозрачность скрытых за землёй/зданиями частей; 0 — не рисовать их
        float bias = 2e-5f;         // сдвиг глубины к камере, чтобы линии на земле не мерцали
        float boxYaw = 0.0f;        // поправка поворота рамки, градусы (в игре не проверено, как ориентированы рамки)
        bool boxMirror = false;

        Color cLight{ 1.0f, 0.82f, 0.35f, 0.95f };
        Color cLightRing{ 1.0f, 0.55f, 0.15f, 0.60f };
        Color cCollision{ 0.20f, 0.90f, 1.00f, 0.95f };
        Color cBounding{ 0.95f, 0.95f, 0.40f, 0.60f };
        Color cSelection{ 0.40f, 1.00f, 0.40f, 0.90f };
        Color cBox{ 1.00f, 0.55f, 0.15f, 0.90f };
        Color cOrigin{ 1.00f, 1.00f, 1.00f, 0.80f };
    };

    Settings& Config();

    // Установка/снятие настроек по имени (для Lua): bool и числа. false — такого имени нет.
    bool SetOption(const std::string& name, double value);
    bool GetOption(const std::string& name, double* value);
    bool OptionIsBool(const std::string& name);
    std::vector<std::string> OptionNames();
    bool SetColorOption(const std::string& name, const Color& color);
    bool GetColorOption(const std::string& name, Color* color);
    std::vector<std::string> ColorNames();

    // Фигуры из Lua / кода
    int Add(const Shape& shape);       // id (> 0)
    bool Remove(int id);
    void Clear();
    std::vector<Shape> List();

    // Пробный набор фигур в точке, куда смотрит камера (на 20 секунд): оси, круг на земле, сфера, коробка, стрелка.
    // Если их видно, рисование работает; если слоёв объектов не видно, дело в данных, а не в рисовании.
    bool AddTestShapes(std::string* error);

    // Точка земли в центре экрана (куда реально смотрит камера): луч через центр кадра по матрицам последнего кадра.
    // GetCameraTargetPosition в части режимов камеры уезжает далеко от видимого. false — кадра ещё не было.
    bool ViewCenter(float* x, float* y, float* z);

    // Положение объекта игры по его handle (x, y вверх, z). false — handle не объект игры (проверка IsClass, как
    // у движка) или объект исчез. Читается под защитой от сбоя: мусорный адрес не роняет игру.
    bool ObjectPosition(uint32_t handle, float* xyz);

    // Ближайший к точке (x, z) объект игры в пределах radius (по горизонтали). false — рядом никого нет.
    bool NearestObject(float x, float z, float radius, uint32_t* handle, float* distance);

    // Жизненный цикл
    bool Install();                    // готовит модуль (хук общий с самодельным светом, см. LightProbe.cpp)
    void RenderInHdr(uint8_t* hdr);    // зовётся из хука прохода bloom: hdr — объект TXPHDR; рисует линии в сцену
    void Update();                     // каждый кадр из Overlay (главный поток)
    void DrawLabels(ImDrawList* list); // подписи поверх кадра; зовёт Overlay перед меню
    bool WantsOverlay();               // есть подписи — Overlay должен рисовать и при закрытом меню

    struct Stats
    {
        bool hooked = false;
        bool inGame = false;
        bool hasCamera = false;        // последний вызов хука видел перспективную проекцию и запомнил матрицы
        unsigned long calls = 0;       // сколько раз сработал хук (даже если рисовать было нечего)
        unsigned long drawn = 0;       // сколько кадров нарисовано
        int segments = 0;              // отрезков в последнем кадре
        bool truncated = false;        // упёрлись в потолок отрезков
        int objectsFound = 0;          // нашлось в радиусе
        int objectsShown = 0;          // из них показано (maxObjects ближайших)
        float refreshMs = 0;           // сколько заняло последнее обновление
        float centerX = 0, centerZ = 0; // вокруг какой точки искали объекты
        bool centerFromView = false;   // центр найден по лучу через центр экрана (иначе — по нативу камеры)
        unsigned glError = 0;          // glGetError после отрисовки
        std::string error;             // непусто — рисование выключено из-за сбоя
    };
    Stats GetStats();

    // Родной оверлей движка TXWorldViewer: сетка коллизий и топология (границы областей поиска пути).
    struct EngineViewer
    {
        bool present = false;          // объект в дереве рендера есть и это TXWorldViewer
        bool wired = false;            // ему выданы карта и топология (иначе рисовать нечего)
        bool visible = false;
        bool collision = false;
        bool topology = false;
    };
    EngineViewer ViewerStatus();
    bool SetViewer(bool collision, bool topology, std::string* error);
}

#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Модели модов в стандартном формате -> форматы игры. Мододел экспортирует .glb из Blender (встроенный
// экспорт glTF), модлоадер при запуске делает из него то, что понимает движок. Формат игры — MODEL_FORMATS.md.
namespace ModelConvert
{
    struct Stats { int verts = 0, tris = 0, meshes = 0, images = 0, colors = 0, tiled = 0, cropped = 0; };

    // Одна картинка в атласе модели: откуда взять пиксели, какой кусок нужен и куда он ляжет.
    struct Tex
    {
        std::string file;         // PNG/JPEG как лежит в .glb (пусто, если картинка задана пикселями)
        std::vector<uint8_t> raw; // пиксели BGRA, w * h * 4 (пусто, если картинка — файл)
        unsigned w = 0, h = 0;    // размер raw

        // Нужный кусок картинки в UV игры (v снизу): [u0, u0 + du) x [v0, v0 + dv). Меньше 1 — материал
        // занимает только часть картинки, остальное в атлас не берём. Больше 1 — повтор (тайлинг
        // запекается в атлас: в игре одна текстура на модель, повторять её кусок нельзя).
        float u0 = 0, v0 = 0, du = 1, dv = 1;
        unsigned x = 0, y = 0, rw = 0, rh = 0; // место в атласе, пиксели (без поля вокруг)
    };

    // Текстура модели: куски картинок материалов, разложенные по одной картинке.
    struct Atlas
    {
        unsigned w = 0, h = 0; // стороны — степени двойки, как у текстур игры
        std::vector<Tex> images;
    };

    // .glb (все меши сцены с их трансформациями, в одну модель) -> статичная .osm.
    // Оси: glTF Y вверх и лицом к +Z -> игра Z вверх и лицом к -Y (как было в Blender); UV v переворачивается,
    // обход треугольников — по часовой стрелке, как в игре. image — первая картинка материала (PNG/JPEG), если есть.
    // part — какую часть взять: "" — готовое здание (все верхние объекты, кроме частей ниже),
    // "stage1".."stage4" — стадии стройки, "death1"/"death2" — руины; "attach", "stage1a".."stage4a",
    // "death1a"/"death2a" — пристройка здания (леса, лестница, обломки: отдельный объект игры в attach/).
    // Часть = верхний объект сцены с таким именем (в Blender — объект или пустышка-родитель).
    // atlas — текстура модели; если материалов больше одного, UV уже пересчитаны под неё. Место в атласе
    // каждый материал получает по своему разрешению и по тому, какую часть картинки он занимает: раскладка
    // одна на весь .glb, чтобы у всех частей здания совпала. Один материал — картинка идёт как есть
    // (UV не трогаем: повтор текстуры в игре работает, пока текстура одна).
    // Материалы без картинки (один Base Color) собираются в одну картинку-палитру: у их вершин UV указывают
    // в клетку своего цвета, исходная развёртка таким материалам не нужна.
    // maxTexture — предел стороны текстуры модели (0 — по умолчанию 4096; у самой игры текстуры до 2048).
    bool GlbToOsm(const std::string& glb, const std::string& part, std::string* osm, Atlas* atlas,
                  unsigned maxTexture, Stats* stats, std::string* error);

    // ---- скелетные и анимированные модели (.oss, .aaf) ----

    // Клип анимации: имя и диапазон кадров .oss (кадр 0 — поза покоя, клипы идут подряд с кадра 1).
    struct Clip { std::string name; int first = 0, last = 0; };

    struct SkelStats { int verts = 0, tris = 0, bones = 0, frames = 0, clips = 0, blended = 0, skinnedMeshes = 0, meshes = 0, images = 0, colors = 0; };

    // Как собрать клипы персонажа из чужих анимаций (скачанных, из Mixamo, из другого файла). Нужно только юниту:
    // у анимированной части здания параметр не передают, и клипы идут как в файле.
    struct AnimOptions
    {
        // Роль игры (walk, idle, attack, death) -> имя анимации в файле. Без учёта регистра: сначала точное совпадение,
        // потом «содержит». Так «Armature|Running» работает как walk без переименования в Blender.
        std::vector<std::pair<std::string, std::string>> roles;

        // Анимации из ДРУГИХ .glb на том же скелете (Mixamo: персонаж отдельно, каждая анимация отдельным файлом).
        // clip — под каким именем клип попадёт в игру (walk, idle, attack, death или любое своё), glb — содержимое файла,
        // animation — какая анимация файла ("" — первая), label — как называть файл в сообщениях. Каналы переносятся на
        // кости персонажа по ИМЕНАМ узлов, поэтому скелет в файле анимации должен быть тот же (имена костей совпадают).
        struct Extra { std::string clip, glb, animation, label; };
        std::vector<Extra> extra;

        bool guessRoles = true; // роль угадывается по имени: run/jog -> walk, stand/breath -> idle, shoot/slash -> attack, die -> death
        bool inPlace = true;    // убрать из ходьбы/бега/покоя смещение вперёд, запечённое в анимацию (движет юнита игра)
        bool fallDeath = true;  // нет клипа смерти — достроить падение назад (иначе юнит «умирает» стоя)

        std::vector<std::string> info; // ВЫХОД: что сделано (угаданные роли, убранный дрейф, падение) — для журнала
    };

    // .glb -> .oss: скелет из скина glTF (Armature) и/или из анимированных узлов (анимация объектов), кадры запечены
    // с частотой 30 fps. part — та же часть, что у GlbToOsm: "" — вся модель (юнит), "anim"/"anim2" — анимированная
    // часть здания. Клипы — анимации файла (имена в нижнем регистре, "Armature|Walk" -> "walk"). Раскладка
    // текстуры (atlas) та же, что у GlbToOsm для этого .glb: UV частей здания совпадают.
    // scale — множитель размера (1 = метры Blender). notes — предупреждения для мододела.
    // opt — настройки клипов персонажа (nullptr: клипы как в файле, без угадывания, дрейфа и падения).
    bool GlbToOss(const std::string& glb, const std::string& part, std::string* oss, std::vector<Clip>* clips,
                  Atlas* atlas, unsigned maxTexture, float scale, SkelStats* stats,
                  std::vector<std::string>* notes, std::string* error, AnimOptions* opt = nullptr);

    // Аварийный переключатель конвенции кадра кости. По умолчанию кватернион пишется сопряжённым (p' = R(q)ᵀ·p + t) —
    // так выведено из 335 родных .oss. Если в игре суставы вращаются в обратную сторону, content.lua: frames = "direct"
    // пишет обычный кватернион (p' = R(q)·p + t). Действует до следующего вызова (Content сбрасывает после модели).
    void SetDirectFrames(bool direct);
    // Поворот скелетной модели вокруг вертикали, градусы (против часовой, если смотреть сверху). Нужен, когда модель в
    // файле смотрит не туда, куда у игры «вперёд» (−Y): в .glb лицо видно только в текстуре, угадать нельзя.
    // Поворачивает вершины и кадры анимации одной и той же матрицей. 0 — не поворачивать. Действует на GlbToOss и GlbToOsm
    // (при 0 статичная модель получается побитово такой же, как раньше).
    void SetYaw(double degrees);

    // Клипы -> текст .aaf (§4 MODEL_FORMATS.md) и обратно: имена анимаций из готового .aaf.
    std::string ClipsToAaf(const std::vector<Clip>& clips);
    std::vector<std::string> AafNames(const std::string& aaf);

    // Дополнить клипы теми именами, которых ждёт логика юнита игры (.acl): walk, idle, idle0/1, death, attack0/1,
    // attack0before/after, prepare/unprepare, trans01/10. Чего нет в модели — берётся из idle/attack по правилам
    // (before/after — доли attack, prepare/unprepare — первые кадры idle, trans — последние). filled — что и откуда.
    void FillClips(std::vector<Clip>* clips, const std::vector<std::string>& required, std::vector<std::string>* filled);

    // Какие части есть в .glb ("" — готовое здание).
    std::vector<std::string> GlbParts(const std::string& glb);

    // Пустой .osm: один вырожденный треугольник в нуле — файл корректный, а рисовать нечего.
    // Так прячутся части здания, которых мододел не дал (стадии стройки, леса, руины).
    std::string EmptyOsm();
    // Тот же .oss, но вместо геометрии один вырожденный треугольник; кости и кадры сохранены (клипы из .aaf
    // остаются валидными). Пусто — файл не разобран.
    std::string HideOss(const std::string& oss);

    // PNG/JPEG/BMP (декодирует Windows) -> DDS DXT5 с мип-уровнями, как текстуры игры.
    // Альфа текстуры в игре — маска цвета игрока (1 — красить). playerColor = false: альфа 0 везде;
    // true: альфа картинки как есть (нет альфы — 0).
    // Атлас из GlbToOsm -> текстура игры (раскладку берём из него, ничего не пересчитываем).
    bool AtlasToDds(const Atlas& atlas, bool playerColor, std::string* dds, std::string* error);

    // Одна картинка на всю модель (image = ... в content.lua).
    bool ImageToDds(const std::string& image, bool playerColor, std::string* dds, std::string* error);
}

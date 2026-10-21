#pragma once

#include <string>
#include <vector>

// Патчи скриптов игры (data/scripts/lib/*.script и любых других текстовых файлов) при загрузке.
//
// Мод кладёт файл patches/<путь в игре>.patch, например
//   modloader/mods/<мод>/patches/data/scripts/lib/unit.script.patch
// и движок получит unit.script уже с правками. Файлы игры не меняются. Несколько модов могут
// править один файл — патчи применяются по очереди (моды по алфавиту папок).
//
// Формат патча — блоки, каждый начинается строкой-командой с @ в начале строки:
//
//   @replace _unit_OrderMove        -- заменить функцию/процедуру целиком (от объявления до end;)
//   function _unit_OrderMove(...) : Pointer;
//   begin
//      ...
//   end;
//
//   @begin _unit_AddOrder           -- вставить строки сразу после begin функции
//   if itype = gc_obj_order_type_move then Log('move');
//
//   @end _unit_AddOrder             -- вставить строки перед последним end; функции
//   @before _unit_AddOrder          -- вставить строки перед объявлением функции (новые функции)
//   @after _unit_AddOrder           -- вставить строки после её end;
//   @append                         -- в конец файла
//
//   @find                           -- найти текст (одна или несколько строк, точно)...
//   Result := nil;
//   @with                           -- ...и заменить (все вхождения в файле)
//   Result := nil; Log('x');
//
// Строки, начинающиеся с "@@", — комментарии. Кодировка патча — UTF-8 или ANSI (как у игры).
// Имя функции ищется без учёта регистра по объявлению в начале строки: "function Имя" / "procedure Имя".
namespace ScriptPatch
{
    // Применить патч к тексту файла. who — для сообщений ("мод/путь"). Вернёт число применённых блоков;
    // ошибки (нет функции, нет текста) пишутся в лог, блок пропускается.
    int Apply(std::string& text, const std::string& patch, const std::string& who);

    // Встроенные правки модлоадера для файла (key — "data\scripts\lib\unit.script"); пусто — нет.
    // Каждая вставка — отдельная строка с 'ML:', поэтому контрольная сумма лобби их не видит.
    std::string Builtin(const std::string& key);

    // Блок патча, который не лёг (нет функции, нет текста-якоря, неизвестная команда). Копится за всё время
    // работы: консоль (.patches) и Lua (game.patchFailures) показывают список, лог — по одной строке на блок.
    struct Failure
    {
        std::string who;        // "мод/путь файла"; "modloader/..." — встроенный патч
        int line = 0;           // строка блока в файле патча
        std::string cmd, arg;   // @команда и её аргумент (для @find — начало искомого текста)
        std::string why;
        bool builtin = false;   // патч самого модлоадера (события, сохранения)
        bool generated = false; // сгенерирован из content.lua мода
        std::string effect;     // что перестанет работать (только для встроенных)
    };
    std::vector<Failure> Failures();

    // Сколько блоков не легло в ЭТОМ потоке за всё время (builtinOnly — только встроенных) — Assets::Build
    // берёт разность до/после файла.
    int FailedBlocks(bool builtinOnly = false);

    // Файл key собран: failedHere блоков не легло, из них builtinFailed встроенных; hadBuiltin — среди патчей
    // были встроенные. Сравнивает сборку игры с той, на которой встроенные патчи файла в последний раз ложились
    // чисто (modloader/patch_state.txt), и пишет в лог, обновлялась ли игра.
    void OnFileBuilt(const std::string& key, bool hadBuiltin, int failedHere, int builtinFailed);

    // Идентификатор сборки игры: размер и время изменения cossacks.exe (версия игры для нативов в момент
    // сборки кеша ещё недоступна — скриптовый движок не создан).
    std::string GameBuildId();
    // Версия игры из GetBuildVersion — когда станет известна (для отчёта).
    void NoteGameVersion(const std::string& version);

    void PrintReport(); // в консоль (.patches)
}

#pragma once

#include <string>
#include <vector>

// Цвета и туман окружения живьём: статические цветовые таблицы из data/env/colors/colors.lib
// (секция statictables: default, yellow, red, blue, gray, dark, winter, desert). Именно отсюда движок
// берёт цвет солнца (LSAmbient/LSDiffuse/LSSpecular), общий ambient, цвет тумана, небо и облака (читатели
// sub_588490 и соседи отдают поля таблицы; что именно потом рисуется — в игре не проверено). Выбор таблицы — нативы
// SetCurrentColorTableIndex/GetCurrentColorTableIndex (gfx.light{ table = N }); этот модуль правит поля
// самой таблицы. Читатели (sub_588490 и соседи) берут значение из таблицы при каждом запросе, поэтому
// запись видна сразу, без «применить».
//
// Путь: движок скриптов -> проект (+4Ch) -> TXProject.GetRenderTree -> +B8h -> +A8h = TXColorTableInterface (так же достаёт его нативный SetCurrentColorTableIndex);
// у него +38h = TXStaticColorTables (список: +04 -> TList, +08 массив, +0C количество), +40h = номер
// текущей таблицы (-1 — таблицы нет, цвет берётся из палитры по времени суток).
// Смещения полей сняты с загрузчика таблицы sub_584C14: каждое имя из colors.lib кладётся ровно в своё поле.
// Всё — только из главного потока игры.
namespace EnvColors
{
    enum class Kind { Color, U16, U8 };

    struct Field
    {
        const char* name;
        Kind kind;
    };

    const std::vector<Field>& Fields();

    bool Available();           // сцена загружена и таблицы есть
    int Count();                // сколько статических таблиц
    int Current();              // номер текущей (-1 — нет)

    // Значение: цвет — четыре числа 0..255 (R, G, B, A), остальное — одно число.
    // table < 0 — текущая таблица.
    bool Get(int table, const std::string& field, std::vector<double>* out, std::string* error);
    bool Set(int table, const std::string& field, const std::vector<double>& value, std::string* error);
}

#pragma once

// Вызовы внутренних функций движка (Delphi register: eax, edx, ecx) и работа с его объектами.
// Всё — только из главного потока игры.
namespace Engine
{
    uint8_t* ScriptEngine();                                // TXDMScript singleton
    // Движок скриптов, только если игра его уже создала (иначе nullptr). ScriptEngine() создала бы его
    // сама — раньше времени этого делать нельзя, поэтому готовность проверяем так.
    uint8_t* ScriptEngineIfCreated();
    bool Ready();                                           // движок и проект загружены — можно работать со скриптами
    // Дерево рендера сцены (TXRenderTree) через проект: движок скриптов -> проект (+4Ch) -> TXProject.GetRenderTree
    // (0x7101F0). nullptr, пока проект не загружен.
    uint8_t* RenderTree();
    uint8_t* GuiStateMachine();                             // TXStateMachine главного меню/интерфейса (menu.aix)
    // TXStateMachine карты (игровая партия). nullptr, пока движок не готов или партии нет. В игре НЕ проверено:
    // адрес и сигнатура взяты из NativesTable.inc (function StateMachineGetMapSMHandle: Integer).
    uint8_t* MapStateMachine();
    // Отвечает ли указатель как state machine (SEH-проба StateCount): карта умирает вместе с партией.
    bool StateMachineAlive(uint8_t* sm);

    int StateIndex(uint8_t* sm, const char* delphiName);    // -1, если нет
    uint8_t* StateByIndex(uint8_t* sm, int index);
    int StateCount(uint8_t* sm);
    uint8_t* FindState(uint8_t* sm, const std::string& name); // nullptr, если нет
    void StateReset(uint8_t* state);                        // сбросить компиляцию — пересоберётся при запуске
    // Скомпилировать сейчас (как при запуске: текущая state machine = sm), с защитой от исключений.
    // false — ошибки компиляции (движок пишет их в лог) или исключение.
    bool StateCompileSafe(uint8_t* sm, uint8_t* state);
    uint8_t* StateCode(uint8_t* state);                     // TStringList с кодом
    void DumpState(const std::string& name, int maxLines);  // в консоль: флаги и первые строки кода

    void FreeString(char** s); // освободить Delphi AnsiString, выделенную игрой (@LStrClr)

    // TStringList
    int ListCount(uint8_t* list);
    std::string ListGet(uint8_t* list, int index);
    int ListIndexOf(uint8_t* list, const std::string& s);
    void ListInsert(uint8_t* list, int index, const std::string& s);
    void ListDelete(uint8_t* list, int index);
}

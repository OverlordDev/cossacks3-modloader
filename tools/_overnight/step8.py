import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
root = os.path.join(os.path.dirname(__file__), '..', '..')
os.chdir(root)
C = 'Modloader For Cossacks 3/core/'

# ---------------- Events.cpp: событие-страж перед ударом ----------------
f = C + 'Events.cpp'
patch(f, '''    std::map<std::string, Counter> g_counters;
    int g_nextId = 1;''', '''    std::map<std::string, Counter> g_counters;
    int g_nextId = 1;
    // Сколько подписчиков у unit.damage.guard (ставится diplomacy.guard{ damage = "block" }). Пока 0, удар не стоит
    // ни одного лишнего вызова: ни события, ни поиска подписчиков.
    std::atomic<int> g_guardSubs{ 0 };''')
patch(f, '''            bool saved = g_blockRequested; // события бывают вложенными
            g_blockRequested = false;
            Dispatch(bar ? std::string(body, bar) : std::string(body), bar ? std::string(bar + 1) : std::string());''',
      '''            bool saved = g_blockRequested; // события бывают вложенными
            g_blockRequested = false;
            const std::string event = bar ? std::string(body, bar) : std::string(body);
            const std::string payload = bar ? std::string(bar + 1) : std::string();
            // Урон: страж спрашивается ДО обычного unit.damage. Отменённый удар обычные подписчики (опыт, звук,
            // камера) не видят — иначе они считали бы урон, которого не было. Подписчиков стража нет — ни одного
            // лишнего вызова на удар. Вставка в _misc_DoDamage после ответа ML:block делает exit (ScriptPatch::Builtin).
            bool guarded = false;
            if (g_guardSubs.load(std::memory_order_relaxed) > 0 && event == "unit.damage")
            {
                Events::Emit("unit.damage.guard", payload);
                guarded = g_blockRequested;
            }
            if (!guarded)
                Dispatch(event, payload);''')
patch(f, '''    int id = g_nextId++;
    g_subs.push_back({ id, event, std::move(handler) });
    return id;''', '''    int id = g_nextId++;
    if (event == "unit.damage.guard")
        ++g_guardSubs;
    g_subs.push_back({ id, event, std::move(handler) });
    return id;''')
patch(f, '''    std::erase_if(g_subs, [id](const Subscription& s) { return s.id == id; });''', '''    std::erase_if(g_subs, [id](const Subscription& s) {
        if (s.id != id)
            return false;
        if (s.event == "unit.damage.guard")
            --g_guardSubs;
        return true;
    });''')
if '#include <atomic>' not in open(f, encoding='utf-8').read():
    patch(f, '#include <mutex>\n', '#include <atomic>\n#include <mutex>\n')

# ---------------- ScriptPatch.cpp: после ответа ML:block - exit ----------------
patch(C + 'ScriptPatch.cpp', '''               "DScriptSetgDbgString0('ML:unit.damage|'+IntToStr(goHnd)+'|'+IntToStr(trgHnd)+'|'+IntToStr(indamage));\\r\\n";''',
      '''               "DScriptSetgDbgString0('ML:unit.damage|'+IntToStr(goHnd)+'|'+IntToStr(trgHnd)+'|'+IntToStr(indamage)); "
               "if (DScriptGetgDbgString0='ML:block') then exit;\\r\\n";''')
patch(C + 'ScriptPatch.cpp', '''    // unit.damage: весь урон — ближний бой, выстрелы, картечь, взрывы, по площади — идёт через _misc_DoDamage.''',
      '''    // unit.damage: весь урон — ближний бой, выстрелы, картечь, взрывы, по площади — идёт через _misc_DoDamage.
    // Строка та же ('ML:' — вычёркивается из контрольной суммы лобби), но после неё стоит проверка отмены, как у
    // unit.order: страж (событие unit.damage.guard, подписчики только по просьбе мода) может ответить ML:block, и функция
    // выходит до применения урона. Процедура без результата, поэтому exit без значения. В игре НЕ проверено.''')

# ---------------- LuaHost.cpp: обработчик стража ----------------
patch(C + 'LuaHost.cpp', '''        // Приказ любому юниту (игрок, ИИ, сеть): function(event, handle, type, target, x, z); true — отменить.''',
      '''        // Страж урона (до удара): function(event, attacker, target, damage); true — отменить удар. Подписчиков нет,
        // пока мод не попросит (diplomacy.guard{ damage = "block" }). Решение обязано быть одинаковым на всех машинах.
        if (event == "unit.damage.guard")
        {
            int a = 0, t = 0, d = 0;
            sscanf_s(payload.c_str(), "%d|%d|%d", &a, &t, &d);
            lua_pushinteger(L, a);
            lua_pushinteger(L, t);
            lua_pushinteger(L, d);
            if (Call(4, 1, who))
            {
                if (lua_isboolean(L, -1) && lua_toboolean(L, -1)) // только настоящее true: случайный truthy-результат не отменяет
                    Events::RequestBlock();
                lua_pop(L, 1);
            }
            return;
        }
        // Приказ любому юниту (игрок, ИИ, сеть): function(event, handle, type, target, x, z); true — отменить.''')

# ---------------- api: каталог и diplomacy ----------------
patch('api/59_events.lua', '''  -- type приходит СТРОКОЙ: move, attackobj,''', '''  -- Страж урона: спрашивается ДО удара и до unit.damage (отменённый удар обычные подписчики не видят). Подписчиков нет,
  -- пока мод не попросит — иначе ни одного лишнего вызова на удар. Решение обязано быть одинаковым на всех машинах (shared).
  ["unit.damage.guard"] = { args = { "attacker", "target", "damage" }, block = true,
                            about = "ПЕРЕД применением урона; true (именно boolean) отменяет удар" },
  -- type приходит СТРОКОЙ: move, attackobj,''')

d = 'api/87_diplomacy.lua'
patch(d, '''local GAME_SUBS = { "unit.order", "player.order", "unit.damage", "game.tick" }''',
      '''local GAME_SUBS = { "unit.order", "player.order", "unit.damage", "unit.damage.guard", "game.tick" }''')
patch(d, '''    else
        busOff("unit.damage")
    end
end

-- diplomacy.guard([opts])''', '''    else
        busOff("unit.damage")
    end
    -- damage = "block": настоящая отмена удара в точке нанесения урона (начало _misc_DoDamage, core/ScriptPatch.cpp).
    -- Решение зависит только от состояния diplomacy, которое в shared-коде одинаково на всех машинах. Пока нет ни явных
    -- правил, ни перемирий, обработчик отвечает false сразу: союзы «по команде» из лобби игра и так не бьёт.
    if guards.damage == "block" then
        busOn("unit.damage.guard", function(_, attacker, target)
            if guards.damage ~= "block" then return false end
            if next(explicit) == nil and next(truces) == nil then return false end
            local ok, blocked = pcall(diplomacy.checkDamage, attacker, target)
            return ok and blocked == true
        end)
    else
        busOff("unit.damage.guard")
    end
end

-- diplomacy.guard([opts])''')
patch(d, '''-- изменении отношений), damage = "refund"|false (компенсация урона между союзниками; по умолчанию выключена, т.к.
-- возвращает hp уже после удара).''', '''-- изменении отношений), damage = "block"|"refund"|false ("block" — удар между не воюющими сторонами отменяется до
-- применения урона, нужен модлоадер со стражем урона; "refund" — компенсация: возвращает hp уже после удара; по
-- умолчанию выключено).''')
patch(d, '''        if opts.damage ~= false and opts.damage ~= "refund" then
            error("diplomacy.guard: damage must be 'refund' or false", 2)
        end''', '''        if opts.damage ~= false and opts.damage ~= "refund" and opts.damage ~= "block" then
            error("diplomacy.guard: damage must be 'block', 'refund' or false", 2)
        end''')
patch(d, '''    if guards.orders ~= false or guards.damage == "refund" then installGuards() end''',
      '''    if guards.orders ~= false or guards.damage then installGuards() end''')
patch(d, '''guards.damage == "refund" and "r" or "-",''', '''guards.damage == "refund" and "r" or guards.damage == "block" and "b" or "-",''')
print('ok')

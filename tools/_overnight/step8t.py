import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..'))

patch('tools/api_test/diplomacy_test.lua', '''    check("refund выключен: подписки нет", #(bus["unit.damage"] or {}), 0)
''', '''    check("refund выключен: подписки нет", #(bus["unit.damage"] or {}), 0)

    -- ── настоящая блокировка урона: guard{ damage = "block" } (событие unit.damage.guard, до удара) ──
    check("block: по умолчанию стража нет", #(bus["unit.damage.guard"] or {}), 0)
    local hashNoBlock = diplomacy.hash()
    diplomacy.guard({ damage = "block" })
    check("block: страж подписан", #(bus["unit.damage.guard"] or {}), 1)
    check("block: компенсации нет", #(bus["unit.damage"] or {}), 0)
    checkTrue("block: удар по союзнику отменён", fire("unit.damage.guard", 1, 3, 10))
    checkFalse("block: удар по врагу проходит", fire("unit.damage.guard", 1, 5, 10))
    checkFalse("block: свой объект", fire("unit.damage.guard", 1, 2, 10))
    checkFalse("block: неизвестный владелец", fire("unit.damage.guard", 1, 9, 10))
    checkTrue("block: счётчик отменённых ударов", diplomacy.guard().damageBlocked > 0)
    checkTrue("block: настройка в отпечатке (у машин с разными настройками hash разойдётся)", diplomacy.hash() ~= hashNoBlock)
    -- Подписчик отвечает строго boolean: ни nil, ни число не должны выглядеть как «отменить».
    for _, e in ipairs(bus["unit.damage.guard"]) do
        check("block: ответ — boolean", type(e.fn("unit.damage.guard", 1, 5, 10)), "boolean")
        check("block: ответ на запрет — boolean", type(e.fn("unit.damage.guard", 1, 3, 10)), "boolean")
    end
    -- Без правил (ни явных, ни перемирий) обработчик отвечает false сразу — нулевой эффект.
    diplomacy.reset()
    diplomacy.guard({ damage = "block" })
    checkFalse("block без правил: союзник по команде не блокируется", fire("unit.damage.guard", 1, 3, 10))
    diplomacy.set(0, 1, "ally")
    checkTrue("block: правило появилось — блок работает", fire("unit.damage.guard", 1, 3, 10) or diplomacy.checkDamage(1, 3))
    diplomacy.guard({ damage = false })
    check("block выключен: стража нет", #(bus["unit.damage.guard"] or {}), 0)
    checkFalse("block выключен: удар проходит", fire("unit.damage.guard", 1, 3, 10))
''')
print('ok')

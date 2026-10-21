import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..'))

patch('DIPLOMACY.md', '''2. **Урон.** `diplomacy.checkDamage(attacker, target)` — для C++-гарда и для кода, который сам наносит урон
   (`weapon.*`, `abilities`). Событие `unit.damage` приходит ПОСЛЕ удара и отменять его не умеет, поэтому из Lua есть
   только компенсация: `diplomacy.guard{ damage = "refund" }` возвращает отнятые hp (смертельный удар вернуть нельзя).
   По умолчанию выключена.''', '''2. **Урон.** `diplomacy.checkDamage(attacker, target)` — проверка для кода, который сам наносит урон (`weapon.*`,
   `abilities`). Два режима защиты, оба по умолчанию выключены:
   * `diplomacy.guard{ damage = "block" }` — **настоящая отмена удара**: событие `unit.damage.guard` приходит в начале
     `_misc_DoDamage` (патч `lib\\miscext2.script`, строка с `ML:`, после ответа `ML:block` функция делает `exit`), до
     применения урона. Отменённый удар обычные подписчики `unit.damage` (опыт, звук, камера) не видят. Пока ни явных
     правил, ни перемирий нет, обработчик отвечает `false` сразу (нулевой эффект), а пока никто не включил `block`,
     у стража вообще нет подписчиков и удар не стоит ни одного лишнего вызова. **В игре не проверено.**
   * `diplomacy.guard{ damage = "refund" }` — запасной путь без нового патча: возвращает отнятые hp уже после удара
     (смертельный удар вернуть нельзя).
   Режим `block` входит в `diplomacy.hash()`: машины с разными настройками покажут рассинхрон в Desync Watchdog.
   **Сеть:** решение должно быть одинаковым у всех — включать `block` и задавать отношения нужно в shared-коде (как и для
   приказов). Если страж включён только на хосте, хост отменит удар, а у клиентов hp посчитаются по-старому
   (клиентская ветка `_misc_DoDamage` считает предварительный урон сама).''')
patch('DIPLOMACY.md', '''- Настоящая блокировка урона (в точке нанесения урона в движке).
''', '''- Блокировка урона сделана (`guard{ damage = "block" }`), но в игре и в сетевой партии не проверялась.
''')

patch('api/87_diplomacy.lua', '''--   2. перед применением урона — diplomacy.checkDamage(attacker, target). Событие unit.damage приходит уже
--      ПОСЛЕ урона и отменять его не умеет, поэтому настоящая блокировка — в C++ (см. отчёт). Из Lua есть
--      компенсация: diplomacy.guard{ damage = "refund" } возвращает отнятые hp (убийственный удар вернуть нельзя).''',
      '''--   2. перед применением урона — diplomacy.checkDamage(attacker, target). diplomacy.guard{ damage = "block" } отменяет
--      удар в начале _misc_DoDamage (событие unit.damage.guard, до unit.damage; в игре не проверено). Запасной путь
--      без патча: diplomacy.guard{ damage = "refund" } возвращает отнятые hp (убийственный удар вернуть нельзя).''')

# справочник: события
patch('AI_MODDING_REFERENCE.md', '''| `unit.damage` | attacker, target, damage |''', '''| `unit.damage.guard` | attacker, target, damage | ДО удара (начало `_misc_DoDamage`); `true` (именно boolean) отменяет удар, обычный `unit.damage` для него не приходит. Подписчиков нет, пока мод не попросит (`diplomacy.guard{ damage = "block" }`); решение должно быть одинаковым на всех машинах (shared). В игре не проверено |
| `unit.damage` | attacker, target, damage |''')
print('ok')

import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..'))

patch('AI_MODDING_REFERENCE.md', '''mod.files("web/img")                            --> { "a.png", ... } имена файлов в папке мода''',
      '''mod.files("web/img")                            --> { "a.png", ... } имена файлов в папке мода
mod.read("locale/ru.json")                      --> текст файла (сырые байты) или nil, "причина"; только внутри папки мода, до 1 МБ,
                                                --  без "..", дисков, абсолютных путей и обхода через symlink/junction''')

# LOCALE.md: «Чего ещё нет» -> есть
s = open('LOCALE.md', 'rb').read().decode('utf-8')
nl = '\r\n' if '\r\n' in s else '\n'
s = s.replace('\r\n', '\n')
a = s.index('## Чего ещё нет')
b = s.find('\n## ', a + 5)
b = len(s) if b < 0 else b + 1
new = '''## Файлы мода

`mod.read(relpath)` (нативная, `core/ModFile.cpp`) читает файл строго внутри папки мода: без `..`, дисков и абсолютных путей,
symlink/junction наружу не пускают, до 1 МБ; возвращает текст или `nil, "причина"`. `locale.loadMod(mod.id, { source = mod })`
берёт `locale/*.json` через неё. Если нужного файла нет, остальные пути прежние: `opts.read`, `opts.strings`,
`locale.loadText`, `store`. Точные значения `gProfile.lang` в игре не проверены — `locale.normalize` понимает и `ru`,
и `Russian`, и `ru-RU`.
'''
s = s[:a] + new + s[b:]
open('LOCALE.md', 'wb').write(s.replace('\n', nl).encode('utf-8'))

patch('api/86_locale.lua', '''-- ОТКУДА БЕРУТСЯ ФАЙЛЫ. Из Lua файл мода прочесть нечем:''', '''-- ОТКУДА БЕРУТСЯ ФАЙЛЫ. Нативный mod.read(path) (core/ModFile.cpp: внутри папки мода, до 1 МБ) есть в сборках после
-- 2026-10-08; в более старых из Lua файл мода прочесть нечем:''')
print('ok')

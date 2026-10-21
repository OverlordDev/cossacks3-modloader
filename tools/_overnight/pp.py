# Помощник ночной сессии: замена текста в файле с сохранением CRLF/LF и BOM.
import sys
def patch(path, old, new, count=1):
    raw = open(path, 'rb').read()
    bom = raw.startswith(b'\xef\xbb\xbf')
    s = raw.decode('utf-8-sig')
    crlf = '\r\n' in s
    s = s.replace('\r\n', '\n')
    n = s.count(old)
    if n != count:
        sys.exit(f'{path}: ожидалось {count} вхождений, найдено {n}: {old[:60]!r}')
    s = s.replace(old, new)
    if crlf: s = s.replace('\n', '\r\n')
    open(path, 'wb').write((b'\xef\xbb\xbf' if bom else b'') + s.encode('utf-8'))
def append_after(path, anchor, text):
    patch(path, anchor, anchor + text)

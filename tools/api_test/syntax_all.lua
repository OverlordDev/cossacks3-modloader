-- Разбор Lua без исполнения: loadfile на каждом файле из списка.
--
--   lua syntax_all.lua <файл со списком путей, по одному на строку>
--
-- Вызывается из tools/check_lua_syntax.py. Печатает по строке на каждый битый
-- файл и итог последней строкой; код возврата 1, если хоть один файл не разобрался.
local listPath = assert(arg[1], "нужен файл со списком путей")
local f = assert(io.open(listPath, "rb"))
local checked, bad = 0, 0
for line in f:lines() do
    local path = line:gsub("[\r\n]+$", "")
    if path ~= "" then
        checked = checked + 1
        local chunk, err = loadfile(path)
        if not chunk then
            bad = bad + 1
            print("СИНТАКСИС: " .. tostring(err))
        end
    end
end
f:close()
if checked == 0 then
    print("синтаксис Lua: список пуст — проверять нечего")
    os.exit(1)
end
if bad > 0 then
    print(("синтаксис Lua: %d из %d файлов не разобрались"):format(bad, checked))
    os.exit(1)
end
print(("синтаксис Lua: %d файлов разобрались"):format(checked))
os.exit(0)

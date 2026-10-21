-- ОТКЛЮЧЕНО, НЕ РАБОТАЕТ (2026-09-29): бенчмарк снимал FPS при нарастающем числе юнитов, но тема оптимизации толпы
-- отложена, а сам спавн в партии ставит объекты без записи в стране игрока (ошибки "not a country member"),
-- и уборка после замера роняла игру. Файл не удалён — как заметка. Чтобы включить для отладки: ENABLED = true.
local ENABLED = false
if not ENABLED then
    return
end

-- Бенчмарк — клиентская половина: ведёт ступени и меряет кадры.
--
-- Ctrl+F10 в одиночной партии. Ступени идут по нарастающей: на каждой сервер ДОСТАВЛЯЕТ объекты (см. server.lua),
-- клиент ждёт, пока картинка успокоится, и меряет кадры. Итог — в лог и в modloader/bench/*.csv, в имени файла
-- доля треугольников из lod.txt: результаты разных настроек лежат рядом и сравниваются.
--
-- Что честно НЕ измеряется: бой (нагрузка симуляции), путь, стройка. Это стоящая толпа — нагрузка на РЕНДЕР
-- (скиннинг, вызовы отрисовки). Юниты стоят в idle, но анимируются, так что скиннинг работает.
-- Камеру не трогайте во время замера: результат зависит от того, что в кадре.
if not game.dev then
    return
end

local STAGES = {
    { units = 0,    buildings = 0, settle = 6 },   -- пустая деревня: точка отсчёта; дольше прогрев — игра ещё подгружает
    { units = 250,  buildings = 0 },
    { units = 500,  buildings = 0 },
    { units = 1000, buildings = 0 },
    { units = 1500, buildings = 0 },
    { units = 2000, buildings = 0 },
    { units = 3000, buildings = 0 },
}
-- Зданий в замере нет: узкий кадр камеры не охватывает их вместе с блоком юнитов, а сырой спавн даёт объект
-- без записи в стране игрока ("unit=ukrhou not a country member"). Включать только для отладки.
local WITH_BUILDINGS = false
if WITH_BUILDINGS then
    for _, n in ipairs({ 10, 20, 40 }) do STAGES[#STAGES + 1] = { units = 3000, buildings = n } end
end
local SETTLE = 2   -- секунд после появления объектов: прогрузка моделей и текстур, стабилизация кадра
local MEASURE = 4  -- секунд самого замера

-- nil — простой; иначе { phase, stage, since, results, aborted }
-- phase: begin -> (spawning -> settle -> measure)* -> clearing
local state = nil

local function say(text) log.info("[бенчмарк] " .. text) end

local function csv(results)
    local rows = { "units,buildings,frames,avg_fps,avg_ms,median_ms,p99_ms,low1_fps,worst_ms,draws,indices" }
    for _, r in ipairs(results) do
        local s = r.stats or {}
        rows[#rows + 1] = string.format("%d,%d,%d,%.1f,%.2f,%.2f,%.2f,%.1f,%.2f,%.0f,%.0f", r.units, r.buildings,
            s.frames or 0, s.avg_fps or 0, s.avg_ms or 0, s.median_ms or 0, s.p99_ms or 0, s.low1_fps or 0,
            s.worst_ms or 0, s.draws or 0, s.indices or 0)
    end
    return table.concat(rows, "\n") .. "\n"
end

local function report()
    local results, aborted = state.results, state.aborted
    if #results == 0 then
        say("замер прерван до первого результата")
        return
    end
    say(aborted and "прервано, что успели:" or "готово:")
    say("  юниты  здания |  FPS ср  1% худших | кадр ср, мс  худший, мс | вызовов отрисовки")
    for _, r in ipairs(results) do
        local s = r.stats
        if s then
            say(string.format("  %5d  %6d | %7.1f  %9.1f | %10.2f  %10.2f | %8.0f", r.units, r.buildings,
                s.avg_fps, s.low1_fps, s.avg_ms, s.worst_ms, s.draws or 0))
        else
            say(string.format("  %5d  %6d | нет кадров", r.units, r.buildings))
        end
    end
    local name = string.format("bench_lod%d_%s.csv", perf.info().lod_units, os.date("%Y%m%d_%H%M%S"))
    local ok, path = pcall(perf.save, name, csv(results))
    say(ok and ("таблица: " .. path) or ("не записал файл: " .. tostring(path)))
end

-- Итог показываем и сохраняем СРАЗУ, до уборки: уборка тысяч объектов — самое рискованное место,
-- результаты она потерять не должна.
local function clear()
    report()
    state = nil
    say("объекты остаются в партии (уборка роняла игру). Для нового прогона начните новую партию")
end

local function nextStage()
    state.stage = state.stage + 1
    local st = STAGES[state.stage]
    if not st then
        clear()
        return
    end
    state.phase = "spawning"
    say(string.format("ступень %d/%d: %d юнитов, %d зданий", state.stage, #STAGES, st.units, st.buildings))
    net.send("bench.spawn", { units = st.units, buildings = st.buildings })
end

net.on("bench.ready", function(view)
    if not state or state.phase ~= "begin" then return end
    camera.position(view.x, view.z)
    say("камера на блоке юнитов, не трогайте её. Ctrl+F10 — прервать")
    nextStage()
end)

net.on("bench.spawned", function(data)
    if not state or state.phase ~= "spawning" then return end
    if data.failed and data.failed > 0 then say(data.failed .. " объектов не поставилось (см. лог)") end
    state.phase = "settle"
    state.since = perf.now()
end)

net.on("bench.dirty", function()
    if state and state.phase == "begin" then
        state = nil
        say("в этой партии уже стоят юниты бенчмарка — начните новую партию и запустите снова")
    end
end)

net.on("bench.cleared", function()
    if state and state.phase == "clearing" then
        state = nil
        say("объекты убраны")
    end
end)

events.on("game.tick", function()
    if not state then return end
    local now = perf.now()
    if state.phase == "settle" and now - state.since >= (STAGES[state.stage].settle or SETTLE) then
        state.phase = "measure"
        state.since = now
    elseif state.phase == "measure" and now - state.since >= MEASURE then
        local st = STAGES[state.stage]
        local stats = perf.since(state.since)
        state.results[#state.results + 1] = { units = st.units, buildings = st.buildings, stats = stats }
        if stats then
            say(string.format("  %d юн / %d зд: %.1f fps (1%% худших %.1f), кадр %.2f мс, отрисовок %.0f",
                st.units, st.buildings, stats.avg_fps, stats.low1_fps, stats.avg_ms, stats.draws or 0))
        end
        nextStage()
    end
end)

events.on("game.end", function()
    if state then
        say("партия закончилась, замер прерван")
        state = nil
    end
end)

input.bind("Ctrl+F10", function()
    if state then
        if state.phase == "clearing" then
            say("убираю объекты, подождите")
        else
            state.aborted = true
            clear()
        end
        return
    end
    if not game.isInGame() or game.mode() ~= "offline" then
        say("нужна одиночная партия (в сети бенчмарк выключен)")
        return
    end
    state = { phase = "begin", stage = 0, results = {} }
    say(string.format("старт: %d ступеней, около %d с. Зум и угол камеры ставьте одинаково во всех прогонах",
        #STAGES, #STAGES * (SETTLE + MEASURE) + 4))
    net.send("bench.begin", true)
end)

say("готов: Ctrl+F10 в одиночной партии (lod units = " .. perf.info().lod_units .. "%)")

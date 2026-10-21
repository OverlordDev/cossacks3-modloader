#include "pch.h"
#include "GfxApi.h"

#include <cstring>
#include <set>
#include <string>

namespace
{
    // Нативы графики, разрешённые клиентским скриптам как gfx.<Name>.
    // Всё здесь меняет только картинку у этого игрока: ход партии не зависит от этих значений,
    // поэтому мод может включать их без сервера и без рассинхрона.
    // Нативов с var-параметрами тут нет — NativeCall их не умеет (см. NativeCall.cpp).
    const std::set<std::string, std::less<>>& Allowed()
    {
        static const std::set<std::string, std::less<>> kNames = {
            // пост-обработка (пресеты из data/posteffects/posteffects.lib)
            "SetCurrentHDRIndex", "GetCurrentHDRIndex", "SetCurrentPHDRIndex", "GetCurrentPHDRIndex",
            "SetDOFEnable", "GetDOFEnable", "SetSSAOEnable", "GetSSAOEnable",
            // камера
            "SetCameraDynamicDOF", "GetCameraDynamicDOF", "SetCameraDepthOfView", "GetCameraDepthOfView",
            "SetCameraDynamicFocalLength", "GetCameraDynamicFocalLength", "SetCameraFocalLengthInfo",
            "GetCameraFieldOfViewByFocalLength", "GetCameraFocalLengthByFieldOfView",
            "SetCameraMouseRotateFactor", "GetCameraMouseRotateFactor",
            "SetCameraMouseDistanceSpeed", "GetCameraMouseDistanceSpeed", "SetCameraSceneScale",
            "SetCameraElasticTargetAngle", "GetCameraElasticTargetAngle",
            "SetCameraElasticTargetDistance", "GetCameraElasticTargetDistance",
            "SetCameraPropertiesFromFile", "GetCameraPropertieFileName",
            "SetCameraBounded", "GetCameraBounded", "SetCameraAutoRayCast", "GetCameraAutoRayCast",
            "SetCameraControlMouseWheelRotate", "GetCameraControlMouseWheelRotate",
            "SetCameraControlMouseWheelDistance", "GetCameraControlMouseWheelDistance",
            "GetCameraHeightTarget",
            "SetCameraFreeRotationInfo", "GetCameraFreeRotationMode", "SetCameraRestrictInfo",
            "SetCameraElasticRotateFactor", "SetCameraElasticVRotateFactor", "SetCameraElasticMoveFactor",
            "SetCameraElasticMoveTurnOff", "SetCameraElasticRotationTurnOff",
            // настоящий угол камеры: читаем позицию и точку взгляда, ставим свои
            "GetCameraAbsolutePosition", "GetCameraPosition", "GetCameraTargetPosition",
            "CameraInfoLoadWithProperties", "SetCameraInfoSmoothingTime", "SetCameraInfoSmoothingChange",
            "AddCameraInfo", "DeleteCameraInfo", "CameraInfoSaveWithProperties", "CameraInfoLoadToCurrentView",
            "CameraInfoNormalizeToElastic", "CameraInfoNormalizeToFreeRotation",
            "GetCameraAbsoluteHeightByXZ",
            "SetCameraElasticDistance", "GetCameraElasticDistance", "GetCameraDistanceToTargetObject",
            "SetCameraControlMode", "GetCameraControlMode", "SetCameraDistToGroups", "GetCameraDistToGroups",
            // туман
            "SetFogEnable", "GetFogEnable",
            "SetCameraDynFogDepth", "GetCameraDynFogDepth", "SetCameraDynFogStart", "GetCameraDynFogStart",
            "SetCameraDynFogEnd", "GetCameraDynFogEnd", "SetCameraDynFogDensity", "GetCameraDynFogDensity",
            "SetCameraDynFogPower", "GetCameraDynFogPower", "SetCameraDynFogOffset", "GetCameraDynFogOffset",
            // облака и небо
            "SetCloudsVisible", "GetCloudsVisible", "SetCloudsActive", "GetCloudsActive",
            "SetCloudsHorizont", "GetCloudsHorizont", "SetCloudsHeight", "GetCloudsHeight",
            "SetCloudsFogDensity", "GetCloudsFogDensity", "SetCloudsSpeedFactor", "GetCloudsSpeedFactor",
            "SetSkyDomeVisible", "GetSkyDomeVisible", "SetSkyDomeActive", "GetSkyDomeActive",
            "SetLensFlareAngle", "GetLensFlareAngle", "SetLensFlareZOffset", "GetLensFlareZOffset",
            "SetLensFlareFileName", "GetLensFlareFileName",
            // свет (пресеты из data/env/lights/light.presets)
            "SetLightPattern", "SetLightPatternByIndex", "GetLightPatternsCount", "GetLightPatternID",
            "SetBlendToLightPattern", "GetBlendToLightPattern",
            "SetBlendToLightPatternInterval", "GetBlendToLightPatternInterval",
            // цветовая таблица окружения (data/env/colors/colors.lib, statictables): цвет солнца, ambient, туман
            "SetCurrentColorTableIndex", "GetCurrentColorTableIndex",
            // тени
            "SetShadowEnabled", "GetShadowEnabled", "SetShadowMapSize", "GetShadowMapSize",
            "SetShadowMapScaleHeight", "GetShadowMapScaleHeight", "SetShadowMapAddHeight", "GetShadowMapAddHeight",
            "SetShadowMapLightDepth", "GetShadowMapLightDepth", "SetShadowMapPolygonOffset",
            // время суток и сезон
            "SetTimeSpeedFactor", "GetTimeSpeedFactor", "GetCurrentTime", "GetTotalTime",
            "SetGameTime", "GetGameTime", "GetRealTime", "SetSeasonType", "GetSeasonType",
            "SetDateTimeManagerEnabled", "GetDateTimeManagerEnabled", "SetFOWDateTime", "GetFOWDateTime",
            // вода
            "SetCurrentWaterName", "GetCurrentWaterName", "SetCurrentWaterIndex", "GetCurrentWaterIndex",
            "GetCurrentWaterOffset",
            // ветер (гнёт траву и деревья, двигает облака)
            "SetAirWindVector", "SetAirWindVectorTarget", "SetAirWindRandom", "GetAirWindRandom",
            "SetAirWindIntervalTarget", "GetAirWindIntervalTarget",
            // земля
            "SetTerrainVisible", "GetTerrainVisible", "SetTerrainBordersVisible", "GetTerrainBordersVisible",
            "SetTerrainBordersEnabled", "GetTerrainBordersEnabled", "SetTerrainBordersStep", "GetTerrainBordersStep",
            "SetTerrainColorMode", "GetTerrainColorMode", "SetTerrainColorData",
            // частицы и подсветка юнитов
            "SetPFXPerlinPFXManagerBrightness", "GetPFXPerlinPFXManagerBrightness",
            "SetPFXPerlinPFXManagerGamma", "GetPFXPerlinPFXManagerGamma",
            "SetHighlightRenderSettings",
            // сглаживание и отсечение невидимого
            "SetFXAAEnable", "GetFXAAEnable", "SetAntiAliasing", "GetAntiAliasing",
            "SetVisibilityCulling", "GetVisibilityCulling",
            "SetObjectBasedVisibilityCulling", "GetObjectBasedVisibilityCulling",
            // вертикальная синхронизация
            "SetVSyncMode", "GetVSyncMode",
            // настройки видео самой игры: тени, SSAO и FXAA движок берёт отсюда, а не только из Set*-нативов
            "SetProjectOptionAsBoolean", "GetProjectOptionAsBoolean",
            "SetProjectOptionAsInteger", "GetProjectOptionAsInteger",
            "SetProjectOptionAsString", "GetProjectOptionAsString",
            "SetProjectOptionAsFloat", "GetProjectOptionAsFloat",
        };
        return kNames;
    }
}

bool GfxApi::IsGraphicsNative(const char* name)
{
    return name && Allowed().count(std::string_view(name)) != 0;
}

// Обёртки: каждая группа вызывается как gfx.<группа>{ключ = значение} для записи и gfx.<группа>()
// для чтения. Значения-списки ({min, max, power}) раскладываются в аргументы натива.
const char* GfxApi::Prelude()
{
    return R"lua(
local groups = {}

local function defgroup(name, props, extra)
    local g = extra or {}
    local function read(onlySettable)
        local out = {}
        for key, p in pairs(props) do
            local getter = p.read or (p.get and gfx[p.get])
            if getter and not (onlySettable and not (p.set or p.apply)) then
                -- вне партии часть нативов падает (сцены ещё нет) — такие ключи просто пропускаем
                local ok, value = pcall(getter)
                if ok then out[key] = value end
            end
        end
        return out
    end
    local function write(t)
        for key, value in pairs(t) do
            local p = props[key]
            if not p then error("gfx." .. name .. ": unknown option '" .. tostring(key) .. "'", 3) end
            if p.apply then p.apply(value)
            elseif not p.set then error("gfx." .. name .. ": '" .. key .. "' is read-only", 3)
            elseif p.list then gfx[p.set](table.unpack(value))
            else gfx[p.set](value) end
        end
        return g
    end
    setmetatable(g, { __call = function(_, t) if t == nil then return read() end return write(t) end })
    groups[name] = { set = write, read = read }
    gfx[name] = g
end

-- Настройки видео самой игры (окно «Настройки»). Тени, SSAO и FXAA движок берёт отсюда: если
-- поменять только Set*Enable-натив, игра вернёт своё значение и эффект «не включится».
-- Полный список ключей — в data/scripts/lib/gui.script, _gui_GetSettingsValues.
function gfx.option(name, value)
    if value == nil then return gfx.GetProjectOptionAsString(name) end
    if type(value) == "boolean" then return gfx.SetProjectOptionAsBoolean(name, value) end
    if type(value) == "number" then return gfx.SetProjectOptionAsInteger(name, value) end
    return gfx.SetProjectOptionAsString(name, value)
end

-- Переключатель, который нужно ставить и нативом, и в настройках игры.
local function switch(native, optionName)
    return {
        read  = function() return gfx.GetProjectOptionAsBoolean(optionName) end,
        apply = function(v)
            gfx["Set" .. native](v)
            gfx.SetProjectOptionAsBoolean(optionName, v)
        end,
    }
end

-- Пост-обработка: bloom/HDR, контраст, виньетка, SSAO, DOF, гамма.
-- preset — номер записи в data/posteffects/posteffects.lib (0 default, 1 winter, 2 desaturate).
defgroup("post", {
    preset  = { get = "GetCurrentHDRIndex",  set = "SetCurrentHDRIndex" },
    preset2 = { get = "GetCurrentPHDRIndex", set = "SetCurrentPHDRIndex" },
    ssao    = switch("SSAOEnable", "SSAOEnable"),
    dof     = { get = "GetDOFEnable",        set = "SetDOFEnable" },
})

-- Сглаживание и отсечение невидимого.
defgroup("render", {
    fxaa          = switch("FXAAEnable", "FXAAEnable"),
    antialiasing  = { get = "GetAntiAliasing", set = "SetAntiAliasing" }, -- строка, см. настройки игры
    culling       = { get = "GetVisibilityCulling", set = "SetVisibilityCulling" },
    objectCulling = { get = "GetObjectBasedVisibilityCulling", set = "SetObjectBasedVisibilityCulling" },
})

defgroup("camera", {
    dof          = { get = "GetCameraDynamicDOF",                 set = "SetCameraDynamicDOF" },
    depth        = { get = "GetCameraDepthOfView",                set = "SetCameraDepthOfView" },
    dynamicFocal = { get = "GetCameraDynamicFocalLength",         set = "SetCameraDynamicFocalLength" },
    focal        = {                                              set = "SetCameraFocalLengthInfo", list = true },
    sceneScale   = {                                              set = "SetCameraSceneScale", list = true },
    angle        = { get = "GetCameraElasticTargetAngle",         set = "SetCameraElasticTargetAngle" },
    distance     = { get = "GetCameraElasticTargetDistance",      set = "SetCameraElasticTargetDistance" },
    rotateSpeed  = { get = "GetCameraMouseRotateFactor",          set = "SetCameraMouseRotateFactor" },
    zoomSpeed    = { get = "GetCameraMouseDistanceSpeed",         set = "SetCameraMouseDistanceSpeed" },
    bounded      = { get = "GetCameraBounded",                    set = "SetCameraBounded" },
    autoRayCast  = { get = "GetCameraAutoRayCast",                set = "SetCameraAutoRayCast" },
    wheelRotate  = { get = "GetCameraControlMouseWheelRotate",    set = "SetCameraControlMouseWheelRotate" },
    wheelZoom    = { get = "GetCameraControlMouseWheelDistance",  set = "SetCameraControlMouseWheelDistance" },
    profile      = { get = "GetCameraPropertieFileName",          set = "SetCameraPropertiesFromFile" },
    controlMode  = { get = "GetCameraControlMode",                set = "SetCameraControlMode" },
    distToGroups = { get = "GetCameraDistToGroups",               set = "SetCameraDistToGroups" },
    elasticDist  = { get = "GetCameraElasticDistance",            set = "SetCameraElasticDistance" },
    -- {minHeightMinAngle, minHeightMaxAngle, maxHeightMinAngle, maxHeightMaxAngle,
    --  anglePower, minDistToTarget, maxDistToTarget, maxHeightLerp}
    freeRotation = {                                              set = "SetCameraFreeRotationInfo", list = true },
    -- {leftX, rightX, forwardY, backwardY, heightTargetMin, sphereHeight, sphereHeightMin,
    --  sphereLength, sphereLengthMin}
    restrict     = {                                              set = "SetCameraRestrictInfo", list = true },
    height       = { get = "GetCameraHeightTarget" },
    toTarget     = { get = "GetCameraDistanceToTargetObject" },
    freeMode     = { get = "GetCameraFreeRotationMode" },
}, {
    fovOf   = function(focal, dimension) return gfx.GetCameraFieldOfViewByFocalLength(focal, dimension) end,
    focalOf = function(fov, dimension)   return gfx.GetCameraFocalLengthByFieldOfView(fov, dimension) end,
    -- Заставить камеру ехать/вращаться саму: это команды движения, а не «плавность».
    -- Останавливают её stop-функции ниже.
    spin    = function(factor)  gfx.SetCameraElasticRotateFactor(factor) end,
    tiltBy  = function(factor)  gfx.SetCameraElasticVRotateFactor(factor) end,
    glide   = function(factor)  gfx.SetCameraElasticMoveFactor(factor) end,
    stop    = function()
        gfx.SetCameraElasticMoveTurnOff()
        gfx.SetCameraElasticRotationTurnOff()
    end,

    -- Куда и под каким углом смотрит камера. Наклон (pitch) и поворот (yaw) движок отдельными
    -- нативами не даёт: угол задаётся тем, где стоит камера относительно точки, на которую смотрит.
    -- Читаем обе точки, считаем нужное положение и ставим его целиком.
    --   local p = gfx.camera.view()            -- { pitch, yaw, distance, target = {x, y, z} }
    --   gfx.camera.look{ pitch = 25, distance = 90 }   -- что не указано — остаётся как есть
    view = function()
        local tx, ty, tz = gfx.GetCameraTargetPosition()
        local cx, cy, cz = gfx.GetCameraAbsolutePosition()
        local dx, dy, dz = cx - tx, cy - ty, cz - tz
        local distance = math.sqrt(dx * dx + dy * dy + dz * dz)
        local flat = math.sqrt(dx * dx + dz * dz)
        return {
            pitch = math.deg(math.atan(dy, flat)),   -- выше нуля — камера над целью
            yaw = math.deg(math.atan(dx, dz)),
            distance = distance,
            target = { x = tx, y = ty, z = tz },
        }
    end,

    look = function(t)
        local v = gfx.camera.view()
        local pitch = math.rad(t.pitch or v.pitch)
        local yaw = math.rad(t.yaw or v.yaw)
        local distance = t.distance or v.distance
        local target = t.target or v.target
        local flat = math.cos(pitch) * distance
        local cx = target.x + flat * math.sin(yaw)
        local cy = target.y + math.sin(pitch) * distance
        local cz = target.z + flat * math.cos(yaw)

        -- Просто поставить камеру мало: движок считает «влево» и «вперёд» по своему внутреннему
        -- состоянию камеры, и после разворота управление оказывалось зеркальным. Поэтому кладём вид
        -- в именованную камеру, приводим его к тому виду, в котором движок его понимает
        -- (Normalize...), и загружаем — так поворачивается и само состояние.
        if not gfx.camera._slot then
            gfx.AddCameraInfo("@modloader")
            gfx.camera._slot = true
        end
        gfx.SetCameraInfoSmoothingChange(false) -- ставим каждый кадр, сглаживание тут только мешает
        gfx.CameraInfoSaveWithProperties("@modloader", target.x, target.y, target.z, cx, cy, cz)
        if gfx.GetCameraFreeRotationMode() then
            gfx.CameraInfoNormalizeToFreeRotation("@modloader")
        else
            gfx.CameraInfoNormalizeToElastic("@modloader")
        end
        gfx.CameraInfoLoadToCurrentView("@modloader")
    end,
})

defgroup("fog", {
    enabled = { get = "GetFogEnable",             set = "SetFogEnable" },
    density = { get = "GetCameraDynFogDensity",   set = "SetCameraDynFogDensity" },
    power   = { get = "GetCameraDynFogPower",     set = "SetCameraDynFogPower" },
    start   = { get = "GetCameraDynFogStart",     set = "SetCameraDynFogStart" },
    finish  = { get = "GetCameraDynFogEnd",       set = "SetCameraDynFogEnd" },   -- end — ключевое слово Lua
    offset  = { get = "GetCameraDynFogOffset",    set = "SetCameraDynFogOffset" },
    depth   = { get = "GetCameraDynFogDepth",     set = "SetCameraDynFogDepth" },
})

-- Цвет солнца и тумана: поля текущей цветовой таблицы (gfx.env, см. gfx.light{ table = N }).
-- Цвета — {r, g, b} или {r, g, b, a}, 0..255. В игре не проверено, что именно меняется на экране.
--   gfx.sun{ diffuse = {255, 120, 60}, ambient = {90, 60, 50} }
--   gfx.fogColor{ 120, 140, 170 }
local ENV_SUN = { ambient = "LSAmbient", diffuse = "LSDiffuse", specular = "LSSpecular" }
gfx.sun = setmetatable({}, { __call = function(_, t)
    if t == nil then
        local out = {}
        for key, field in pairs(ENV_SUN) do out[key] = gfx.env.get(field) end
        return out
    end
    for key, value in pairs(t) do
        local field = ENV_SUN[key] or error("gfx.sun: unknown option '" .. tostring(key) .. "'", 2)
        gfx.env.set(field, value)
    end
end })
function gfx.fogColor(color)
    if color == nil then return gfx.env.get("Fog") end
    gfx.env.set("Fog", color)
end

-- Самодельные точечные источники света (core/Lights.*): игра знает один свет, остальные дорисовываем
-- поверх кадра по буферу глубины. Тени от них пока нет. В игре не проверено.
--   local id = gfx.lights.add{ x = 100, y = 6, z = 80, radius = 45, intensity = 1.5, color = {255, 190, 110} }
--   gfx.lights.set(id, { intensity = 0.8 })      gfx.lights.remove(id)      gfx.lights.clear()
--   gfx.lights.here{ radius = 50 }               -- в точке, куда смотрит камера (y — на 8 выше)
-- Координаты мира: y — вверх (те же, что у GetGameObjectPosition...). Не больше 16 источников.
function gfx.lights.here(opts)
    opts = opts or {}
    local cx, cy, cz = gfx.viewCenter() -- середина экрана; GetCameraTargetPosition в части режимов камеры уезжает далеко
    if not cx then
        local target = gfx.camera.view().target
        cx, cy, cz = target.x, target.y, target.z
    end
    opts.x = opts.x or cx
    opts.z = opts.z or cz
    opts.y = opts.y or (cy + (opts.height or 8))
    return gfx.lights.add(opts)
end

-- Свет на ближайшем к середине экрана объекте: едет вместе с ним, пока объект жив.
--   gfx.lights.onNearest{ radius = 30, color = {255, 190, 110}, dy = 3 }      -- id или nil (рядом никого)
-- radius поиска — opts.search (по умолчанию 40).
function gfx.lights.onNearest(opts)
    opts = opts or {}
    local cx, _, cz = gfx.viewCenter()
    if not cx then return nil end
    local handle = gfx.lights.nearest(cx, cz, opts.search or 40)
    if not handle then return nil end
    opts.follow = handle
    opts.dy = opts.dy or 3
    return gfx.lights.add(opts)
end

-- Кольца дальностей юнита на земле — из характеристик типа (units.stats; нужна сторона server/shared). Какие числа игра
-- считает дальностью атаки и в каких единицах, в игре не проверено: на каждом кольце подпись с исходным числом,
-- сверьте его с тем, что видите. Радиусы weapon[i].radiusmax, searchradius, minattackradius, explradius рисуются как есть;
-- vision — только если указан opts.vision = множитель к числу (единицы зрения неизвестны).
--   gfx.gizmo.ranges()                    -- у выделенных игроком
--   gfx.gizmo.ranges(handle, { ttl = 60 })
--   gfx.gizmo.ranges({ h1, h2 }, { vision = 0.01 })
-- Возврат: сколько колец нарисовано. Кольца живут opts.ttl секунд (30), gfx.gizmo.clear() убирает все.
local RANGE_COLORS = {
    attack = { 1.0, 0.3, 0.25, 0.9 }, minattack = { 1.0, 0.6, 0.2, 0.9 }, search = { 1.0, 0.9, 0.3, 0.9 },
    explosion = { 1.0, 0.4, 0.8, 0.9 }, vision = { 0.4, 0.8, 1.0, 0.9 },
}
function gfx.gizmo.ranges(target, opts)
    opts = opts or {}
    local list
    if target == nil then list = units.selected()
    elseif type(target) == "table" then list = target
    else list = { target } end
    local ttl = opts.ttl or 30
    local made = 0
    local function ring(x, y, z, kind, value, label)
        value = tonumber(value)
        if not value or value <= 0 then return end
        gfx.gizmo.circle{ at = { x, y + 0.15, z }, radius = value, color = RANGE_COLORS[kind], ttl = ttl,
                          label = label }
        made = made + 1
    end
    for _, h in ipairs(list) do
        local x, y, z = gfx.objectPosition(h)
        local st = x and units.stats(h)
        if st then
            for _, pair in ipairs(st.base or {}) do
                local name, value = pair[1], pair[2]
                local slot = name:match("^weapon%[(%d+)%]%.radiusmax$")
                if slot then ring(x, y, z, "attack", value, ("attack %s: %s"):format(slot, tostring(value)))
                elseif name == "minattackradius" then ring(x, y, z, "minattack", value, "min attack: " .. tostring(value))
                elseif name == "searchradius" then ring(x, y, z, "search", value, "search: " .. tostring(value))
                elseif name == "explradius" then ring(x, y, z, "explosion", value, "explosion: " .. tostring(value)) end
            end
            if opts.vision then
                for _, pair in ipairs(st.prop or {}) do
                    if pair[1] == "vision" then
                        ring(x, y, z, "vision", (tonumber(pair[2]) or 0) * opts.vision, "vision: " .. tostring(pair[2]))
                    end
                end
            end
        end
    end
    return made
end

-- Ночь: тёмная цветовая таблица окружения (солнце → лунный свет, чёрное небо, густой туман) и чуть
-- другая пост-обработка. Всё меняется в выбранной цветовой таблице памяти игры, поэтому до выключения
-- ночи запоминаем исходные значения и возвращаем их (gfx.night(false)). В игре не проверено.
--   gfx.night{}                                  -- полная ночь, лунный свет по умолчанию
--   gfx.night{ level = 0.6 }                     -- вечер: 0 — день, 1 — полная ночь
--   gfx.night{ moon = {90, 110, 180}, fog = false, post = false }
--   gfx.night(false)                             -- вернуть как было
--   gfx.night()                                  -- включена ли и с каким level
local NIGHT_FIELDS = {
    "LSAmbient", "LSDiffuse", "LSSpecular", "Ambient", "Fog", "FogBack",
    "SkyDomeTop", "SkyDomeHorizon", "CloudColor", "CloudFogColor", "CloudFogBackColor",
    "FogStart", "FogEnd",
}
local night = { on = false, level = 0 }

local function lerpNum(a, b, t) return a + (b - a) * t end
local function lerpColor(a, b, t)
    return { lerpNum(a[1], b[1], t), lerpNum(a[2], b[2], t), lerpNum(a[3], b[3], t) }
end
local function scaled(c, k) return { c[1] * k, c[2] * k, c[3] * k } end

function gfx.night(opts)
    if opts == nil then return night.on and night.level or false end
    if opts == false or opts.on == false then
        local saved = night.saved
        if saved then
            for _, field in ipairs(NIGHT_FIELDS) do gfx.env.set(field, saved.values[field], saved.table) end
            if saved.post then gfx.preset(saved.post) end
            gfx.SetCurrentColorTableIndex(saved.previous)
        end
        night.saved, night.on, night.level = nil, false, 0
        return false
    end

    local level = math.max(0, math.min(1, opts.level or 1))
    if not night.saved then
        -- Берём текущую статическую таблицу; если игра идёт по палитре времени суток (-1), берём default.
        local previous = gfx.GetCurrentColorTableIndex()
        local table = previous >= 0 and previous or 0
        gfx.SetCurrentColorTableIndex(table)
        local values = {}
        for _, field in ipairs(NIGHT_FIELDS) do values[field] = gfx.env.get(field, table) end
        local post
        if opts.post ~= false then
            post = {}
            for _, key in ipairs({ "TMBlurOpacity", "ContrastSaturate", "ContrastBright", "TMHDRIntencity",
                                   "ContrastVignetteInner", "ContrastVignetteOuter" }) do
                post[key] = gfx.fx.get(key)
            end
        end
        night.saved = { table = table, previous = previous, values = values, post = post }
    end
    local saved = night.saved
    local was = saved.values

    local moon = opts.moon or { 60, 80, 140 }
    local target = {
        LSDiffuse  = scaled(moon, 0.55),
        LSAmbient  = scaled(moon, 0.30),
        LSSpecular = scaled(moon, 0.25),
        Ambient    = scaled(moon, 0.55),
        Fog        = { 4, 7, 16 },
        FogBack    = { 4, 7, 16 },
        SkyDomeTop     = { 1, 3, 10 },
        SkyDomeHorizon = { 8, 12, 30 },
        CloudColor     = { 10, 12, 24 },
        CloudFogColor  = { 6, 8, 18 },
        CloudFogBackColor = { 6, 8, 18 },
    }
    for field, color in pairs(target) do
        local base = was[field]
        local mixed = lerpColor(base, color, level)
        mixed[4] = base[4] -- альфу не трогаем
        gfx.env.set(field, mixed, saved.table)
    end
    if opts.fog ~= false then
        -- Ночью видно недалеко: туман подступает ближе (расстояния в тех же единицах, что в colors.lib).
        gfx.env.set("FogStart", lerpNum(was.FogStart, opts.fogStart or 40, level), saved.table)
        gfx.env.set("FogEnd", lerpNum(was.FogEnd, opts.fogEnd or 320, level), saved.table)
    end
    if saved.post then
        local p = saved.post
        gfx.preset({
            TMBlurOpacity    = lerpNum(p.TMBlurOpacity, p.TMBlurOpacity + 0.10, level), -- ярче ореолы
            ContrastSaturate = lerpNum(p.ContrastSaturate, p.ContrastSaturate * 0.7, level),
            ContrastVignetteInner = lerpNum(p.ContrastVignetteInner, p.ContrastVignetteInner - 0.25, level),
        })
    end
    night.on, night.level = true, level
    return level
end

defgroup("clouds", {
    visible = { get = "GetCloudsVisible",     set = "SetCloudsVisible" },
    active  = { get = "GetCloudsActive",      set = "SetCloudsActive" },
    height  = { get = "GetCloudsHeight",      set = "SetCloudsHeight" },
    horizon = { get = "GetCloudsHorizont",    set = "SetCloudsHorizont" },
    fog     = { get = "GetCloudsFogDensity",  set = "SetCloudsFogDensity" },
    speed   = { get = "GetCloudsSpeedFactor", set = "SetCloudsSpeedFactor" },
})

defgroup("sky", {
    visible    = { get = "GetSkyDomeVisible",     set = "SetSkyDomeVisible" },
    active     = { get = "GetSkyDomeActive",      set = "SetSkyDomeActive" },
    flareAngle = { get = "GetLensFlareAngle",     set = "SetLensFlareAngle" },
    flareZ     = { get = "GetLensFlareZOffset",   set = "SetLensFlareZOffset" },
    flare      = { get = "GetLensFlareFileName",  set = "SetLensFlareFileName" },
})

defgroup("shadows", {
    enabled     = switch("ShadowEnabled", "ShadowMapEnabled"),
    size        = { get = "GetShadowMapSize",         set = "SetShadowMapSize" },
    scaleHeight = { get = "GetShadowMapScaleHeight",  set = "SetShadowMapScaleHeight" },
    addHeight   = { get = "GetShadowMapAddHeight",    set = "SetShadowMapAddHeight" },
    lightDepth  = { get = "GetShadowMapLightDepth",   set = "SetShadowMapLightDepth" },
    polygonOffset = {                                 set = "SetShadowMapPolygonOffset", list = true },
})

-- Освещение: pattern — мгновенно, blendTo — плавный переход за blendTime миллисекунд.
defgroup("light", {
    pattern   = {                                    set = "SetLightPattern" },
    index     = {                                    set = "SetLightPatternByIndex" },
    blendTo   = { get = "GetBlendToLightPattern",    set = "SetBlendToLightPattern" },
    blendTime = { get = "GetBlendToLightPatternInterval", set = "SetBlendToLightPatternInterval" },
    -- таблица цветов окружения: 0 default, 1 yellow, 2 red, 3 blue, 4 gray, 5 dark, 6 winter, 7 desert
    -- (data/env/colors/colors.lib). Поля самой таблицы (солнце, туман) — gfx.env.set.
    table     = { get = "GetCurrentColorTableIndex", set = "SetCurrentColorTableIndex" },
}, {
    list = function()
        local out = {}
        for i = 0, gfx.GetLightPatternsCount() - 1 do out[#out + 1] = gfx.GetLightPatternID(i) end
        return out
    end,
})

defgroup("time", {
    game        = { get = "GetGameTime",                set = "SetGameTime" },
    speed       = { get = "GetTimeSpeedFactor",         set = "SetTimeSpeedFactor" },
    season      = { get = "GetSeasonType",              set = "SetSeasonType" },
    dayNight    = { get = "GetDateTimeManagerEnabled",  set = "SetDateTimeManagerEnabled" },
    fogOfWarDay = { get = "GetFOWDateTime",             set = "SetFOWDateTime" },
    current     = { get = "GetCurrentTime" },
    total       = { get = "GetTotalTime" },
    real        = { get = "GetRealTime" },
})

defgroup("water", {
    name   = { get = "GetCurrentWaterName",   set = "SetCurrentWaterName" },
    index  = { get = "GetCurrentWaterIndex",  set = "SetCurrentWaterIndex" },
    offset = { get = "GetCurrentWaterOffset" },
})

defgroup("wind", {
    vector   = {                                set = "SetAirWindVector", list = true },
    target   = {                                set = "SetAirWindVectorTarget", list = true },
    random   = { get = "GetAirWindRandom",      set = "SetAirWindRandom" },
    interval = { get = "GetAirWindIntervalTarget", set = "SetAirWindIntervalTarget" },
})

defgroup("terrain", {
    visible        = { get = "GetTerrainVisible",         set = "SetTerrainVisible" },
    borders        = { get = "GetTerrainBordersEnabled",  set = "SetTerrainBordersEnabled" },
    bordersVisible = { get = "GetTerrainBordersVisible",  set = "SetTerrainBordersVisible" },
    bordersStep    = { get = "GetTerrainBordersStep",     set = "SetTerrainBordersStep" },
    colorMode      = { get = "GetTerrainColorMode",       set = "SetTerrainColorMode" },
}, {
    setColor = function(x, y, r, g, b, a) gfx.SetTerrainColorData(x, y, r, g, b, a) end,
})

-- Частицы (дым, огонь, пыль): имя менеджера — из data/pfx.
gfx.pfx = {
    brightness = function(manager, value)
        if value == nil then return gfx.GetPFXPerlinPFXManagerBrightness(manager) end
        gfx.SetPFXPerlinPFXManagerBrightness(manager, value)
    end,
    gamma = function(manager, value)
        if value == nil then return gfx.GetPFXPerlinPFXManagerGamma(manager) end
        gfx.SetPFXPerlinPFXManagerGamma(manager, value)
    end,
}

-- Подсветка выделенных юнитов.
function gfx.highlight(t)
    gfx.SetHighlightRenderSettings(t.size, t.dir[1], t.dir[2], t.dir[3], t.textures,
                                   t.scaling and true or false, t.visible and true or false)
end

function gfx.vsync(on)
    if on == nil then return gfx.GetVSyncMode() == "vsmSync" end
    gfx.SetVSyncMode(on and "vsmSync" or "vsmNoSync")
end

-- Пресет пост-обработки живьём: bloom, насыщенность, виньетка, SSAO, DOF, цветокоррекция по LUT.
-- Этого нет в настройках игры и нет в нативах: нативы умеют только выбрать пресет по номеру.
-- Имена полей — ровно как в data/posteffects/posteffects.lib, плюс короткие псевдонимы ниже.
local alias = {
    brightness    = "ContrastBright",
    saturation    = "ContrastSaturate",
    contrast      = "ContrastContrast",
    vignetteInner = "ContrastVignetteInner",
    vignetteOuter = "ContrastVignetteOuter",
    vignetteFade  = "ContrastVignetteAdjust",
    bloom         = "TMBlurOpacity",
    bloomPasses   = "HDRNumPasses",
    blurPasses    = "BlurNumPasses",
    blurOffset    = "BlurOffset",
    hdr           = "TMHDRIntencity",
    brightMax     = "TMBrightMax",
    tint          = "TMMulColor",
    dof           = "DOFEnable",
    focal         = "FocalLength",
    focalNear     = "FocalDNear",
    focalFar      = "FocalDFar",
    ssao          = "SSAOEnable",
    ssaoRange     = "SSAORange",
    ssaoPower     = "SSAOMultiplier",
    ssaoCap       = "SSAOCap",
    ssaoColor     = "SSAOColor",
    fxaa          = "FXAAEnable",
    gamma         = "GammaEnabled",
    gammaFade     = "GammaFade",
    lut           = "GammaTexName",   -- текстура цветокоррекции
    enabled       = "Enabled",
}

local function fxName(key)
    return alias[key] or key
end

-- gfx.fxName("saturation") -> "ContrastSaturate": имя поля по псевдониму (чтобы читать gfx.fx.get по тем же ключам).
function gfx.fxName(key) return fxName(key) end

-- gfx.preset{ saturation = 1.3, bloom = 0.1 }   — изменить текущий пресет и показать сразу
-- gfx.preset()                                  — прочитать все поля текущего
-- Вторым аргументом можно указать номер пресета: gfx.preset({...}, 1)
function gfx.preset(values, index)
    if values == nil then
        local out = {}
        for _, f in ipairs(gfx.fx.fields()) do out[f.name] = gfx.fx.get(f.name, index) end
        return out
    end
    for key, value in pairs(values) do gfx.fx.set(fxName(key), value, index) end
    gfx.fx.apply(index)
    return gfx
end

-- Сколько пресетов, какой сейчас и как называется.
function gfx.presets()
    local count, current, name = gfx.fx.info()
    return count, current, name
end

-- Список всех пресетов: { [0] = "default", [1] = "winter", ... } — вместе с теми, что принёс мод.
function gfx.presetNames()
    local names = {}
    local count = gfx.fx.info()
    for i = 0, count - 1 do names[i] = gfx.fx.name(i) end
    return names
end

-- Переключиться на пресет по имени или номеру: gfx.usePreset("mlCinematic").
-- Именно переключить, а не «перелить»: gfx.preset(values, i) правит пресет номер i, но текущим
-- его не делает, и движок продолжит рисовать прежним.
function gfx.usePreset(which)
    local index = which
    if type(which) == "string" then
        index = nil
        local count = gfx.fx.info()
        for i = 0, count - 1 do
            if gfx.fx.name(i) == which then index = i break end
        end
        if not index then error("gfx.usePreset: no preset named '" .. which .. "'", 2) end
    end
    gfx.SetCurrentHDRIndex(index)
    return index
end

-- Снимок настроек: сохранить перед экспериментом и вернуть обратно через gfx.apply.
-- Только то, что можно записать обратно (height, current и прочее «только чтение» сюда не попадает).
function gfx.snapshot()
    local out = {}
    for name, g in pairs(groups) do out[name] = g.read(true) end
    return out
end

-- Целый профиль сразу: gfx.apply{ fog = {...}, shadows = {...}, post = {...} }
function gfx.apply(profile)
    for name, options in pairs(profile) do
        local g = groups[name] or error("gfx.apply: unknown group '" .. tostring(name) .. "'", 2)
        g.set(options)
    end
end
)lua";
}

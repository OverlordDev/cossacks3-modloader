# Audio Core — звук и музыка в модах

Мод может проиграть свой файл, собрать звук синтезатором, поставить звук в точку мира или на юнит,
привязать звуки к событиям игры и написать **адаптивную музыку**, в которой слои включаются по накалу боя.
Всё это — клиентская сторона: звук слышит только его владелец, на ход партии и контрольную сумму
лобби он не влияет, поэтому мод с одним лишь звуком — `multiplayer = "optional"`.

Демо без единого звукового файла: `examples/mods/living_battlefield` (музыка и эффекты — синтезом).

## Как это устроено

Игра сама играет звук через OpenAL (`TOSWSMOpenAL`, `openal32.dll` грузится динамически) и ведёт
музыку «ambient-потоками» движка (`data/sounds/ambient/*.ogg`, нация = трек). Мы **не** подменяем её
звуковую систему, а подключаемся к её контексту OpenAL:

```
 мод (Lua)            api/72_audio.lua        core/AudioApi.cpp        core/AudioEngine.cpp
 audio.emit(...)  ->  имена, события,    ->   тонкая обёртка      ->   аудио-поток (~100 Гц): стриминг,
 audio.music.*        музыка, накал боя       audio.load/play/...      громкости, затухание, ducking
                                                                        │
                                       декодеры WAV/OGG/MP3/FLAC ◄──────┤  свои источники и буферы
                                       (dr_libs, stb_vorbis)            ▼
                                                                  контекст OpenAL игры
```

* **Один контекст с игрой.** Источники и буферы создаются в контексте, который игра сделала текущим
  (`alcGetCurrentContext`), поэтому всё идёт на то же устройство. Если игра сменит контекст (смена устройства) —
  наши голоса сбрасываются и движок подхватывает новый. Если у игры контекста нет совсем (звук выключен) —
  спустя 90 с по первому `Play` создаётся собственный.
* **Мы не трогаем глобальное.** Модель расстояния, доплер и слушатель OpenAL — настройки игры. Положение звука мы
  считаем сами (`core/AudioMath.h`) и отдаём источнику как «относительно слушателя» с `rolloff = 0`.
* **Слушатель — по камере.** Для RTS «где ухо» — не глаз камеры, а точка на земле, куда она смотрит
  (`GetCameraTargetPosition`); чем выше камера, тем звуки дальше (`heightFactor`). Лево/право берётся из
  направления камеры. Обновляется каждый кадр из `core/AudioTab.cpp`.
* **Громкости игры уважаются.** Ползунки «Звук» из настроек игры (`sndmaster`, `sndmusic`, `sndambient`,
  `sndfx`, `sndinterface`, `sndmute`) раз в секунду применяются к нашим шинам (`api/72_audio.lua`).
* **Поток микшера отдельный** — музыка не заикается, когда игра грузит карту.
* **Ничего не ломаем при сбое.** Ошибка драйвера внутри аудио-потока (SEH) гасится, звук объявляется неготовым
  и перезапускается; OpenAL-ошибки, которые могли бы дойти до кода игры, мы сами вычитываем и не создаём.

## Быстрый старт

```lua
-- client.lua
audio.define("my.shot", {
    file = mod.path("audio/shot.ogg"),        -- wav / ogg / mp3 / flac
    gain = 0.8, pitch = { 0.95, 1.05 },        -- разброс тона
    minDist = 40, maxDist = 500,               -- затухание в мире
    cooldown = 0.05, maxVoices = 6,            -- защита от каши в большом бою
    echo = { delay = 0.3, count = 2, decay = 0.45 },
})
audio.emitAt("my.shot", x, y, z)               -- в точке мира
audio.emit("my.shot")                          -- «в уши»
audio.emitOn("my.engine", handle, { loop = true, follow = true })   -- на объекте, едет с ним
```

Без файлов — синтезатор: слой = волна + огибающая + фильтр + задержка.

```lua
audio.define("my.boom", { synth = { seconds = 1.6, layers = {
    { wave = "sine",  freq = 90, freq2 = 28, decay = 0.7, gain = 1.4 },               -- удар вниз по тону
    { wave = "noise", lowpass = 1100, lowpass2 = 120, decay = 0.5 },                  -- гул
    { wave = "noise", highpass = 1800, decay = 0.05, length = 0.15 },                 -- хлопок
} } })
```

События игры → звуки:

```lua
audio.on("unit.death", { sound = "my.thud", chance = 0.5,
                         filter = function(handle, base) return base:find("musket") end })
audio.on("unit.damage", { sound = function(attacker, target, dmg) return "my.hit" end, at = 2 })
```

## Адаптивная музыка

```lua
audio.music.define("battle", { stems = {                     -- слои одной музыки играют вместе (старт синхронный)
    { file = mod.path("audio/battle_base.ogg") },             -- from = 0: слышен всегда
    { file = mod.path("audio/battle_drums.ogg"), from = 0.25, to = 0.5 },   -- входит с накалом 0.25 до 0.5
    { file = mod.path("audio/battle_brass.ogg"), from = 0.6,  to = 0.9 },
} })
audio.music.define("peace", { files = { mod.path("audio/p1.ogg"), mod.path("audio/p2.ogg") } })   -- плейлист
audio.music.states{ menu = "title", peace = "peace", battle = "battle" }
audio.music.auto(true)        -- меню → мир → бой переключаются сами
```

* **Накал боя** — `audio.combat.level()` (0..1): взвешенный счётчик `unit.damage` и `unit.death` с затуханием
  (полураспад 6 с), события возле камеры весят больше далёких. Настройка: `audio.combat.config{ fullRate = 30,
  viewRadius = 90, halfLife = 6, hitWeight = 1, deathWeight = 5, farWeight = 0.25 }`.
* **Состояния.** В «мире» накал выше `enter` дольше `holdIn` секунд — включается `battle`; ниже `leave` дольше
  `holdOut` — возвращается `peace`. `audio.music.config{ enter, leave, holdIn, holdOut, fade }`.
* **Вручную:** `audio.music.play(name, { fade = 3 })`, `audio.music.stop(2)`, `audio.music.intensity(0.7)`
  (`false` — вернуть автоматику), `audio.music.volume(v)`, `audio.music.state("victory")`.
* **Штатная музыка игры** глушится, пока играет наша (`audio.music.vanilla("keep")` — не глушить), и возвращается
  по настройкам профиля, когда мы замолчали.
* Вместо `file` в стемах и треках можно дать `synth = { ... }` — музыка прямо из кода.

## Шины, ducking, реверберация

Шины: `master, music, sfx, ambient, voice, ui`. `audio.bus("music", 0.6)`, `audio.bus("sfx", nil, true)` (mute).
По умолчанию голос (`voice`) приглушает музыку (до 45%) и амбиент (до 60%): `audio.duck(target, trigger, amount,
attack, release)`, `audio.unduck()`.

Реверберация через EFX (`audio.reverb("cave", 0.5)`, пресеты `audio.reverbPresets()`) есть **только если драйвер
её даёт**: `audio.reverbAvailable()`. На стандартном «Generic Software» её нет, поэтому эхо артиллерии
сделано повторами (`echo = {...}`) — это работает везде.

## Справочник низкого уровня (`audio.*`, C++)

| вызов | что делает |
|---|---|
| `available()` / `status()` | движок готов (контекст игры найден) / состояние, шины, счётчики |
| `load(path, {stream=bool})` → clip \| nil, err | файл (UTF-8, абсолютный или от папки игры). `stream=true` — музыка, не грузить целиком. Тот же файл → тот же клип |
| `synth(spec)` → clip | клип из синтезатора (`seconds, rate, gain, seed, layers={...}`) |
| `play(clip, opts)` → voice \| nil, err | `gain, pitch, loop, bus, pos={x,y,z}, minDist, maxDist, rolloff, pan, fadeIn, offset, priority, paused, reverb` |
| `playGroup({ {clip, opts}, ... })` | несколько голосов одним вызовом OpenAL — слои не расходятся по фазе |
| `set(v, {gain, gainTime, pitch, pos, minDist, maxDist, rolloff, pan, loop, reverb})` | менять играющий голос |
| `stop(v, fade)` / `stopAll(bus, fade)` / `pause(v, bool)` / `seek(v, sec)` / `alive(v)` | управление |
| `voice(v)` / `voices()` / `poll()` | состояние голоса / все голоса / закончившиеся с прошлого вызова |
| `bus(name, gain, muted)` / `master(g)` / `duck(...)` / `unduck()` | микшер |
| `listener(fx,fy,fz, cx,cy,cz [,mirror [,heightFactor]])` | слушатель вручную (обычно не нужно) |
| `config{ autoListener, mirror, heightFactor }` | `mirror = true` — перевернуть право/лево |
| `vanilla.mute(group, bool)` / `vanilla.volume(group, v)` | штатный звук игры: `svgMusic, svgAmbient, svgSFX, svgVoice, svgInterface` |

Приоритет `priority` (0–100): при нехватке источников (по умолчанию 24 голоса) менее важные вытесняются.
Далёкий короткий звук (тише 0.3%) не играется вовсе.

## Вкладка Audio (Insert)

Микшер с ползунками и mute, индикатор уровня, список живых голосов (файл, шина, громкость, расстояние, позиция,
кнопка stop), группы звука самой игры, и **проверка право/лево**: кнопки «Beep: RIGHT/LEFT» ставят сигнал справа/слева
от центра экрана. Если справа слышно в левом ухе — галочка `mirror left/right`.

## Проверка

```bash
python tools/audio_test/run.py --engine          # математика, декодеры, синтезатор + движок на настоящем openal32.dll игры
lua tools/api_test/audio_test.lua                # Lua-слой: звуки, события, накал, музыка, настройки, демо-мод
python tools/run_tests.py                        # общий шлюз
```

`run.py --engine` на самом деле играет — тихо (мастер 3%) и доли секунды. Нужны `pip install soundfile numpy`
(генерация тестовых WAV/OGG/FLAC/MP3) и Visual Studio.

## Не проверено в игре (проверить ушами)

1. Слышно ли вообще: вкладка Audio → «Beep: centre».
2. **Право/лево**: «Beep: RIGHT» должен звучать справа. Если нет — `mirror`. Ось карты и ось камеры не проверялись.
3. Единицы расстояний: `minDist/maxDist` заданы в единицах карты наугад (орудие 60/900, мушкет 40/520). Если звуки
   пропадают слишком близко — увеличить; камера высоко — `audio.config{ heightFactor = 0.2 }`.
4. Позиции объектов (`GetGameObjectPosition*ByHandle`) и камеры (`GetCameraTargetPosition`) — в одной системе
   координат? Если Ctrl+F6 в точке под курсором звучит «не оттуда» — это то самое.
5. Штатная музыка: глушится ли `SetSoundManagerMuteMode("svgMusic", true)` и возвращается ли после `stop`.
6. Ducking, эхо и вытеснение голосов в большом бою (много `unit.damage`) — нагрузка и «каша».
7. Реверберация (EFX) — на целевой звуковой карте.
8. Загрузка музыки синтезом даёт паузу ~0.2–0.5 с при первом включении каждого трека (синтез идёт в потоке игры).

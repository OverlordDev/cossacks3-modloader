#pragma once

// Аудио-ядро модлоадера: свои звуки поверх OpenAL игры.
//
// Игра сама играет звук через OpenAL (TOSWSMOpenAL, openal32.dll грузится динамически) и ведёт музыку
// «ambient-потоками» движка. Мы подключаемся к ТОМУ ЖЕ контексту: свои буферы и источники создаём в
// контексте, который игра сделала текущим (alcGetCurrentContext), и ничего глобального не трогаем —
// ни модель расстояния, ни доплер, ни слушателя. Позиция звука считается у нас (AudioMath.h) и
// передаётся источнику относительно слушателя с rolloff = 0, поэтому настройки игры нам не мешают.
//
// Потоки: Lua и API — главный поток игры; отдельный аудио-поток (~100 Гц) подкачивает потоковые
// файлы, сглаживает громкости, считает затухание и ducking. Всё под одним мьютексом.
// Клиентская вещь: на lockstep и контрольную сумму лобби не влияет.
#include <cstdint>
#include <string>
#include <vector>

namespace Audio
{
    enum Bus : int { BusMaster = 0, BusMusic, BusSfx, BusAmbient, BusVoice, BusUi, BusCount };
    const char* BusName(int bus);
    int BusFromName(const std::string& name); // -1 — нет такой шины

    struct PlayParams
    {
        float gain = 1.0f;
        float pitch = 1.0f;
        bool loop = false;
        int bus = BusSfx;
        bool spatial = false; // true — звук в мире (x, y, z), false — «в уши» (интерфейс, музыка)
        float x = 0, y = 0, z = 0;
        float minDist = 25.0f, maxDist = 300.0f, rolloff = 1.0f;
        float pan = 0.0f;     // -1..1 только для моно-клипов вне мира
        float fadeIn = 0.0f;  // секунд
        float offset = 0.0f;  // начать с секунды
        int priority = 50;    // 0..100: при нехватке источников вытесняют менее важные
        bool paused = false;
        float reverb = 0.0f;  // 0 — без реверберации; >0 — отправка в реверб (если есть EFX)
    };

    // Что менять у играющего голоса (optional — «не трогать»).
    struct VoiceUpdate
    {
        bool hasGain = false, hasPitch = false, hasPos = false, hasDist = false, hasPan = false, hasLoop = false,
             hasReverb = false;
        float gain = 1, pitch = 1, x = 0, y = 0, z = 0, minDist = 25, maxDist = 300, rolloff = 1, pan = 0, reverb = 0;
        bool loop = false;
        float gainTime = 0.0f; // за сколько секунд плавно дойти до нового gain (0 — сразу)
    };

    struct ClipInfo
    {
        bool valid = false;
        int channels = 0, sampleRate = 0;
        double seconds = 0;
        bool stream = false;
        std::string path;
    };

    struct VoiceInfo
    {
        int id = 0, clip = 0, bus = 0;
        bool playing = false, paused = false, loop = false, spatial = false, stream = false, fadingOut = false;
        float gain = 0, effective = 0, pitch = 1, x = 0, y = 0, z = 0, dist = 0;
        double time = 0;
        std::string path;
    };

    struct Stats
    {
        bool ready = false;          // контекст OpenAL игры найден
        bool efx = false;            // есть EFX (реверберация)
        bool ownContext = false;     // контекст создали мы (у игры своего не нашлось)
        int voices = 0, maxVoices = 0, clips = 0, streams = 0;
        int sourcesCreated = 0;
        uint64_t played = 0, stolen = 0, dropped = 0;
        std::string device, vendor, renderer;
        float master = 1;
        float busGain[BusCount] = {};
        float busDuck[BusCount] = {};
        bool busMuted[BusCount] = {};
        float peak = 0;              // условный уровень: сумма эффективных громкостей голосов
    };

    // Жизненный цикл. Install — из потока загрузчика (запускает аудио-поток), Shutdown — до выгрузки DLL.
    void Install();
    void Shutdown();
    bool Ready();

    // ----- клипы -----
    // Файл (UTF-8, абсолютный или относительно папки игры). stream=true — не грузить целиком (музыка).
    // Возвращает номер клипа (>0), 0 — ошибка (*error).
    int Load(const std::string& path, bool stream, std::string* error);
    // Клип из готового PCM 16 бит (синтезатор, процедурные звуки). label — для списков и отладки.
    int AddPcm(std::vector<int16_t>&& pcm, int channels, int sampleRate, const std::string& label);
    void Unload(int clip);
    ClipInfo Info(int clip);

    // ----- голоса -----
    // 0 — не сыграно (нет контекста, клип не найден, слишком тихо, нет свободных источников).
    int Play(int clip, const PlayParams& p);

    // Несколько голосов стартуют ОДНИМ вызовом OpenAL (alSourcePlayv): слои одной музыки не расходятся
    // по фазе. Результат — по голосу на каждый элемент (0 там, где не получилось).
    struct GroupItem
    {
        int clip = 0;
        PlayParams params;
    };
    std::vector<int> PlayGroup(const std::vector<GroupItem>& items);
    void Stop(int voice, float fadeOut = 0.0f);
    void StopAll(int bus = -1, float fadeOut = 0.0f); // bus < 0 — все шины
    void Pause(int voice, bool paused, float fade = 0.0f);
    bool Alive(int voice);
    bool Update(int voice, const VoiceUpdate& u);
    bool Seek(int voice, double seconds);
    VoiceInfo Query(int voice);
    std::vector<VoiceInfo> Voices();

    // Номера голосов, закончившихся с прошлого вызова (для onEnd в Lua).
    std::vector<int> TakeFinished();

    // ----- шины и слушатель -----
    void SetBus(int bus, float gain, int muted /* -1 — не менять, 0/1 */);
    void SetMaster(float gain);
    // Duck: пока на trigger что-то звучит — target играет на amount от громкости.
    void SetDuck(int target, int trigger, float amount, float attack, float release);
    void ClearDuck(int target);
    // Слушатель по камере RTS: фокус на земле и откуда смотрит камера.
    void SetListener(float fx, float fy, float fz, float camx, float camy, float camz, bool mirror, float heightFactor);

    // Настройки слушателя. autoUpdate — модлоадер сам обновляет слушателя по камере игры каждый кадр
    // (core/AudioTab.cpp); mirror — перевернуть право/лево, если ось карты окажется зеркальной.
    struct ListenerConfig
    {
        bool autoUpdate = true;
        bool mirror = false;
        float heightFactor = 0.5f;
    };
    void SetListenerConfig(const ListenerConfig& c);
    ListenerConfig GetListenerConfig();

    // ----- реверберация (EFX) -----
    bool ReverbAvailable();
    // preset: "", "none", "room", "hall", "cave", "forest", "valley", "city", "arena". wet — 0..1.
    bool SetReverb(const std::string& preset, float wet);
    std::vector<std::string> ReverbPresets();

    Stats GetStats();
    std::string LastError();
}

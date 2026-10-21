#include "pch.h"
#include "AudioEngine.h"
#include "AudioDecode.h"
#include "AudioMath.h"
#include "Console.h"
#include "DetachingThread.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace Audio
{
    namespace
    {
        // ---------- минимальные объявления OpenAL / ALC / EFX ----------
        // Заголовков OpenAL в проекте нет и не нужно: функции берутся из openal32.dll игры (cdecl).
        using ALenum = int;
        using ALuint = unsigned int;
        using ALint = int;
        using ALsizei = int;
        using ALfloat = float;
        using ALboolean = char;
        using ALCdevice = void;
        using ALCcontext = void;

        constexpr ALenum AL_FALSE_ = 0, AL_TRUE_ = 1;
        constexpr ALenum AL_PITCH_ = 0x1003, AL_POSITION_ = 0x1004, AL_LOOPING_ = 0x1007, AL_BUFFER_ = 0x1009,
                         AL_GAIN_ = 0x100A, AL_MIN_GAIN_ = 0x100D, AL_MAX_GAIN_ = 0x100E,
                         AL_SOURCE_RELATIVE_ = 0x202, AL_CONE_INNER_ANGLE_ = 0x1001, AL_CONE_OUTER_ANGLE_ = 0x1002,
                         AL_CONE_OUTER_GAIN_ = 0x1022, AL_REFERENCE_DISTANCE_ = 0x1020, AL_ROLLOFF_FACTOR_ = 0x1021,
                         AL_MAX_DISTANCE_ = 0x1023, AL_SEC_OFFSET_ = 0x1024, AL_SAMPLE_OFFSET_ = 0x1025,
                         AL_SOURCE_STATE_ = 0x1010, AL_PLAYING_ = 0x1012, AL_PAUSED_ = 0x1013, AL_STOPPED_ = 0x1014,
                         AL_BUFFERS_QUEUED_ = 0x1015, AL_BUFFERS_PROCESSED_ = 0x1016,
                         AL_FORMAT_MONO16_ = 0x1101, AL_FORMAT_STEREO16_ = 0x1103, AL_NO_ERROR_ = 0,
                         AL_VENDOR_ = 0xB001, AL_RENDERER_ = 0xB003, ALC_DEVICE_SPECIFIER_ = 0x1005,
                         ALC_MAX_AUXILIARY_SENDS_ = 0x20003;
        // EFX
        constexpr ALenum AL_EFFECT_TYPE_ = 0x8001, AL_EFFECT_NULL_ = 0, AL_EFFECT_REVERB_ = 1,
                         AL_EFFECTSLOT_EFFECT_ = 1, AL_EFFECTSLOT_GAIN_ = 2, AL_AUXILIARY_SEND_FILTER_ = 0x20006,
                         AL_REVERB_DENSITY_ = 1, AL_REVERB_DIFFUSION_ = 2, AL_REVERB_GAIN_ = 3, AL_REVERB_GAINHF_ = 4,
                         AL_REVERB_DECAY_TIME_ = 5, AL_REVERB_DECAY_HFRATIO_ = 6, AL_REVERB_REFLECTIONS_GAIN_ = 7,
                         AL_REVERB_REFLECTIONS_DELAY_ = 8, AL_REVERB_LATE_REVERB_GAIN_ = 9,
                         AL_REVERB_LATE_REVERB_DELAY_ = 0xA, AL_REVERB_AIR_ABSORPTION_GAINHF_ = 0xB,
                         AL_REVERB_ROOM_ROLLOFF_FACTOR_ = 0xC, AL_REVERB_DECAY_HFLIMIT_ = 0xD;

        // clang-format off
        struct AlApi
        {
            ALenum  (__cdecl* alGetError)();
            void    (__cdecl* alGenSources)(ALsizei, ALuint*);
            void    (__cdecl* alDeleteSources)(ALsizei, const ALuint*);
            void    (__cdecl* alGenBuffers)(ALsizei, ALuint*);
            void    (__cdecl* alDeleteBuffers)(ALsizei, const ALuint*);
            void    (__cdecl* alBufferData)(ALuint, ALenum, const void*, ALsizei, ALsizei);
            void    (__cdecl* alSourcei)(ALuint, ALenum, ALint);
            void    (__cdecl* alSourcef)(ALuint, ALenum, ALfloat);
            void    (__cdecl* alSource3f)(ALuint, ALenum, ALfloat, ALfloat, ALfloat);
            void    (__cdecl* alSource3i)(ALuint, ALenum, ALint, ALint, ALint);
            void    (__cdecl* alSourcePlay)(ALuint);
            void    (__cdecl* alSourcePlayv)(ALsizei, const ALuint*);
            void    (__cdecl* alSourcePause)(ALuint);
            void    (__cdecl* alSourceStop)(ALuint);
            void    (__cdecl* alGetSourcei)(ALuint, ALenum, ALint*);
            void    (__cdecl* alGetSourcef)(ALuint, ALenum, ALfloat*);
            void    (__cdecl* alSourceQueueBuffers)(ALuint, ALsizei, const ALuint*);
            void    (__cdecl* alSourceUnqueueBuffers)(ALuint, ALsizei, ALuint*);
            const char* (__cdecl* alGetString)(ALenum);
            void*   (__cdecl* alGetProcAddress)(const char*);
            ALCcontext* (__cdecl* alcGetCurrentContext)();
            ALCdevice*  (__cdecl* alcGetContextsDevice)(ALCcontext*);
            ALCdevice*  (__cdecl* alcOpenDevice)(const char*);
            ALCcontext* (__cdecl* alcCreateContext)(ALCdevice*, const ALint*);
            ALboolean (__cdecl* alcMakeContextCurrent)(ALCcontext*);
            void    (__cdecl* alcDestroyContext)(ALCcontext*);
            ALboolean (__cdecl* alcCloseDevice)(ALCdevice*);
            ALboolean (__cdecl* alcIsExtensionPresent)(ALCdevice*, const char*);
            const char* (__cdecl* alcGetString)(ALCdevice*, ALenum);
            void    (__cdecl* alcGetIntegerv)(ALCdevice*, ALenum, ALsizei, ALint*);
        };
        struct EfxApi
        {
            void (__cdecl* alGenEffects)(ALsizei, ALuint*);
            void (__cdecl* alDeleteEffects)(ALsizei, const ALuint*);
            void (__cdecl* alEffecti)(ALuint, ALenum, ALint);
            void (__cdecl* alEffectf)(ALuint, ALenum, ALfloat);
            void (__cdecl* alGenAuxiliaryEffectSlots)(ALsizei, ALuint*);
            void (__cdecl* alDeleteAuxiliaryEffectSlots)(ALsizei, const ALuint*);
            void (__cdecl* alAuxiliaryEffectSloti)(ALuint, ALenum, ALint);
            void (__cdecl* alAuxiliaryEffectSlotf)(ALuint, ALenum, ALfloat);
        };
        // clang-format on

        const int kStreamBuffers = 4;
        const int kStreamFrames = 16384;
        const int64_t kMaxMemoryFrames = 44100LL * 60 * 5; // 5 минут в памяти — предел для не-потокового клипа
        const int kDefaultMaxVoices = 24;

        struct Clip
        {
            int id = 0;
            std::string path;
            std::wstring wpath;
            bool stream = false;
            AudioDecode::Format fmt;
            double seconds = 0;
            std::vector<int16_t> pcm; // для не-потоковых, пока нет AL-буфера
            ALuint buf = 0, bufMono = 0;
            int bufRate = 0;
            bool ownedPcm = true;
        };

        struct Voice
        {
            int id = 0, clip = 0;
            ALuint src = 0;
            bool stream = false, monoize = false;
            PlayParams p;
            float fade = 1.0f, fadeTarget = 1.0f, fadeRate = 1000.0f;
            bool stopAfterFade = false;
            float userGain = 1.0f, userGainTarget = 1.0f, userGainRate = 1000.0f;
            bool paused = false, started = false;
            // потоковые
            std::unique_ptr<AudioDecode::Source> dec;
            ALuint bufs[kStreamBuffers] = {};
            std::deque<ALuint> queued;                   // порядок в очереди источника
            std::map<ALuint, int64_t> queuedFrames;      // сколько кадров в каждом буфере
            int64_t playedFrames = 0;                    // уже сыграно (отцепленные буферы)
            bool eof = false;
            std::vector<ALuint> freeBufs;
            // кэш значений в OpenAL (чтобы не слать лишнее)
            float alGain = -1, alPitch = -1, alX = 1e9f, alY = 1e9f, alZ = 1e9f;
            bool alReverb = false;
            float lastEffective = 0;
            float lastDist = 0;
            uint64_t serial = 0;
            int chans = 1, rate = 44100;
        };

        struct Efx
        {
            bool available = false;
            EfxApi api{};
            ALuint effect = 0, slot = 0;
            bool active = false;
            float wet = 0.5f;
            std::string preset;
        };

        std::mutex g_mu;
        DetachingThread g_thread; // статический: см. DetachingThread.h (выход из игры без std::terminate)
        std::atomic<bool> g_quit{ false };
        bool g_installed = false;

        HMODULE g_alMod = nullptr;
        AlApi g_al{};
        bool g_apiLoaded = false;
        ALCcontext* g_ctx = nullptr;
        ALCdevice* g_dev = nullptr;
        bool g_ready = false, g_ownCtx = false, g_ownDev = false;
        ULONGLONG g_startTick = 0;
        std::string g_device, g_vendor, g_renderer;
        std::string g_lastError;

        Efx g_efx;

        std::map<int, Clip> g_clips;
        std::map<int, Voice> g_voices;
        std::vector<ALuint> g_freeSources;
        int g_sourcesCreated = 0;
        int g_maxVoices = kDefaultMaxVoices;
        int g_nextClip = 1, g_nextVoice = 1;
        uint64_t g_serial = 0;
        uint64_t g_played = 0, g_stolen = 0, g_dropped = 0;
        std::vector<int> g_finished;

        float g_master = 1.0f;
        float g_busGain[BusCount];
        bool g_busMuted[BusCount];
        std::vector<AudioMath::Duck> g_ducks;
        AudioMath::Listener g_listener;
        ListenerConfig g_lcfg;
        bool g_listenerSet = false; // пока слушателя не задали, звуки «в мире» играют по центру без затухания
        float g_peak = 0;

        const char* const kBusNames[BusCount] = { "master", "music", "sfx", "ambient", "voice", "ui" };

        void SetError(const std::string& e) { g_lastError = e; }

        // Лишних ошибок OpenAL мы не создаём: ошибка в общем контексте могла бы дойти до кода игры.
        bool AlClean(const char* what)
        {
            ALenum e = g_al.alGetError();
            if (e == AL_NO_ERROR_)
                return true;
            LOG_DEV("[audio] OpenAL error 0x%X in %s", e, what);
            SetError(std::string("OpenAL error in ") + what);
            return false;
        }

        std::wstring Widen(const std::string& s)
        {
            if (s.empty())
                return {};
            int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring w(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
            return w;
        }

        // Папка игры — рядом с cossacks.exe.
        std::wstring GameDir()
        {
            wchar_t buf[MAX_PATH * 2] = {};
            GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
            std::wstring p = buf;
            size_t cut = p.find_last_of(L"\\/");
            return cut == std::wstring::npos ? L"." : p.substr(0, cut);
        }

        bool IsAbsolute(const std::wstring& p)
        {
            return p.size() >= 2 && (p[1] == L':' || (p[0] == L'\\' && p[1] == L'\\'));
        }

        // ---------- загрузка OpenAL ----------
        template <typename T>
        bool Fetch(T& fn, const char* name)
        {
            fn = reinterpret_cast<T>(GetProcAddress(g_alMod, name));
            return fn != nullptr;
        }

        bool LoadApi(HMODULE mod)
        {
            g_alMod = mod;
            bool ok = true;
#define F(n) ok &= Fetch(g_al.n, #n)
            F(alGetError); F(alGenSources); F(alDeleteSources); F(alGenBuffers); F(alDeleteBuffers);
            F(alBufferData); F(alSourcei); F(alSourcef); F(alSource3f); F(alSourcePlay); F(alSourcePause);
            F(alSourceStop); F(alGetSourcei); F(alGetSourcef); F(alSourceQueueBuffers); F(alSourceUnqueueBuffers);
            F(alGetString); F(alGetProcAddress); F(alcGetCurrentContext); F(alcGetContextsDevice);
            F(alcOpenDevice); F(alcCreateContext); F(alcMakeContextCurrent); F(alcDestroyContext);
            F(alcCloseDevice); F(alcIsExtensionPresent); F(alcGetString); F(alcGetIntegerv);
#undef F
            // alSourcePlayv нужен для синхронного старта слоёв; без него стартуем по одному.
            g_al.alSourcePlayv = reinterpret_cast<decltype(g_al.alSourcePlayv)>(GetProcAddress(mod, "alSourcePlayv"));
            // alSource3i есть не во всех старых реализациях — нужен только для реверберации.
            g_al.alSource3i = reinterpret_cast<decltype(g_al.alSource3i)>(GetProcAddress(mod, "alSource3i"));
            g_apiLoaded = ok;
            return ok;
        }

        void InitEfx()
        {
            g_efx = Efx{};
            if (!g_dev || !g_al.alSource3i || !g_al.alcIsExtensionPresent(g_dev, "ALC_EXT_EFX"))
                return;
            ALint sends = 0;
            g_al.alcGetIntegerv(g_dev, ALC_MAX_AUXILIARY_SENDS_, 1, &sends);
            if (sends < 1)
                return;
            EfxApi& e = g_efx.api;
            bool ok = true;
#define F(n) e.n = reinterpret_cast<decltype(e.n)>(g_al.alGetProcAddress(#n)); ok &= e.n != nullptr
            F(alGenEffects); F(alDeleteEffects); F(alEffecti); F(alEffectf); F(alGenAuxiliaryEffectSlots);
            F(alDeleteAuxiliaryEffectSlots); F(alAuxiliaryEffectSloti); F(alAuxiliaryEffectSlotf);
#undef F
            g_al.alGetError();
            g_efx.available = ok;
        }

        void ReadDeviceInfo()
        {
            const char* s = g_dev ? g_al.alcGetString(g_dev, ALC_DEVICE_SPECIFIER_) : nullptr;
            g_device = s ? s : "";
            s = g_al.alGetString(AL_VENDOR_);
            g_vendor = s ? s : "";
            s = g_al.alGetString(AL_RENDERER_);
            g_renderer = s ? s : "";
        }

        // ---------- освобождение ----------
        // lost = true: контекст уже уничтожен игрой — OpenAL-объекты не трогаем, только забываем.
        void ReleaseAl(bool lost)
        {
            for (auto& [id, v] : g_voices)
            {
                if (!lost && v.src)
                {
                    g_al.alSourceStop(v.src);
                    ALint q = 0;
                    g_al.alGetSourcei(v.src, AL_BUFFERS_QUEUED_, &q);
                    while (q-- > 0)
                    {
                        ALuint b = 0;
                        g_al.alSourceUnqueueBuffers(v.src, 1, &b);
                    }
                    g_al.alSourcei(v.src, AL_BUFFER_, 0);
                    g_al.alDeleteSources(1, &v.src);
                    if (v.stream)
                        for (int i = 0; i < kStreamBuffers; ++i)
                            if (v.bufs[i])
                                g_al.alDeleteBuffers(1, &v.bufs[i]);
                }
                g_finished.push_back(id);
            }
            g_voices.clear();
            if (!lost)
            {
                for (ALuint s : g_freeSources)
                    g_al.alDeleteSources(1, &s);
                for (auto& [id, c] : g_clips)
                {
                    if (c.buf)
                        g_al.alDeleteBuffers(1, &c.buf);
                    if (c.bufMono)
                        g_al.alDeleteBuffers(1, &c.bufMono);
                }
                if (g_efx.available && g_efx.active)
                {
                    g_efx.api.alDeleteAuxiliaryEffectSlots(1, &g_efx.slot);
                    g_efx.api.alDeleteEffects(1, &g_efx.effect);
                }
                g_al.alGetError();
            }
            g_freeSources.clear();
            g_sourcesCreated = 0;
            for (auto& [id, c] : g_clips)
            {
                c.buf = 0;
                c.bufMono = 0;
            }
            g_efx.active = false;
            g_efx.slot = g_efx.effect = 0;
        }

        // ---------- вспомогательное ----------
        float BusEffective(int bus)
        {
            if (bus < 0 || bus >= BusCount)
                bus = BusSfx;
            float g = g_master * g_busGain[bus];
            if (g_busMuted[bus] || g_busMuted[BusMaster])
                return 0.0f;
            for (const AudioMath::Duck& d : g_ducks)
                if (d.target == bus)
                    g *= d.current;
            return g;
        }

        bool VoiceAudible(const Voice& v) { return !v.paused && v.started && v.lastEffective > 0.02f; }

        ALuint GetBuffer(Clip& c, bool mono)
        {
            ALuint& buf = mono ? c.bufMono : c.buf;
            if (buf)
                return buf;
            if (c.pcm.empty())
                return 0;
            const std::vector<int16_t>* data = &c.pcm;
            std::vector<int16_t> monoPcm;
            int ch = c.fmt.channels;
            if (mono && ch == 2)
            {
                monoPcm.resize(c.pcm.size() / 2);
                for (size_t i = 0; i < monoPcm.size(); ++i)
                    monoPcm[i] = static_cast<int16_t>((static_cast<int>(c.pcm[i * 2]) + c.pcm[i * 2 + 1]) / 2);
                data = &monoPcm;
                ch = 1;
            }
            g_al.alGenBuffers(1, &buf);
            if (!AlClean("alGenBuffers"))
            {
                buf = 0;
                return 0;
            }
            g_al.alBufferData(buf, ch == 2 ? AL_FORMAT_STEREO16_ : AL_FORMAT_MONO16_, data->data(),
                              static_cast<ALsizei>(data->size() * sizeof(int16_t)), c.fmt.sampleRate);
            if (!AlClean("alBufferData"))
            {
                g_al.alDeleteBuffers(1, &buf);
                g_al.alGetError();
                buf = 0;
                return 0;
            }
            return buf;
        }

        // Источник для нового голоса: из пула, новый или вытесненный у менее важного голоса.
        ALuint AcquireSource(int priority, float newEffective)
        {
            if (!g_freeSources.empty())
            {
                ALuint s = g_freeSources.back();
                g_freeSources.pop_back();
                return s;
            }
            if (g_sourcesCreated < g_maxVoices)
            {
                ALuint s = 0;
                g_al.alGenSources(1, &s);
                if (AlClean("alGenSources") && s)
                {
                    ++g_sourcesCreated;
                    return s;
                }
                // Источников у драйвера не хватило (игра держит свои): дальше довольствуемся тем, что есть.
                g_maxVoices = std::max(1, g_sourcesCreated);
            }
            // Вытесняем: берём голос с наименьшим приоритетом, среди равных — самый тихий, потом старый.
            Voice* victim = nullptr;
            for (auto& [id, v] : g_voices)
            {
                if (v.p.priority > priority)
                    continue;
                if (!victim || v.p.priority < victim->p.priority ||
                    (v.p.priority == victim->p.priority &&
                     (v.lastEffective < victim->lastEffective - 0.001f ||
                      (std::abs(v.lastEffective - victim->lastEffective) <= 0.001f && v.serial < victim->serial))))
                    victim = &v;
            }
            if (!victim || (victim->p.priority == priority && victim->lastEffective > newEffective + 0.05f))
                return 0;
            ALuint s = victim->src;
            // Освобождаем голос без повторного пула (источник отдаём сразу).
            int vid = victim->id;
            Voice& vv = *victim;
            g_al.alSourceStop(s);
            if (vv.stream)
            {
                ALint q = 0;
                g_al.alGetSourcei(s, AL_BUFFERS_QUEUED_, &q);
                while (q-- > 0)
                {
                    ALuint b = 0;
                    g_al.alSourceUnqueueBuffers(s, 1, &b);
                }
                for (int i = 0; i < kStreamBuffers; ++i)
                    if (vv.bufs[i])
                        g_al.alDeleteBuffers(1, &vv.bufs[i]);
            }
            g_al.alSourcei(s, AL_BUFFER_, 0);
            g_al.alGetError();
            g_finished.push_back(vid);
            g_voices.erase(vid);
            ++g_stolen;
            return s;
        }

        // Освобождает голос и возвращает итератор на следующий.
        std::map<int, Voice>::iterator ReleaseVoice(std::map<int, Voice>::iterator it, bool recycleSource)
        {
            Voice& v = it->second;
            if (v.src)
            {
                g_al.alSourceStop(v.src);
                if (v.stream)
                {
                    ALint q = 0;
                    g_al.alGetSourcei(v.src, AL_BUFFERS_QUEUED_, &q);
                    while (q-- > 0)
                    {
                        ALuint b = 0;
                        g_al.alSourceUnqueueBuffers(v.src, 1, &b);
                    }
                    for (int i = 0; i < kStreamBuffers; ++i)
                        if (v.bufs[i])
                            g_al.alDeleteBuffers(1, &v.bufs[i]);
                }
                g_al.alSourcei(v.src, AL_BUFFER_, 0);
                if (g_efx.available && g_efx.active && v.alReverb)
                    g_al.alSource3i(v.src, AL_AUXILIARY_SEND_FILTER_, 0, 0, 0);
                g_al.alGetError();
                if (recycleSource)
                    g_freeSources.push_back(v.src);
            }
            g_finished.push_back(it->first);
            return g_voices.erase(it);
        }

        // Заполняет один потоковый буфер из декодера. false — данных больше нет (eof).
        bool FillBuffer(Voice& v, ALuint buf)
        {
            static thread_local std::vector<int16_t> chunk;
            static thread_local std::vector<int16_t> monoChunk;
            const int ch = v.chans;
            chunk.resize(static_cast<size_t>(kStreamFrames) * ch);
            int64_t got = 0;
            bool justRewound = false;
            while (got < kStreamFrames)
            {
                int64_t n = v.dec->Read(chunk.data() + got * ch, kStreamFrames - got);
                if (n > 0)
                {
                    got += n;
                    justRewound = false;
                    continue;
                }
                // конец потока: по кругу или всё
                if (v.p.loop && !justRewound && v.dec->Rewind())
                {
                    justRewound = true; // если и после перемотки пусто — файл пуст, не крутимся вечно
                    continue;
                }
                v.eof = true;
                break;
            }
            if (got <= 0)
                return false;
            const int16_t* data = chunk.data();
            int outCh = ch;
            if (v.monoize && ch == 2)
            {
                monoChunk.resize(static_cast<size_t>(got));
                for (int64_t i = 0; i < got; ++i)
                    monoChunk[static_cast<size_t>(i)] = static_cast<int16_t>((static_cast<int>(chunk[static_cast<size_t>(i) * 2]) + chunk[static_cast<size_t>(i) * 2 + 1]) / 2);
                data = monoChunk.data();
                outCh = 1;
            }
            g_al.alBufferData(buf, outCh == 2 ? AL_FORMAT_STEREO16_ : AL_FORMAT_MONO16_, data,
                              static_cast<ALsizei>(got * outCh * sizeof(int16_t)), v.rate);
            if (!AlClean("stream alBufferData"))
                return false;
            g_al.alSourceQueueBuffers(v.src, 1, &buf);
            if (!AlClean("alSourceQueueBuffers"))
                return false;
            v.queued.push_back(buf);
            v.queuedFrames[buf] = got;
            return true;
        }

        void ApplyPosition(Voice& v, bool force)
        {
            float px = 0, py = 0, pz = -1;
            if (v.p.spatial && g_listenerSet)
            {
                AudioMath::Spatial s = AudioMath::ToListenerSpace(g_listener, v.p.x, v.p.y, v.p.z, v.p.minDist);
                px = s.px; py = s.py; pz = s.pz;
                v.lastDist = s.dist;
            }
            else if (v.p.pan != 0.0f)
            {
                float pan = AudioMath::Clamp(v.p.pan, -1.0f, 1.0f);
                px = pan;
                pz = -std::sqrt(std::max(0.0f, 1.0f - pan * pan));
                v.lastDist = 0;
            }
            else
                v.lastDist = 0;
            if (force || std::abs(px - v.alX) > 0.002f || std::abs(py - v.alY) > 0.002f || std::abs(pz - v.alZ) > 0.002f)
            {
                g_al.alSource3f(v.src, AL_POSITION_, px, py, pz);
                v.alX = px; v.alY = py; v.alZ = pz;
            }
        }

        // Итоговая громкость голоса. Расстояние берётся из последнего ApplyPosition.
        float ComputeEffective(const Voice& v)
        {
            float g = v.p.gain * v.userGain * v.fade * BusEffective(v.p.bus);
            if (v.p.spatial)
                g *= AudioMath::DistanceGain(v.lastDist, v.p.minDist, v.p.maxDist, v.p.rolloff);
            return g;
        }

        void ApplyReverb(Voice& v)
        {
            if (!g_efx.available || !g_efx.active)
                return;
            bool want = v.p.reverb > 0.01f;
            if (want != v.alReverb)
            {
                g_al.alSource3i(v.src, AL_AUXILIARY_SEND_FILTER_, want ? static_cast<ALint>(g_efx.slot) : 0, 0, 0);
                g_al.alGetError();
                v.alReverb = want;
            }
        }

        void ApplyGain(Voice& v, bool force)
        {
            ApplyPosition(v, force);
            float eff = ComputeEffective(v);
            v.lastEffective = eff;
            float g = AudioMath::Clamp(eff, 0.0f, 1.0f);
            if (force || std::abs(g - v.alGain) > 0.0015f)
            {
                g_al.alSourcef(v.src, AL_GAIN_, g);
                v.alGain = g;
            }
            float pitch = AudioMath::Clamp(v.p.pitch, 0.1f, 4.0f);
            if (force || std::abs(pitch - v.alPitch) > 0.001f)
            {
                g_al.alSourcef(v.src, AL_PITCH_, pitch);
                v.alPitch = pitch;
            }
            ApplyReverb(v);
        }

        // ---------- установка контекста ----------
        void TryFallbackContext()
        {
            // У игры своего контекста OpenAL нет (обычно значит: звук выключен/нет устройства), а мод
            // просит звук — создаём свой. Только после долгого ожидания: игра создаёт свой при старте.
            if (!g_alMod)
            {
                std::wstring p = GameDir() + L"\\openal32.dll";
                HMODULE m = LoadLibraryW(p.c_str());
                if (!m || !LoadApi(m))
                    return;
            }
            ALCdevice* dev = g_al.alcOpenDevice(nullptr);
            if (!dev)
                return;
            ALCcontext* ctx = g_al.alcCreateContext(dev, nullptr);
            if (!ctx)
            {
                g_al.alcCloseDevice(dev);
                return;
            }
            g_al.alcMakeContextCurrent(ctx);
            g_ctx = ctx;
            g_dev = dev;
            g_ownCtx = g_ownDev = true;
            ReadDeviceInfo();
            InitEfx();
            g_ready = true;
            LOG_INFO("[audio] own OpenAL context created (game has none)");
        }

        void Poll()
        {
            if (!g_apiLoaded)
            {
                HMODULE m = GetModuleHandleW(L"openal32.dll");
                if (!m || !LoadApi(m))
                    return; // игра ещё не загрузила OpenAL; свой контекст — только по запросу Play (TryFallbackContext)
            }
            ALCcontext* cur = g_al.alcGetCurrentContext();
            if (g_ready && !g_ownCtx && cur != g_ctx)
            {
                // Игра сменила или уничтожила контекст (смена устройства, перезапуск звука).
                LOG_INFO("[audio] game OpenAL context changed — dropping our voices");
                ReleaseAl(true);
                g_ready = false;
                g_ctx = nullptr;
                g_dev = nullptr;
            }
            if (!g_ready && cur)
            {
                g_ctx = cur;
                g_dev = g_al.alcGetContextsDevice(cur);
                g_ownCtx = false;
                g_al.alGetError();
                ReadDeviceInfo();
                InitEfx();
                g_ready = true;
                LOG_INFO("[audio] attached to the game's OpenAL context (%s)", g_device.c_str());
            }
        }

        // ---------- такт аудио-потока ----------
        void Tick(float dt)
        {
            Poll();
            if (!g_ready)
                return;

            // ducking
            for (AudioMath::Duck& d : g_ducks)
            {
                bool active = false;
                for (const auto& [id, v] : g_voices)
                    if (v.p.bus == d.trigger && VoiceAudible(v))
                    {
                        active = true;
                        break;
                    }
                d.Update(active, dt);
            }

            float peak = 0;
            for (auto it = g_voices.begin(); it != g_voices.end();)
            {
                Voice& v = it->second;
                // плавные громкости
                v.fade = AudioMath::Slew(v.fade, v.fadeTarget, v.fadeRate, v.fadeRate, dt);
                v.userGain = AudioMath::Slew(v.userGain, v.userGainTarget, v.userGainRate, v.userGainRate, dt);
                if (v.stopAfterFade && v.fade <= 0.0005f)
                {
                    it = ReleaseVoice(it, true);
                    continue;
                }
                ApplyGain(v, false);
                peak += std::min(1.0f, v.lastEffective);

                if (v.stream)
                {
                    ALint processed = 0;
                    g_al.alGetSourcei(v.src, AL_BUFFERS_PROCESSED_, &processed);
                    while (processed-- > 0)
                    {
                        ALuint b = 0;
                        g_al.alSourceUnqueueBuffers(v.src, 1, &b);
                        if (!b)
                            break;
                        auto q = std::find(v.queued.begin(), v.queued.end(), b);
                        if (q != v.queued.end())
                            v.queued.erase(q);
                        v.playedFrames += v.queuedFrames[b];
                        v.queuedFrames.erase(b);
                        if (!v.eof)
                        {
                            if (!FillBuffer(v, b))
                                v.freeBufs.push_back(b);
                        }
                        else
                            v.freeBufs.push_back(b);
                    }
                    ALint state = 0;
                    g_al.alGetSourcei(v.src, AL_SOURCE_STATE_, &state);
                    if (v.queued.empty() && v.eof)
                    {
                        it = ReleaseVoice(it, true);
                        continue;
                    }
                    if (!v.paused && v.started && state != AL_PLAYING_ && !v.queued.empty())
                    {
                        g_al.alSourcePlay(v.src); // недогруз: источник встал — продолжаем
                        g_al.alGetError();
                    }
                }
                else
                {
                    ALint state = 0;
                    g_al.alGetSourcei(v.src, AL_SOURCE_STATE_, &state);
                    if (v.started && !v.paused && state == AL_STOPPED_)
                    {
                        it = ReleaseVoice(it, true);
                        continue;
                    }
                }
                ++it;
            }
            g_peak = peak;
        }

        // Драйверный сбой (SEH) гасим здесь: __try нельзя в функциях с деструкторами.
        bool SafeTick(float dt)
        {
            __try
            {
                Tick(dt);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void ThreadMain()
        {
            LARGE_INTEGER freq{}, last{}, now{};
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&last);
            while (!g_quit.load())
            {
                QueryPerformanceCounter(&now);
                float dt = static_cast<float>(static_cast<double>(now.QuadPart - last.QuadPart) / freq.QuadPart);
                last = now;
                dt = AudioMath::Clamp(dt, 0.0f, 0.25f);
                {
                    std::lock_guard<std::mutex> lock(g_mu);
                    if (!SafeTick(dt))
                    {
                        // Сбой в драйвере не должен ронять игру: звук считаем неготовым и пробуем заново.
                        g_ready = false;
                        g_ctx = nullptr;
                        g_voices.clear();
                        g_freeSources.clear();
                        g_sourcesCreated = 0;
                        for (auto& [id, c] : g_clips)
                            c.buf = c.bufMono = 0;
                    }
                }
                Sleep(g_ready ? 8 : 200);
            }
        }
    }

    // =====================================================================
    // Публичное API
    // =====================================================================

    const char* BusName(int bus) { return bus >= 0 && bus < BusCount ? kBusNames[bus] : "?"; }

    int BusFromName(const std::string& name)
    {
        for (int i = 0; i < BusCount; ++i)
            if (name == kBusNames[i])
                return i;
        return -1;
    }

    void Install()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_installed)
            return;
        g_installed = true;
        g_quit = false;
        for (int i = 0; i < BusCount; ++i)
        {
            g_busGain[i] = 1.0f;
            g_busMuted[i] = false;
        }
        g_startTick = GetTickCount64();
        g_thread = DetachingThread(ThreadMain);
    }

    void Shutdown()
    {
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (!g_installed)
                return;
        }
        g_quit = true;
        if (g_thread.joinable())
            g_thread.join();
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_ready && g_apiLoaded)
        {
            ALCcontext* cur = g_al.alcGetCurrentContext();
            bool lost = !g_ownCtx && cur != g_ctx; // чужой контекст уже ушёл — не трогаем
            ReleaseAl(lost);
            if (g_ownCtx)
            {
                g_al.alcMakeContextCurrent(nullptr);
                g_al.alcDestroyContext(g_ctx);
                if (g_ownDev && g_dev)
                    g_al.alcCloseDevice(g_dev);
            }
        }
        g_clips.clear();
        g_voices.clear();
        g_ducks.clear();
        g_finished.clear();
        g_ready = false;
        g_apiLoaded = false;
        g_installed = false;
    }

    bool Ready()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return g_ready;
    }

    int Load(const std::string& path, bool stream, std::string* error)
    {
        std::wstring w = Widen(path);
        if (!IsAbsolute(w))
            w = GameDir() + L"\\" + w;
        for (wchar_t& c : w)
            if (c == L'/')
                c = L'\\';

        std::lock_guard<std::mutex> lock(g_mu);
        // тот же файл и режим — тот же клип
        for (const auto& [id, c] : g_clips)
            if (c.wpath == w && c.stream == stream)
                return id;

        std::string err;
        auto src = AudioDecode::Open(w, &err);
        if (!src)
        {
            if (error)
                *error = err;
            return 0;
        }
        Clip c;
        c.id = g_nextClip;
        c.path = path;
        c.wpath = w;
        c.stream = stream;
        c.fmt = src->Info();
        if (!stream)
        {
            if (!AudioDecode::DecodeAll(*src, c.pcm, kMaxMemoryFrames, &err))
            {
                if (error)
                    *error = err;
                return 0;
            }
            c.fmt.totalFrames = static_cast<int64_t>(c.pcm.size() / std::max(1, c.fmt.channels));
        }
        else
        {
            c.fmt.totalFrames = src->FrameCount();
        }
        c.seconds = (c.fmt.totalFrames > 0 && c.fmt.sampleRate > 0)
                        ? static_cast<double>(c.fmt.totalFrames) / c.fmt.sampleRate : 0.0;
        ++g_nextClip;
        g_clips[c.id] = std::move(c);
        return g_nextClip - 1;
    }

    int AddPcm(std::vector<int16_t>&& pcm, int channels, int sampleRate, const std::string& label)
    {
        if (pcm.empty() || channels < 1 || channels > 2 || sampleRate < 1000)
            return 0;
        std::lock_guard<std::mutex> lock(g_mu);
        Clip c;
        c.id = g_nextClip;
        c.path = "synth:" + label;
        c.fmt.channels = channels;
        c.fmt.sampleRate = sampleRate;
        c.fmt.totalFrames = static_cast<int64_t>(pcm.size() / channels);
        c.seconds = static_cast<double>(c.fmt.totalFrames) / sampleRate;
        c.pcm = std::move(pcm);
        g_clips[c.id] = std::move(c);
        return g_nextClip++;
    }

    void Unload(int clip)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_clips.find(clip);
        if (it == g_clips.end())
            return;
        for (auto v = g_voices.begin(); v != g_voices.end();)
        {
            if (v->second.clip == clip)
            {
                auto cur = v++;
                if (g_ready)
                    ReleaseVoice(cur, true);
                else
                    g_voices.erase(cur);
            }
            else
                ++v;
        }
        if (g_ready)
        {
            if (it->second.buf)
                g_al.alDeleteBuffers(1, &it->second.buf);
            if (it->second.bufMono)
                g_al.alDeleteBuffers(1, &it->second.bufMono);
            g_al.alGetError();
        }
        g_clips.erase(it);
    }

    ClipInfo Info(int clip)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        ClipInfo r;
        auto it = g_clips.find(clip);
        if (it == g_clips.end())
            return r;
        r.valid = true;
        r.channels = it->second.fmt.channels;
        r.sampleRate = it->second.fmt.sampleRate;
        r.seconds = it->second.seconds;
        r.stream = it->second.stream;
        r.path = it->second.path;
        return r;
    }

    // Создаёт голос; startNow = false — источник готов, но не запущен (его запустит PlayGroup).
    static int PlayLocked(int clipId, const PlayParams& pIn, bool startNow)
    {
        if (!g_ready)
        {
            // Игра ещё не создала контекст (или звука нет). После долгого ожидания пробуем свой.
            if (GetTickCount64() - g_startTick > 90000)
                TryFallbackContext();
            if (!g_ready)
            {
                SetError("audio is not ready (the game has no OpenAL context yet)");
                ++g_dropped;
                return 0;
            }
        }
        auto cit = g_clips.find(clipId);
        if (cit == g_clips.end())
        {
            SetError("unknown clip");
            return 0;
        }
        Clip& clip = cit->second;
        PlayParams p = pIn;
        p.bus = (p.bus < 0 || p.bus >= BusCount) ? BusSfx : p.bus;
        p.gain = AudioMath::Clamp(p.gain, 0.0f, 8.0f);
        p.priority = std::max(0, std::min(100, p.priority));

        Voice v;
        v.id = g_nextVoice;
        v.clip = clipId;
        v.p = p;
        v.stream = clip.stream;
        v.serial = ++g_serial;
        v.chans = clip.fmt.channels;
        v.rate = clip.fmt.sampleRate;
        v.monoize = (p.spatial || p.pan != 0.0f) && clip.fmt.channels == 2;
        v.paused = p.paused;
        v.fade = p.fadeIn > 0.0f ? 0.0f : 1.0f;
        v.fadeTarget = 1.0f;
        v.fadeRate = AudioMath::RateFromTime(p.fadeIn);

        // Слишком далёкий короткий звук не играем вообще: дешевле, чем занимать источник.
        if (p.spatial && !p.loop && g_listenerSet)
        {
            AudioMath::Spatial s = AudioMath::ToListenerSpace(g_listener, p.x, p.y, p.z, p.minDist);
            v.lastDist = s.dist;
            float e = p.gain * BusEffective(p.bus) * AudioMath::DistanceGain(s.dist, p.minDist, p.maxDist, p.rolloff);
            if (e < 0.003f)
            {
                ++g_dropped;
                return 0;
            }
        }

        v.src = AcquireSource(p.priority, p.gain * BusEffective(p.bus));
        if (!v.src)
        {
            SetError("no free voice");
            ++g_dropped;
            return 0;
        }
        // источник из пула мог остаться со старыми свойствами — задаём всё, что мы меняем
        g_al.alSourcei(v.src, AL_SOURCE_RELATIVE_, AL_TRUE_);
        g_al.alSourcef(v.src, AL_ROLLOFF_FACTOR_, 0.0f);
        g_al.alSourcef(v.src, AL_REFERENCE_DISTANCE_, 1.0f);
        g_al.alSourcef(v.src, AL_MIN_GAIN_, 0.0f);
        g_al.alSourcef(v.src, AL_MAX_GAIN_, 1.0f);
        g_al.alSourcef(v.src, AL_CONE_INNER_ANGLE_, 360.0f);
        g_al.alSourcef(v.src, AL_CONE_OUTER_ANGLE_, 360.0f);
        g_al.alSourcef(v.src, AL_CONE_OUTER_GAIN_, 0.0f);
        g_al.alSource3f(v.src, AL_POSITION_, 0.0f, 0.0f, -1.0f);
        g_al.alSourcei(v.src, AL_LOOPING_, AL_FALSE_);

        bool ok = true;
        if (!v.stream)
        {
            ALuint buf = GetBuffer(clip, v.monoize);
            if (!buf)
            {
                SetError("could not create an OpenAL buffer");
                g_freeSources.push_back(v.src);
                return 0;
            }
            g_al.alSourcei(v.src, AL_BUFFER_, static_cast<ALint>(buf));
            g_al.alSourcei(v.src, AL_LOOPING_, p.loop ? AL_TRUE_ : AL_FALSE_);
            if (p.offset > 0.0f)
                g_al.alSourcef(v.src, AL_SEC_OFFSET_, p.offset);
            ok = AlClean("play setup");
        }
        else
        {
            std::string err;
            v.dec = AudioDecode::Open(clip.wpath, &err);
            if (!v.dec)
            {
                SetError("cannot reopen stream: " + err);
                g_freeSources.push_back(v.src);
                return 0;
            }
            if (p.offset > 0.0f)
                v.dec->Seek(static_cast<int64_t>(p.offset * v.rate));
            g_al.alGenBuffers(kStreamBuffers, v.bufs);
            if (!AlClean("stream alGenBuffers"))
            {
                for (ALuint& b : v.bufs)
                    b = 0;
                g_freeSources.push_back(v.src);
                return 0;
            }
            for (int i = 0; i < kStreamBuffers; ++i)
                if (!FillBuffer(v, v.bufs[i]))
                    v.freeBufs.push_back(v.bufs[i]);
            ok = !v.queued.empty();
        }
        if (!ok)
        {
            g_al.alSourceStop(v.src);
            g_al.alSourcei(v.src, AL_BUFFER_, 0);
            g_al.alGetError();
            g_freeSources.push_back(v.src);
            if (v.stream)
                for (ALuint b : v.bufs)
                    if (b)
                        g_al.alDeleteBuffers(1, &b);
            ++g_dropped;
            return 0;
        }

        ApplyGain(v, true);
        if (startNow)
        {
            if (!v.paused)
                g_al.alSourcePlay(v.src);
            v.started = true;
            AlClean("alSourcePlay");
        }
        ++g_nextVoice;
        ++g_played;
        int id = v.id;
        g_voices[id] = std::move(v);
        return id;
    }

    int Play(int clipId, const PlayParams& p)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return PlayLocked(clipId, p, true);
    }

    std::vector<int> PlayGroup(const std::vector<GroupItem>& items)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        std::vector<int> ids;
        std::vector<ALuint> sources;
        for (const GroupItem& it : items)
        {
            int id = PlayLocked(it.clip, it.params, false);
            ids.push_back(id);
            if (id)
            {
                Voice& v = g_voices[id];
                if (!v.paused)
                    sources.push_back(v.src);
            }
        }
        if (!sources.empty())
        {
            if (g_al.alSourcePlayv)
                g_al.alSourcePlayv(static_cast<ALsizei>(sources.size()), sources.data());
            else
                for (ALuint s : sources)
                    g_al.alSourcePlay(s);
            AlClean("alSourcePlayv");
        }
        for (int id : ids)
            if (id)
                g_voices[id].started = true;
        return ids;
    }

    void Stop(int voice, float fadeOut)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_voices.find(voice);
        if (it == g_voices.end() || !g_ready)
            return;
        if (fadeOut > 0.005f)
        {
            it->second.fadeTarget = 0.0f;
            it->second.fadeRate = AudioMath::RateFromTime(fadeOut);
            it->second.stopAfterFade = true;
        }
        else
            ReleaseVoice(it, true);
    }

    void StopAll(int bus, float fadeOut)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (!g_ready)
            return;
        for (auto it = g_voices.begin(); it != g_voices.end();)
        {
            if (bus >= 0 && it->second.p.bus != bus)
            {
                ++it;
                continue;
            }
            if (fadeOut > 0.005f)
            {
                it->second.fadeTarget = 0.0f;
                it->second.fadeRate = AudioMath::RateFromTime(fadeOut);
                it->second.stopAfterFade = true;
                ++it;
            }
            else
            {
                auto cur = it++;
                ReleaseVoice(cur, true);
            }
        }
    }

    void Pause(int voice, bool paused, float)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_voices.find(voice);
        if (it == g_voices.end() || !g_ready)
            return;
        Voice& v = it->second;
        if (v.paused == paused)
            return;
        v.paused = paused;
        if (paused)
            g_al.alSourcePause(v.src);
        else
            g_al.alSourcePlay(v.src);
        g_al.alGetError();
    }

    bool Alive(int voice)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return g_voices.count(voice) != 0;
    }

    bool Update(int voice, const VoiceUpdate& u)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_voices.find(voice);
        if (it == g_voices.end())
            return false;
        Voice& v = it->second;
        if (u.hasGain)
        {
            const float old = v.p.gain;
            v.p.gain = AudioMath::Clamp(u.gain, 0.0f, 8.0f);
            if (u.gainTime > 0.005f)
            {
                // плавно: текущая громкость переезжает в userGain, p.gain = 1, и userGain едет к цели
                float cur = old * v.userGain, target = v.p.gain;
                v.p.gain = 1.0f;
                v.userGain = cur;
                v.userGainTarget = target;
                v.userGainRate = std::abs(target - cur) / u.gainTime;
            }
            else
            {
                v.userGain = v.userGainTarget = 1.0f;
            }
        }
        if (u.hasPitch)
            v.p.pitch = u.pitch;
        if (u.hasPos)
        {
            v.p.x = u.x; v.p.y = u.y; v.p.z = u.z;
        }
        if (u.hasDist) // отрицательное — «не менять»
        {
            if (u.minDist >= 0) v.p.minDist = u.minDist;
            if (u.maxDist >= 0) v.p.maxDist = u.maxDist;
            if (u.rolloff >= 0) v.p.rolloff = u.rolloff;
        }
        if (u.hasPan)
            v.p.pan = u.pan;
        if (u.hasReverb)
            v.p.reverb = u.reverb;
        if (u.hasLoop)
        {
            v.p.loop = u.loop;
            if (!v.stream && g_ready)
                g_al.alSourcei(v.src, AL_LOOPING_, u.loop ? AL_TRUE_ : AL_FALSE_);
        }
        return true;
    }

    bool Seek(int voice, double seconds)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_voices.find(voice);
        if (it == g_voices.end() || !g_ready)
            return false;
        Voice& v = it->second;
        if (!v.stream)
        {
            g_al.alSourcef(v.src, AL_SEC_OFFSET_, static_cast<float>(seconds));
            return AlClean("seek");
        }
        // потоковый: перематываем декодер и пересобираем очередь
        g_al.alSourceStop(v.src);
        ALint q = 0;
        g_al.alGetSourcei(v.src, AL_BUFFERS_QUEUED_, &q);
        while (q-- > 0)
        {
            ALuint b = 0;
            g_al.alSourceUnqueueBuffers(v.src, 1, &b);
            if (b)
                v.freeBufs.push_back(b);
        }
        v.queued.clear();
        v.queuedFrames.clear();
        v.freeBufs.clear();
        for (ALuint b : v.bufs)
            v.freeBufs.push_back(b);
        v.eof = false;
        int64_t frame = static_cast<int64_t>(seconds * v.rate);
        if (!v.dec->Seek(frame))
            v.dec->Rewind();
        v.playedFrames = frame;
        std::vector<ALuint> bufs = v.freeBufs;
        v.freeBufs.clear();
        for (ALuint b : bufs)
            if (!FillBuffer(v, b))
                v.freeBufs.push_back(b);
        if (!v.paused)
            g_al.alSourcePlay(v.src);
        return AlClean("seek stream");
    }

    static VoiceInfo MakeInfo(const Voice& v)
    {
        VoiceInfo i;
        i.id = v.id;
        i.clip = v.clip;
        i.bus = v.p.bus;
        i.playing = v.started && !v.paused;
        i.paused = v.paused;
        i.loop = v.p.loop;
        i.spatial = v.p.spatial;
        i.stream = v.stream;
        i.fadingOut = v.stopAfterFade;
        i.gain = v.p.gain * v.userGain;
        i.effective = v.lastEffective;
        i.pitch = v.p.pitch;
        i.x = v.p.x; i.y = v.p.y; i.z = v.p.z;
        i.dist = v.lastDist;
        auto c = g_clips.find(v.clip);
        if (c != g_clips.end())
            i.path = c->second.path;
        // позиция воспроизведения
        if (g_ready && v.src)
        {
            if (v.stream)
            {
                ALint off = 0;
                g_al.alGetSourcei(v.src, AL_SAMPLE_OFFSET_, &off);
                i.time = static_cast<double>(v.playedFrames + off) / std::max(1, v.rate);
                if (c != g_clips.end() && c->second.seconds > 0 && v.p.loop)
                    i.time = std::fmod(i.time, c->second.seconds);
            }
            else
            {
                ALfloat s = 0;
                g_al.alGetSourcef(v.src, AL_SEC_OFFSET_, &s);
                i.time = s;
            }
        }
        return i;
    }

    VoiceInfo Query(int voice)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_voices.find(voice);
        return it == g_voices.end() ? VoiceInfo{} : MakeInfo(it->second);
    }

    std::vector<VoiceInfo> Voices()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        std::vector<VoiceInfo> out;
        for (const auto& [id, v] : g_voices)
            out.push_back(MakeInfo(v));
        return out;
    }

    std::vector<int> TakeFinished()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        std::vector<int> r;
        r.swap(g_finished);
        return r;
    }

    void SetBus(int bus, float gain, int muted)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (bus < 0 || bus >= BusCount)
            return;
        if (bus == BusMaster)
            g_master = AudioMath::Clamp(gain, 0.0f, 4.0f);
        else
            g_busGain[bus] = AudioMath::Clamp(gain, 0.0f, 4.0f);
        if (muted >= 0)
            g_busMuted[bus] = muted != 0;
    }

    void SetMaster(float gain)
    {
        SetBus(BusMaster, gain, -1);
    }

    void SetDuck(int target, int trigger, float amount, float attack, float release)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (target <= 0 || target >= BusCount || trigger <= 0 || trigger >= BusCount || target == trigger)
            return;
        for (AudioMath::Duck& d : g_ducks)
            if (d.target == target && d.trigger == trigger)
            {
                d.amount = AudioMath::Clamp(amount, 0.0f, 1.0f);
                d.attack = attack;
                d.release = release;
                return;
            }
        AudioMath::Duck d;
        d.target = target;
        d.trigger = trigger;
        d.amount = AudioMath::Clamp(amount, 0.0f, 1.0f);
        d.attack = attack;
        d.release = release;
        g_ducks.push_back(d);
    }

    void ClearDuck(int target)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_ducks.erase(std::remove_if(g_ducks.begin(), g_ducks.end(),
                                     [&](const AudioMath::Duck& d) { return target < 0 || d.target == target; }),
                      g_ducks.end());
    }

    void SetListener(float fx, float fy, float fz, float camx, float camy, float camz, bool mirror,
                     float heightFactor)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        AudioMath::Listener& l = g_listener;
        g_listenerSet = true;
        l.x = fx; l.y = fy; l.z = fz;
        float dx = fx - camx, dz = fz - camz;
        float len = std::sqrt(dx * dx + dz * dz);
        if (len > 0.05f)
        {
            l.fx = dx / len;
            l.fz = dz / len;
        } // иначе камера смотрит строго вниз — оставляем прошлое направление
        l.height = std::max(0.0f, camy - fy);
        l.mirror = mirror;
        l.heightFactor = heightFactor;
    }

    void SetListenerConfig(const ListenerConfig& c)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_lcfg = c;
        g_listener.mirror = c.mirror;
        g_listener.heightFactor = c.heightFactor;
    }

    ListenerConfig GetListenerConfig()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return g_lcfg;
    }

    // ----- реверберация -----
    namespace
    {
        struct Preset
        {
            const char* name;
            float density, diffusion, gain, gainHf, decay, decayHf, reflGain, reflDelay, lateGain, lateDelay,
                airHf, rolloff;
        };
        // Значения подобраны на слух по пресетам EFX-Util (room/hall/cave/forest/mountains/city/arena).
        const Preset kPresets[] = {
            { "room",   1.00f, 0.90f, 0.32f, 0.89f, 0.40f, 0.83f, 0.25f, 0.002f, 1.26f, 0.011f, 0.994f, 0.0f },
            { "hall",   1.00f, 1.00f, 0.32f, 0.59f, 3.90f, 0.70f, 0.24f, 0.020f, 0.44f, 0.029f, 0.994f, 0.0f },
            { "cave",   1.00f, 1.00f, 0.32f, 0.71f, 2.91f, 1.30f, 0.50f, 0.015f, 1.50f, 0.022f, 0.994f, 0.0f },
            { "forest", 0.30f, 0.30f, 0.32f, 0.20f, 1.49f, 0.54f, 0.16f, 0.162f, 0.77f, 0.088f, 0.994f, 0.0f },
            { "valley", 0.27f, 1.00f, 0.32f, 0.17f, 8.20f, 0.27f, 0.07f, 0.100f, 0.60f, 0.100f, 0.994f, 0.0f },
            { "city",   0.50f, 1.00f, 0.32f, 0.37f, 1.49f, 0.67f, 0.12f, 0.007f, 0.57f, 0.011f, 0.994f, 0.0f },
            { "arena",  1.00f, 1.00f, 0.32f, 0.49f, 7.24f, 0.33f, 0.26f, 0.020f, 0.50f, 0.030f, 0.994f, 0.0f },
        };
    }

    bool ReverbAvailable()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return g_ready && g_efx.available;
    }

    std::vector<std::string> ReverbPresets()
    {
        std::vector<std::string> r{ "none" };
        for (const Preset& p : kPresets)
            r.push_back(p.name);
        return r;
    }

    bool SetReverb(const std::string& preset, float wet)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (!g_ready || !g_efx.available)
            return false;
        EfxApi& e = g_efx.api;
        const Preset* pr = nullptr;
        bool none = preset.empty() || preset == "none";
        if (!none)
        {
            for (const Preset& p : kPresets)
                if (preset == p.name)
                    pr = &p;
            if (!pr)
                return false;
        }
        if (!g_efx.active)
        {
            e.alGenEffects(1, &g_efx.effect);
            e.alGenAuxiliaryEffectSlots(1, &g_efx.slot);
            if (!AlClean("efx gen") || !g_efx.effect || !g_efx.slot)
                return false;
            e.alEffecti(g_efx.effect, AL_EFFECT_TYPE_, AL_EFFECT_REVERB_);
            if (!AlClean("efx reverb type"))
            {
                e.alDeleteEffects(1, &g_efx.effect);
                e.alDeleteAuxiliaryEffectSlots(1, &g_efx.slot);
                g_al.alGetError();
                return false;
            }
            g_efx.active = true;
        }
        g_efx.wet = AudioMath::Clamp(wet, 0.0f, 1.0f);
        g_efx.preset = none ? "" : preset;
        if (pr)
        {
            e.alEffectf(g_efx.effect, AL_REVERB_DENSITY_, pr->density);
            e.alEffectf(g_efx.effect, AL_REVERB_DIFFUSION_, pr->diffusion);
            e.alEffectf(g_efx.effect, AL_REVERB_GAIN_, pr->gain);
            e.alEffectf(g_efx.effect, AL_REVERB_GAINHF_, pr->gainHf);
            e.alEffectf(g_efx.effect, AL_REVERB_DECAY_TIME_, pr->decay);
            e.alEffectf(g_efx.effect, AL_REVERB_DECAY_HFRATIO_, pr->decayHf);
            e.alEffectf(g_efx.effect, AL_REVERB_REFLECTIONS_GAIN_, pr->reflGain);
            e.alEffectf(g_efx.effect, AL_REVERB_REFLECTIONS_DELAY_, pr->reflDelay);
            e.alEffectf(g_efx.effect, AL_REVERB_LATE_REVERB_GAIN_, pr->lateGain);
            e.alEffectf(g_efx.effect, AL_REVERB_LATE_REVERB_DELAY_, pr->lateDelay);
            e.alEffectf(g_efx.effect, AL_REVERB_AIR_ABSORPTION_GAINHF_, pr->airHf);
            e.alEffectf(g_efx.effect, AL_REVERB_ROOM_ROLLOFF_FACTOR_, pr->rolloff);
            e.alEffecti(g_efx.effect, AL_REVERB_DECAY_HFLIMIT_, 1);
        }
        e.alAuxiliaryEffectSloti(g_efx.slot, AL_EFFECTSLOT_EFFECT_, none ? 0 : static_cast<ALint>(g_efx.effect));
        e.alAuxiliaryEffectSlotf(g_efx.slot, AL_EFFECTSLOT_GAIN_, none ? 0.0f : g_efx.wet);
        return AlClean("efx apply");
    }

    Stats GetStats()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        Stats s;
        s.ready = g_ready;
        s.efx = g_ready && g_efx.available;
        s.ownContext = g_ownCtx;
        s.voices = static_cast<int>(g_voices.size());
        s.maxVoices = g_maxVoices;
        s.clips = static_cast<int>(g_clips.size());
        for (const auto& [id, v] : g_voices)
            if (v.stream)
                ++s.streams;
        s.sourcesCreated = g_sourcesCreated;
        s.played = g_played;
        s.stolen = g_stolen;
        s.dropped = g_dropped;
        s.device = g_device;
        s.vendor = g_vendor;
        s.renderer = g_renderer;
        s.master = g_master;
        for (int i = 0; i < BusCount; ++i)
        {
            s.busGain[i] = g_busGain[i];
            s.busMuted[i] = g_busMuted[i];
            float duck = 1.0f;
            for (const AudioMath::Duck& d : g_ducks)
                if (d.target == i)
                    duck *= d.current;
            s.busDuck[i] = duck;
        }
        s.peak = g_peak;
        return s;
    }

    std::string LastError()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return g_lastError;
    }
}

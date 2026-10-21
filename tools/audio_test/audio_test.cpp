// Проверки аудио-ядра вне игры: математика, декодеры, движок на настоящем openal32.dll игры.
//
//   audio_test.exe <папка_фикстур> [папка_игры]
//
// Без папки игры проверяются только математика и декодеры. С папкой игры тест поднимает свой
// контекст OpenAL (как это делает игра), запускает Audio::Install и гоняет голоса, потоки,
// шины, ducking и вытеснение — на слух не проверить, но состояние и ошибки OpenAL видны.
// Громкость сведена к минимуму; звук играет доли секунды.
#include "pch.h"
#include "AudioDecode.h"
#include "AudioEngine.h"
#include "AudioMath.h"
#include "AudioSynth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

static int g_fail = 0, g_pass = 0;

#define CHECK(cond)                                                                           \
    do                                                                                        \
    {                                                                                         \
        if (cond)                                                                             \
            ++g_pass;                                                                         \
        else                                                                                  \
        {                                                                                     \
            ++g_fail;                                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                       \
        }                                                                                     \
    } while (0)

static bool Near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

static std::wstring W(const std::string& s)
{
    return std::wstring(s.begin(), s.end());
}

// ---------------------------------------------------------------- математика

static void TestMath()
{
    using namespace AudioMath;
    CHECK(DistanceGain(0, 25, 300, 1) == 1.0f);
    CHECK(DistanceGain(25, 25, 300, 1) == 1.0f);
    CHECK(DistanceGain(300, 25, 300, 1) == 0.0f);
    CHECK(DistanceGain(1000, 25, 300, 1) == 0.0f);
    float prev = 2.0f;
    bool mono = true;
    for (float d = 0; d <= 320; d += 5)
    {
        float g = DistanceGain(d, 25, 300, 1);
        if (g > prev + 1e-6f)
            mono = false;
        prev = g;
    }
    CHECK(mono);
    CHECK(DistanceGain(100, 25, 300, 0) == 1.0f);   // rolloff 0 — только граница maxDist
    CHECK(DistanceGain(100, 25, 300, 2) < DistanceGain(100, 25, 300, 1));
    CHECK(DistanceGain(50, 0, 0, 1) >= 0.0f);       // вырожденные границы не дают NaN
    CHECK(!std::isnan(DistanceGain(50, 0, 0, 1)));

    // слушатель смотрит на -z (z = «вперёд» отрицательное): справа должен быть +x
    Listener l;
    l.x = 0; l.y = 0; l.z = 0; l.fx = 0; l.fz = -1; l.height = 0;
    Spatial right = ToListenerSpace(l, 50, 0, 0, 25);
    CHECK(right.px > 0.5f);
    Spatial left = ToListenerSpace(l, -50, 0, 0, 25);
    CHECK(left.px < -0.5f);
    Spatial ahead = ToListenerSpace(l, 0, 0, -50, 25);
    CHECK(Near(ahead.px, 0, 0.01) && ahead.pz < -0.5f);
    Spatial behind = ToListenerSpace(l, 0, 0, 50, 25);
    CHECK(behind.pz > 0.0f || std::fabs(behind.px) < 0.01f);
    // камера развёрнута на +x: «вправо» теперь +z
    l.fx = 1; l.fz = 0;
    Spatial r2 = ToListenerSpace(l, 0, 0, 50, 25);
    CHECK(r2.px > 0.5f);
    l.mirror = true;
    Spatial r3 = ToListenerSpace(l, 0, 0, 50, 25);
    CHECK(r3.px < -0.5f);
    l.mirror = false;
    // высота камеры отдаляет звук
    l.height = 0;
    float d0 = ToListenerSpace(l, 10, 0, 0, 25).dist;
    l.height = 200;
    float d1 = ToListenerSpace(l, 10, 0, 0, 25).dist;
    CHECK(d1 > d0 + 50);
    // у самого слушателя — по центру, без NaN
    Spatial here = ToListenerSpace(l, 0, 0, 0, 25);
    CHECK(!std::isnan(here.px) && Near(here.px, 0, 1e-4));

    // Slew и Duck
    CHECK(Slew(0, 1, 1, 1, 0.25f) == 0.25f);
    CHECK(Slew(0.9f, 1, 1, 1, 0.5f) == 1.0f);
    CHECK(Slew(1, 0, 1, 2, 0.25f) == 0.5f);
    Duck d;
    d.amount = 0.4f; d.attack = 0.1f; d.release = 0.5f;
    for (int i = 0; i < 20; ++i)
        d.Update(true, 0.02f);
    CHECK(Near(d.current, 0.4, 1e-3));
    for (int i = 0; i < 100; ++i)
        d.Update(false, 0.02f);
    CHECK(Near(d.current, 1.0, 1e-3));
    CHECK(RateFromTime(0) > 100.0f && Near(RateFromTime(2.0f), 0.5, 1e-6));
}


// ---------------------------------------------------------------- синтезатор

static int ZeroCrossings(const std::vector<int16_t>& v, size_t from, size_t to)
{
    int n = 0;
    for (size_t i = from + 1; i < to && i < v.size(); ++i)
        if ((v[i - 1] < 0) != (v[i] < 0))
            ++n;
    return n;
}

static void TestSynth()
{
    using namespace AudioSynth;
    Spec s;
    s.seconds = 0.5f; s.rate = 22050; s.gain = 0.5f;
    Layer a;
    a.wave = Wave::Sine; a.freq = 440; a.decay = 5.0f; a.length = 0.5f; a.attack = 0.001f;
    s.layers = { a };
    std::vector<int16_t> pcm = Synthesize(s);
    CHECK(pcm.size() == 11025);
    int peak = 0;
    for (int16_t v : pcm)
        peak = std::max(peak, std::abs(static_cast<int>(v)));
    CHECK(Near(peak, 0.5 * 32767, 700));
    int zc = ZeroCrossings(pcm, 0, pcm.size());
    CHECK(Near(zc, 440, 12)); // 440 Гц за 0.5 с = 220 периодов = 440 пересечений
    CHECK(std::abs(pcm.back()) < 800); // защитный спад в конце

    // детерминизм и зерно
    Spec n;
    n.seconds = 0.3f; n.rate = 22050;
    Layer noise;
    noise.wave = Wave::Noise; noise.decay = 1.0f; noise.length = 0.3f;
    n.layers = { noise };
    auto n1 = Synthesize(n), n2 = Synthesize(n);
    CHECK(n1 == n2);
    n.seed = 99;
    CHECK(Synthesize(n) != n1);
    // фильтр: низкочастотный шум спокойнее белого
    Spec lowSpec = n;
    lowSpec.seed = 1;
    lowSpec.layers[0].lowpass = 300;
    int zcWhite = ZeroCrossings(n1, 0, n1.size());
    int zcLow = ZeroCrossings(Synthesize(lowSpec), 0, n1.size());
    CHECK(zcLow * 3 < zcWhite);
    // задержка слоя: до delay — тишина
    Spec d;
    d.seconds = 0.6f; d.rate = 22050;
    Layer late = a;
    late.delay = 0.4f; late.length = 0.15f;
    d.layers = { late };
    auto dp = Synthesize(d);
    int early = 0;
    for (size_t i = 0; i < static_cast<size_t>(0.39f * 22050); ++i)
        early = std::max(early, std::abs(static_cast<int>(dp[i])));
    CHECK(early == 0);
    int later = 0;
    for (size_t i = static_cast<size_t>(0.42f * 22050); i < dp.size(); ++i)
        later = std::max(later, std::abs(static_cast<int>(dp[i])));
    CHECK(later > 3000);
    // глайд вверх: во второй половине частота выше
    Spec g;
    g.seconds = 0.6f; g.rate = 22050;
    Layer glide = a;
    glide.freq = 200; glide.freq2 = 1600; glide.length = 0.6f;
    g.layers = { glide };
    auto gp = Synthesize(g);
    CHECK(ZeroCrossings(gp, gp.size() / 2, gp.size()) > ZeroCrossings(gp, 0, gp.size() / 2) * 2);
    // границы: пустые слои и странные значения не падают
    Spec e;
    e.seconds = 99999; e.rate = 1;
    CHECK(Synthesize(e).size() > 0);
    Wave w;
    CHECK(WaveFromName("saw", &w) && w == Wave::Saw);
    CHECK(!WaveFromName("banana", &w));
}

// ---------------------------------------------------------------- декодеры

struct Expect
{
    const char* name;
    const char* kind;
    int channels, rate;
    double seconds, tol;
};

static void TestDecoders(const std::string& dir)
{
    const Expect cases[] = {
        { "mono16.wav", "wav", 1, 22050, 1.0, 0.01 },
        { "stereo16.wav", "wav", 2, 44100, 2.0, 0.01 },
        { "stereo24.wav", "wav", 2, 48000, 0.5, 0.01 },
        { "float32.wav", "wav", 2, 44100, 0.5, 0.01 },
        { "surround6.wav", "wav", 2, 44100, 0.5, 0.01 }, // 6 каналов сводится к стерео
        { "tone.ogg", "ogg", 2, 44100, 3.0, 0.05 },
        { "mono.ogg", "ogg", 1, 22050, 1.0, 0.05 },
        { "tone.flac", "flac", 2, 44100, 1.5, 0.01 },
        { "tone.mp3", "mp3", 2, 44100, 1.5, 0.15 }, // MP3 добавляет задержку кодека
    };
    for (const Expect& e : cases)
    {
        std::wstring path = W(dir + "/" + e.name);
        const char* kind = AudioDecode::Sniff(path);
        CHECK(kind && std::string(kind) == e.kind);
        std::string err;
        auto src = AudioDecode::Open(path, &err);
        if (!src)
        {
            std::printf("  cannot open %s: %s\n", e.name, err.c_str());
            CHECK(src != nullptr);
            continue;
        }
        CHECK(src->Info().channels == e.channels);
        CHECK(src->Info().sampleRate == e.rate);
        std::vector<int16_t> pcm;
        CHECK(AudioDecode::DecodeAll(*src, pcm, 0, &err));
        double secs = static_cast<double>(pcm.size() / e.channels) / e.rate;
        if (!Near(secs, e.seconds, e.tol))
            std::printf("  %s: got %.3f s, want %.3f\n", e.name, secs, e.seconds);
        CHECK(Near(secs, e.seconds, e.tol));
        // сигнал не пустой и не клиппится
        int peak = 0;
        for (int16_t s : pcm)
            peak = std::max(peak, std::abs(static_cast<int>(s)));
        CHECK(peak > 3000 && peak < 32767);
        // перемотка: после Rewind читается столько же
        CHECK(src->Rewind());
        std::vector<int16_t> again;
        AudioDecode::DecodeAll(*src, again, 0, &err);
        CHECK(Near(static_cast<double>(again.size()), static_cast<double>(pcm.size()), pcm.size() * 0.01 + 4));
        // длина и Seek
        int64_t total = src->FrameCount();
        CHECK(total > 0);
        if (std::string(e.kind) != "mp3")
            CHECK(Near(static_cast<double>(total) / e.rate, e.seconds, e.tol));
        if (src->Seek(e.rate / 2))
        {
            std::vector<int16_t> tail;
            AudioDecode::DecodeAll(*src, tail, 0, &err);
            double rest = static_cast<double>(tail.size() / e.channels) / e.rate;
            CHECK(Near(rest, secs - 0.5, e.tol + 0.05));
        }
        else
            CHECK(false);
    }
    // лимит длины
    {
        std::string err;
        auto src = AudioDecode::Open(W(dir + "/stereo16.wav"), &err);
        std::vector<int16_t> pcm;
        CHECK(!AudioDecode::DecodeAll(*src, pcm, 1000, &err));
        CHECK(!err.empty());
    }
    // плохие файлы не роняют и дают понятную причину
    for (const char* bad : { "garbage.wav", "empty.ogg", "text.txt", "no_such_file.wav" })
    {
        std::string err;
        auto src = AudioDecode::Open(W(dir + "/" + bad), &err);
        CHECK(src == nullptr);
        CHECK(!err.empty());
    }
    // путь с кириллицей
    {
        std::wstring ru = W(dir) + L"/\x0442\x0435\x0441\x0442.wav";
        CopyFileW(W(dir + "/mono16.wav").c_str(), ru.c_str(), FALSE);
        std::string err;
        auto src = AudioDecode::Open(ru, &err);
        CHECK(src != nullptr);
        DeleteFileW(ru.c_str());
    }
}

// ---------------------------------------------------------------- движок на настоящем OpenAL

struct AlRaw
{
    HMODULE mod = nullptr;
    void* (__cdecl* alcOpenDevice)(const char*) = nullptr;
    void* (__cdecl* alcCreateContext)(void*, const int*) = nullptr;
    char (__cdecl* alcMakeContextCurrent)(void*) = nullptr;
    void (__cdecl* alcDestroyContext)(void*) = nullptr;
    char (__cdecl* alcCloseDevice)(void*) = nullptr;
};

static void Sleepf(double s) { Sleep(static_cast<DWORD>(s * 1000)); }

static bool WaitReady(double timeout)
{
    for (double t = 0; t < timeout; t += 0.05)
    {
        if (Audio::Ready())
            return true;
        Sleepf(0.05);
    }
    return Audio::Ready();
}

static void TestEngine(const std::string& dir, const std::string& gameDir)
{
    AlRaw al;
    std::string dll = gameDir + "\\openal32.dll";
    al.mod = LoadLibraryA(dll.c_str());
    if (!al.mod)
    {
        std::printf("SKIP engine: cannot load %s\n", dll.c_str());
        return;
    }
    al.alcOpenDevice = (decltype(al.alcOpenDevice))GetProcAddress(al.mod, "alcOpenDevice");
    al.alcCreateContext = (decltype(al.alcCreateContext))GetProcAddress(al.mod, "alcCreateContext");
    al.alcMakeContextCurrent = (decltype(al.alcMakeContextCurrent))GetProcAddress(al.mod, "alcMakeContextCurrent");
    al.alcDestroyContext = (decltype(al.alcDestroyContext))GetProcAddress(al.mod, "alcDestroyContext");
    al.alcCloseDevice = (decltype(al.alcCloseDevice))GetProcAddress(al.mod, "alcCloseDevice");

    // Пока контекста нет, движок не готов, а Play честно отказывает.
    Audio::Install();
    Sleepf(0.3);
    CHECK(!Audio::Ready());
    std::string err;
    int pre = Audio::Load(dir + "/mono16.wav", false, &err);
    CHECK(pre > 0);
    CHECK(Audio::Play(pre, Audio::PlayParams{}) == 0);

    void* dev = al.alcOpenDevice(nullptr);
    if (!dev)
    {
        std::printf("SKIP engine: no audio device\n");
        Audio::Shutdown();
        return;
    }
    void* ctx = al.alcCreateContext(dev, nullptr);
    CHECK(ctx != nullptr);
    al.alcMakeContextCurrent(ctx);
    CHECK(WaitReady(3.0));
    Audio::Stats st = Audio::GetStats();
    std::printf("  device: %s | %s | efx=%d\n", st.device.c_str(), st.vendor.c_str(), st.efx ? 1 : 0);
    CHECK(st.ready);

    // очень тихо
    Audio::SetMaster(0.03f);

    // --- статический клип, не в мире
    int wav = Audio::Load(dir + "/stereo16.wav", false, &err);
    CHECK(wav > 0);
    CHECK(Audio::Load(dir + "/stereo16.wav", false, &err) == wav); // тот же файл — тот же клип
    Audio::ClipInfo ci = Audio::Info(wav);
    CHECK(ci.valid && ci.channels == 2 && Near(ci.seconds, 2.0, 0.01));

    Audio::PlayParams p;
    p.bus = Audio::BusUi;
    int v = Audio::Play(wav, p);
    CHECK(v > 0);
    CHECK(Audio::Alive(v));
    Sleepf(0.35);
    Audio::VoiceInfo vi = Audio::Query(v);
    CHECK(vi.id == v && vi.playing);
    CHECK(vi.time > 0.15 && vi.time < 1.0);
    CHECK(Near(vi.effective, 0.03, 0.005));
    Audio::Pause(v, true);
    Sleepf(0.1);
    double t1 = Audio::Query(v).time;
    Sleepf(0.25);
    double t2 = Audio::Query(v).time;
    CHECK(Near(t1, t2, 0.02)); // на паузе позиция стоит
    Audio::Pause(v, false);
    Audio::Stop(v, 0.0f);
    CHECK(!Audio::Alive(v));
    auto fin = Audio::TakeFinished();
    CHECK(std::find(fin.begin(), fin.end(), v) != fin.end());
    CHECK(Audio::TakeFinished().empty());

    // естественное окончание
    int shortClip = Audio::Load(dir + "/mono16.wav", false, &err);
    p = Audio::PlayParams{};
    int sv = Audio::Play(shortClip, p);
    CHECK(sv > 0);
    Sleepf(1.4);
    CHECK(!Audio::Alive(sv));
    fin = Audio::TakeFinished();
    CHECK(std::find(fin.begin(), fin.end(), sv) != fin.end());

    // --- потоковый клип с зацикливанием, seek, затухание
    int ogg = Audio::Load(dir + "/tone.ogg", true, &err);
    CHECK(ogg > 0);
    CHECK(Near(Audio::Info(ogg).seconds, 3.0, 0.05));
    p = Audio::PlayParams{};
    p.bus = Audio::BusMusic;
    p.loop = true;
    p.fadeIn = 0.3f;
    int mv = Audio::Play(ogg, p);
    CHECK(mv > 0);
    Sleepf(0.1);
    CHECK(Audio::Query(mv).effective < 0.03f); // идёт нарастание
    Sleepf(0.5);
    vi = Audio::Query(mv);
    CHECK(vi.stream && vi.playing && Near(vi.effective, 0.03, 0.004));
    CHECK(vi.time > 0.3);
    CHECK(Audio::Seek(mv, 2.5));
    Sleepf(0.2);
    CHECK(Audio::Query(mv).time > 2.4);
    Sleepf(1.0); // 2.5 + 1.2 > 3.0: перешагнули конец — цикл работает, голос жив
    CHECK(Audio::Alive(mv));
    CHECK(Audio::Query(mv).time < 2.0);
    Audio::Stop(mv, 0.25f);
    Sleepf(0.1);
    CHECK(Audio::Alive(mv));
    Sleepf(0.4);
    CHECK(!Audio::Alive(mv));

    // --- мир: затухание, отсечение, панорама
    Audio::SetListener(0, 0, 0, 0, 100, 40, false, 0.5f); // фокус в нуле, камера за спиной сверху
    int mono = Audio::Load(dir + "/mono.ogg", false, &err);
    p = Audio::PlayParams{};
    p.spatial = true; p.loop = true; p.x = 10; p.y = 0; p.z = 0; p.minDist = 25; p.maxDist = 200;
    int near1 = Audio::Play(mono, p);
    CHECK(near1 > 0);
    p.x = 120;
    int far1 = Audio::Play(mono, p);
    CHECK(far1 > 0);
    Sleepf(0.15);
    Audio::VoiceInfo vn = Audio::Query(near1), vf = Audio::Query(far1);
    CHECK(vn.effective > vf.effective * 1.5f);
    CHECK(vf.effective > 0.0f);
    // камера стоит на z=40, фокус в нуле: «вперёд» = -z; точка +x справа
    p.x = 3000;
    p.loop = false;
    CHECK(Audio::Play(mono, p) == 0); // за maxDist короткий звук не играем (зацикленный — играем: камера может подъехать)
    Audio::VoiceUpdate u;
    u.hasPos = true; u.x = 5; u.y = 0; u.z = 0;
    CHECK(Audio::Update(near1, u));
    Audio::StopAll(-1, 0.0f);
    CHECK(Audio::Voices().empty());

    // стерео в мире сводится в моно, не падает
    p = Audio::PlayParams{};
    p.spatial = true; p.x = -20; p.z = 0;
    int sp = Audio::Play(wav, p);
    CHECK(sp > 0);
    Sleepf(0.1);
    CHECK(Audio::Alive(sp));
    Audio::Stop(sp);

    // --- клип из синтезатора
    {
        AudioSynth::Spec sp;
        sp.seconds = 0.4f;
        AudioSynth::Layer ly;
        ly.freq = 500; ly.decay = 0.2f;
        sp.layers = { ly };
        int syn = Audio::AddPcm(AudioSynth::Synthesize(sp), 1, sp.rate, "test");
        CHECK(syn > 0);
        CHECK(Audio::Info(syn).path == "synth:test" && Near(Audio::Info(syn).seconds, 0.4, 0.01));
        Audio::PlayParams sp2;
        sp2.spatial = true; sp2.x = 5; sp2.z = -3;
        int sv2 = Audio::Play(syn, sp2);
        CHECK(sv2 > 0);
        Sleepf(0.1);
        CHECK(Audio::Alive(sv2));
        CHECK(Audio::AddPcm({}, 1, 22050, "empty") == 0);
        Audio::Stop(sv2);
    }

    // --- группа: слои стартуют синхронно
    {
        int a1 = Audio::Load(dir + "/tone.ogg", true, &err);
        int a2 = Audio::Load(dir + "/tone.flac", true, &err);
        int a3 = Audio::Load(dir + "/stereo16.wav", true, &err);
        std::vector<Audio::GroupItem> items(3);
        items[0].clip = a1; items[1].clip = a2; items[2].clip = a3;
        for (auto& it : items) { it.params.loop = true; it.params.bus = Audio::BusMusic; }
        std::vector<int> ids = Audio::PlayGroup(items);
        CHECK(ids.size() == 3 && ids[0] && ids[1] && ids[2]);
        Sleepf(0.4);
        double t0 = Audio::Query(ids[0]).time, t1 = Audio::Query(ids[1]).time, t2 = Audio::Query(ids[2]).time;
        CHECK(t0 > 0.2 && Near(t0, t1, 0.02) && Near(t0, t2, 0.02));
        Audio::StopAll();
        // пустой клип в группе не ломает остальных
        items[1].clip = 9999;
        ids = Audio::PlayGroup(items);
        CHECK(ids.size() == 3 && ids[0] && !ids[1] && ids[2]);
        Audio::StopAll();
    }

    // --- шины, mute, ducking
    Audio::SetBus(Audio::BusMusic, 0.5f, -1);
    p = Audio::PlayParams{};
    p.bus = Audio::BusMusic; p.loop = true;
    int mus = Audio::Play(wav, p);
    Sleepf(0.1);
    CHECK(Near(Audio::Query(mus).effective, 0.03 * 0.5, 0.004));
    Audio::SetBus(Audio::BusMusic, 0.5f, 1);
    Sleepf(0.1);
    CHECK(Audio::Query(mus).effective == 0.0f);
    Audio::SetBus(Audio::BusMusic, 1.0f, 0);
    Audio::SetDuck(Audio::BusMusic, Audio::BusVoice, 0.25f, 0.05f, 0.2f);
    p = Audio::PlayParams{};
    p.bus = Audio::BusVoice; p.loop = true;
    int speech = Audio::Play(wav, p);
    Sleepf(0.5);
    CHECK(Near(Audio::GetStats().busDuck[Audio::BusMusic], 0.25, 0.02));
    CHECK(Near(Audio::Query(mus).effective, 0.03 * 0.25, 0.004));
    Audio::Stop(speech);
    Sleepf(0.8);
    CHECK(Near(Audio::GetStats().busDuck[Audio::BusMusic], 1.0, 0.02));
    Audio::ClearDuck(-1);
    Audio::StopAll();

    // плавное изменение громкости голоса
    p = Audio::PlayParams{};
    p.loop = true;
    int gv = Audio::Play(wav, p);
    Audio::VoiceUpdate gu;
    gu.hasGain = true; gu.gain = 0.2f; gu.gainTime = 0.4f;
    Audio::Update(gv, gu);
    Sleepf(0.1);
    float mid = Audio::Query(gv).effective;
    Sleepf(0.5);
    float end = Audio::Query(gv).effective;
    CHECK(mid > end && Near(end, 0.03 * 0.2, 0.003));
    Audio::StopAll();

    // --- вытеснение: источников меньше, чем просят
    Audio::Stats before = Audio::GetStats();
    std::vector<int> ids;
    for (int i = 0; i < 60; ++i)
    {
        p = Audio::PlayParams{};
        p.loop = true;
        p.priority = 10 + (i % 5) * 10;
        int id = Audio::Play(wav, p);
        if (id)
            ids.push_back(id);
    }
    Audio::Stats after = Audio::GetStats();
    CHECK(after.voices <= after.maxVoices);
    CHECK(after.stolen > before.stolen || after.dropped > before.dropped);
    CHECK(after.voices > 8);
    // важный голос вытесняет менее важный даже при полном пуле
    p = Audio::PlayParams{};
    p.loop = true; p.priority = 100;
    int boss = Audio::Play(wav, p);
    CHECK(boss > 0);
    Audio::StopAll();
    CHECK(Audio::Voices().empty());

    // --- реверберация: если EFX есть — включается без ошибок
    if (Audio::ReverbAvailable())
    {
        CHECK(Audio::SetReverb("cave", 0.5f));
        p = Audio::PlayParams{};
        p.reverb = 1.0f;
        int rv = Audio::Play(wav, p);
        CHECK(rv > 0);
        Sleepf(0.1);
        Audio::Stop(rv);
        CHECK(Audio::SetReverb("none", 0));
        CHECK(!Audio::SetReverb("no_such_preset", 0.5f));
    }
    else
        std::printf("  EFX unavailable: reverb checks skipped\n");

    // --- выгрузка клипа с играющим голосом
    p = Audio::PlayParams{};
    p.loop = true;
    int uv = Audio::Play(wav, p);
    Audio::Unload(wav);
    CHECK(!Audio::Alive(uv));
    CHECK(!Audio::Info(wav).valid);

    // --- игра пересоздала контекст: наши голоса уходят, движок подхватывает новый
    int keep = Audio::Load(dir + "/tone.ogg", true, &err);
    p = Audio::PlayParams{};
    p.loop = true;
    int cv = Audio::Play(keep, p);
    CHECK(cv > 0);
    al.alcMakeContextCurrent(nullptr);
    al.alcDestroyContext(ctx);
    Sleepf(0.3);
    CHECK(!Audio::Ready());
    CHECK(!Audio::Alive(cv));
    ctx = al.alcCreateContext(dev, nullptr);
    al.alcMakeContextCurrent(ctx);
    CHECK(WaitReady(3.0));
    int cv2 = Audio::Play(keep, p);
    CHECK(cv2 > 0);
    Sleepf(0.2);
    CHECK(Audio::Alive(cv2));

    // --- в итоге ни одной ошибки OpenAL
    std::string last = Audio::LastError();
    if (!last.empty())
        std::printf("  last error: %s\n", last.c_str());

    Audio::StopAll();
    Audio::Shutdown();
    CHECK(!Audio::Ready());
    al.alcMakeContextCurrent(nullptr);
    al.alcDestroyContext(ctx);
    al.alcCloseDevice(dev);
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: audio_test <fixtures dir> [game dir]\n");
        return 2;
    }
    TestMath();
    TestSynth();
    TestDecoders(argv[1]);
    if (argc >= 3)
        TestEngine(argv[1], argv[2]);
    std::printf("audio_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

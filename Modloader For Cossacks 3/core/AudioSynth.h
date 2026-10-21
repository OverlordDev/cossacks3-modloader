#pragma once

// Синтезатор звуков: из описания (слои «волна + огибающая + фильтр») получается PCM.
// Нужен, чтобы мод мог получить звук без единого файла — выстрел, взрыв, сигнал, шаги, ветер —
// и чтобы демо-моды и тесты не тащили чужие записи. Без OpenAL и без игры: проверяется отдельно.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace AudioSynth
{
    enum class Wave { Sine, Square, Saw, Triangle, Noise };

    struct Layer
    {
        Wave wave = Wave::Sine;
        float freq = 440.0f;
        float freq2 = 0.0f;     // конечная частота (0 — без глайда); глайд экспоненциальный за длину слоя
        float gain = 1.0f;
        float attack = 0.003f;  // сек, линейное нарастание
        float decay = 0.3f;     // сек до -60 дБ после атаки (экспонента)
        float delay = 0.0f;     // сек от начала звука
        float length = 0.0f;    // сек; 0 — пока огибающая не затихнет (5 * decay)
        float lowpass = 0.0f;   // Гц, 0 — без фильтра
        float lowpass2 = 0.0f;  // Гц, конечная срезка (развёртка вниз/вверх за длину слоя)
        float highpass = 0.0f;  // Гц
        float duty = 0.5f;      // скважность для square
        float tremolo = 0.0f;   // Гц
        float tremoloDepth = 0.0f; // 0..1
    };

    struct Spec
    {
        float seconds = 1.0f;
        int rate = 22050;
        float gain = 0.8f;       // пик после нормализации
        bool normalize = true;
        float fadeOut = 0.01f;   // защитный спад в конце, чтобы не щёлкало
        uint32_t seed = 1;
        std::vector<Layer> layers;
    };

    inline uint32_t XorShift(uint32_t& s)
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }

    inline std::vector<int16_t> Synthesize(const Spec& spec)
    {
        const int rate = std::max(4000, std::min(48000, spec.rate));
        const float seconds = std::max(0.01f, std::min(30.0f, spec.seconds));
        const size_t n = static_cast<size_t>(seconds * rate);
        std::vector<float> mix(n, 0.0f);
        const float kPi2 = 6.28318530718f;
        uint32_t rng = spec.seed ? spec.seed : 1u;

        for (const Layer& L : spec.layers)
        {
            float length = L.length > 0.0f ? L.length : std::min(seconds, L.attack + L.decay * 5.0f);
            size_t start = static_cast<size_t>(std::max(0.0f, L.delay) * rate);
            size_t count = static_cast<size_t>(std::max(0.0f, length) * rate);
            if (start >= n || count == 0)
                continue;
            count = std::min(count, n - start);

            double phase = 0.0;
            float lp = 0.0f, hpState = 0.0f;
            const float f1 = std::max(1.0f, L.freq);
            const float f2 = L.freq2 > 0.0f ? L.freq2 : f1;
            const float decayK = 6.9078f / std::max(0.001f, L.decay); // ln(1000): -60 дБ за decay секунд
            for (size_t i = 0; i < count; ++i)
            {
                float t = static_cast<float>(i) / rate;
                float u = count > 1 ? static_cast<float>(i) / static_cast<float>(count - 1) : 0.0f;
                float f = f2 == f1 ? f1 : f1 * std::pow(f2 / f1, u);
                float s = 0.0f;
                switch (L.wave)
                {
                case Wave::Sine:     s = std::sin(static_cast<float>(phase * kPi2)); break;
                case Wave::Square:   s = (phase - std::floor(phase)) < L.duty ? 1.0f : -1.0f; break;
                case Wave::Saw:      s = 2.0f * static_cast<float>(phase - std::floor(phase)) - 1.0f; break;
                case Wave::Triangle: s = 4.0f * std::fabs(static_cast<float>(phase - std::floor(phase)) - 0.5f) - 1.0f; break;
                case Wave::Noise:    s = static_cast<float>(XorShift(rng) & 0xFFFFFF) / 8388608.0f - 1.0f; break;
                }
                phase += f / rate;
                if (phase > 1e6)
                    phase -= 1e6;

                // фильтры
                if (L.lowpass > 0.0f)
                {
                    float fc = L.lowpass2 > 0.0f ? L.lowpass + (L.lowpass2 - L.lowpass) * u : L.lowpass;
                    float a = 1.0f - std::exp(-kPi2 * std::min(fc, rate * 0.45f) / rate);
                    lp += a * (s - lp);
                    s = lp;
                }
                if (L.highpass > 0.0f)
                {
                    float a = 1.0f - std::exp(-kPi2 * std::min(L.highpass, rate * 0.45f) / rate);
                    hpState += a * (s - hpState);
                    s -= hpState;
                }

                float env = t < L.attack ? t / std::max(1e-6f, L.attack) : std::exp(-(t - L.attack) * decayK);
                if (L.tremoloDepth > 0.0f && L.tremolo > 0.0f)
                    env *= 1.0f - L.tremoloDepth * 0.5f * (1.0f - std::cos(kPi2 * L.tremolo * t));
                // хвост слоя гасим к нулю, чтобы обрезанный слой не щёлкал
                float tail = std::min(1.0f, static_cast<float>(count - i) / std::max(1.0f, 0.004f * rate));
                mix[start + i] += s * env * L.gain * tail;
            }
        }

        // нормализация и защитный спад
        float peak = 0.0f;
        for (float v : mix)
            peak = std::max(peak, std::fabs(v));
        float scale = 1.0f;
        if (spec.normalize && peak > 1e-6f)
            scale = spec.gain / peak;
        else
            scale = spec.gain;
        size_t fade = std::min(n, static_cast<size_t>(std::max(0.0f, spec.fadeOut) * rate));
        std::vector<int16_t> pcm(n);
        for (size_t i = 0; i < n; ++i)
        {
            float v = mix[i] * scale;
            if (fade && i + fade > n)
                v *= static_cast<float>(n - i) / static_cast<float>(fade);
            v = std::max(-1.0f, std::min(1.0f, v));
            pcm[i] = static_cast<int16_t>(v * 32767.0f);
        }
        return pcm;
    }

    inline bool WaveFromName(const std::string& s, Wave* out)
    {
        if (s == "sine") *out = Wave::Sine;
        else if (s == "square") *out = Wave::Square;
        else if (s == "saw") *out = Wave::Saw;
        else if (s == "triangle") *out = Wave::Triangle;
        else if (s == "noise") *out = Wave::Noise;
        else return false;
        return true;
    }
}

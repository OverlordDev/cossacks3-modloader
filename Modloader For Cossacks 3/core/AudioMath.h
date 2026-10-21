#pragma once

// Чистая математика звука: затухание, панорама, сглаживание, ducking.
// Без OpenAL и без игры — этот файл компилируется и проверяется отдельно (tools/audio_test).
#include <algorithm>
#include <cmath>

namespace AudioMath
{
    inline float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

    // Затухание по расстоянию. До minDist — полная громкость, дальше — по обратной кривой
    // 1 / (1 + rolloff * (d - min) / min), к maxDist плавно уходит в ноль (последние 25% пути),
    // за maxDist — тишина. rolloff = 0 — без затухания (только граница maxDist).
    inline float DistanceGain(float dist, float minDist, float maxDist, float rolloff)
    {
        if (minDist < 0.001f)
            minDist = 0.001f;
        if (maxDist <= minDist)
            maxDist = minDist + 0.001f;
        if (dist <= minDist)
            return 1.0f;
        if (dist >= maxDist)
            return 0.0f;
        float g = 1.0f / (1.0f + rolloff * (dist - minDist) / minDist);
        const float fadeStart = minDist + (maxDist - minDist) * 0.75f;
        if (dist > fadeStart)
        {
            float t = (dist - fadeStart) / (maxDist - fadeStart); // 0..1
            g *= 1.0f - t * t * (3.0f - 2.0f * t);                // smoothstep вниз
        }
        return Clamp(g, 0.0f, 1.0f);
    }

    // Слушатель в плоскости карты. Ось x — восток, z — «вперёд по карте»; высота — отдельно.
    // Камера RTS смотрит сверху вниз, поэтому «где слушатель» — не глаз камеры, а точка на земле,
    // куда она смотрит (focus). Высота камеры лишь отдаляет звуки (чем выше камера, тем тише).
    struct Listener
    {
        float x = 0, y = 0, z = 0;       // точка фокуса на земле
        float fx = 0, fz = -1;           // горизонтальное «вперёд» (единичный вектор)
        float height = 0;                // высота камеры над фокусом
        float heightFactor = 0.5f;       // вклад высоты в расстояние
        bool mirror = false;             // перевернуть право/лево, если ось карты зеркальная
    };

    // Вектор «куда смотреть на звук» в системе слушателя OpenAL (+x вправо, +y вверх, -z вперёд)
    // и расстояние для затухания.
    struct Spatial
    {
        float px = 0, py = 0, pz = -1; // для AL_POSITION (источник относителен слушателю)
        float dist = 0;                // расстояние с учётом высоты камеры
    };

    inline Spatial ToListenerSpace(const Listener& l, float ex, float ey, float ez, float minDist)
    {
        Spatial s;
        float dx = ex - l.x, dz = ez - l.z, dy = ey - l.y;
        float horiz = std::sqrt(dx * dx + dz * dz);
        float rx = -l.fz, rz = l.fx;       // right = forward x up (правая система)
        float lat = dx * rx + dz * rz;     // вправо
        float fwd = dx * l.fx + dz * l.fz; // вперёд
        if (l.mirror)
            lat = -lat;
        float vh = l.height * l.heightFactor;
        s.dist = std::sqrt(horiz * horiz + vh * vh + (dy * dy) * 0.25f);
        // Единичное направление: у самого слушателя звук «по центру», не прыгает в бок.
        float len = std::sqrt(lat * lat + fwd * fwd + dy * dy);
        if (len < 1e-4f)
        {
            s.px = 0; s.py = 0; s.pz = -1;
        }
        else
        {
            float k = minDist > 0.001f ? Clamp(horiz / minDist, 0.0f, 1.0f) : 1.0f; // вплотную — к центру
            s.px = lat / len * k;
            s.py = dy / len * k * 0.5f;
            s.pz = -fwd / len * (0.35f + 0.65f * k) - (1.0f - k) * 0.5f;
        }
        return s;
    }

    // Плавный подход значения к цели: rise/fall — доли «полного хода» (0..1) в секунду.
    inline float Slew(float cur, float target, float rise, float fall, float dt)
    {
        if (target > cur)
            return std::min(target, cur + rise * dt);
        return std::max(target, cur - fall * dt);
    }

    // Скорость затухания по времени: fade за t секунд -> доля в секунду. t <= 0 — мгновенно.
    inline float RateFromTime(float seconds) { return seconds <= 0.0005f ? 1000.0f : 1.0f / seconds; }

    // Ducking: пока на шине-триггере что-то звучит, шина-цель приглушается до amount (0..1).
    struct Duck
    {
        int target = 0, trigger = 0;
        float amount = 0.4f;   // во сколько раз громкость цели при активном триггере
        float attack = 0.15f;  // сек до полного приглушения
        float release = 0.8f;  // сек до возврата
        float current = 1.0f;  // текущий множитель
        void Update(bool triggerActive, float dt)
        {
            float to = triggerActive ? amount : 1.0f;
            float span = std::max(0.001f, 1.0f - amount);
            float rate = (triggerActive ? span / std::max(attack, 0.001f) : span / std::max(release, 0.001f));
            current = Slew(current, to, rate, rate, dt);
        }
    };
}

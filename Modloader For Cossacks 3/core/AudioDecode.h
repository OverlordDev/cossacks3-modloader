#pragma once

// Декодеры звука: WAV, OGG Vorbis, MP3, FLAC -> PCM 16 бит, интерлив, 1 или 2 канала.
// Не зависит ни от игры, ни от OpenAL: проверяется отдельно (tools/audio_test).
// Библиотеки: dr_wav / dr_mp3 / dr_flac (public domain), stb_vorbis (public domain) — external/audio.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace AudioDecode
{
    struct Format
    {
        int channels = 0;        // 1 или 2 (больше каналов сводится к стерео)
        int sampleRate = 0;
        int64_t totalFrames = -1; // -1 — неизвестно (до FrameCount())
    };

    class Source
    {
    public:
        virtual ~Source() = default;
        const Format& Info() const { return m_info; }
        // Читает до frames кадров в out (frames * channels int16). Вернёт 0 в конце потока.
        virtual int64_t Read(int16_t* out, int64_t frames) = 0;
        virtual bool Rewind() = 0;
        virtual bool Seek(int64_t frame) = 0;
        // Длина в кадрах; для MP3 считается один раз по всему файлу (может занять время).
        virtual int64_t FrameCount() { return m_info.totalFrames; }

    protected:
        Format m_info;
    };

    // Путь в UTF-8 или широкая строка. Формат определяется по заголовку файла, расширение — подсказка.
    // nullptr — не удалось (причина в *error).
    std::unique_ptr<Source> Open(const std::wstring& path, std::string* error);

    // Декодирует всё (не больше maxFrames кадров, 0 — без ограничения). false — не удалось или слишком длинно.
    bool DecodeAll(Source& src, std::vector<int16_t>& pcm, int64_t maxFrames, std::string* error);

    // Для тестов и инструментов: «есть ли декодер для этого файла» по заголовку.
    const char* Sniff(const std::wstring& path); // "wav" / "ogg" / "mp3" / "flac" / nullptr
}

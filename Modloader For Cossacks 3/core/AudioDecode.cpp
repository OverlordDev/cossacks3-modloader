#include "pch.h"
#include "AudioDecode.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <windows.h>

// stb_vorbis собирается отдельно как C (external/audio/stb_vorbis.c); здесь только объявления.
#define STB_VORBIS_HEADER_ONLY
#include "audio/stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY

// dr_libs подключаются одним заголовком: реализации живут в этом файле.
#define DR_WAV_IMPLEMENTATION
#include "audio/dr_wav.h"
#define DR_MP3_IMPLEMENTATION
#include "audio/dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#include "audio/dr_flac.h"

namespace AudioDecode
{
    namespace
    {
        FILE* OpenFile(const std::wstring& path)
        {
            FILE* f = nullptr;
            return _wfopen_s(&f, path.c_str(), L"rb") == 0 ? f : nullptr;
        }

        // Многоканальный звук сводим к стерео: берём передние левый и правый.
        void Downmix(const int16_t* in, int inCh, int64_t frames, int16_t* out)
        {
            for (int64_t i = 0; i < frames; ++i)
            {
                out[i * 2] = in[i * inCh];
                out[i * 2 + 1] = in[i * inCh + 1];
            }
        }

        // Общая часть: декодер отдаёт «родное» число каналов, а мы — не больше двух.
        class Base : public Source
        {
        protected:
            int m_srcChannels = 0;
            std::vector<int16_t> m_scratch;

            // Читает frames кадров «родного» формата в buf, возвращает прочитанное.
            virtual int64_t ReadNative(int16_t* buf, int64_t frames) = 0;

        public:
            int64_t Read(int16_t* out, int64_t frames) override
            {
                if (frames <= 0)
                    return 0;
                if (m_srcChannels <= 2)
                    return ReadNative(out, frames);
                m_scratch.resize(static_cast<size_t>(frames) * m_srcChannels);
                int64_t got = ReadNative(m_scratch.data(), frames);
                Downmix(m_scratch.data(), m_srcChannels, got, out);
                return got;
            }
        };

        // ---------- WAV ----------
        class WavSource final : public Base
        {
            drwav m_wav{};
            bool m_open = false;

        public:
            bool Open(const std::wstring& path, std::string* err)
            {
                if (!drwav_init_file_w(&m_wav, path.c_str(), nullptr))
                {
                    if (err)
                        *err = "not a readable WAV file";
                    return false;
                }
                m_open = true;
                m_srcChannels = static_cast<int>(m_wav.channels);
                if (m_srcChannels < 1)
                {
                    if (err)
                        *err = "WAV has no channels";
                    return false;
                }
                m_info.channels = std::min(m_srcChannels, 2);
                m_info.sampleRate = static_cast<int>(m_wav.sampleRate);
                m_info.totalFrames = static_cast<int64_t>(m_wav.totalPCMFrameCount);
                return true;
            }
            ~WavSource() override
            {
                if (m_open)
                    drwav_uninit(&m_wav);
            }
            int64_t ReadNative(int16_t* buf, int64_t frames) override
            {
                return static_cast<int64_t>(drwav_read_pcm_frames_s16(&m_wav, static_cast<drwav_uint64>(frames), buf));
            }
            bool Rewind() override { return Seek(0); }
            bool Seek(int64_t frame) override
            {
                return drwav_seek_to_pcm_frame(&m_wav, static_cast<drwav_uint64>(std::max<int64_t>(frame, 0))) != 0;
            }
        };

        // ---------- MP3 ----------
        class Mp3Source final : public Base
        {
            drmp3 m_mp3{};
            bool m_open = false;
            bool m_counted = false;

        public:
            bool Open(const std::wstring& path, std::string* err)
            {
                if (!drmp3_init_file_w(&m_mp3, path.c_str(), nullptr))
                {
                    if (err)
                        *err = "not a readable MP3 file";
                    return false;
                }
                m_open = true;
                m_srcChannels = static_cast<int>(m_mp3.channels);
                m_info.channels = std::min(m_srcChannels, 2);
                m_info.sampleRate = static_cast<int>(m_mp3.sampleRate);
                return m_info.channels >= 1;
            }
            ~Mp3Source() override
            {
                if (m_open)
                    drmp3_uninit(&m_mp3);
            }
            int64_t ReadNative(int16_t* buf, int64_t frames) override
            {
                return static_cast<int64_t>(drmp3_read_pcm_frames_s16(&m_mp3, static_cast<drmp3_uint64>(frames), buf));
            }
            bool Rewind() override { return Seek(0); }
            bool Seek(int64_t frame) override
            {
                return drmp3_seek_to_pcm_frame(&m_mp3, static_cast<drmp3_uint64>(std::max<int64_t>(frame, 0))) != 0;
            }
            int64_t FrameCount() override
            {
                if (!m_counted)
                {
                    m_counted = true;
                    m_info.totalFrames = static_cast<int64_t>(drmp3_get_pcm_frame_count(&m_mp3));
                    drmp3_seek_to_pcm_frame(&m_mp3, 0);
                }
                return m_info.totalFrames;
            }
        };

        // ---------- FLAC ----------
        class FlacSource final : public Base
        {
            drflac* m_flac = nullptr;

        public:
            bool Open(const std::wstring& path, std::string* err)
            {
                m_flac = drflac_open_file_w(path.c_str(), nullptr);
                if (!m_flac)
                {
                    if (err)
                        *err = "not a readable FLAC file";
                    return false;
                }
                m_srcChannels = static_cast<int>(m_flac->channels);
                m_info.channels = std::min(m_srcChannels, 2);
                m_info.sampleRate = static_cast<int>(m_flac->sampleRate);
                m_info.totalFrames = static_cast<int64_t>(m_flac->totalPCMFrameCount);
                return m_info.channels >= 1;
            }
            ~FlacSource() override
            {
                if (m_flac)
                    drflac_close(m_flac);
            }
            int64_t ReadNative(int16_t* buf, int64_t frames) override
            {
                return static_cast<int64_t>(drflac_read_pcm_frames_s16(m_flac, static_cast<drflac_uint64>(frames), buf));
            }
            bool Rewind() override { return Seek(0); }
            bool Seek(int64_t frame) override
            {
                return drflac_seek_to_pcm_frame(m_flac, static_cast<drflac_uint64>(std::max<int64_t>(frame, 0))) != 0;
            }
        };

        // ---------- OGG Vorbis ----------
        class OggSource final : public Source
        {
            stb_vorbis* m_v = nullptr;
            int m_srcChannels = 0;

        public:
            bool Open(const std::wstring& path, std::string* err)
            {
                FILE* f = OpenFile(path); // stb_vorbis сам закроет (close_on_free)
                if (!f)
                {
                    if (err)
                        *err = "cannot open file";
                    return false;
                }
                int e = 0;
                m_v = stb_vorbis_open_file(f, 1, &e, nullptr);
                if (!m_v)
                {
                    if (err)
                        *err = "not a readable OGG Vorbis file (stb_vorbis error " + std::to_string(e) + ")";
                    return false;
                }
                stb_vorbis_info info = stb_vorbis_get_info(m_v);
                m_srcChannels = info.channels;
                m_info.channels = std::min(info.channels, 2);
                m_info.sampleRate = static_cast<int>(info.sample_rate);
                unsigned len = stb_vorbis_stream_length_in_samples(m_v);
                m_info.totalFrames = len ? static_cast<int64_t>(len) : -1;
                stb_vorbis_seek_start(m_v);
                return m_info.channels >= 1;
            }
            ~OggSource() override
            {
                if (m_v)
                    stb_vorbis_close(m_v);
            }
            int64_t Read(int16_t* out, int64_t frames) override
            {
                if (frames <= 0)
                    return 0;
                // stb_vorbis сам сводит многоканальный звук к запрошенному числу каналов.
                int64_t total = 0;
                while (total < frames)
                {
                    int want = static_cast<int>(std::min<int64_t>(frames - total, 8192));
                    int got = stb_vorbis_get_samples_short_interleaved(
                        m_v, m_info.channels, out + total * m_info.channels, want * m_info.channels);
                    if (got <= 0)
                        break;
                    total += got;
                }
                return total;
            }
            bool Rewind() override { return stb_vorbis_seek_start(m_v) != 0; }
            bool Seek(int64_t frame) override
            {
                return stb_vorbis_seek(m_v, static_cast<unsigned>(std::max<int64_t>(frame, 0))) != 0;
            }
        };

        std::wstring Lower(std::wstring s)
        {
            for (wchar_t& c : s)
                if (c >= L'A' && c <= L'Z')
                    c = static_cast<wchar_t>(c - L'A' + L'a');
            return s;
        }

        bool EndsWith(const std::wstring& s, const wchar_t* suffix)
        {
            size_t n = wcslen(suffix);
            return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
        }
    }

    const char* Sniff(const std::wstring& path)
    {
        FILE* f = OpenFile(path);
        if (!f)
            return nullptr;
        unsigned char h[12] = {};
        size_t n = fread(h, 1, sizeof(h), f);
        fclose(f);
        if (n < 4)
            return nullptr;
        if (!memcmp(h, "RIFF", 4) || !memcmp(h, "RF64", 4))
            return "wav";
        if (!memcmp(h, "OggS", 4))
            return "ogg";
        if (!memcmp(h, "fLaC", 4))
            return "flac";
        if (!memcmp(h, "ID3", 3) || (h[0] == 0xFF && (h[1] & 0xE0) == 0xE0))
            return "mp3";
        // Заголовка не узнали — подсказка по расширению (бывает MP3 без кадра на старте).
        std::wstring p = Lower(path);
        if (EndsWith(p, L".mp3"))
            return "mp3";
        return nullptr;
    }

    std::unique_ptr<Source> Open(const std::wstring& path, std::string* error)
    {
        const char* kind = Sniff(path);
        if (!kind)
        {
            if (error)
            {
                FILE* f = OpenFile(path);
                *error = f ? "unsupported audio format (need wav, ogg, mp3 or flac)" : "file not found";
                if (f)
                    fclose(f);
            }
            return nullptr;
        }
        std::string err;
        auto fail = [&]() -> std::unique_ptr<Source> {
            if (error)
                *error = err;
            return nullptr;
        };
        if (!strcmp(kind, "wav"))
        {
            auto s = std::make_unique<WavSource>();
            return s->Open(path, &err) ? std::unique_ptr<Source>(std::move(s)) : fail();
        }
        if (!strcmp(kind, "ogg"))
        {
            auto s = std::make_unique<OggSource>();
            return s->Open(path, &err) ? std::unique_ptr<Source>(std::move(s)) : fail();
        }
        if (!strcmp(kind, "flac"))
        {
            auto s = std::make_unique<FlacSource>();
            return s->Open(path, &err) ? std::unique_ptr<Source>(std::move(s)) : fail();
        }
        auto s = std::make_unique<Mp3Source>();
        return s->Open(path, &err) ? std::unique_ptr<Source>(std::move(s)) : fail();
    }

    bool DecodeAll(Source& src, std::vector<int16_t>& pcm, int64_t maxFrames, std::string* error)
    {
        const int ch = src.Info().channels;
        pcm.clear();
        int64_t reserve = src.Info().totalFrames;
        if (reserve > 0 && (maxFrames == 0 || reserve <= maxFrames))
            pcm.reserve(static_cast<size_t>(reserve) * ch);
        const int64_t kChunk = 16384;
        std::vector<int16_t> buf(static_cast<size_t>(kChunk) * ch);
        int64_t total = 0;
        for (;;)
        {
            int64_t got = src.Read(buf.data(), kChunk);
            if (got <= 0)
                break;
            pcm.insert(pcm.end(), buf.begin(), buf.begin() + static_cast<size_t>(got) * ch);
            total += got;
            if (maxFrames > 0 && total > maxFrames)
            {
                if (error)
                    *error = "clip is longer than the in-memory limit; load it with stream=true";
                pcm.clear();
                return false;
            }
        }
        if (total == 0)
        {
            if (error)
                *error = "file has no audio data";
            return false;
        }
        return true;
    }
}

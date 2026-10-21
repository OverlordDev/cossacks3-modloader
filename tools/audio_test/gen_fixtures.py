# Делает тестовые аудиофайлы для tools/audio_test: синусы разных форматов.
# Нужен: pip install soundfile numpy (libsndfile умеет WAV/OGG/FLAC/MP3).
import os
import sys

import numpy as np
import soundfile as sf


def tone(freq, seconds, rate, channels):
    t = np.arange(int(seconds * rate)) / rate
    mono = 0.4 * np.sin(2 * np.pi * freq * t)
    if channels == 1:
        return mono
    cols = [mono * (0.9 - 0.2 * c) for c in range(channels)]
    return np.stack(cols, axis=1)


def main(out):
    os.makedirs(out, exist_ok=True)
    # (имя, герц, секунды, частота дискретизации, каналы, формат, subtype)
    specs = [
        ("mono16.wav", 440, 1.0, 22050, 1, "WAV", "PCM_16"),
        ("stereo16.wav", 330, 2.0, 44100, 2, "WAV", "PCM_16"),
        ("stereo24.wav", 550, 0.5, 48000, 2, "WAV", "PCM_24"),
        ("float32.wav", 660, 0.5, 44100, 2, "WAV", "FLOAT"),
        ("surround6.wav", 220, 0.5, 44100, 6, "WAV", "PCM_16"),
        ("tone.ogg", 440, 3.0, 44100, 2, "OGG", "VORBIS"),
        ("mono.ogg", 523, 1.0, 22050, 1, "OGG", "VORBIS"),
        ("tone.flac", 392, 1.5, 44100, 2, "FLAC", "PCM_16"),
        ("tone.mp3", 349, 1.5, 44100, 2, "MP3", None),
    ]
    for name, f, s, r, c, fmt, sub in specs:
        data = tone(f, s, r, c)
        kw = {"subtype": sub} if sub else {}
        sf.write(os.path.join(out, name), data, r, format=fmt, **kw)
    # заведомо битые файлы
    with open(os.path.join(out, "garbage.wav"), "wb") as fh:
        fh.write(b"RIFF" + os.urandom(200))
    with open(os.path.join(out, "empty.ogg"), "wb") as fh:
        pass
    with open(os.path.join(out, "text.txt"), "w") as fh:
        fh.write("not audio")
    print("fixtures:", len(os.listdir(out)))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "fixtures")

#pragma once

// Время кадра: хук gdi32!SwapBuffers (конец кадра игры).
namespace FrameStats
{
    bool Install();
    void Update();             // из цикла модлоадера: авто-вывод раз в 5 с, если включён
    void SetAutoReport(bool on);
    void Report(double seconds); // статистика за последние N секунд

    // Итог по кадрам, законченным после момента since (секунды от Now()). Для замеров из Lua (perf.*).
    struct Summary
    {
        size_t frames = 0;
        double seconds = 0, avgFps = 0, avgMs = 0, medianMs = 0, p99Ms = 0, low1Fps = 0, worstMs = 0;
        double avgDraws = 0, avgIndices = 0; // вызовы отрисовки OpenGL 1.1 и индексы в них, в среднем на кадр
    };
    double Now(); // секунды на том же счётчике, что и метки кадров
    bool Measure(double since, Summary* out); // false — кадров меньше двух
}

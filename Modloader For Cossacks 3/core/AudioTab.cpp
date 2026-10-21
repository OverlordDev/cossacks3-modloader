#include "pch.h"
#include "AudioTab.h"
#include "AudioEngine.h"
#include "AudioSynth.h"
#include "Game.h"
#include "NativeCall.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
    // Камера игры: точка, куда она смотрит (на земле), и её положение.
    struct View
    {
        float tx = 0, ty = 0, tz = 0, cx = 0, cy = 0, cz = 0;
        bool valid = false;
    };
    View g_view;
    ULONGLONG g_lastRead = 0;

    bool ReadCamera(View* v)
    {
        auto get = [](const char* name, float out[3]) {
            const NativeCall::Signature* sig = NativeCall::Find(name);
            if (!sig || !sig->error.empty())
                return false;
            NativeCall::Value r;
            std::vector<NativeCall::Value> outs;
            std::string error;
            if (!NativeCall::Invoke(*sig, {}, &r, &error, &outs) || outs.size() != 3)
                return false;
            for (int i = 0; i < 3; ++i)
                out[i] = outs[i].f;
            return true;
        };
        float t[3], c[3];
        if (!get("GetCameraTargetPosition", t) || !get("GetCameraAbsolutePosition", c))
            return false;
        if (!std::isfinite(t[0]) || !std::isfinite(c[0]) || !std::isfinite(t[2]) || !std::isfinite(c[2]))
            return false;
        v->tx = t[0]; v->ty = t[1]; v->tz = t[2];
        v->cx = c[0]; v->cy = c[1]; v->cz = c[2];
        v->valid = true;
        return true;
    }

    int g_beep = 0;

    // Короткий двухтональный сигнал: не спутать со звуками игры.
    int Beep()
    {
        if (g_beep && Audio::Info(g_beep).valid)
            return g_beep;
        AudioSynth::Spec s;
        s.seconds = 0.5f;
        s.rate = 22050;
        s.gain = 0.7f;
        AudioSynth::Layer a;
        a.wave = AudioSynth::Wave::Triangle;
        a.freq = 660.0f;
        a.decay = 0.18f;
        AudioSynth::Layer b = a;
        b.freq = 990.0f;
        b.delay = 0.16f;
        s.layers = { a, b };
        g_beep = Audio::AddPcm(AudioSynth::Synthesize(s), 1, s.rate, "ui.beep");
        return g_beep;
    }

    // Сигнал в мире: side — смещение от фокуса камеры вправо (+) / влево (-) в единицах карты, ahead — вперёд.
    void PlayBeep(bool spatial, float side, float ahead)
    {
        int clip = Beep();
        if (!clip)
            return;
        Audio::PlayParams p;
        p.bus = Audio::BusUi;
        p.priority = 90;
        if (spatial && g_view.valid)
        {
            float fx = g_view.tx - g_view.cx, fz = g_view.tz - g_view.cz;
            float len = std::sqrt(fx * fx + fz * fz);
            if (len < 0.05f)
            {
                fx = 0;
                fz = -1;
            }
            else
            {
                fx /= len;
                fz /= len;
            }
            float rx = -fz, rz = fx; // «вправо» — как в AudioMath.h
            p.spatial = true;
            p.x = g_view.tx + rx * side + fx * ahead;
            p.y = g_view.ty;
            p.z = g_view.tz + rz * side + fz * ahead;
            p.minDist = 10.0f;
            p.maxDist = 400.0f;
        }
        Audio::Play(clip, p);
    }

    const char* const kVanilla[] = { "svgMusic", "svgAmbient", "svgSFX", "svgVoice", "svgInterface" };

    bool VanillaMuted(const char* group)
    {
        const NativeCall::Signature* sig = NativeCall::Find("GetSoundManagerMuteMode");
        if (!sig || !sig->error.empty())
            return false;
        NativeCall::Value g, r;
        g.type = NativeCall::Type::String;
        g.s = group;
        std::string error;
        return NativeCall::Invoke(*sig, { g }, &r, &error) && r.b;
    }

    void SetVanillaMuted(const char* group, bool mute)
    {
        const NativeCall::Signature* sig = NativeCall::Find("SetSoundManagerMuteMode");
        if (!sig || !sig->error.empty())
            return;
        NativeCall::Value g, m, r;
        g.type = NativeCall::Type::String;
        g.s = group;
        m.type = NativeCall::Type::Bool;
        m.b = mute;
        std::string error;
        NativeCall::Invoke(*sig, { g, m }, &r, &error);
    }
}

void AudioTab::Tick()
{
    if (!Game::InGame())
    {
        g_view.valid = false;
        return;
    }
    // Камера читается нативами; 30 раз в секунду хватает с запасом (звуку нужна не точность кадра).
    ULONGLONG now = GetTickCount64();
    if (now - g_lastRead < 33)
        return;
    g_lastRead = now;
    if (!ReadCamera(&g_view))
        return;
    Audio::ListenerConfig cfg = Audio::GetListenerConfig();
    if (cfg.autoUpdate && Audio::Ready())
        Audio::SetListener(g_view.tx, g_view.ty, g_view.tz, g_view.cx, g_view.cy, g_view.cz, cfg.mirror,
                           cfg.heightFactor);
}

void AudioTab::Draw()
{
    Audio::Stats st = Audio::GetStats();
    if (!st.ready)
    {
        ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "Audio is not ready: the game has not created its OpenAL context yet.");
        ImGui::TextDisabled("Waiting... (the game's sound system starts a few seconds after launch)");
        return;
    }
    ImGui::Text("Device: %s", st.device.c_str());
    ImGui::TextDisabled("%s | %s | reverb (EFX): %s%s", st.vendor.c_str(), st.renderer.c_str(),
                        st.efx ? "yes" : "no", st.ownContext ? " | own context" : "");
    ImGui::Text("Voices %d/%d   clips %d   streams %d   played %llu  stolen %llu  dropped %llu", st.voices,
                st.maxVoices, st.clips, st.streams, static_cast<unsigned long long>(st.played),
                static_cast<unsigned long long>(st.stolen), static_cast<unsigned long long>(st.dropped));
    ImGui::ProgressBar(std::min(1.0f, st.peak / 4.0f), ImVec2(-1, 6), "");

    if (ImGui::CollapsingHeader("Mixer", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (int b = 0; b < Audio::BusCount; ++b)
        {
            float gain = b == Audio::BusMaster ? st.master : st.busGain[b];
            bool muted = st.busMuted[b];
            ImGui::PushID(b);
            ImGui::SetNextItemWidth(220);
            if (ImGui::SliderFloat("##g", &gain, 0.0f, 1.5f, "%.2f"))
                Audio::SetBus(b, gain, -1);
            ImGui::SameLine();
            if (ImGui::Checkbox("mute", &muted))
                Audio::SetBus(b, gain, muted ? 1 : 0);
            ImGui::SameLine();
            ImGui::Text("%s", Audio::BusName(b));
            if (st.busDuck[b] < 0.99f)
            {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1, 0.8f, 0.2f, 1), "ducked x%.2f", st.busDuck[b]);
            }
            ImGui::PopID();
        }
        ImGui::TextDisabled("Game sliders (Settings > Sound) are applied to these buses by api/72_audio.lua.");
    }

    if (ImGui::CollapsingHeader("Listener and pan test", ImGuiTreeNodeFlags_DefaultOpen))
    {
        Audio::ListenerConfig cfg = Audio::GetListenerConfig();
        bool changed = false;
        changed |= ImGui::Checkbox("follow the game camera", &cfg.autoUpdate);
        ImGui::SameLine();
        changed |= ImGui::Checkbox("mirror left/right", &cfg.mirror);
        ImGui::SetNextItemWidth(160);
        changed |= ImGui::SliderFloat("camera height weight", &cfg.heightFactor, 0.0f, 2.0f, "%.2f");
        if (changed)
            Audio::SetListenerConfig(cfg);
        if (!g_view.valid)
            ImGui::TextDisabled("Camera is available only inside a match. Beeps below play centred.");
        else
            ImGui::TextDisabled("Focus (%.0f, %.0f)  camera height %.0f", g_view.tx, g_view.tz, g_view.cy - g_view.ty);
        if (ImGui::Button("Beep: centre"))
            PlayBeep(false, 0, 0);
        ImGui::SameLine();
        if (ImGui::Button("Beep: 40 to the RIGHT of the screen"))
            PlayBeep(true, 40.0f, 0.0f);
        ImGui::SameLine();
        if (ImGui::Button("Beep: 40 to the LEFT"))
            PlayBeep(true, -40.0f, 0.0f);
        if (ImGui::Button("Beep: far ahead (150)"))
            PlayBeep(true, 0.0f, 150.0f);
        ImGui::SameLine();
        if (ImGui::Button("Beep: far right (300)"))
            PlayBeep(true, 300.0f, 0.0f);
        ImGui::TextDisabled("If RIGHT is heard in the left ear - tick 'mirror left/right' (and tell the developer).");
    }

    if (ImGui::CollapsingHeader("Game's own sound groups"))
    {
        for (const char* g : kVanilla)
        {
            bool muted = VanillaMuted(g);
            if (ImGui::Checkbox(g, &muted))
                SetVanillaMuted(g, muted);
        }
        ImGui::TextDisabled("The game restores these from your settings when you open Settings > Sound.");
    }

    if (ImGui::CollapsingHeader("Voices", ImGuiTreeNodeFlags_DefaultOpen))
    {
        std::vector<Audio::VoiceInfo> voices = Audio::Voices();
        if (voices.empty())
            ImGui::TextDisabled("(nothing is playing)");
        else if (ImGui::BeginTable("voices", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("id");
            ImGui::TableSetupColumn("bus");
            ImGui::TableSetupColumn("file");
            ImGui::TableSetupColumn("level");
            ImGui::TableSetupColumn("dist");
            ImGui::TableSetupColumn("time");
            ImGui::TableSetupColumn("");
            ImGui::TableHeadersRow();
            for (const Audio::VoiceInfo& v : voices)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%d", v.id);
                ImGui::TableNextColumn();
                ImGui::Text("%s", Audio::BusName(v.bus));
                ImGui::TableNextColumn();
                size_t cut = v.path.find_last_of("/\\");
                ImGui::Text("%s%s%s", cut == std::string::npos ? v.path.c_str() : v.path.c_str() + cut + 1,
                            v.stream ? " [stream]" : "", v.loop ? " [loop]" : "");
                ImGui::TableNextColumn();
                ImGui::ProgressBar(std::min(1.0f, v.effective), ImVec2(60, 8), "");
                ImGui::TableNextColumn();
                if (v.spatial)
                    ImGui::Text("%.0f", v.dist);
                else
                    ImGui::TextDisabled("-");
                ImGui::TableNextColumn();
                ImGui::Text("%.1f", v.time);
                ImGui::TableNextColumn();
                ImGui::PushID(v.id);
                if (ImGui::SmallButton("stop"))
                    Audio::Stop(v.id, 0.1f);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (ImGui::Button("Stop all"))
            Audio::StopAll(-1, 0.2f);
    }
}

#include "pch.h"
#include "GraphicsTab.h"
#include "NativeCall.h"
#include "PostFx.h"
#include "EnvColors.h"
#include "Lights.h"
#include "Gizmo.h"
#include "LuaHost.h"

#include "imgui.h"

#include <cmath>
#include <string>
#include <vector>

namespace
{
    // ---------- нативы одним значением ----------

    bool CallNative(const char* name, const std::vector<NativeCall::Value>& args, NativeCall::Value* out)
    {
        const NativeCall::Signature* sig = NativeCall::Find(name);
        if (!sig || !sig->error.empty() || sig->params.size() != args.size())
            return false;
        std::string error;
        return NativeCall::Invoke(*sig, args, out, &error);
    }

    bool CallNativeOut(const char* name, const std::vector<NativeCall::Value>& args, std::vector<NativeCall::Value>* outs)
    {
        const NativeCall::Signature* sig = NativeCall::Find(name);
        if (!sig || !sig->error.empty() || static_cast<int>(args.size()) != sig->inputCount)
            return false;
        NativeCall::Value r;
        std::string error;
        return NativeCall::Invoke(*sig, args, &r, &error, outs);
    }

    // Boolean-нативы движок отдаёт в поле b, а не в i: через GetInt они всегда читались как «выключено»
    // (флажки Fog/DOF не включались, а камера считала, что свободного вращения нет).
    bool GetBool(const char* name)
    {
        NativeCall::Value r;
        if (!CallNative(name, {}, &r))
            return false;
        return r.type == NativeCall::Type::Bool ? r.b : r.i != 0;
    }

    float GetFloat(const char* name)
    {
        NativeCall::Value r;
        return CallNative(name, {}, &r) ? r.f : 0.0f;
    }

    int GetInt(const char* name)
    {
        NativeCall::Value r;
        return CallNative(name, {}, &r) ? r.i : 0;
    }

    void SetFloat(const char* name, float value)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::Float;
        v.f = value;
        NativeCall::Value r;
        CallNative(name, { v }, &r);
    }

    void SetInt(const char* name, int value)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::Int;
        v.i = value;
        NativeCall::Value r;
        CallNative(name, { v }, &r);
    }

    void SetFloats(const char* name, std::initializer_list<float> values)
    {
        std::vector<NativeCall::Value> args;
        for (float f : values)
        {
            NativeCall::Value v;
            v.type = NativeCall::Type::Float;
            v.f = f;
            args.push_back(v);
        }
        NativeCall::Value r;
        CallNative(name, args, &r);
    }

    std::string GetString(const char* name)
    {
        NativeCall::Value r;
        return CallNative(name, {}, &r) ? r.s : std::string();
    }

    void SetString(const char* name, const std::string& value)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::String;
        v.s = value;
        NativeCall::Value r;
        CallNative(name, { v }, &r);
    }

    void SetBool(const char* name, bool value)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::Bool;
        v.b = value;
        NativeCall::Value r;
        CallNative(name, { v }, &r);
    }

    // Тени, SSAO и FXAA движок берёт из настроек игры, а не из Set*-нативов (см. GfxApi.cpp).
    bool GetOption(const char* option)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::String;
        v.s = option;
        NativeCall::Value r;
        return CallNative("GetProjectOptionAsBoolean", { v }, &r) && r.b;
    }

    void SetSwitch(const char* nativeName, const char* option, bool value)
    {
        SetBool(nativeName, value);
        NativeCall::Value name, on;
        name.type = NativeCall::Type::String;
        name.s = option;
        on.type = NativeCall::Type::Bool;
        on.b = value;
        NativeCall::Value r;
        CallNative("SetProjectOptionAsBoolean", { name, on }, &r);
    }

    // Фокус и угол наклона движок обратно не отдаёт (у геттеров var-параметры), поэтому помним их
    // сами. Значения по умолчанию — как ставит сама игра: фокус 400, наклон -32.
    //
    // Держать их приходится силой: состояние OnResize (data/gui/menu.inc/onresize.inc) при каждом
    // изменении размера окна и на старте партии жёстко возвращает 400 и -32. Поэтому, если игрок
    // что-то подвинул, повторяем установку каждый кадр (g_keepCamera).
    float g_focal = 400.0f;

    // Наклон и поворот движок отдельными нативами не даёт: угол — это то, где камера стоит
    // относительно точки, на которую смотрит. Читаем обе точки и ставим камеру сами.
    float g_pitch = 32.0f;    // градусов над целью
    float g_yaw = 0.0f;
    float g_distance = 100.0f;
    bool g_keepCamera = false;
    // Сдвиг по осям: X/Z — перенос точки взгляда (разово, дальше игрок водит камеру как обычно),
    // Y — подъём над землёй под точкой взгляда (держится, пока включено «Keep»).
    float g_moveX = 0.0f, g_moveZ = 0.0f, g_lift = 0.0f;
    float g_pendingX = 0.0f, g_pendingZ = 0.0f;

    struct View { float pitch, yaw, distance, tx, ty, tz; };

    // Вид «как в игре»: запоминаем один раз, пока камеру ещё не трогали, — к нему возвращает Reset camera.
    // Наклон игра держит -32 (data/cameras/camera.cfg), поэтому его берём не из снимка.
    float g_homeYaw = 0.0f, g_homeDistance = 100.0f;
    bool g_homeSet = false;

    bool ReadView(View* v)
    {
        std::vector<NativeCall::Value> target, camera;
        if (!CallNativeOut("GetCameraTargetPosition", {}, &target) || target.size() != 3)
            return false;
        if (!CallNativeOut("GetCameraAbsolutePosition", {}, &camera) || camera.size() != 3)
            return false;
        v->tx = target[0].f; v->ty = target[1].f; v->tz = target[2].f;
        float dx = camera[0].f - v->tx, dy = camera[1].f - v->ty, dz = camera[2].f - v->tz;
        v->distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        v->pitch = static_cast<float>(atan2(dy, std::sqrt(dx * dx + dz * dz)) * 180.0 / 3.14159265358979);
        v->yaw = static_cast<float>(atan2(dx, dz) * 180.0 / 3.14159265358979);
        return v->distance > 0.01f;
    }

    void ApplyView()
    {
        View v;
        if (!ReadView(&v))
            return;
        v.tx += g_pendingX;
        v.tz += g_pendingZ;
        g_pendingX = g_pendingZ = 0.0f;
        if (g_lift != 0.0f)
        {
            // Высота — от земли, а не от прошлого кадра: иначе подъём копился бы каждый кадр.
            NativeCall::Value x, z, ground;
            x.type = z.type = NativeCall::Type::Float;
            x.f = v.tx;
            z.f = v.tz;
            if (CallNative("RayCastHeight", { x, z }, &ground))
                v.ty = ground.f + g_lift;
        }
        double pitch = g_pitch * 3.14159265358979 / 180.0;
        double yaw = g_yaw * 3.14159265358979 / 180.0;
        double flat = cos(pitch) * g_distance;
        std::vector<NativeCall::Value> args;
        for (float f : { v.tx, v.ty, v.tz,
                         static_cast<float>(v.tx + flat * sin(yaw)),
                         static_cast<float>(v.ty + sin(pitch) * g_distance),
                         static_cast<float>(v.tz + flat * cos(yaw)) })
        {
            NativeCall::Value a;
            a.type = NativeCall::Type::Float;
            a.f = f;
            args.push_back(a);
        }
        // Просто поставить камеру мало: движок считает «влево» и «вперёд» по своему внутреннему
        // состоянию камеры, и после разворота управление оказывается зеркальным. Поэтому кладём вид
        // в именованную камеру, приводим к понятному движку виду и загружаем — так поворачивается
        // и состояние тоже.
        static bool slotCreated = false;
        NativeCall::Value slot;
        slot.type = NativeCall::Type::String;
        slot.s = "@modloader";
        NativeCall::Value r;
        if (!slotCreated)
        {
            CallNative("AddCameraInfo", { slot }, &r);
            slotCreated = true;
        }

        NativeCall::Value smoothing;
        smoothing.type = NativeCall::Type::Bool;
        smoothing.b = false; // ставим каждый кадр, сглаживание тут только мешает
        CallNative("SetCameraInfoSmoothingChange", { smoothing }, &r);

        std::vector<NativeCall::Value> saveArgs{ slot };
        saveArgs.insert(saveArgs.end(), args.begin(), args.end());
        CallNative("CameraInfoSaveWithProperties", saveArgs, &r);
        CallNative(GetBool("GetCameraFreeRotationMode") ? "CameraInfoNormalizeToFreeRotation"
                                                       : "CameraInfoNormalizeToElastic", { slot }, &r);
        CallNative("CameraInfoLoadToCurrentView", { slot }, &r);
    }

    // ---------- поля пресета ----------

    float Field(const char* name)
    {
        PostFx::Value v;
        std::string error;
        return PostFx::Get(-1, name, &v, &error) ? static_cast<float>(v.number) : 0.0f;
    }

    // Последняя ошибка записи: без неё ползунки при сбое просто молча «не работали».
    std::string g_lastError;

    void SetField(const char* name, float value)
    {
        PostFx::Value v;
        v.type = PostFx::Type::Float;
        v.number = value;
        std::string error;
        if (!PostFx::Set(-1, name, v, &error) || !PostFx::Apply(-1, &error)) // Apply — иначе до шейдеров не доедет
            g_lastError = error;
        else
            g_lastError.clear();
    }

    // Ползунок поверх поля пресета: значение читаем у движка, пишем только при изменении.
    bool FieldSlider(const char* label, const char* field, float min, float max, const char* hint = nullptr)
    {
        float value = Field(field);
        bool changed = ImGui::SliderFloat(label, &value, min, max, "%.3f");
        if (changed)
            SetField(field, value);
        if (hint && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s\n(%s)", hint, field);
        return changed;
    }

    // ---------- Copy as Lua ----------

    std::string Num(float v)
    {
        char buf[32];
        sprintf_s(buf, "%.4g", v);
        return buf;
    }

    std::string LuaSnippet()
    {
        std::string s;
        s += "gfx.preset{ brightness = " + Num(Field("ContrastBright")) +
             ", saturation = " + Num(Field("ContrastSaturate")) +
             ", contrast = " + Num(Field("ContrastContrast")) +
             ", bloom = " + Num(Field("TMBlurOpacity")) +
             ", hdr = " + Num(Field("TMHDRIntencity")) +
             ", vignetteInner = " + Num(Field("ContrastVignetteInner")) +
             ", vignetteOuter = " + Num(Field("ContrastVignetteOuter")) +
             ", ssaoRange = " + Num(Field("SSAORange")) +
             ", ssaoPower = " + Num(Field("SSAOMultiplier")) + " }\n";
        s += std::string("gfx.post{ ssao = ") + (GetOption("SSAOEnable") ? "true" : "false") +
             ", dof = " + (GetBool("GetDOFEnable") ? "true" : "false") + " }\n";
        s += std::string("gfx.render{ fxaa = ") + (GetOption("FXAAEnable") ? "true" : "false") + " }\n";
        s += std::string("gfx.shadows{ enabled = ") + (GetOption("ShadowMapEnabled") ? "true" : "false") +
             ", size = " + std::to_string(GetInt("GetShadowMapSize")) + " }\n";
        s += "gfx.camera{ focal = { " + Num(g_focal) + ", " + Num(g_focal) + ", 0.5 } }\n";
        s += "gfx.camera.look{ pitch = " + Num(g_pitch) + ", yaw = " + Num(g_yaw) +
             ", distance = " + Num(g_distance) + " }\n";
        s += std::string("gfx.fog{ enabled = ") + (GetBool("GetFogEnable") ? "true" : "false") +
             ", density = " + Num(GetFloat("GetCameraDynFogDensity")) +
             ", power = " + Num(GetFloat("GetCameraDynFogPower")) + " }\n";
        return s;
    }
}

void GraphicsTab::Draw()
{
    int count = PostFx::Count();
    if (count <= 0)
    {
        ImGui::TextDisabled("Post-processing is not loaded yet — start a game.");
        return;
    }

    // ---------- пресет ----------
    int current = PostFx::Current();
    std::string preview = PostFx::Name(-1);
    if (ImGui::BeginCombo("Preset", preview.c_str()))
    {
        for (int i = 0; i < count; ++i)
        {
            std::string name = PostFx::Name(i);
            if (ImGui::Selectable((name + "##" + std::to_string(i)).c_str(), i == current))
                SetInt("SetCurrentHDRIndex", i);
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Presets come from data/posteffects/posteffects.lib.\n"
                          "A mod can add its own through assets/data/posteffects/posteffects.lib.");

    ImGui::TextDisabled("Changes are live and not saved — use Copy as Lua to keep them in a mod.");
    if (!g_lastError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Last write failed: %s", g_lastError.c_str());

    // Конвейер пост-обработки: если он выключен, ползунки ниже ничего не покажут на экране.
    PostFx::Status st = PostFx::GetStatus();
    if (st.valid)
    {
        bool working = st.hdrType == 1 && st.hardware && st.phdrEnabled;
        ImGui::TextColored(working ? ImVec4(0.5f, 0.9f, 0.5f, 1.0f) : ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                           "Pipeline: HDR type %d, GPU support %s, preset enabled %s",
                           st.hdrType, st.hardware ? "yes" : "NO", st.phdrEnabled ? "yes" : "NO");
        if (st.hdrType != 1)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Turn on HDR"))
            {
                PostFx::EnableHdrPipeline();
                NativeCall::Value name, value;
                name.type = value.type = NativeCall::Type::String;
                name.s = "HDRType";
                value.s = "htPseudoHDR";
                NativeCall::Value r;
                CallNative("SetProjectOptionAsString", { name, value }, &r);
            }
        }
        if (!st.hardware && ImGui::IsItemHovered())
            ImGui::SetTooltip("The game could not enable post-processing on this GPU.");
    }

    // ---------- цвет ----------
    ImGui::SeparatorText("Colour");
    FieldSlider("Brightness", "ContrastBright", 0.5f, 2.0f);
    FieldSlider("Saturation", "ContrastSaturate", 0.0f, 2.0f, "0 — чёрно-белое, 1 — как в игре");
    FieldSlider("Contrast", "ContrastContrast", 0.5f, 2.0f);

    // ---------- свечение ----------
    ImGui::SeparatorText("Bloom / HDR");
    FieldSlider("Bloom", "TMBlurOpacity", 0.0f, 0.5f, "Сила свечения ярких мест");
    FieldSlider("HDR intensity", "TMHDRIntencity", 0.5f, 4.0f);
    FieldSlider("Bright max", "TMBrightMax", 0.5f, 4.0f);
    FieldSlider("Blur offset", "BlurOffset", 0.0f, 0.02f, "Радиус размытия для свечения");

    // ---------- виньетка ----------
    ImGui::SeparatorText("Vignette");
    FieldSlider("Inner", "ContrastVignetteInner", 0.0f, 2.0f, "Где начинается затемнение по краям");
    FieldSlider("Outer", "ContrastVignetteOuter", 0.0f, 3.0f);
    FieldSlider("Fade", "ContrastVignetteAdjust", 0.5f, 2.0f);

    // ---------- эффекты ----------
    ImGui::SeparatorText("Effects");
    bool ssao = GetOption("SSAOEnable");
    if (ImGui::Checkbox("SSAO", &ssao))
        SetSwitch("SetSSAOEnable", "SSAOEnable", ssao);
    ImGui::SameLine();
    bool fxaa = GetOption("FXAAEnable");
    if (ImGui::Checkbox("FXAA", &fxaa))
        SetSwitch("SetFXAAEnable", "FXAAEnable", fxaa);
    ImGui::SameLine();
    bool dof = GetBool("GetDOFEnable");
    if (ImGui::Checkbox("DOF", &dof))
        SetBool("SetDOFEnable", dof);

    if (ssao)
    {
        FieldSlider("SSAO range", "SSAORange", 1.0f, 64.0f, "Радиус затенения в углах и щелях");
        FieldSlider("SSAO power", "SSAOMultiplier", 100.0f, 20000.0f);
        FieldSlider("SSAO cap", "SSAOCap", 0.0f, 2.0f);
    }
    if (dof)
    {
        FieldSlider("Focal length", "FocalLength", 16.0f, 1024.0f);
        FieldSlider("Near", "FocalDNear", 16.0f, 2048.0f);
        FieldSlider("Far", "FocalDFar", 16.0f, 2048.0f);
    }

    // ---------- тени ----------
    ImGui::SeparatorText("Shadows");
    bool shadows = GetOption("ShadowMapEnabled");
    if (ImGui::Checkbox("Shadows##on", &shadows))
        SetSwitch("SetShadowEnabled", "ShadowMapEnabled", shadows);
    if (shadows)
    {
        static const int kSizes[] = { 1024, 2048, 4096, 8192 };
        int size = GetInt("GetShadowMapSize");
        if (ImGui::BeginCombo("Shadow map", std::to_string(size).c_str()))
        {
            for (int s : kSizes)
                if (ImGui::Selectable(std::to_string(s).c_str(), s == size))
                    SetInt("SetShadowMapSize", s);
            ImGui::EndCombo();
        }
    }

    // ---------- туман ----------
    ImGui::SeparatorText("Fog");
    bool fog = GetBool("GetFogEnable");
    if (ImGui::Checkbox("Fog##on", &fog))
        SetBool("SetFogEnable", fog);
    if (fog)
    {
        float density = GetFloat("GetCameraDynFogDensity");
        if (ImGui::SliderFloat("Density", &density, 0.0f, 5.0f, "%.2f"))
            SetFloat("SetCameraDynFogDensity", density);
        float power = GetFloat("GetCameraDynFogPower");
        if (ImGui::SliderFloat("Power", &power, 0.0f, 4.0f, "%.2f"))
            SetFloat("SetCameraDynFogPower", power);
    }

    // ---------- цвет солнца и тумана ----------
    // Поля статической цветовой таблицы окружения (data/env/colors/colors.lib), см. EnvColors.h.
    ImGui::SeparatorText("Sun / sky colour");
    int tables = EnvColors::Count();
    int table = EnvColors::Current();
    if (tables > 0)
    {
        static const char* kTableNames[] = { "default", "yellow", "red", "blue", "gray", "dark", "winter", "desert" };
        std::string preview = table < 0 ? "time-of-day palette" :
            (table < 8 ? std::string(kTableNames[table]) : "table " + std::to_string(table));
        if (ImGui::BeginCombo("Colour table", preview.c_str()))
        {
            if (ImGui::Selectable("time-of-day palette", table < 0))
                SetInt("SetCurrentColorTableIndex", -1);
            for (int i = 0; i < tables; ++i)
            {
                std::string name = i < 8 ? kTableNames[i] : "table " + std::to_string(i);
                if (ImGui::Selectable((name + "##t" + std::to_string(i)).c_str(), i == table))
                    SetInt("SetCurrentColorTableIndex", i);
            }
            ImGui::EndCombo();
        }
        if (table >= 0)
        {
            struct ColorRow { const char* label; const char* field; };
            static const ColorRow kRows[] = {
                { "Sun diffuse", "LSDiffuse" }, { "Sun ambient", "LSAmbient" }, { "Sun specular", "LSSpecular" },
                { "Ambient", "Ambient" }, { "Fog colour", "Fog" },
                { "Sky top", "SkyDomeTop" }, { "Sky horizon", "SkyDomeHorizon" }, { "Clouds", "CloudColor" },
            };
            for (const ColorRow& row : kRows)
            {
                std::vector<double> c;
                if (!EnvColors::Get(-1, row.field, &c, nullptr) || c.size() != 4)
                    continue;
                float rgb[3] = { static_cast<float>(c[0] / 255.0), static_cast<float>(c[1] / 255.0),
                                 static_cast<float>(c[2] / 255.0) };
                if (ImGui::ColorEdit3(row.label, rgb, ImGuiColorEditFlags_NoInputs))
                {
                    std::vector<double> value = { rgb[0] * 255.0, rgb[1] * 255.0, rgb[2] * 255.0 };
                    std::string error;
                    if (!EnvColors::Set(-1, row.field, value, &error))
                        g_lastError = error;
                }
            }
            std::vector<double> startV, endV;
            if (EnvColors::Get(-1, "FogStart", &startV, nullptr) && EnvColors::Get(-1, "FogEnd", &endV, nullptr))
            {
                float start = static_cast<float>(startV[0]), end = static_cast<float>(endV[0]);
                std::string error;
                if (ImGui::SliderFloat("Fog start", &start, 0.0f, 3000.0f, "%.0f"))
                    EnvColors::Set(-1, "FogStart", { static_cast<double>(start) }, &error);
                if (ImGui::SliderFloat("Fog end", &end, 0.0f, 3000.0f, "%.0f"))
                    EnvColors::Set(-1, "FogEnd", { static_cast<double>(end) }, &error);
            }
        }
        else
            ImGui::TextDisabled("Pick a table to edit the colours (the palette follows the time of day).");
    }

    // ---------- камера ----------
    // Фокус и углы наклона движок обратно не отдаёт (у геттеров var-параметры), поэтому помним
    // их сами. Стартовые значения — как в data/cameras/camera.cfg: зума нет, наклон всегда -32.
    ImGui::SeparatorText("Camera");

    // Пока не трогали — показываем то, что у камеры сейчас, чтобы ползунки не врали.
    if (!g_keepCamera)
    {
        View v;
        if (ReadView(&v))
        {
            g_pitch = v.pitch;
            g_yaw = v.yaw;
            g_distance = v.distance;
            if (!g_homeSet)
            {
                g_homeYaw = v.yaw;
                g_homeDistance = v.distance;
                g_homeSet = true;
            }
        }
        std::vector<NativeCall::Value> focal; // var-параметры: min, max, power
        if (CallNativeOut("GetCameraFocalLengthInfo", {}, &focal) && !focal.empty() && focal[0].f > 1.0f)
            g_focal = focal[0].f;
    }

    bool viewChanged = ImGui::SliderFloat("Tilt", &g_pitch, 5.0f, 85.0f, "%.0f°");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Угол над целью. В игре всегда 32° — угол не менялся никогда.");
    viewChanged |= ImGui::SliderFloat("Rotate", &g_yaw, -180.0f, 180.0f, "%.0f°");
    viewChanged |= ImGui::SliderFloat("Distance", &g_distance, 20.0f, 400.0f, "%.0f");

    // Сдвиг камеры по осям. X/Z тянутся мышью (Ctrl+клик — ввести число), Y — высота над землёй.
    // Сдвиг — разовый: Keep не включает, углы и зум остаются игровыми.
    float oldX = g_moveX, oldZ = g_moveZ;
    bool moved = false;
    if (ImGui::DragFloat("Move X", &g_moveX, 0.5f, -1000.0f, 1000.0f, "%.1f"))
    {
        g_pendingX += g_moveX - oldX;
        moved = true;
    }
    if (ImGui::DragFloat("Move Z", &g_moveZ, 0.5f, -1000.0f, 1000.0f, "%.1f"))
    {
        g_pendingZ += g_moveZ - oldZ;
        moved = true;
    }
    if (moved && !viewChanged && !g_keepCamera)
        ApplyView();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Перенос точки, на которую смотрит камера. Тянуть мышью, Ctrl+клик — ввести число.");
    viewChanged |= ImGui::SliderFloat("Height (Y)", &g_lift, -20.0f, 200.0f, "%.1f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Подъём камеры вместе с точкой взгляда над землёй. 0 — как в игре.");
    if (viewChanged)
    {
        g_keepCamera = true;
        ApplyView();
    }

    // Поле зрения: этим игра делает скрытый зум на Ctrl+колесо.
    if (ImGui::SliderFloat("Field of view (focal)", &g_focal, 150.0f, 900.0f, "%.0f"))
        SetFloats("SetCameraFocalLengthInfo", { g_focal, g_focal, 0.5f });
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("400 — как в игре. Меньше — шире обзор, больше — ближе.");

    ImGui::Checkbox("Keep against the game", &g_keepCamera);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Игра возвращает камеру к своему углу каждый кадр.\n"
                          "С галочкой модлоадер ставит её обратно.");

    if (ImGui::Button("Reset camera"))
    {
        g_keepCamera = false;
        g_focal = 400.0f;
        g_moveX = g_moveZ = g_lift = 0.0f;
        g_pendingX = g_pendingZ = 0.0f;
        SetString("SetCameraPropertiesFromFile", GetString("GetCameraPropertieFileName"));
        // Файл возвращает только свойства камеры (фокус, пределы), а положение остаётся там, где его
        // оставили ползунки, — поэтому угол, поворот и дистанцию возвращаем сами.
        g_pitch = 32.0f;
        g_yaw = g_homeYaw;
        g_distance = g_homeDistance;
        ApplyView();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("свойства из data/cameras/camera.cfg + угол 32°, как в игре");

    // ---------- перенос в мод ----------
    ImGui::SeparatorText("");
    if (ImGui::Button("Copy as Lua"))
        ImGui::SetClipboardText(LuaSnippet().c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("вставить в client.lua мода");
}

// Каждый кадр из Overlay: возвращаем свои значения после того, как игра их сбросила.
void GraphicsTab::Tick()
{
    if (!g_keepCamera)
        return;
    SetFloats("SetCameraFocalLengthInfo", { g_focal, g_focal, 0.5f });
    ApplyView();
}

// ---------- вкладка Light: ночь и самодельные источники света ----------
// Всё крутится прямо в игре: ночь через gfx.night (Lua, та же логика, что в консоли), источники — напрямую.
namespace
{
    // Ночь включаем/обновляем строкой Lua в окружении консоли (там есть gfx).
    void ApplyNight(float level, const float moon[3], bool fog, bool post)
    {
        char code[256];
        sprintf_s(code, "gfx.night{ level = %.3f, moon = { %.0f, %.0f, %.0f }, fog = %s, post = %s }", level,
                  moon[0] * 255.0f, moon[1] * 255.0f, moon[2] * 255.0f, fog ? "true" : "false",
                  post ? "true" : "false");
        bool ok = false;
        std::string out = LuaHost::EvalJson(code, &ok);
        if (!ok)
            g_lastError = "night: " + out;
    }

    void DayAgain()
    {
        bool ok = false;
        LuaHost::EvalJson("gfx.night(false)", &ok);
    }

    // Куда сейчас смотрит камера: сюда ставим новый источник.
    bool CameraTarget(float* x, float* y, float* z)
    {
        if (Gizmo::ViewCenter(x, y, z)) // точка земли в центре экрана — GetCameraTargetPosition в части режимов камеры далеко
            return true;
        std::vector<NativeCall::Value> t;
        if (!CallNativeOut("GetCameraTargetPosition", {}, &t) || t.size() != 3)
            return false;
        *x = t[0].f;
        *y = t[1].f;
        *z = t[2].f;
        return true;
    }
}

void GraphicsTab::DrawLights()
{
    // ---------- состояние прохода ----------
    Lights::Stats st = Lights::GetStats();
    std::string error = Lights::LastError();
    if (!error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Light pass is off: %s", error.c_str());
    else if (Lights::List().empty())
        ImGui::TextDisabled("No lights yet - press \"Add light at camera\".");
    else if (st.frames == 0)
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                           "Light pass has not run yet (%lu skipped%s%s). Turn on HDR in the Graphics tab.",
                           st.skipped, st.skipped ? ": " : "", st.skipped ? st.skipReason : "");
    else
        ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f),
                           "Light pass running: scene FBO %d (colour #%d, depth #%d), %dx%d, GL error 0x%X",
                           st.sceneFbo, st.colorTex, st.depthTex, st.width, st.height, st.glError);

    bool enabled = Lights::Enabled();
    if (ImGui::Checkbox("Lights on", &enabled))
        Lights::SetEnabled(enabled);
    ImGui::SameLine();
    bool debug = Lights::Debug();
    if (ImGui::Checkbox("Debug (bright additive)", &debug))
        Lights::SetDebug(debug);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Light is drawn as plain bright colour ADDED to the picture, so it washes the\n"
                          "textures out by design. Only for seeing where a light falls; switch it off to judge looks.");
    float fill = Lights::Fill();
    if (ImGui::SliderFloat("Glow", &fill, 0.0f, 4.0f, "%.2f"))
        Lights::SetFill(fill);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Adds brightness in the colour of the texture itself (tinted by the light colour).\n"
                          "This is what makes a lamp visible at night. Raise it for a stronger light.");
    float gain = Lights::Gain();
    if (ImGui::SliderFloat("Multiply", &gain, 0.0f, 20.0f, "%.1f"))
        Lights::SetGain(gain);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Scene colour times the light: keeps textures exactly, but a dark scene stays dark.");
    if (debug)
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "Debug is on: colours are washed out on purpose.");

    // ---------- ночь ----------
    ImGui::SeparatorText("Night");
    static float level = 1.0f;
    static float moon[3] = { 60.0f / 255.0f, 80.0f / 255.0f, 140.0f / 255.0f };
    static bool nightFog = true, nightPost = true, nightOn = false;
    bool changed = false;
    changed |= ImGui::SliderFloat("Darkness", &level, 0.0f, 1.0f, "%.2f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("0 - day, 1 - full night. Edits the current colour table; Day restores it.");
    changed |= ImGui::ColorEdit3("Moonlight", moon, ImGuiColorEditFlags_NoInputs);
    changed |= ImGui::Checkbox("Close the fog in", &nightFog);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Night post-processing", &nightPost);
    if (ImGui::Button("Night"))
    {
        nightOn = true;
        ApplyNight(level, moon, nightFog, nightPost);
    }
    ImGui::SameLine();
    if (ImGui::Button("Day"))
    {
        nightOn = false;
        DayAgain();
    }
    // Пока ночь включена, любое движение ползунков применяется сразу.
    if (changed && nightOn)
    {
        // gfx.night запоминает исходное один раз; при смене fog/post сначала возвращаем день, потом ночь заново.
        DayAgain();
        ApplyNight(level, moon, nightFog, nightPost);
    }

    // ---------- тени ----------
    ImGui::SeparatorText("Shadows");
    {
        Lights::Shadows sh = Lights::GetShadows();
        bool shEdited = false;
        shEdited |= ImGui::SliderFloat("Shadow strength", &sh.strength, 0.0f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("0 = no shadows. Shadows are traced through the screen depth: everything you can see casts\n"
                              "one (buildings, units, trees, terrain); hidden or off-screen things do not.");
        shEdited |= ImGui::SliderInt("Shadow steps", &sh.steps, 4, 32);
        shEdited |= ImGui::SliderFloat("Shadow bias", &sh.bias, 0.0f, 2.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Raise it if surfaces shadow themselves (dotted/striped patterns).");
        shEdited |= ImGui::SliderFloat("Shadow thickness", &sh.thickness, 0.5f, 30.0f, "%.1f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Obstacles thicker than this are treated as 'the ray passed behind them'.\n"
                              "Larger = long shadows from tall buildings, but more false shadows.");
        if (shEdited)
            Lights::SetShadows(sh);
    }

    // ---------- источники ----------
    ImGui::SeparatorText("Lights");
    if (ImGui::Button("Add light at camera"))
    {
        Lights::Light l;
        float x, y, z;
        if (CameraTarget(&x, &y, &z))
        {
            l.x = x;
            l.y = y + 8.0f;
            l.z = z;
        }
        if (!Lights::Add(l))
            g_lastError = "at most 16 lights";
    }
    ImGui::SameLine();
    if (ImGui::Button("Add light on nearest object"))
    {
        float x, y, z;
        uint32_t handle = 0;
        if (!CameraTarget(&x, &y, &z))
            g_lastError = "cannot find the middle of the screen";
        else if (!Gizmo::NearestObject(x, z, 40.0f, &handle, nullptr))
            g_lastError = "no object within 40 units of the screen centre";
        else
        {
            Lights::Light l;
            l.follow = handle;
            l.dy = 3.0f;
            if (!Lights::Add(l))
                g_lastError = "at most 16 lights";
            else
                g_lastError.clear();
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Takes the object closest to the middle of the screen; the light then follows it.");
    ImGui::SameLine();
    if (ImGui::Button("Remove all"))
        Lights::Clear();

    int removeId = 0;
    for (const Lights::Light& l : Lights::List())
    {
        Lights::Light v = l;
        ImGui::PushID(l.id);
        ImGui::Separator();
        ImGui::Text("Light %d", l.id);
        bool edited = false;
        if (v.follow)
        {
            ImGui::TextDisabled("Follows object %08X", v.follow);
            float off[3] = { v.dx, v.dy, v.dz };
            if (ImGui::DragFloat3("Offset (x, up, z)", off, 0.1f, -50.0f, 50.0f, "%.1f"))
            {
                v.dx = off[0];
                v.dy = off[1];
                v.dz = off[2];
                edited = true;
            }
            if (ImGui::Button("Detach"))
            {
                v.follow = 0;
                edited = true;
            }
        }
        else
        {
            float pos[3] = { v.x, v.y, v.z };
            if (ImGui::DragFloat3("Position (x, up, z)", pos, 0.5f, -2000.0f, 2000.0f, "%.1f"))
            {
                v.x = pos[0];
                v.y = pos[1];
                v.z = pos[2];
                edited = true;
            }
            if (ImGui::Button("Attach to nearest object"))
            {
                uint32_t handle = 0;
                if (Gizmo::NearestObject(v.x, v.z, 25.0f, &handle, nullptr))
                {
                    v.follow = handle;
                    v.dx = 0;
                    v.dy = 3.0f;
                    v.dz = 0;
                    edited = true;
                    g_lastError.clear();
                }
                else
                    g_lastError = "no object within 25 units of this light";
            }
        }
        edited |= ImGui::SliderFloat("Radius", &v.radius, 5.0f, 300.0f, "%.0f");
        edited |= ImGui::SliderFloat("Intensity", &v.intensity, 0.0f, 8.0f, "%.2f");
        edited |= ImGui::Checkbox("Casts shadows", &v.shadow);
        float rgb[3] = { v.r / 255.0f, v.g / 255.0f, v.b / 255.0f };
        if (ImGui::ColorEdit3("Colour", rgb, ImGuiColorEditFlags_NoInputs))
        {
            v.r = rgb[0] * 255.0f;
            v.g = rgb[1] * 255.0f;
            v.b = rgb[2] * 255.0f;
            edited = true;
        }
        if (ImGui::Button("To camera"))
        {
            float x, y, z;
            if (CameraTarget(&x, &y, &z))
            {
                v.x = x;
                v.y = y + 8.0f;
                v.z = z;
                edited = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove"))
            removeId = l.id;
        if (edited)
            Lights::Set(l.id, v);
        ImGui::PopID();
    }
    if (removeId)
        Lights::Remove(removeId);

    if (!g_lastError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%s", g_lastError.c_str());
}

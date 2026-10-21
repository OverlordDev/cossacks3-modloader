#include "pch.h"
#include "Gizmo.h"
#include "Console.h"
#include "CrashHandler.h"
#include "Engine.h"
#include "Game.h"
#include "GameApi.h"
#include "Hooks.h"
#include "Lights.h"
#include "NativeCall.h"
#include "Text.h"

#include "imgui.h"

#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace
{
    // Рисуем из хука на sub_5D1FA4 (проход bloom, он же рисует самодельный свет; хук — в LightProbe.cpp): там матрицы —
    // главной камеры, а сцена (цвет + глубина) лежит в FBO TXPHDR+30h. Первая попытка была на sub_59DD34 («блики после
    // сцены»), но там проекция другая (журнал 2026-10-03: 1.3465 против 5.6693 при том же виде) — линии не были видны.
    constexpr uint32_t OffHdrScene = 0x30; // TXPHDR -> объект FBO сцены (id по +8)

    // TXWorldViewer: класс по VMT_776554 (+4Ch = указатель класса), лежит в дереве рендера по +D8h.
    constexpr uintptr_t VaViewerClass = 0x7765A0;
    constexpr uint32_t OffTreeViewer = 0xD8;
    constexpr uint32_t OffViewerVisible = 0x64;   // TOSWBaseSceneObject: Visible (byte)
    constexpr uint32_t OffViewerGrid = 0xA0;      // карта (выдаётся проектом), 0 — рисовать нечего
    constexpr uint32_t OffViewerTopo = 0xA4;
    constexpr uint32_t OffViewerAux = 0xA8;
    constexpr uint32_t OffViewerCollision = 0xD8; // byte: рисовать сетку коллизий
    constexpr uint32_t OffViewerTopology = 0xD9;  // byte: рисовать топологию

    // Объект игры (handle — это указатель на TXGameObject, его проверяет sub_706090 через IsClass).
    constexpr uint32_t OffObjPos = 0x44;   // -> структура: положение float x,y,z по +1Ch,+20h,+24h
    constexpr uint32_t OffObjDir = 0x48;   // -> структура: направление float x,y,z по +1Ch,+20h,+24h
    constexpr uint32_t OffCoordX = 0x1C;
    constexpr uintptr_t VaIsClass = 0x40470C;       // @IsClass(eax = объект, edx = класс) -> al
    // Класс TXGameObject, его проверяет sub_706090. Метка IDA VMT_7C3160 стоит на начале VMT, указатель класса — на 4Ch
    // дальше: по 7C3160 лежит само значение 7C31AC (vmtSelfPtr), IsClass с 7C3160 всегда возвращал false (журнал 2026-10-04).
    constexpr uintptr_t VaGameObjectClass = 0x7C31AC;
    constexpr uint32_t OffEngineObjects = 100; // TXDMScript +64h -> список (+8 массив, +0Ch количество)

    // GL, которого нет в gl.h 1.1.
    constexpr GLenum kCurrentProgram = 0x8B8D, kFramebufferBinding = 0x8CA6, kActiveTexture = 0x84E0;
    constexpr GLenum kTexture0 = 0x84C0, kTexture3D = 0x806F, kTextureCubeMap = 0x8513;
    constexpr GLenum kColorAttachment0 = 0x8CE0, kDepthAttachment = 0x8D00, kFuncAdd = 0x8006;
    constexpr GLenum kFramebuffer = 0x8D40, kReadFramebuffer = 0x8CA8, kDrawFramebuffer = 0x8CA9;
    constexpr GLenum kReadFramebufferBinding = 0x8CAA, kAttachmentName = 0x8CD1, kFramebufferComplete = 0x8CD5;

    constexpr size_t kMaxSegs = 60000; // потолок отрезков за кадр: каждый — 3 вызова GL в непосредственном режиме

    // ---------- матрицы (столбцовая раскладка GL) ----------
    void Mul4(const float* a, const float* b, float* out)
    {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
            {
                float s = 0;
                for (int k = 0; k < 4; ++k)
                    s += a[k * 4 + r] * b[c * 4 + k];
                out[c * 4 + r] = s;
            }
    }

    bool Invert4(const float m[16], float inv[16])
    {
        float t[16];
        t[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
        t[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
        t[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
        t[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
        t[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
        t[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
        t[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
        t[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
        t[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
        t[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
        t[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
        t[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
        t[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
        t[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
        t[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
        t[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
        float det = m[0] * t[0] + m[1] * t[4] + m[2] * t[8] + m[3] * t[12];
        if (std::fabs(det) < 1e-30f)
            return false;
        float k = 1.0f / det;
        for (int i = 0; i < 16; ++i)
            inv[i] = t[i] * k;
        return true;
    }

    // ---------- расширения GL ----------
    using UseProgram_t = void(APIENTRY*)(GLuint);
    using ActiveTexture_t = void(APIENTRY*)(GLenum);
    using BlendEquation_t = void(APIENTRY*)(GLenum);
    using GenFramebuffers_t = void(APIENTRY*)(GLsizei, GLuint*);
    using BindFramebuffer_t = void(APIENTRY*)(GLenum, GLuint);
    using FramebufferTexture2D_t = void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint, GLint);
    using CheckFramebufferStatus_t = GLenum(APIENTRY*)(GLenum);
    using GetFbAttach_t = void(APIENTRY*)(GLenum, GLenum, GLenum, GLint*);

    struct Ext
    {
        UseProgram_t useProgram = nullptr;
        ActiveTexture_t activeTexture = nullptr;
        BlendEquation_t blendEquation = nullptr;
        GenFramebuffers_t genFramebuffers = nullptr;
        BindFramebuffer_t bindFramebuffer = nullptr;
        FramebufferTexture2D_t framebufferTexture2D = nullptr;
        CheckFramebufferStatus_t checkFramebufferStatus = nullptr;
        GetFbAttach_t getFbAttach = nullptr;
        bool tried = false;
    } g_ext;

    bool LoadExt()
    {
        if (!g_ext.tried)
        {
            g_ext.tried = true;
            using Wgl = PROC(WINAPI*)(LPCSTR);
            Wgl wgl = reinterpret_cast<Wgl>(GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "wglGetProcAddress"));
            if (wgl)
            {
                g_ext.useProgram = reinterpret_cast<UseProgram_t>(wgl("glUseProgram"));
                g_ext.activeTexture = reinterpret_cast<ActiveTexture_t>(wgl("glActiveTexture"));
                g_ext.blendEquation = reinterpret_cast<BlendEquation_t>(wgl("glBlendEquation"));
                g_ext.genFramebuffers = reinterpret_cast<GenFramebuffers_t>(wgl("glGenFramebuffers"));
                g_ext.bindFramebuffer = reinterpret_cast<BindFramebuffer_t>(wgl("glBindFramebuffer"));
                g_ext.framebufferTexture2D = reinterpret_cast<FramebufferTexture2D_t>(wgl("glFramebufferTexture2D"));
                g_ext.checkFramebufferStatus = reinterpret_cast<CheckFramebufferStatus_t>(wgl("glCheckFramebufferStatus"));
                g_ext.getFbAttach = reinterpret_cast<GetFbAttach_t>(wgl("glGetFramebufferAttachmentParameteriv"));
            }
        }
        return g_ext.useProgram && g_ext.activeTexture && g_ext.genFramebuffers && g_ext.bindFramebuffer &&
               g_ext.framebufferTexture2D && g_ext.checkFramebufferStatus && g_ext.getFbAttach;
    }

    // ---------- данные кадра ----------
    struct Seg
    {
        float a[3];
        float b[3];
        uint32_t c; // R | G<<8 | B<<16 | A<<24
    };

    struct Label
    {
        float p[3];
        std::string text;
        uint32_t c;
    };

    struct Cam
    {
        float proj[16] = {};
        float view[16] = {};
        bool valid = false;
    } g_cam;

    GLuint g_fbo = 0; // свой FBO: цвет и глубина сцены (глубина только для проверки, писать в неё мы не будем)

    Gizmo::Settings g_cfg;
    Gizmo::Stats g_stats;
    std::string g_error;
    bool g_truncated = false;

    std::vector<Seg> g_segs;        // свет и фигуры из Lua — пересобираются каждый кадр
    std::vector<Seg> g_objSegs;     // объекты — раз в refresh
    std::vector<Label> g_labels;
    std::vector<Label> g_objLabels;
    ULONGLONG g_lastRefresh = 0;
    ULONGLONG g_lastGround = 0;
    std::unordered_map<int, float> g_lightGround; // id света -> высота земли под ним

    uint32_t Pack(const Gizmo::Color& c)
    {
        auto byte = [](float v) { return static_cast<uint32_t>(std::max(0.0f, std::min(1.0f, v)) * 255.0f + 0.5f); };
        return byte(c.r) | (byte(c.g) << 8) | (byte(c.b) << 16) | (byte(c.a) << 24);
    }

    // ---------- построение фигур ----------
    void AddSeg(std::vector<Seg>& out, const float* a, const float* b, uint32_t c)
    {
        if (out.size() >= kMaxSegs)
        {
            g_truncated = true;
            return;
        }
        Seg s;
        memcpy(s.a, a, sizeof s.a);
        memcpy(s.b, b, sizeof s.b);
        s.c = c;
        out.push_back(s);
    }

    void AddCircle(std::vector<Seg>& out, const float c[3], float r, int axis, uint32_t col, int segments = 28)
    {
        if (r <= 0.0f)
            return;
        float prev[3] = {};
        for (int i = 0; i <= segments; ++i)
        {
            float t = 6.28318530718f * static_cast<float>(i) / static_cast<float>(segments);
            float u = std::cos(t) * r, v = std::sin(t) * r;
            float p[3] = { c[0], c[1], c[2] };
            if (axis == 0) { p[1] += u; p[2] += v; }
            else if (axis == 1) { p[0] += u; p[2] += v; }
            else { p[0] += u; p[1] += v; }
            if (i > 0)
                AddSeg(out, prev, p, col);
            memcpy(prev, p, sizeof prev);
        }
    }

    void AddSphere(std::vector<Seg>& out, const float c[3], float r, uint32_t col, int segments = 28)
    {
        AddCircle(out, c, r, 0, col, segments);
        AddCircle(out, c, r, 1, col, segments);
        AddCircle(out, c, r, 2, col, segments);
    }

    void AddCross(std::vector<Seg>& out, const float c[3], float size, uint32_t col)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            float a[3] = { c[0], c[1], c[2] }, b[3] = { c[0], c[1], c[2] };
            a[axis] -= size;
            b[axis] += size;
            AddSeg(out, a, b, col);
        }
    }

    void AddArrow(std::vector<Seg>& out, const float a[3], const float b[3], uint32_t col)
    {
        AddSeg(out, a, b, col);
        float d[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
        float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (len < 1e-4f)
            return;
        for (float& v : d)
            v /= len;
        // Две перпендикулярные оси к направлению: берём любую «не параллельную» опору.
        float up[3] = { 0, 1, 0 };
        if (std::fabs(d[1]) > 0.95f)
        {
            up[0] = 1;
            up[1] = 0;
        }
        float p1[3] = { d[1] * up[2] - d[2] * up[1], d[2] * up[0] - d[0] * up[2], d[0] * up[1] - d[1] * up[0] };
        float l1 = std::sqrt(p1[0] * p1[0] + p1[1] * p1[1] + p1[2] * p1[2]);
        for (float& v : p1)
            v /= l1;
        float p2[3] = { d[1] * p1[2] - d[2] * p1[1], d[2] * p1[0] - d[0] * p1[2], d[0] * p1[1] - d[1] * p1[0] };
        float head = std::min(len * 0.25f, 1.2f);
        for (int k = 0; k < 4; ++k)
        {
            const float* p = k < 2 ? p1 : p2;
            float sgn = (k % 2 == 0) ? 1.0f : -1.0f;
            float tip[3] = { b[0] - d[0] * head + p[0] * head * 0.4f * sgn, b[1] - d[1] * head + p[1] * head * 0.4f * sgn,
                             b[2] - d[2] * head + p[2] * head * 0.4f * sgn };
            AddSeg(out, b, tip, col);
        }
    }

    void AddBox(std::vector<Seg>& out, const float mn[3], const float mx[3], uint32_t col)
    {
        float c[8][3];
        for (int i = 0; i < 8; ++i)
        {
            c[i][0] = (i & 1) ? mx[0] : mn[0];
            c[i][1] = (i & 2) ? mx[1] : mn[1];
            c[i][2] = (i & 4) ? mx[2] : mn[2];
        }
        static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                          { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
        for (const auto& e : edges)
            AddSeg(out, c[e[0]], c[e[1]], col);
    }

    // Рамка в системе объекта (Y вверх), повёрнутая вокруг Y на yaw и сдвинутая в pos.
    void AddOrientedBox(std::vector<Seg>& out, const float pos[3], const float mn[3], const float mx[3], float yaw,
                        bool mirror, uint32_t col)
    {
        float cs = std::cos(yaw), sn = std::sin(yaw);
        float c[8][3];
        for (int i = 0; i < 8; ++i)
        {
            float lx = (i & 1) ? mx[0] : mn[0];
            float ly = (i & 2) ? mx[1] : mn[1];
            float lz = (i & 4) ? mx[2] : mn[2];
            if (mirror)
                lx = -lx;
            c[i][0] = pos[0] + lx * cs + lz * sn;
            c[i][1] = pos[1] + ly;
            c[i][2] = pos[2] - lx * sn + lz * cs;
        }
        static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                          { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
        for (const auto& e : edges)
            AddSeg(out, c[e[0]], c[e[1]], col);
    }

    void AddLabel(std::vector<Label>& out, const float p[3], const std::string& text, uint32_t col)
    {
        if (out.size() >= 600)
            return;
        Label l;
        memcpy(l.p, p, sizeof l.p);
        l.text = text;
        l.c = col;
        out.push_back(std::move(l));
    }

    // ---------- фигуры из Lua ----------
    struct Retained
    {
        Gizmo::Shape shape;
        ULONGLONG expires = 0; // GetTickCount64; 0 — без срока
    };
    std::vector<Retained> g_retained;
    int g_nextShape = 1;

    void EmitShape(const Gizmo::Shape& s, std::vector<Seg>& segs, std::vector<Label>& labels)
    {
        uint32_t col = Pack(s.color);
        switch (s.kind)
        {
        case Gizmo::Kind::Line:   AddSeg(segs, s.a, s.b, col); break;
        case Gizmo::Kind::Arrow:  AddArrow(segs, s.a, s.b, col); break;
        case Gizmo::Kind::Circle: AddCircle(segs, s.a, s.radius, s.axis, col, 36); break;
        case Gizmo::Kind::Sphere: AddSphere(segs, s.a, s.radius, col, 32); break;
        case Gizmo::Kind::Box:    AddBox(segs, s.a, s.b, col); break;
        case Gizmo::Kind::Cross:  AddCross(segs, s.a, s.radius, col); break;
        case Gizmo::Kind::Text:   break;
        }
        if (!s.label.empty())
            AddLabel(labels, s.a, s.label, col);
    }

    // ---------- настройки по именам ----------
    struct Opt
    {
        const char* name;
        char type; // 'b' bool, 'f' float, 'i' int
        void* ptr;
    };

    const std::vector<Opt>& Opts()
    {
        static const std::vector<Opt> v = {
            { "enabled", 'b', &g_cfg.enabled },
            { "lights", 'b', &g_cfg.lights },
            { "lightRings", 'b', &g_cfg.lightRings },
            { "lightLabels", 'b', &g_cfg.lightLabels },
            { "collision", 'b', &g_cfg.collision },
            { "bounding", 'b', &g_cfg.bounding },
            { "selection", 'b', &g_cfg.selection },
            { "boxes", 'b', &g_cfg.boxes },
            { "origins", 'b', &g_cfg.origins },
            { "names", 'b', &g_cfg.names },
            { "range", 'f', &g_cfg.range },
            { "maxObjects", 'i', &g_cfg.maxObjects },
            { "refresh", 'f', &g_cfg.refresh },
            { "lineWidth", 'f', &g_cfg.lineWidth },
            { "xray", 'f', &g_cfg.xray },
            { "bias", 'f', &g_cfg.bias },
            { "boxYaw", 'f', &g_cfg.boxYaw },
            { "boxMirror", 'b', &g_cfg.boxMirror },
        };
        return v;
    }

    struct ColorOpt
    {
        const char* name;
        Gizmo::Color* ptr;
    };

    const std::vector<ColorOpt>& ColorOpts()
    {
        static const std::vector<ColorOpt> v = {
            { "light", &g_cfg.cLight },         { "lightRing", &g_cfg.cLightRing }, { "collision", &g_cfg.cCollision },
            { "bounding", &g_cfg.cBounding },   { "selection", &g_cfg.cSelection }, { "box", &g_cfg.cBox },
            { "origin", &g_cfg.cOrigin },
        };
        return v;
    }

    // ---------- нативы ----------
    const NativeCall::Signature* nTarget = nullptr;
    const NativeCall::Signature* nInRadius = nullptr;
    const NativeCall::Signature* nCollision = nullptr;
    const NativeCall::Signature* nBounding = nullptr;
    const NativeCall::Signature* nSelection = nullptr;
    const NativeCall::Signature* nAabb = nullptr;
    const NativeCall::Signature* nName = nullptr;
    const NativeCall::Signature* nHeight = nullptr;
    bool g_nativesBound = false;

    bool BindNatives()
    {
        if (g_nativesBound)
            return nTarget && nInRadius;
        g_nativesBound = true;
        auto find = [](const char* name) -> const NativeCall::Signature* {
            const NativeCall::Signature* s = NativeCall::Find(name);
            return (s && s->error.empty()) ? s : nullptr;
        };
        nTarget = find("GetCameraTargetPosition");
        nInRadius = find("GetGameObjectsInRadius");
        nCollision = find("GetGameObjectCollisionRadiusByHandle");
        nBounding = find("GetGameObjectBoundingSphereByHandle");
        nSelection = find("GetGameObjectSelectionSizeByHandle");
        nAabb = find("GetGameObjectCustomBoundingAABBByHandle");
        nName = find("GetGameObjectBaseNameByHandle");
        nHeight = find("RayCastHeight");
        if (!nTarget || !nInRadius)
            g_stats.error = "natives GetCameraTargetPosition/GetGameObjectsInRadius not found - object outlines are off";
        return nTarget && nInRadius;
    }

    NativeCall::Value VF(float f)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::Float;
        v.f = f;
        return v;
    }
    NativeCall::Value VI(int i)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::Int;
        v.i = i;
        return v;
    }
    NativeCall::Value VB(bool b)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::Bool;
        v.b = b;
        return v;
    }

    bool CallNative(const NativeCall::Signature* sig, const std::vector<NativeCall::Value>& args,
                    NativeCall::Value* result, std::vector<NativeCall::Value>* outs = nullptr)
    {
        if (!sig)
            return false;
        std::string error;
        NativeCall::Value dummy;
        return NativeCall::Invoke(*sig, args, result ? result : &dummy, &error, outs);
    }

    bool CameraTarget(float* x, float* y, float* z)
    {
        std::vector<NativeCall::Value> outs;
        if (!CallNative(nTarget, {}, nullptr, &outs) || outs.size() != 3)
            return false;
        *x = outs[0].f;
        *y = outs[1].f;
        *z = outs[2].f;
        return true;
    }

    float GroundHeight(float x, float z, bool* ok)
    {
        NativeCall::Value r;
        bool good = CallNative(nHeight, { VF(x), VF(z) }, &r);
        if (ok)
            *ok = good;
        return good ? r.f : 0.0f;
    }

    // Луч через точку экрана (ndc) по матрицам последнего кадра.
    bool ViewRay(float ndcX, float ndcY, float origin[3], float dir[3])
    {
        if (!g_cam.valid)
            return false;
        float pv[16], inv[16];
        Mul4(g_cam.proj, g_cam.view, pv);
        if (!Invert4(pv, inv))
            return false;
        float pts[2][3];
        for (int i = 0; i < 2; ++i)
        {
            const float z = i == 0 ? -1.0f : 1.0f;
            float v[4] = { ndcX, ndcY, z, 1.0f };
            float r[4];
            for (int row = 0; row < 4; ++row)
                r[row] = inv[row] * v[0] + inv[4 + row] * v[1] + inv[8 + row] * v[2] + inv[12 + row] * v[3];
            if (std::fabs(r[3]) < 1e-12f)
                return false;
            for (int k = 0; k < 3; ++k)
                pts[i][k] = r[k] / r[3];
        }
        float d[3] = { pts[1][0] - pts[0][0], pts[1][1] - pts[0][1], pts[1][2] - pts[0][2] };
        float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (len < 1e-9f)
            return false;
        for (int k = 0; k < 3; ++k)
        {
            origin[k] = pts[0][k];
            dir[k] = d[k] / len;
        }
        return true;
    }

    // Точка земли в центре кадра: пересечение луча с плоскостью; высоту земли уточняем нативом (два шага).
    bool ViewCenterImpl(float* x, float* y, float* z)
    {
        float o[3], d[3];
        if (!ViewRay(0.0f, 0.0f, o, d) || d[1] > -1e-3f)
            return false;
        float height = 0.0f;
        float p[3] = { 0, 0, 0 };
        for (int step = 0; step < 3; ++step)
        {
            float tt = (height - o[1]) / d[1];
            if (tt < 0.0f)
                return false;
            for (int k = 0; k < 3; ++k)
                p[k] = o[k] + d[k] * tt;
            if (!BindNatives() || !nHeight)
                break;
            bool ok = false;
            float h = GroundHeight(p[0], p[2], &ok);
            if (!ok)
                break;
            height = h;
        }
        *x = p[0];
        *y = height;
        *z = p[2];
        return true;
    }

    // ---------- объекты ----------
    struct Pose
    {
        float x, y, z, dx, dy, dz;
    };

    // handle — указатель на TXGameObject. Читаем под SEH: список только что заполнил сам движок, но мало ли.
    bool ReadPoseRaw(uint32_t handle, Pose* p)
    {
        __try
        {
            const uint8_t* obj = reinterpret_cast<const uint8_t*>(handle);
            const uint8_t* pos = *reinterpret_cast<const uint8_t* const*>(obj + OffObjPos);
            const uint8_t* dir = *reinterpret_cast<const uint8_t* const*>(obj + OffObjDir);
            if (!pos || !dir)
                return false;
            const float* pf = reinterpret_cast<const float*>(pos + OffCoordX);
            const float* df = reinterpret_cast<const float*>(dir + OffCoordX);
            p->x = pf[0];
            p->y = pf[1];
            p->z = pf[2];
            p->dx = df[0];
            p->dy = df[1];
            p->dz = df[2];
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool IsGameObjectRaw(uint32_t handle)
    {
        void* fn = GameApi::Addr(VaIsClass);
        void* cls = GameApi::Addr(VaGameObjectClass);
        const void* obj = reinterpret_cast<const void*>(handle);
        bool result = false;
        __asm
        {
            mov eax, obj
            mov edx, cls
            call fn
            mov result, al
        }
        return result;
    }

    bool IsGameObject(uint32_t handle)
    {
        __try
        {
            return IsGameObjectRaw(handle);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool ReadPose(uint32_t handle, Pose* p)
    {
        if (handle < 0x10000 || (handle & 3) != 0)
            return false;
        CrashHandler::Guard guard; // сбой здесь ожидаем и обработан
        if (!ReadPoseRaw(handle, p))
            return false;
        return std::isfinite(p->x) && std::isfinite(p->y) && std::isfinite(p->z) && std::fabs(p->x) < 1.0e6f &&
               std::fabs(p->z) < 1.0e6f;
    }

    struct ObjStatic
    {
        ULONGLONG tColl = 0, tBound = 0, tSel = 0, tBox = 0;
        float coll = 0, bound = 0, sel = 0;
        float box[6] = {};
        bool hasBox = false;
        std::string name;
        bool hasName = false;
        ULONGLONG lastSeen = 0;
    };
    std::unordered_map<uint32_t, ObjStatic> g_static;
    constexpr ULONGLONG kStaticTtl = 3000; // мс: свойства объекта почти не меняются, но handle переиспользуются

    float ObjFloat(const NativeCall::Signature* sig, uint32_t h)
    {
        NativeCall::Value r;
        return CallNative(sig, { VI(static_cast<int>(h)) }, &r) ? r.f : 0.0f;
    }

    void FetchStatic(ObjStatic& s, uint32_t h, ULONGLONG now, const Gizmo::Settings& c)
    {
        s.lastSeen = now;
        if (c.collision && now - s.tColl > kStaticTtl) { s.coll = ObjFloat(nCollision, h); s.tColl = now; }
        if (c.bounding && now - s.tBound > kStaticTtl) { s.bound = ObjFloat(nBounding, h); s.tBound = now; }
        if (c.selection && now - s.tSel > kStaticTtl) { s.sel = ObjFloat(nSelection, h); s.tSel = now; }
        if (c.boxes && now - s.tBox > kStaticTtl)
        {
            s.tBox = now;
            std::vector<NativeCall::Value> outs;
            s.hasBox = false;
            if (CallNative(nAabb, { VI(static_cast<int>(h)) }, nullptr, &outs) && outs.size() == 6)
            {
                for (int i = 0; i < 6; ++i)
                    s.box[i] = outs[i].f;
                s.hasBox = s.box[3] > s.box[0] || s.box[4] > s.box[1] || s.box[5] > s.box[2];
            }
        }
        if (c.names && !s.hasName)
        {
            NativeCall::Value r;
            if (CallNative(nName, { VI(static_cast<int>(h)) }, &r))
                s.name = Text::AnsiToUtf8(r.s);
            s.hasName = true;
        }
    }

    bool g_loggedFirstRefresh = false;

    void RefreshObjects(ULONGLONG now)
    {
        LARGE_INTEGER freq, t0, t1;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);

        g_objSegs.clear();
        g_objLabels.clear();
        g_stats.objectsFound = g_stats.objectsShown = 0;
        if (g_nativesBound && nTarget && nInRadius)
            g_stats.error.clear(); // ошибка относится к последнему обновлению
        if (!BindNatives())
            return;

        // Центр поиска — точка земли в центре экрана; не вышло (кадра ещё не было) — цель камеры из нативов.
        float tx, ty, tz;
        g_stats.centerFromView = ViewCenterImpl(&tx, &ty, &tz);
        if (!g_stats.centerFromView && !CameraTarget(&tx, &ty, &tz))
            return;
        g_stats.centerX = tx;
        g_stats.centerZ = tz;

        // 1. Просим движок собрать объекты в радиусе (x, z — мировые, как у всех нативов «в радиусе»).
        std::vector<NativeCall::Value> args = { VF(tx), VF(tz), VF(g_cfg.range), VB(false), VB(false),
                                                VI(0), VI(-1), VI(0), VB(false), VB(false), VB(false),
                                                VB(false), VB(false), VB(false) };
        if (!CallNative(nInRadius, args, nullptr))
        {
            g_stats.error = "GetGameObjectsInRadius failed";
            return;
        }

        // 2. Список лежит в движке скриптов: +64h -> {+8 массив указателей, +0Ch количество}
        //    (так его читает и сам GetGameObjectListByIndex, sub_6B1AE0).
        const uint8_t* engine = Engine::ScriptEngineIfCreated();
        if (!engine)
            return;
        const uint8_t* list = *reinterpret_cast<const uint8_t* const*>(engine + OffEngineObjects);
        if (!list)
            return;
        int count = *reinterpret_cast<const int*>(list + 12);
        const uint32_t* items = *reinterpret_cast<const uint32_t* const*>(list + 8);
        if (!items || count <= 0 || count > 100000)
        {
            g_stats.objectsFound = 0;
            return;
        }
        g_stats.objectsFound = count;
        count = std::min(count, 4000);

        struct Cand
        {
            uint32_t h;
            Pose p;
            float d2;
        };
        std::vector<Cand> cands;
        cands.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i)
        {
            Cand c;
            c.h = items[i];
            if (!ReadPose(c.h, &c.p))
                continue;
            float dx = c.p.x - tx, dz = c.p.z - tz;
            c.d2 = dx * dx + dz * dz;
            cands.push_back(c);
        }
        size_t keep = std::min(cands.size(), static_cast<size_t>(std::max(1, g_cfg.maxObjects)));
        if (cands.size() > keep)
        {
            std::nth_element(cands.begin(), cands.begin() + static_cast<std::ptrdiff_t>(keep), cands.end(),
                             [](const Cand& a, const Cand& b) { return a.d2 < b.d2; });
            cands.resize(keep);
        }
        g_stats.objectsShown = static_cast<int>(cands.size());

        // 3. Фигуры.
        const uint32_t cCollision = Pack(g_cfg.cCollision), cBounding = Pack(g_cfg.cBounding);
        const uint32_t cSelection = Pack(g_cfg.cSelection), cBox = Pack(g_cfg.cBox), cOrigin = Pack(g_cfg.cOrigin);
        for (const Cand& c : cands)
        {
            ObjStatic& s = g_static[c.h];
            FetchStatic(s, c.h, now, g_cfg);
            const float pos[3] = { c.p.x, c.p.y, c.p.z };
            const float lifted[3] = { c.p.x, c.p.y + 0.06f, c.p.z }; // чуть выше земли, чтобы не мерцало
            if (g_cfg.origins)
                AddCross(g_objSegs, pos, 0.35f, cOrigin);
            if (g_cfg.collision && s.coll > 0.0f)
                AddCircle(g_objSegs, lifted, s.coll, 1, cCollision, 24);
            if (g_cfg.selection && s.sel > 0.0f)
                AddCircle(g_objSegs, lifted, s.sel, 1, cSelection, 24);
            if (g_cfg.bounding && s.bound > 0.0f)
                AddSphere(g_objSegs, pos, s.bound, cBounding, 20);
            if (g_cfg.boxes && s.hasBox)
            {
                float yaw = 0.0f;
                if (std::fabs(c.p.dx) + std::fabs(c.p.dz) > 1e-5f)
                    yaw = std::atan2(c.p.dx, c.p.dz);
                yaw += g_cfg.boxYaw * 0.017453292f;
                AddOrientedBox(g_objSegs, pos, s.box, s.box + 3, yaw, g_cfg.boxMirror, cBox);
            }
            if (g_cfg.names && !s.name.empty())
            {
                const float top[3] = { c.p.x, c.p.y + std::max(1.5f, s.sel), c.p.z };
                AddLabel(g_objLabels, top, s.name, cOrigin);
            }
        }

        // Забытые объекты: handle — это адрес, он скоро достанется другому объекту, держать свойства незачем.
        if (g_static.size() > 6000)
            for (auto it = g_static.begin(); it != g_static.end();)
                it = (now - it->second.lastSeen > 10000) ? g_static.erase(it) : std::next(it);

        QueryPerformanceCounter(&t1);
        g_stats.refreshMs = static_cast<float>(static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 /
                                               static_cast<double>(freq.QuadPart));
        if (!g_loggedFirstRefresh && !cands.empty())
        {
            g_loggedFirstRefresh = true;
            const Cand& c = cands.front();
            const ObjStatic& s = g_static[c.h];
            Console::Info("[gizmo] first object refresh: %d object(s) in range, showing %d, %.2f ms; nearest handle %08X "
                          "at %.1f,%.1f,%.1f dir %.2f,%.2f,%.2f collision %.2f bounding %.2f selection %.2f box %s "
                          "[%.2f %.2f %.2f .. %.2f %.2f %.2f] name '%s'",
                          g_stats.objectsFound, g_stats.objectsShown, g_stats.refreshMs, c.h, c.p.x, c.p.y, c.p.z,
                          c.p.dx, c.p.dy, c.p.dz, s.coll, s.bound, s.sel, s.hasBox ? "yes" : "no", s.box[0], s.box[1],
                          s.box[2], s.box[3], s.box[4], s.box[5], s.name.c_str());
        }
    }

    // ---------- свет ----------
    void RefreshLightGround(ULONGLONG now)
    {
        if (now - g_lastGround < 150)
            return;
        g_lastGround = now;
        if (!BindNatives() || !nHeight)
            return;
        for (const Lights::Light& l : Lights::List())
        {
            bool ok = false;
            float h = GroundHeight(l.x, l.z, &ok);
            if (ok)
                g_lightGround[l.id] = h;
        }
    }

    void BuildLights()
    {
        const uint32_t cMain = Pack(g_cfg.cLight), cRing = Pack(g_cfg.cLightRing);
        for (const Lights::Light& l : Lights::List())
        {
            const float c[3] = { l.x, l.y, l.z };
            AddCross(g_segs, c, std::max(0.3f, l.radius * 0.02f), cMain);
            AddSphere(g_segs, c, l.radius, cMain, 32);
            if (g_cfg.lightRings)
            {
                AddSphere(g_segs, c, l.radius * 0.5f, cRing, 24); // здесь свет ещё в четверть силы: (1 - 0.5)^2
                auto it = g_lightGround.find(l.id);
                if (it != g_lightGround.end())
                {
                    float h = l.y - it->second;
                    const float foot[3] = { l.x, it->second + 0.08f, l.z };
                    AddSeg(g_segs, c, foot, cRing); // отвес до земли
                    if (h >= 0.0f && h < l.radius)
                        AddCircle(g_segs, foot, std::sqrt(l.radius * l.radius - h * h), 1, cMain, 48); // охват на земле
                }
            }
            if (g_cfg.lightLabels)
            {
                char text[64];
                sprintf_s(text, "light %d  r=%.0f%s%s", l.id, l.radius, l.follow ? "  follows" : "", l.shadow ? "" : "  no shadow");
                const float top[3] = { l.x, l.y + 0.8f, l.z };
                AddLabel(g_labels, top, text, cMain);
            }
        }
    }

    // ---------- отрисовка в кадре игры ----------
    void DrawSegs(const std::vector<Seg>& segs, float alphaScale, GLenum depthFunc)
    {
        if (segs.empty())
            return;
        glDepthFunc(depthFunc);
        glBegin(GL_LINES);
        for (const Seg& s : segs)
        {
            float a = static_cast<float>(s.c >> 24) * alphaScale;
            glColor4ub(static_cast<GLubyte>(s.c & 255), static_cast<GLubyte>((s.c >> 8) & 255),
                       static_cast<GLubyte>((s.c >> 16) & 255), static_cast<GLubyte>(std::min(255.0f, a)));
            glVertex3fv(s.a);
            glVertex3fv(s.b);
        }
        glEnd();
    }

    void DrawImpl(uint8_t* hdr)
    {
        // Матрицы камеры — для подписей (их рисует ImGui позже, в конце кадра). Берём только перспективную
        // проекцию: у ортографической (карта, интерфейс) [15] != 0.
        glGetFloatv(GL_PROJECTION_MATRIX, g_cam.proj);
        glGetFloatv(GL_MODELVIEW_MATRIX, g_cam.view);
        g_cam.valid = std::fabs(g_cam.proj[15]) < 1e-3f && std::fabs(g_cam.proj[11] + 1.0f) < 1e-3f;
        ++g_stats.calls;
        if (g_stats.calls <= 3)
        {
            GLint vp[4] = {}, fbo = 0;
            glGetIntegerv(GL_VIEWPORT, vp);
            glGetIntegerv(kFramebufferBinding, &fbo);
            Console::Info("[gizmo] hook call %lu: projection %.4f %.4f %.4f %.4f / %.4f (perspective: %s), view translation "
                          "%.2f %.2f %.2f, viewport %dx%d, fbo %d, %d + %d segment(s)", g_stats.calls, g_cam.proj[0],
                          g_cam.proj[5], g_cam.proj[10], g_cam.proj[11], g_cam.proj[14], g_cam.valid ? "yes" : "NO",
                          g_cam.view[12], g_cam.view[13], g_cam.view[14], vp[2], vp[3], fbo,
                          static_cast<int>(g_segs.size()), static_cast<int>(g_objSegs.size()));
        }
        if (!g_cam.valid)
            return;

        g_stats.segments = static_cast<int>(g_segs.size() + g_objSegs.size());
        g_stats.truncated = g_truncated;
        if (g_segs.empty() && g_objSegs.empty())
            return;
        if (!LoadExt())
        {
            g_error = "OpenGL framebuffer/program entry points are missing - gizmos are off";
            Console::Warn("[gizmo] %s", g_error.c_str());
            return;
        }
        const uint8_t* sceneObj = hdr ? *reinterpret_cast<const uint8_t* const*>(hdr + OffHdrScene) : nullptr;
        if (!sceneObj)
            return;
        const GLuint sceneId = *reinterpret_cast<const uint32_t*>(sceneObj + 8);
        if (!sceneId)
            return;

        GLint program = 0, activeTexture = 0, drawFbo = 0, readFbo = 0, vp[4] = {};
        glGetIntegerv(kCurrentProgram, &program);
        glGetIntegerv(kActiveTexture, &activeTexture);
        glGetIntegerv(kFramebufferBinding, &drawFbo);
        glGetIntegerv(kReadFramebufferBinding, &readFbo);
        glGetIntegerv(GL_VIEWPORT, vp);
        if (g_stats.drawn < 3)
            for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {} // чтобы ошибка в журнале была только нашей

        // Цвет и глубина сцены: на входе в проход bloom сцена не привязана (рисование идёт в экран), берём из её FBO.
        GLint colorTex = 0, depthTex = 0;
        g_ext.bindFramebuffer(kReadFramebuffer, sceneId);
        g_ext.getFbAttach(kReadFramebuffer, kColorAttachment0, kAttachmentName, &colorTex);
        g_ext.getFbAttach(kReadFramebuffer, kDepthAttachment, kAttachmentName, &depthTex);
        g_ext.bindFramebuffer(kReadFramebuffer, static_cast<GLuint>(readFbo));
        if (colorTex <= 0 || depthTex <= 0)
            return;

        // Свой FBO: цвет сцены + её глубина. Глубину не пишем (glDepthMask(FALSE)) и не читаем шейдером — петли нет.
        if (!g_fbo)
            g_ext.genFramebuffers(1, &g_fbo);
        g_ext.bindFramebuffer(kFramebuffer, g_fbo);
        g_ext.framebufferTexture2D(kFramebuffer, kColorAttachment0, GL_TEXTURE_2D, static_cast<GLuint>(colorTex), 0);
        g_ext.framebufferTexture2D(kFramebuffer, kDepthAttachment, GL_TEXTURE_2D, static_cast<GLuint>(depthTex), 0);
        const GLenum status = g_ext.checkFramebufferStatus(kFramebuffer);
        if (status != kFramebufferComplete)
        {
            g_ext.bindFramebuffer(kDrawFramebuffer, static_cast<GLuint>(drawFbo));
            g_ext.bindFramebuffer(kReadFramebuffer, static_cast<GLuint>(readFbo));
            g_error = "scene FBO for gizmos is incomplete (status 0x" + std::to_string(status) + ") - gizmos are off";
            Console::Warn("[gizmo] %s", g_error.c_str());
            return;
        }

        glPushAttrib(GL_ALL_ATTRIB_BITS);
        glViewport(vp[0], vp[1], vp[2], vp[3]);
        g_ext.useProgram(0);
        for (GLenum unit = 0; unit < 4; ++unit)
        {
            g_ext.activeTexture(kTexture0 + unit);
            glDisable(GL_TEXTURE_1D);
            glDisable(GL_TEXTURE_2D);
            glDisable(kTexture3D);
            glDisable(kTextureCubeMap);
            glDisable(GL_TEXTURE_GEN_S);
            glDisable(GL_TEXTURE_GEN_T);
            glDisable(GL_TEXTURE_GEN_R);
            glDisable(GL_TEXTURE_GEN_Q);
        }
        g_ext.activeTexture(kTexture0);

        glDisable(GL_LIGHTING);
        glDisable(GL_FOG);
        glDisable(GL_CULL_FACE);
        glDisable(GL_ALPHA_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_COLOR_LOGIC_OP);
        glDisable(GL_LINE_STIPPLE);
        glDisable(GL_COLOR_MATERIAL);
        for (GLenum i = 0; i < 6; ++i)
            glDisable(GL_CLIP_PLANE0 + i);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (g_ext.blendEquation)
            g_ext.blendEquation(kFuncAdd);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE); // альфу сцены не трогаем
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDepthRange(0.0, 1.0 - static_cast<double>(g_cfg.bias)); // сдвиг к камере: линии на земле не мерцают
        glEnable(GL_LINE_SMOOTH);
        glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);

        // Скрытые части — бледно (то, что дальше уже нарисованного), потом видимые — ярко.
        if (g_cfg.xray > 0.001f)
        {
            glLineWidth(std::max(1.0f, g_cfg.lineWidth * 0.75f));
            DrawSegs(g_segs, g_cfg.xray, GL_GREATER);
            DrawSegs(g_objSegs, g_cfg.xray, GL_GREATER);
        }
        glLineWidth(g_cfg.lineWidth);
        DrawSegs(g_segs, 1.0f, GL_LEQUAL);
        DrawSegs(g_objSegs, 1.0f, GL_LEQUAL);

        glPopAttrib();
        g_ext.bindFramebuffer(kDrawFramebuffer, static_cast<GLuint>(drawFbo));
        g_ext.bindFramebuffer(kReadFramebuffer, static_cast<GLuint>(readFbo));
        g_ext.activeTexture(static_cast<GLenum>(activeTexture));
        g_ext.useProgram(static_cast<GLuint>(program));

        ++g_stats.drawn;
        if (g_stats.drawn <= 3)
        {
            g_stats.glError = glGetError();
            Console::Info("[gizmo] frame %lu: %d segment(s)%s, GL error 0x%X, scene FBO %u (colour #%d, depth #%d), "
                          "viewport %dx%d", g_stats.drawn, g_stats.segments, g_truncated ? " (truncated)" : "",
                          g_stats.glError, sceneId, colorTex, depthTex, vp[2], vp[3]);
        }
    }

    bool SafeDraw(uint8_t* hdr)
    {
        __try
        {
            DrawImpl(hdr);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // ---------- родной оверлей движка ----------
    uint8_t* Viewer()
    {
        uint8_t* tree = Engine::RenderTree();
        if (!tree)
            return nullptr;
        uint8_t* viewer = *reinterpret_cast<uint8_t**>(tree + OffTreeViewer);
        if (!viewer)
            return nullptr;
        // Это именно TXWorldViewer? Нативы EditorSetWorldViewer* пишут в объект без проверок — проверяем сами.
        void* expected = GameApi::Addr(VaViewerClass);
        if (*reinterpret_cast<void**>(viewer) != expected)
            return nullptr;
        return viewer;
    }
}

// ---------- публичное ----------

Gizmo::Settings& Gizmo::Config() { return g_cfg; }

bool Gizmo::SetOption(const std::string& name, double value)
{
    for (const Opt& o : Opts())
    {
        if (name != o.name)
            continue;
        if (o.type == 'b') *static_cast<bool*>(o.ptr) = value != 0.0;
        else if (o.type == 'f') *static_cast<float*>(o.ptr) = static_cast<float>(value);
        else *static_cast<int*>(o.ptr) = static_cast<int>(value);
        return true;
    }
    return false;
}

bool Gizmo::GetOption(const std::string& name, double* value)
{
    for (const Opt& o : Opts())
    {
        if (name != o.name)
            continue;
        if (o.type == 'b') *value = *static_cast<bool*>(o.ptr) ? 1.0 : 0.0;
        else if (o.type == 'f') *value = *static_cast<float*>(o.ptr);
        else *value = *static_cast<int*>(o.ptr);
        return true;
    }
    return false;
}

bool Gizmo::OptionIsBool(const std::string& name)
{
    for (const Opt& o : Opts())
        if (name == o.name)
            return o.type == 'b';
    return false;
}

std::vector<std::string> Gizmo::OptionNames()
{
    std::vector<std::string> names;
    for (const Opt& o : Opts())
        names.push_back(o.name);
    return names;
}

bool Gizmo::SetColorOption(const std::string& name, const Color& color)
{
    for (const ColorOpt& o : ColorOpts())
        if (name == o.name)
        {
            *o.ptr = color;
            return true;
        }
    return false;
}

bool Gizmo::GetColorOption(const std::string& name, Color* color)
{
    for (const ColorOpt& o : ColorOpts())
        if (name == o.name)
        {
            *color = *o.ptr;
            return true;
        }
    return false;
}

std::vector<std::string> Gizmo::ColorNames()
{
    std::vector<std::string> names;
    for (const ColorOpt& o : ColorOpts())
        names.push_back(o.name);
    return names;
}

int Gizmo::Add(const Shape& shape)
{
    if (g_retained.size() >= 2000)
        return 0;
    Retained r;
    r.shape = shape;
    r.shape.id = g_nextShape++;
    r.expires = shape.ttl > 0.0 ? GetTickCount64() + static_cast<ULONGLONG>(shape.ttl * 1000.0) : 0;
    g_retained.push_back(r);
    return r.shape.id;
}

bool Gizmo::Remove(int id)
{
    for (size_t i = 0; i < g_retained.size(); ++i)
        if (g_retained[i].shape.id == id)
        {
            g_retained.erase(g_retained.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    return false;
}

void Gizmo::Clear() { g_retained.clear(); }

std::vector<Gizmo::Shape> Gizmo::List()
{
    std::vector<Shape> out;
    for (const Retained& r : g_retained)
        out.push_back(r.shape);
    return out;
}

bool Gizmo::ObjectPosition(uint32_t handle, float* xyz)
{
    if (handle < 0x10000 || (handle & 3) != 0 || !Engine::Ready())
        return false;
    CrashHandler::Guard guard;
    if (!IsGameObject(handle))
        return false;
    Pose p;
    if (!ReadPose(handle, &p))
        return false;
    xyz[0] = p.x;
    xyz[1] = p.y;
    xyz[2] = p.z;
    return true;
}

bool Gizmo::NearestObject(float x, float z, float radius, uint32_t* handle, float* distance)
{
    if (!Game::InGame() || !Engine::Ready() || !BindNatives() || !nInRadius)
        return false;
    std::vector<NativeCall::Value> args = { VF(x), VF(z), VF(radius), VB(false), VB(false), VI(0), VI(-1), VI(0),
                                            VB(false), VB(false), VB(false), VB(false), VB(false), VB(false) };
    if (!CallNative(nInRadius, args, nullptr))
        return false;
    const uint8_t* engine = Engine::ScriptEngineIfCreated();
    if (!engine)
        return false;
    const uint8_t* list = *reinterpret_cast<const uint8_t* const*>(engine + OffEngineObjects);
    if (!list)
        return false;
    const int count = *reinterpret_cast<const int*>(list + 12);
    const uint32_t* items = *reinterpret_cast<const uint32_t* const*>(list + 8);
    if (!items || count <= 0 || count > 100000)
        return false;
    bool found = false;
    float best = radius * radius;
    for (int i = 0; i < std::min(count, 4000); ++i)
    {
        Pose p;
        if (!ReadPose(items[i], &p))
            continue;
        const float d2 = (p.x - x) * (p.x - x) + (p.z - z) * (p.z - z);
        if (d2 <= best)
        {
            best = d2;
            *handle = items[i];
            found = true;
        }
    }
    if (found && distance)
        *distance = std::sqrt(best);
    return found;
}

bool Gizmo::ViewCenter(float* x, float* y, float* z)
{
    if (!Game::InGame() || !Engine::Ready())
        return false;
    return ViewCenterImpl(x, y, z);
}

bool Gizmo::AddTestShapes(std::string* error)
{
    if (!Game::InGame() || !Engine::Ready())
    {
        if (error) *error = "start a match first";
        return false;
    }
    if (!BindNatives() || !nHeight)
    {
        if (error) *error = "natives are missing";
        return false;
    }
    float tx, ty, tz;
    if (!ViewCenterImpl(&tx, &ty, &tz) && !CameraTarget(&tx, &ty, &tz))
    {
        if (error) *error = "cannot find where the camera looks";
        return false;
    }
    bool ok = false;
    float gy = GroundHeight(tx, tz, &ok);
    if (!ok)
        gy = ty;
    auto add = [&](Kind kind, float ax, float ay, float az, float bx, float by, float bz, float radius, Color color,
                   const char* label) {
        Shape s;
        s.kind = kind;
        s.a[0] = ax; s.a[1] = ay; s.a[2] = az;
        s.b[0] = bx; s.b[1] = by; s.b[2] = bz;
        s.radius = radius;
        s.color = color;
        s.ttl = 20.0;
        if (label)
            s.label = label;
        Add(s);
    };
    const float y = gy + 0.1f;
    add(Kind::Circle, tx, y, tz, 0, 0, 0, 6.0f, Color{ 0.3f, 1.0f, 0.4f, 0.95f }, "test: circle r=6 on the ground");
    add(Kind::Cross, tx, y, tz, 0, 0, 0, 3.0f, Color{ 1.0f, 1.0f, 1.0f, 0.9f }, nullptr);
    add(Kind::Sphere, tx, y + 4.0f, tz, 0, 0, 0, 4.0f, Color{ 1.0f, 0.6f, 0.2f, 0.95f }, "test: sphere r=4");
    add(Kind::Box, tx - 2.0f, y, tz - 2.0f, tx + 2.0f, y + 4.0f, tz + 2.0f, 0, Color{ 0.4f, 0.7f, 1.0f, 0.95f }, "test: box 4x4x4");
    add(Kind::Arrow, tx, y, tz, tx, y + 9.0f, tz, 0, Color{ 1.0f, 0.25f, 0.25f, 0.95f }, "test: arrow up (9)");
    return true;
}

bool Gizmo::Install()
{
    // Своего хука нет: рисуем из прохода bloom (LightProbe.cpp вызывает RenderInHdr). Статус «установлен» ставит он же.
    g_stats.hooked = true;
    return true;
}

void Gizmo::RenderInHdr(uint8_t* hdr)
{
    Hooks::InFlight inFlight;
    if (!g_cfg.enabled || !g_error.empty())
        return;
    CrashHandler::Scope scope("gizmo: линии поверх сцены");
    if (!SafeDraw(hdr))
    {
        g_error = "exception while drawing - gizmos are off until the game is restarted";
        Console::Error("[gizmo] %s", g_error.c_str());
    }
}

void Gizmo::Update()
{
    Lights::Tick(); // привязанные и временные источники живут и без включённых гизмо
    const ULONGLONG now = GetTickCount64();
    g_stats.inGame = Game::InGame() && Engine::Ready();
    g_stats.hasCamera = g_cam.valid;

    g_segs.clear();
    g_labels.clear();
    g_truncated = false;
    if (!g_cfg.enabled)
    {
        g_objSegs.clear();
        g_objLabels.clear();
        return;
    }

    // Фигуры из Lua: срок вышел — убираем.
    g_retained.erase(std::remove_if(g_retained.begin(), g_retained.end(),
                                    [now](const Retained& r) { return r.expires != 0 && now >= r.expires; }),
                     g_retained.end());

    if (g_stats.inGame && g_cfg.lights)
    {
        RefreshLightGround(now);
        BuildLights();
    }
    for (const Retained& r : g_retained)
        EmitShape(r.shape, g_segs, g_labels);

    const bool wantObjects = g_stats.inGame && (g_cfg.collision || g_cfg.bounding || g_cfg.selection ||
                                                g_cfg.boxes || g_cfg.origins || g_cfg.names);
    if (wantObjects)
    {
        if (now - g_lastRefresh >= static_cast<ULONGLONG>(std::max(0.02f, g_cfg.refresh) * 1000.0f))
        {
            g_lastRefresh = now;
            RefreshObjects(now);
        }
    }
    else if (!g_objSegs.empty() || !g_objLabels.empty())
    {
        g_objSegs.clear();
        g_objLabels.clear();
    }
    g_stats.truncated = g_truncated;
}

bool Gizmo::WantsOverlay()
{
    return g_cfg.enabled && g_cam.valid && (!g_labels.empty() || !g_objLabels.empty());
}

void Gizmo::DrawLabels(ImDrawList* list)
{
    if (!g_cfg.enabled || !g_cam.valid || (g_labels.empty() && g_objLabels.empty()))
        return;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    auto draw = [&](const std::vector<Label>& labels) {
        for (const Label& l : labels)
        {
            const float* v = g_cam.view;
            const float* p = g_cam.proj;
            float ex = v[0] * l.p[0] + v[4] * l.p[1] + v[8] * l.p[2] + v[12];
            float ey = v[1] * l.p[0] + v[5] * l.p[1] + v[9] * l.p[2] + v[13];
            float ez = v[2] * l.p[0] + v[6] * l.p[1] + v[10] * l.p[2] + v[14];
            float ew = v[3] * l.p[0] + v[7] * l.p[1] + v[11] * l.p[2] + v[15];
            float cx = p[0] * ex + p[4] * ey + p[8] * ez + p[12] * ew;
            float cy = p[1] * ex + p[5] * ey + p[9] * ez + p[13] * ew;
            float cw = p[3] * ex + p[7] * ey + p[11] * ez + p[15] * ew;
            if (cw <= 1e-4f)
                continue;
            float nx = cx / cw, ny = cy / cw;
            if (nx < -1.1f || nx > 1.1f || ny < -1.1f || ny > 1.1f)
                continue;
            ImVec2 at((nx * 0.5f + 0.5f) * size.x, (1.0f - (ny * 0.5f + 0.5f)) * size.y);
            const ImU32 color = IM_COL32(l.c & 255, (l.c >> 8) & 255, (l.c >> 16) & 255, 255);
            list->AddText(ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, 200), l.text.c_str());
            list->AddText(at, color, l.text.c_str());
        }
    };
    draw(g_labels);
    draw(g_objLabels);
}

Gizmo::Stats Gizmo::GetStats()
{
    Stats s = g_stats;
    s.hooked = g_stats.hooked;
    s.drawn = g_stats.drawn;
    s.hasCamera = g_cam.valid;
    s.error = g_error.empty() ? g_stats.error : g_error;
    return s;
}

Gizmo::EngineViewer Gizmo::ViewerStatus()
{
    EngineViewer st;
    uint8_t* v = Viewer();
    if (!v)
        return st;
    st.present = true;
    st.wired = *reinterpret_cast<void**>(v + OffViewerGrid) && *reinterpret_cast<void**>(v + OffViewerTopo) &&
               *reinterpret_cast<void**>(v + OffViewerAux);
    st.visible = *(v + OffViewerVisible) != 0;
    st.collision = *(v + OffViewerCollision) != 0;
    st.topology = *(v + OffViewerTopology) != 0;
    return st;
}

bool Gizmo::SetViewer(bool collision, bool topology, std::string* error)
{
    uint8_t* v = Viewer();
    if (!v)
    {
        if (error) *error = "the engine's world viewer is not in the render tree (start a match first)";
        return false;
    }
    *(v + OffViewerCollision) = collision ? 1 : 0;
    *(v + OffViewerTopology) = topology ? 1 : 0;
    // Видимость — тем же нативом, что и редактор (виртуальный SetVisible), не руками: он сбрасывает кэш отрисовки.
    if (const NativeCall::Signature* sig = NativeCall::Find("EditorSetWorldViewerVisible"))
        if (sig->error.empty())
            CallNative(sig, { VB(collision || topology) }, nullptr);
    return true;
}

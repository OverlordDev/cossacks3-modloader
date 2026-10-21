#include "pch.h"
#include "Lights.h"
#include "Console.h"
#include "Gizmo.h"

#include <cmath>
#include <cstring>

#include <GL/gl.h>

namespace
{
    constexpr uint32_t OffFboScene = 0x30; // TXPHDR -> объект FBO сцены (id по +8)

    // GL-константы, которых нет в gl.h 1.1.
    constexpr GLenum kFramebuffer = 0x8D40, kReadFramebuffer = 0x8CA8, kDrawFramebuffer = 0x8CA9;
    constexpr GLenum kColorAttachment0 = 0x8CE0, kDepthAttachment = 0x8D00;
    constexpr GLenum kFragmentShader = 0x8B30, kVertexShader = 0x8B31;
    constexpr GLenum kCompileStatus = 0x8B81, kLinkStatus = 0x8B82, kInfoLogLength = 0x8B84;
    constexpr GLenum kTexture0 = 0x84C0, kActiveTexture = 0x84E0, kCurrentProgram = 0x8B8D;
    constexpr GLenum kFramebufferBinding = 0x8CA6, kReadFramebufferBinding = 0x8CAA;
    constexpr GLenum kAttachmentObjectName = 0x8CD1, kFramebufferComplete = 0x8CD5;
    constexpr GLenum kCompareMode = 0x884C;
    constexpr int kUnitDepth = 7;

    using PFNGLCREATESHADER = GLuint(APIENTRY*)(GLenum);
    using PFNGLSHADERSOURCE = void(APIENTRY*)(GLuint, GLsizei, const char* const*, const GLint*);
    using PFNGLCOMPILESHADER = void(APIENTRY*)(GLuint);
    using PFNGLGETSHADERIV = void(APIENTRY*)(GLuint, GLenum, GLint*);
    using PFNGLGETSHADERINFOLOG = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, char*);
    using PFNGLCREATEPROGRAM = GLuint(APIENTRY*)();
    using PFNGLATTACHSHADER = void(APIENTRY*)(GLuint, GLuint);
    using PFNGLLINKPROGRAM = void(APIENTRY*)(GLuint);
    using PFNGLGETPROGRAMIV = void(APIENTRY*)(GLuint, GLenum, GLint*);
    using PFNGLGETPROGRAMINFOLOG = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, char*);
    using PFNGLUSEPROGRAM = void(APIENTRY*)(GLuint);
    using PFNGLGETUNIFORMLOCATION = GLint(APIENTRY*)(GLuint, const char*);
    using PFNGLUNIFORM1I = void(APIENTRY*)(GLint, GLint);
    using PFNGLUNIFORM1F = void(APIENTRY*)(GLint, GLfloat);
    using PFNGLUNIFORM4FV = void(APIENTRY*)(GLint, GLsizei, const GLfloat*);
    using PFNGLUNIFORMMATRIX4FV = void(APIENTRY*)(GLint, GLsizei, GLboolean, const GLfloat*);
    using PFNGLACTIVETEXTURE = void(APIENTRY*)(GLenum);
    using PFNGLGENFRAMEBUFFERS = void(APIENTRY*)(GLsizei, GLuint*);
    using PFNGLBINDFRAMEBUFFER = void(APIENTRY*)(GLenum, GLuint);
    using PFNGLFRAMEBUFFERTEXTURE2D = void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint, GLint);
    using PFNGLCHECKFRAMEBUFFERSTATUS = GLenum(APIENTRY*)(GLenum);
    using PFNGLGETFBATTACH = void(APIENTRY*)(GLenum, GLenum, GLenum, GLint*);

    struct Gl
    {
        PFNGLCREATESHADER createShader;
        PFNGLSHADERSOURCE shaderSource;
        PFNGLCOMPILESHADER compileShader;
        PFNGLGETSHADERIV getShaderiv;
        PFNGLGETSHADERINFOLOG getShaderInfoLog;
        PFNGLCREATEPROGRAM createProgram;
        PFNGLATTACHSHADER attachShader;
        PFNGLLINKPROGRAM linkProgram;
        PFNGLGETPROGRAMIV getProgramiv;
        PFNGLGETPROGRAMINFOLOG getProgramInfoLog;
        PFNGLUSEPROGRAM useProgram;
        PFNGLGETUNIFORMLOCATION getUniformLocation;
        PFNGLUNIFORM1I uniform1i;
        PFNGLUNIFORM1F uniform1f;
        PFNGLUNIFORM4FV uniform4fv;
        PFNGLUNIFORMMATRIX4FV uniformMatrix4fv;
        PFNGLACTIVETEXTURE activeTexture;
        PFNGLGENFRAMEBUFFERS genFramebuffers;
        PFNGLBINDFRAMEBUFFER bindFramebuffer;
        PFNGLFRAMEBUFFERTEXTURE2D framebufferTexture2D;
        PFNGLCHECKFRAMEBUFFERSTATUS checkFramebufferStatus;
        PFNGLGETFBATTACH getFbAttach;
    };

    Gl g_gl = {};
    bool g_glLoaded = false;
    GLuint g_program = 0, g_fbo = 0;
    GLint g_uDepth = -1, g_uInvProj = -1, g_uInvView = -1, g_uCount = -1, g_uPos = -1, g_uCol = -1;

    std::vector<Lights::Light> g_lights;
    int g_nextId = 1;
    bool g_enabled = true;
    bool g_debug = false;
    float g_gain = 1.0f;   // «Multiply»: цвет сцены * свет (сохраняет текстуру, но на тёмном почти не виден)
    float g_fill = 1.0f;   // «Glow»: яркость в оттенке самой текстуры, видна и ночью
    GLuint g_copyTex = 0;
    int g_copyW = 0, g_copyH = 0;
    GLint g_uScene = -1, g_uMul = -1, g_uFill = -1;
    std::string g_error;
    Lights::Stats g_stats;
    GLint g_uDebug = -1, g_uProj = -1, g_uView = -1, g_uShadowP = -1;
    Lights::Shadows g_shadows;
    bool g_loggedFirst = false;

    const char* kVertexSrc =
        "#version 120\n"
        "varying vec2 vUV;\n"
        "void main(){ vUV = gl_Vertex.xy * 0.5 + 0.5; gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0); }\n";

    // GLSL 1.20 (совместимый профиль, как у самой игры). dFdx/dFdy есть в нём штатно.
    const char* kFragmentSrc =
        "#version 120\n"
        "uniform sampler2D uDepth;\n"
        "uniform sampler2D uScene;\n"   // копия цвета сцены: читаем её, а пишем в оригинал
        "uniform float uMul;\n"
        "uniform float uFill;\n"
        "uniform mat4 uInvProj;\n"
        "uniform mat4 uInvView;\n"
        "uniform mat4 uProj;\n"
        "uniform mat4 uView;\n"
        "uniform vec4 uShadowP;\n"  // x — сила, y — шагов, z — bias, w — толщина преграды
        "uniform int uCount;\n"
        "uniform int uDebug;\n"
        "uniform vec4 uPos[16];\n"   // xyz — мир, w — радиус
        "uniform vec4 uCol[16];\n"   // rgb уже умножен на яркость
        "varying vec2 vUV;\n"
        "vec3 worldAt(vec2 uv, float d){\n"
        "  vec4 ndc = vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);\n"
        "  vec4 v = uInvProj * ndc; v /= v.w;\n"
        "  return (uInvView * v).xyz;\n"
        "}\n"
        // Доля света, дошедшая от источника Lp до точки P (1 — открыта, 0 — в тени): луч шагается по глубине экрана.
        "float lit(vec3 P, vec3 N, vec3 Lp){\n"
        "  int steps = int(uShadowP.y);\n"
        "  vec3 start = P + N * uShadowP.z;\n"
        "  vec3 seg = Lp - start;\n"
        "  float jitter = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);\n"
        "  for (int s = 0; s < 32; ++s) {\n"
        "    if (s >= steps) break;\n"
        "    float t = (float(s) + jitter) / float(steps);\n"
        "    vec3 Q = start + seg * t;\n"
        "    vec4 qv = uView * vec4(Q, 1.0);\n"
        "    vec4 c = uProj * qv;\n"
        "    if (c.w <= 0.001) break;\n"
        "    vec2 ndc = c.xy / c.w;\n"
        "    if (abs(ndc.x) >= 1.0 || abs(ndc.y) >= 1.0) break;\n"
        "    float sd = texture2D(uDepth, ndc * 0.5 + 0.5).r;\n"
        "    if (sd >= 0.99999) continue;\n"
        "    vec4 sv = uInvProj * vec4(ndc, sd * 2.0 - 1.0, 1.0);\n"
        "    float sceneZ = sv.z / sv.w;\n"
        "    float dz = sceneZ - qv.z;\n"                  // > 0 — поверхность экрана ближе к камере, чем точка луча
        "    if (dz > uShadowP.z && dz < uShadowP.w) return 0.0;\n"
        "  }\n"
        "  return 1.0;\n"
        "}\n"
        "void main(){\n"
        "  float d = texture2D(uDepth, vUV).r;\n"
        "  if (d >= 0.99999) discard;\n"           // небо и пустота
        "  vec3 P = worldAt(vUV, d);\n"
        "  vec3 N = normalize(cross(dFdx(P), dFdy(P)));\n"
        "  vec3 eye = (uInvView * vec4(0.0, 0.0, 0.0, 1.0)).xyz;\n"
        "  if (dot(N, eye - P) < 0.0) N = -N;\n"   // нормаль — к камере
        "  vec3 sum = vec3(0.0);\n"
        "  for (int i = 0; i < 16; ++i) {\n"
        "    if (i >= uCount) break;\n"
        "    vec3 L = uPos[i].xyz - P;\n"
        "    float dist = length(L);\n"
        "    float att = clamp(1.0 - dist / uPos[i].w, 0.0, 1.0);\n"
        "    att *= att;\n"
        "    if (uShadowP.x > 0.0 && uCol[i].a > 0.0 && att > 0.002)\n"
        "      att *= 1.0 - uShadowP.x * (1.0 - lit(P, N, uPos[i].xyz));\n"
        "    float ndl = clamp(dot(N, L / max(dist, 0.001)), 0.0, 1.0) * 0.75 + 0.25;\n"
        "    sum += uCol[i].rgb * (att * ndl);\n"
        "  }\n"
        "  if (uDebug != 0) { gl_FragColor = vec4(sum * 2.0, 0.0); return; }\n"
        "  vec3 base = texture2D(uScene, vUV).rgb;\n"
        "  float peak = max(max(base.r, base.g), base.b);\n"
        "  vec3 hue = (base + 0.03) / (peak + 0.03);\n"   // оттенок текстуры при полной яркости (у тёмных — почти серый)
        "  gl_FragColor = vec4(base + base * sum * uMul + hue * sum * uFill, 0.0);\n"
        "}\n";

    template <typename Fn>
    Fn Load(const char* name)
    {
        using Wgl = PROC(WINAPI*)(LPCSTR);
        static Wgl wgl = reinterpret_cast<Wgl>(
            GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "wglGetProcAddress"));
        return reinterpret_cast<Fn>(wgl ? wgl(name) : nullptr);
    }

    bool LoadGl()
    {
        if (g_glLoaded)
            return true;
        Gl& g = g_gl;
#define L(member, name) g.member = Load<decltype(g.member)>(name); if (!g.member) return false;
        L(createShader, "glCreateShader") L(shaderSource, "glShaderSource") L(compileShader, "glCompileShader")
        L(getShaderiv, "glGetShaderiv") L(getShaderInfoLog, "glGetShaderInfoLog") L(createProgram, "glCreateProgram")
        L(attachShader, "glAttachShader") L(linkProgram, "glLinkProgram") L(getProgramiv, "glGetProgramiv")
        L(getProgramInfoLog, "glGetProgramInfoLog") L(useProgram, "glUseProgram")
        L(getUniformLocation, "glGetUniformLocation") L(uniform1i, "glUniform1i") L(uniform1f, "glUniform1f")
        L(uniform4fv, "glUniform4fv") L(uniformMatrix4fv, "glUniformMatrix4fv") L(activeTexture, "glActiveTexture")
        L(genFramebuffers, "glGenFramebuffers") L(bindFramebuffer, "glBindFramebuffer")
        L(framebufferTexture2D, "glFramebufferTexture2D") L(checkFramebufferStatus, "glCheckFramebufferStatus")
        L(getFbAttach, "glGetFramebufferAttachmentParameteriv")
#undef L
        g_glLoaded = true;
        return true;
    }

    bool Compile(GLenum type, const char* src, GLuint* out, std::string* error)
    {
        GLuint s = g_gl.createShader(type);
        g_gl.shaderSource(s, 1, &src, nullptr);
        g_gl.compileShader(s);
        GLint ok = 0;
        g_gl.getShaderiv(s, kCompileStatus, &ok);
        if (!ok)
        {
            char log[1024] = {};
            g_gl.getShaderInfoLog(s, sizeof log - 1, nullptr, log);
            *error = std::string(type == kVertexShader ? "vertex" : "fragment") + " shader: " + log;
            return false;
        }
        *out = s;
        return true;
    }

    bool BuildProgram(std::string* error)
    {
        GLuint vs = 0, fs = 0;
        if (!Compile(kVertexShader, kVertexSrc, &vs, error) || !Compile(kFragmentShader, kFragmentSrc, &fs, error))
            return false;
        g_program = g_gl.createProgram();
        g_gl.attachShader(g_program, vs);
        g_gl.attachShader(g_program, fs);
        g_gl.linkProgram(g_program);
        GLint ok = 0;
        g_gl.getProgramiv(g_program, kLinkStatus, &ok);
        if (!ok)
        {
            char log[1024] = {};
            g_gl.getProgramInfoLog(g_program, sizeof log - 1, nullptr, log);
            *error = std::string("link: ") + log;
            return false;
        }
        g_uDepth = g_gl.getUniformLocation(g_program, "uDepth");
        g_uInvProj = g_gl.getUniformLocation(g_program, "uInvProj");
        g_uInvView = g_gl.getUniformLocation(g_program, "uInvView");
        g_uCount = g_gl.getUniformLocation(g_program, "uCount");
        g_uDebug = g_gl.getUniformLocation(g_program, "uDebug");
        g_uProj = g_gl.getUniformLocation(g_program, "uProj");
        g_uView = g_gl.getUniformLocation(g_program, "uView");
        g_uShadowP = g_gl.getUniformLocation(g_program, "uShadowP");
        g_uScene = g_gl.getUniformLocation(g_program, "uScene");
        g_uMul = g_gl.getUniformLocation(g_program, "uMul");
        g_uFill = g_gl.getUniformLocation(g_program, "uFill");
        g_uPos = g_gl.getUniformLocation(g_program, "uPos");
        g_uCol = g_gl.getUniformLocation(g_program, "uCol");
        return true;
    }

    // Обратная матрица 4x4 (столбцовая раскладка GL), общий случай. false — вырождена.
    bool Invert(const float m[16], float inv[16])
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
        if (std::fabs(det) < 1e-20f)
            return false;
        float k = 1.0f / det;
        for (int i = 0; i < 16; ++i)
            inv[i] = t[i] * k;
        return true;
    }
}

int Lights::Add(const Light& light)
{
    if (static_cast<int>(g_lights.size()) >= kMaxLights)
        return 0;
    Light l = light;
    l.id = g_nextId++;
    l.born = GetTickCount64();
    l.fadeMul = 1.0f;
    if (l.follow)
    {
        float p[3];
        if (Gizmo::ObjectPosition(l.follow, p))
        {
            l.x = p[0] + l.dx;
            l.y = p[1] + l.dy;
            l.z = p[2] + l.dz;
        }
    }
    g_lights.push_back(l);
    return l.id;
}

bool Lights::Set(int id, const Light& light)
{
    for (Light& l : g_lights)
        if (l.id == id)
        {
            l = light;
            l.id = id;
            return true;
        }
    return false;
}

bool Lights::Get(int id, Light* out)
{
    for (const Light& l : g_lights)
        if (l.id == id)
        {
            *out = l;
            return true;
        }
    return false;
}

bool Lights::Remove(int id)
{
    for (size_t i = 0; i < g_lights.size(); ++i)
        if (g_lights[i].id == id)
        {
            g_lights.erase(g_lights.begin() + i);
            return true;
        }
    return false;
}

void Lights::Clear() { g_lights.clear(); }

void Lights::Tick()
{
    if (g_lights.empty())
        return;
    const ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_lights.size();)
    {
        Light& l = g_lights[i];
        bool drop = false;
        if (l.ttl > 0.0f)
        {
            const float age = static_cast<float>(now - l.born) / 1000.0f;
            if (age >= l.ttl)
                drop = true;
            else
                l.fadeMul = l.fade ? 1.0f - age / l.ttl : 1.0f;
        }
        if (!drop && l.follow)
        {
            float p[3];
            if (Gizmo::ObjectPosition(l.follow, p))
            {
                l.x = p[0] + l.dx;
                l.y = p[1] + l.dy;
                l.z = p[2] + l.dz;
            }
            else if (l.keep)
                l.follow = 0;
            else
                drop = true;
        }
        if (drop)
            g_lights.erase(g_lights.begin() + static_cast<std::ptrdiff_t>(i));
        else
            ++i;
    }
}
std::vector<Lights::Light> Lights::List() { return g_lights; }
void Lights::SetDebug(bool on) { g_debug = on; }
bool Lights::Debug() { return g_debug; }
void Lights::SetShadows(const Shadows& s)
{
    g_shadows = s;
    g_shadows.strength = std::fmin(1.0f, std::fmax(0.0f, s.strength));
    g_shadows.steps = s.steps < 4 ? 4 : (s.steps > 32 ? 32 : s.steps);
    g_shadows.bias = std::fmax(0.0f, s.bias);
    g_shadows.thickness = std::fmax(0.5f, s.thickness);
}
Lights::Shadows Lights::GetShadows() { return g_shadows; }
void Lights::SetGain(float gain) { g_gain = gain < 0 ? 0 : gain; }
float Lights::Gain() { return g_gain; }
void Lights::SetFill(float fill) { g_fill = fill < 0 ? 0 : fill; }
float Lights::Fill() { return g_fill; }
Lights::Stats Lights::GetStats() { return g_stats; }
void Lights::SetEnabled(bool on) { g_enabled = on; }
bool Lights::Enabled() { return g_enabled; }
std::string Lights::LastError() { return g_error; }

void Lights::Render(uint8_t* hdr)
{
    Tick();
    if (!g_enabled || g_lights.empty() || !hdr || !g_error.empty())
        return;

    if (!LoadGl())
    {
        g_error = "OpenGL framebuffer/shader entry points are missing";
        Console::Warn("[lights] %s — lights are off", g_error.c_str());
        return;
    }

    auto skip = [](const char* why) {
        ++g_stats.skipped;
        g_stats.skipReason = why;
    };
    uint8_t* sceneFbo = *reinterpret_cast<uint8_t**>(hdr + OffFboScene);
    if (!sceneFbo)
        return skip("no scene FBO object");
    GLuint sceneId = *reinterpret_cast<uint32_t*>(sceneFbo + 8);
    if (!sceneId)
        return skip("scene FBO id is 0");

    // Сбрасываем накопленные ошибки движка, чтобы glGetError после прохода показывал только наши.
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}

    // Состояние GL, которое мы трогаем и которое PushAttrib не хранит.
    GLint prevProgram = 0, prevDrawFbo = 0, prevReadFbo = 0, prevActive = 0, prevTex7 = 0;
    glGetIntegerv(kCurrentProgram, &prevProgram);
    glGetIntegerv(kFramebufferBinding, &prevDrawFbo);
    glGetIntegerv(kReadFramebufferBinding, &prevReadFbo);
    glGetIntegerv(kActiveTexture, &prevActive);

    // Чем прикреплены цвет и глубина сцены (после resize текстуры пересоздаются, поэтому каждый кадр).
    GLint colorTex = 0, depthTex = 0;
    g_gl.bindFramebuffer(kReadFramebuffer, sceneId);
    g_gl.getFbAttach(kReadFramebuffer, kColorAttachment0, kAttachmentObjectName, &colorTex);
    g_gl.getFbAttach(kReadFramebuffer, kDepthAttachment, kAttachmentObjectName, &depthTex);
    g_gl.bindFramebuffer(kReadFramebuffer, prevReadFbo);
    if (colorTex <= 0 || depthTex <= 0)
        return skip("scene FBO has no colour/depth texture");

    if (!g_program)
    {
        std::string error;
        if (!BuildProgram(&error))
        {
            g_error = error;
            Console::Warn("[lights] %s — lights are off", error.c_str());
            return;
        }
        g_gl.genFramebuffers(1, &g_fbo);
    }

    float proj[16], view[16], invProj[16], invView[16];
    glGetFloatv(GL_PROJECTION_MATRIX, proj);
    glGetFloatv(GL_MODELVIEW_MATRIX, view);
    if (!Invert(proj, invProj) || !Invert(view, invView))
        return skip("camera matrix is not invertible");

    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);

    glPushAttrib(0x000FFFFF); // GL_ALL_ATTRIB_BITS

    // Свой FBO: цвет сцены как единственное прикрепление, глубины нет — её мы читаем как текстуру.
    g_gl.bindFramebuffer(kFramebuffer, g_fbo);
    g_gl.framebufferTexture2D(kFramebuffer, kColorAttachment0, GL_TEXTURE_2D, colorTex, 0);
    GLenum status = g_gl.checkFramebufferStatus(kFramebuffer);
    if (status != kFramebufferComplete)
    {
        g_error = "light FBO incomplete (0x" + std::to_string(status) + ")";
        Console::Warn("[lights] %s — lights are off", g_error.c_str());
        g_gl.bindFramebuffer(kFramebuffer, prevDrawFbo);
        glPopAttrib();
        return;
    }

    // Глубина как обычная текстура: без сравнения и без мипов (иначе выборка вернёт нули).
    g_gl.activeTexture(kTexture0 + kUnitDepth);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex7);
    glBindTexture(GL_TEXTURE_2D, depthTex);
    GLint oldMin = 0, oldMag = 0, oldCompare = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &oldMin);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &oldMag);
    glGetTexParameteriv(GL_TEXTURE_2D, kCompareMode, &oldCompare);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, kCompareMode, 0);

    // Копия цвета сцены в нашу текстуру (блок 6): шейдер читает копию и пишет итог в оригинал.
    GLint prevTex6 = 0;
    if (!g_debug)
    {
        g_gl.activeTexture(kTexture0 + 6);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);
        if (!g_copyTex)
            glGenTextures(1, &g_copyTex);
        glBindTexture(GL_TEXTURE_2D, g_copyTex);
        if (g_copyW != vp[2] || g_copyH != vp[3])
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, vp[2], vp[3], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F); // CLAMP_TO_EDGE
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
            g_copyW = vp[2];
            g_copyH = vp[3];
        }
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vp[0], vp[1], vp[2], vp[3]); // читает из нашего FBO
        g_gl.activeTexture(kTexture0 + kUnitDepth);
    }

    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_FOG);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    if (g_debug)
    {
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);       // отладка: просто прибавить свет, виден и днём
    }
    else
        glDisable(GL_BLEND);               // итог считает шейдер сам (база + свет), без смешивания

    g_gl.useProgram(g_program);
    g_gl.uniform1i(g_uDepth, kUnitDepth);
    g_gl.uniformMatrix4fv(g_uInvProj, 1, GL_FALSE, invProj);
    g_gl.uniformMatrix4fv(g_uInvView, 1, GL_FALSE, invView);
    g_gl.uniformMatrix4fv(g_uProj, 1, GL_FALSE, proj);
    g_gl.uniformMatrix4fv(g_uView, 1, GL_FALSE, view);
    {
        const float sp[4] = { g_shadows.strength, static_cast<float>(g_shadows.steps), g_shadows.bias, g_shadows.thickness };
        g_gl.uniform4fv(g_uShadowP, 1, sp);
    }
    float pos[kMaxLights * 4] = {}, col[kMaxLights * 4] = {};
    int n = 0;
    for (const Light& l : g_lights)
    {
        if (n >= kMaxLights)
            break;
        pos[n * 4 + 0] = l.x; pos[n * 4 + 1] = l.y; pos[n * 4 + 2] = l.z; pos[n * 4 + 3] = l.radius;
        const float power = l.intensity * l.fadeMul;
        col[n * 4 + 0] = l.r / 255.0f * power;
        col[n * 4 + 1] = l.g / 255.0f * power;
        col[n * 4 + 2] = l.b / 255.0f * power;
        col[n * 4 + 3] = l.shadow ? 1.0f : 0.0f; // альфа цвета не используется — несёт флаг теней
        ++n;
    }
    g_gl.uniform1i(g_uCount, n);
    g_gl.uniform1i(g_uDebug, g_debug ? 1 : 0);
    g_gl.uniform1i(g_uScene, 6);
    g_gl.uniform1f(g_uMul, g_gain);
    g_gl.uniform1f(g_uFill, g_fill);
    g_gl.uniform4fv(g_uPos, kMaxLights, pos);
    g_gl.uniform4fv(g_uCol, kMaxLights, col);

    glBegin(GL_QUADS);
    glVertex2f(-1.0f, -1.0f);
    glVertex2f(1.0f, -1.0f);
    glVertex2f(1.0f, 1.0f);
    glVertex2f(-1.0f, 1.0f);
    glEnd();

    g_gl.useProgram(0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, oldMin);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, oldMag);
    glTexParameteri(GL_TEXTURE_2D, kCompareMode, oldCompare);
    glBindTexture(GL_TEXTURE_2D, prevTex7);
    if (!g_debug)
    {
        g_gl.activeTexture(kTexture0 + 6);
        glBindTexture(GL_TEXTURE_2D, prevTex6);
        g_gl.activeTexture(kTexture0 + kUnitDepth);
    }
    g_gl.activeTexture(prevActive);

    g_gl.bindFramebuffer(kFramebuffer, prevDrawFbo);
    glPopAttrib();
    g_gl.bindFramebuffer(kDrawFramebuffer, prevDrawFbo);
    g_gl.bindFramebuffer(kReadFramebuffer, prevReadFbo);
    g_gl.useProgram(prevProgram);

    ++g_stats.frames;
    g_stats.sceneFbo = static_cast<int>(sceneId);
    g_stats.colorTex = colorTex;
    g_stats.depthTex = depthTex;
    g_stats.width = vp[2];
    g_stats.height = vp[3];
    g_stats.glError = glGetError();
    if (!g_loggedFirst)
    {
        g_loggedFirst = true;
        Console::Info("[lights] first pass: %d light(s), scene FBO %u (colour #%d, depth #%d), viewport %dx%d, GL error 0x%X",
                      n, sceneId, colorTex, depthTex, vp[2], vp[3], g_stats.glError);
    }
}

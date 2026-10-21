#include "pch.h"
#include "LightProbe.h"
#include "Console.h"
#include "GameApi.h"
#include "Hooks.h"
#include "Lights.h"
#include "Gizmo.h"

#include <atomic>
#include <cstdio>
#include <string>

#include <GL/gl.h>

namespace
{
    constexpr uintptr_t VaPostBloom = 0x5D1FA4; // TXPHDR: проход bloom (eax = TXPHDR, edx = дерево рендера)

    // Смещения по sub_5D1DF0/sub_5D1C60: у TXPHDR +24h = MSAA-FBO, +30h = FBO сцены после блита,
    // у объектов FBO id лежит по +8. Текстуры проходов — +10h, +1Ch, +20h, +14h (см. sub_5D2234).
    constexpr uint32_t OffFboMsaa = 0x24;
    constexpr uint32_t OffFboScene = 0x30;

    std::atomic<int> g_request{ 0 };

    using GetAttach_t = void(APIENTRY*)(GLenum, GLenum, GLenum, GLint*);
    using GetTexLevel_t = void(APIENTRY*)(GLenum, GLint, GLenum, GLint*);
    using BindFbo_t = void(APIENTRY*)(GLenum, GLuint);
    using GetRbParam_t = void(APIENTRY*)(GLenum, GLenum, GLint*);
    using BindRb_t = void(APIENTRY*)(GLenum, GLuint);

    template <typename Fn>
    Fn Proc(const char* a, const char* b = nullptr)
    {
        using Wgl = PROC(WINAPI*)(LPCSTR);
        static Wgl wgl = reinterpret_cast<Wgl>(
            GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "wglGetProcAddress"));
        PROC p = wgl ? wgl(a) : nullptr;
        if (!p && b && wgl)
            p = wgl(b);
        return reinterpret_cast<Fn>(p);
    }

    const char* TypeName(GLint t)
    {
        switch (t)
        {
        case 0:      return "none";
        case 0x1702: return "texture";
        case 0x8D41: return "renderbuffer";
        default:     return "?";
        }
    }

    // Что прикреплено к FBO по одной точке: тип, имя и (для текстур/renderbuffer) размер и формат.
    void DescribeAttachment(const char* fboName, GLenum point, const char* pointName, GetAttach_t getAttach,
                            GetTexLevel_t getTexLevel, GetRbParam_t getRb, BindRb_t bindRb)
    {
        GLint type = 0, name = 0;
        getAttach(0x8D40, point, 0x8CD0, &type); // FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE
        if (type == 0)
        {
            Console::Info("[lightprobe]   %s %s: nothing", fboName, pointName);
            return;
        }
        getAttach(0x8D40, point, 0x8CD1, &name); // FRAMEBUFFER_ATTACHMENT_OBJECT_NAME
        GLint w = 0, h = 0, fmt = 0, samples = 0;
        if (type == 0x1702)
        {
            GLint prev = 0;
            glGetIntegerv(0x8069, &prev); // TEXTURE_BINDING_2D
            glBindTexture(GL_TEXTURE_2D, name);
            getTexLevel(GL_TEXTURE_2D, 0, 0x1000, &w);   // WIDTH
            getTexLevel(GL_TEXTURE_2D, 0, 0x1001, &h);   // HEIGHT
            getTexLevel(GL_TEXTURE_2D, 0, 0x1003, &fmt); // INTERNAL_FORMAT
            glBindTexture(GL_TEXTURE_2D, prev);
        }
        else if (getRb && bindRb)
        {
            GLint prev = 0;
            glGetIntegerv(0x8CA7, &prev); // RENDERBUFFER_BINDING
            bindRb(0x8D41, name);
            getRb(0x8D41, 0x8D42, &w);       // WIDTH
            getRb(0x8D41, 0x8D43, &h);       // HEIGHT
            getRb(0x8D41, 0x8D44, &fmt);     // INTERNAL_FORMAT
            getRb(0x8D41, 0x8CAB, &samples); // SAMPLES
            bindRb(0x8D41, prev);
        }
        Console::Info("[lightprobe]   %s %s: %s #%d  %dx%d  format 0x%X  samples %d", fboName, pointName,
                      TypeName(type), name, w, h, fmt, samples);
    }

    void DescribeFbo(const char* label, GLuint id, GetAttach_t getAttach, GetTexLevel_t getTexLevel,
                     GetRbParam_t getRb, BindRb_t bindRb, BindFbo_t bindFbo)
    {
        GLint prev = 0;
        glGetIntegerv(0x8CA6, &prev);
        Console::Info("[lightprobe] FBO %s id=%u", label, id);
        bindFbo(0x8D40, id);
        DescribeAttachment(label, 0x8CE0, "color0", getAttach, getTexLevel, getRb, bindRb);
        DescribeAttachment(label, 0x8D00, "depth", getAttach, getTexLevel, getRb, bindRb);
        DescribeAttachment(label, 0x8D20, "stencil", getAttach, getTexLevel, getRb, bindRb);
        bindFbo(0x8D40, prev);
    }

    void Probe(uint8_t* hdr)
    {
        if (g_request.load() <= 0)
            return;
        g_request.fetch_sub(1);

        auto getAttach = Proc<GetAttach_t>("glGetFramebufferAttachmentParameteriv",
                                           "glGetFramebufferAttachmentParameterivEXT");
        auto getTexLevel = Proc<GetTexLevel_t>("glGetTexLevelParameteriv");
        if (!getTexLevel)
            getTexLevel = reinterpret_cast<GetTexLevel_t>(
                GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "glGetTexLevelParameteriv"));
        auto getRb = Proc<GetRbParam_t>("glGetRenderbufferParameteriv", "glGetRenderbufferParameterivEXT");
        auto bindRb = Proc<BindRb_t>("glBindRenderbuffer", "glBindRenderbufferEXT");
        auto bindFbo = Proc<BindFbo_t>("glBindFramebuffer", "glBindFramebufferEXT");

        Console::Info("[lightprobe] ---- state at sub_5D1FA4 entry, hdr=%p ----", hdr);
        Console::Info("[lightprobe] GL_VERSION  %s", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
        Console::Info("[lightprobe] GL_RENDERER %s", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
        if (!getAttach || !bindFbo)
        {
            Console::Info("[lightprobe] no framebuffer-object entry points (attach %p, bind %p)", getAttach, bindFbo);
            return;
        }

        GLint draw = 0, read = 0, program = 0, vp[4] = {};
        glGetIntegerv(0x8CA6, &draw);
        glGetIntegerv(0x8CAA, &read);
        glGetIntegerv(0x8B8D, &program);
        glGetIntegerv(GL_VIEWPORT, vp);
        Console::Info("[lightprobe] bound: draw FBO %d, read FBO %d, program %d, viewport %d,%d %dx%d", draw, read,
                      program, vp[0], vp[1], vp[2], vp[3]);

        float mv[16], pr[16];
        glGetFloatv(GL_MODELVIEW_MATRIX, mv);
        glGetFloatv(GL_PROJECTION_MATRIX, pr);
        Console::Info("[lightprobe] projection  %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
                      pr[0], pr[1], pr[2], pr[3], pr[4], pr[5], pr[6], pr[7], pr[8], pr[9], pr[10], pr[11], pr[12],
                      pr[13], pr[14], pr[15]);
        Console::Info("[lightprobe] modelview   %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
                      mv[0], mv[1], mv[2], mv[3], mv[4], mv[5], mv[6], mv[7], mv[8], mv[9], mv[10], mv[11], mv[12],
                      mv[13], mv[14], mv[15]);

        if (draw != 0)
            DescribeFbo("(currently bound)", draw, getAttach, getTexLevel, getRb, bindRb, bindFbo);

        if (hdr)
        {
            uint8_t* msaa = *reinterpret_cast<uint8_t**>(hdr + OffFboMsaa);
            uint8_t* scene = *reinterpret_cast<uint8_t**>(hdr + OffFboScene);
            if (msaa)
                DescribeFbo("hdr.msaa", *reinterpret_cast<uint32_t*>(msaa + 8), getAttach, getTexLevel, getRb, bindRb, bindFbo);
            if (scene)
                DescribeFbo("hdr.scene", *reinterpret_cast<uint32_t*>(scene + 8), getAttach, getTexLevel, getRb, bindRb, bindFbo);
        }
        Console::Info("[lightprobe] ---- end ----");
    }

    // Здесь же рисуем самодельный свет: к этому моменту сцена уже в FBO, а пост-обработка ещё не началась.
    void OnPostBloom(uint8_t* hdr)
    {
        Hooks::InFlight inFlight;
        Probe(hdr);
        Lights::Render(hdr);
        Gizmo::RenderInHdr(hdr); // после света: линии не получают подсветку
    }

    // Все регистры сохраняем: sub_5D1FA4 вызывается с eax = TXPHDR, edx = дерево рендера.
    void* oPostBloom = nullptr;
    __declspec(naked) void hkPostBloom()
    {
        __asm pushad
        __asm push eax
        __asm call OnPostBloom
        __asm add esp, 4
        __asm popad
        __asm jmp dword ptr [oPostBloom]
    }
}

bool LightProbe::Install()
{
    return Hooks::CreateRaw("LightProbe PostBloom", GameApi::Addr(VaPostBloom),
                            reinterpret_cast<void*>(&hkPostBloom), &oPostBloom);
}

void LightProbe::Request()
{
    g_request.store(2);
}

#include "pch.h"
#include "AudioApi.h"
#include "AudioEngine.h"
#include "AudioSynth.h"
#include "Console.h"
#include "NativeCall.h"

// Lua собран как C++ — заголовки без extern "C".
#include "lua.h"
#include "lauxlib.h"

#include <cmath>
#include <string>

namespace
{
    // ---------- чтение опций ----------

    bool FieldNumber(lua_State* L, int t, const char* name, float* out)
    {
        lua_getfield(L, t, name);
        bool ok = lua_isnumber(L, -1) != 0;
        if (ok)
            *out = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 1);
        return ok;
    }

    bool FieldBool(lua_State* L, int t, const char* name, bool* out)
    {
        lua_getfield(L, t, name);
        bool ok = lua_type(L, -1) == LUA_TBOOLEAN;
        if (ok)
            *out = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        return ok;
    }

    // pos = {x, y, z} или {x=, y=, z=}; ровно два числа (x, z) тоже годятся — высота 0.
    bool FieldPos(lua_State* L, int t, const char* name, float* x, float* y, float* z)
    {
        lua_getfield(L, t, name);
        bool ok = false;
        if (lua_istable(L, -1))
        {
            int p = lua_gettop(L);
            float v[3] = { 0, 0, 0 };
            bool named = FieldNumber(L, p, "x", &v[0]);
            named |= FieldNumber(L, p, "y", &v[1]);
            named |= FieldNumber(L, p, "z", &v[2]);
            if (!named)
            {
                int n = static_cast<int>(lua_rawlen(L, p));
                for (int i = 0; i < 3 && i < n; ++i)
                {
                    lua_rawgeti(L, p, i + 1);
                    v[i] = static_cast<float>(lua_tonumber(L, -1));
                    lua_pop(L, 1);
                }
                if (n == 2) // {x, z}
                {
                    v[2] = v[1];
                    v[1] = 0;
                }
                named = n >= 2;
            }
            if (named)
            {
                *x = v[0]; *y = v[1]; *z = v[2];
                ok = true;
            }
        }
        lua_pop(L, 1);
        return ok;
    }

    int BusArg(lua_State* L, int idx)
    {
        if (lua_type(L, idx) == LUA_TNUMBER)
            return static_cast<int>(lua_tointeger(L, idx));
        const char* name = luaL_checkstring(L, idx);
        int b = Audio::BusFromName(name);
        if (b < 0)
            luaL_error(L, "audio: unknown bus '%s' (master, music, sfx, ambient, voice, ui)", name);
        return b;
    }

    bool FieldBus(lua_State* L, int t, const char* name, int* out)
    {
        lua_getfield(L, t, name);
        bool ok = false;
        if (lua_type(L, -1) == LUA_TSTRING)
        {
            int b = Audio::BusFromName(lua_tostring(L, -1));
            if (b < 0)
            {
                std::string msg = std::string("audio: unknown bus '") + lua_tostring(L, -1) +
                                  "' (master, music, sfx, ambient, voice, ui)";
                lua_pop(L, 1);
                luaL_error(L, "%s", msg.c_str());
            }
            *out = b;
            ok = true;
        }
        lua_pop(L, 1);
        return ok;
    }

    Audio::PlayParams ReadPlayParams(lua_State* L, int t)
    {
        Audio::PlayParams p;
        if (!lua_istable(L, t))
            return p;
        FieldNumber(L, t, "gain", &p.gain);
        FieldNumber(L, t, "volume", &p.gain);
        FieldNumber(L, t, "pitch", &p.pitch);
        FieldBool(L, t, "loop", &p.loop);
        FieldBus(L, t, "bus", &p.bus);
        FieldNumber(L, t, "minDist", &p.minDist);
        FieldNumber(L, t, "maxDist", &p.maxDist);
        FieldNumber(L, t, "rolloff", &p.rolloff);
        FieldNumber(L, t, "pan", &p.pan);
        FieldNumber(L, t, "fadeIn", &p.fadeIn);
        FieldNumber(L, t, "offset", &p.offset);
        FieldBool(L, t, "paused", &p.paused);
        FieldNumber(L, t, "reverb", &p.reverb);
        float prio = static_cast<float>(p.priority);
        if (FieldNumber(L, t, "priority", &prio))
            p.priority = static_cast<int>(prio);
        p.spatial = FieldPos(L, t, "pos", &p.x, &p.y, &p.z);
        return p;
    }

    // ---------- простые ----------

    int l_available(lua_State* L)
    {
        lua_pushboolean(L, Audio::Ready());
        return 1;
    }

    int l_status(lua_State* L)
    {
        Audio::Stats s = Audio::GetStats();
        lua_newtable(L);
        lua_pushboolean(L, s.ready);        lua_setfield(L, -2, "ready");
        lua_pushboolean(L, s.efx);          lua_setfield(L, -2, "efx");
        lua_pushboolean(L, s.ownContext);   lua_setfield(L, -2, "ownContext");
        lua_pushinteger(L, s.voices);       lua_setfield(L, -2, "voices");
        lua_pushinteger(L, s.maxVoices);    lua_setfield(L, -2, "maxVoices");
        lua_pushinteger(L, s.clips);        lua_setfield(L, -2, "clips");
        lua_pushinteger(L, s.streams);      lua_setfield(L, -2, "streams");
        lua_pushinteger(L, s.sourcesCreated); lua_setfield(L, -2, "sources");
        lua_pushinteger(L, static_cast<lua_Integer>(s.played));  lua_setfield(L, -2, "played");
        lua_pushinteger(L, static_cast<lua_Integer>(s.stolen));  lua_setfield(L, -2, "stolen");
        lua_pushinteger(L, static_cast<lua_Integer>(s.dropped)); lua_setfield(L, -2, "dropped");
        lua_pushstring(L, s.device.c_str());   lua_setfield(L, -2, "device");
        lua_pushstring(L, s.vendor.c_str());   lua_setfield(L, -2, "vendor");
        lua_pushstring(L, s.renderer.c_str()); lua_setfield(L, -2, "renderer");
        lua_pushnumber(L, s.master);        lua_setfield(L, -2, "master");
        lua_pushnumber(L, s.peak);          lua_setfield(L, -2, "level");
        lua_newtable(L);
        for (int b = 0; b < Audio::BusCount; ++b)
        {
            lua_newtable(L);
            lua_pushnumber(L, s.busGain[b]);   lua_setfield(L, -2, "gain");
            lua_pushnumber(L, s.busDuck[b]);   lua_setfield(L, -2, "duck");
            lua_pushboolean(L, s.busMuted[b]); lua_setfield(L, -2, "muted");
            lua_setfield(L, -2, Audio::BusName(b));
        }
        lua_setfield(L, -2, "buses");
        std::string err = Audio::LastError();
        if (!err.empty())
        {
            lua_pushstring(L, err.c_str());
            lua_setfield(L, -2, "lastError");
        }
        return 1;
    }

    // audio.load(path [, { stream = true }]) -> clip | nil, error
    int l_load(lua_State* L)
    {
        std::string path = luaL_checkstring(L, 1);
        bool stream = false;
        if (lua_istable(L, 2))
            FieldBool(L, 2, "stream", &stream);
        else if (lua_isboolean(L, 2))
            stream = lua_toboolean(L, 2) != 0;
        else if (lua_type(L, 2) == LUA_TSTRING)
            stream = std::string(lua_tostring(L, 2)) == "stream";
        std::string err;
        int clip = Audio::Load(path, stream, &err);
        if (!clip)
        {
            lua_pushnil(L);
            lua_pushstring(L, err.c_str());
            return 2;
        }
        lua_pushinteger(L, clip);
        return 1;
    }

    // audio.synth{ seconds=, rate=, gain=, layers={ {wave=, freq=, freq2=, gain=, attack=, decay=, delay=,
    //   length=, lowpass=, lowpass2=, highpass=, duty=, tremolo=, tremoloDepth=}, ... } } -> clip | nil, error
    int l_synth(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        AudioSynth::Spec spec;
        FieldNumber(L, 1, "seconds", &spec.seconds);
        float rate = static_cast<float>(spec.rate);
        if (FieldNumber(L, 1, "rate", &rate))
            spec.rate = static_cast<int>(rate);
        FieldNumber(L, 1, "gain", &spec.gain);
        FieldNumber(L, 1, "fadeOut", &spec.fadeOut);
        FieldBool(L, 1, "normalize", &spec.normalize);
        float seed = 1;
        if (FieldNumber(L, 1, "seed", &seed))
            spec.seed = static_cast<uint32_t>(seed);
        std::string label = "audio.synth";
        lua_getfield(L, 1, "name");
        if (lua_type(L, -1) == LUA_TSTRING)
            label = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "layers");
        if (!lua_istable(L, -1))
        {
            lua_pop(L, 1);
            lua_pushnil(L);
            lua_pushstring(L, "audio.synth: layers = { {...}, ... } is required");
            return 2;
        }
        int lt = lua_gettop(L);
        int count = static_cast<int>(lua_rawlen(L, lt));
        if (count < 1 || count > 512)
        {
            lua_pushnil(L);
            lua_pushstring(L, "audio.synth: need from 1 to 512 layers");
            return 2;
        }
        for (int i = 1; i <= count; ++i)
        {
            lua_rawgeti(L, lt, i);
            if (!lua_istable(L, -1))
            {
                lua_pop(L, 1);
                continue;
            }
            int t = lua_gettop(L);
            AudioSynth::Layer ly;
            lua_getfield(L, t, "wave");
            if (lua_type(L, -1) == LUA_TSTRING && !AudioSynth::WaveFromName(lua_tostring(L, -1), &ly.wave))
            {
                std::string bad = lua_tostring(L, -1);
                lua_pop(L, 3);
                lua_pushnil(L);
                lua_pushstring(L, ("audio.synth: unknown wave '" + bad + "' (sine, square, saw, triangle, noise)").c_str());
                return 2;
            }
            lua_pop(L, 1);
            FieldNumber(L, t, "freq", &ly.freq);
            FieldNumber(L, t, "freq2", &ly.freq2);
            FieldNumber(L, t, "gain", &ly.gain);
            FieldNumber(L, t, "attack", &ly.attack);
            FieldNumber(L, t, "decay", &ly.decay);
            FieldNumber(L, t, "delay", &ly.delay);
            FieldNumber(L, t, "length", &ly.length);
            FieldNumber(L, t, "lowpass", &ly.lowpass);
            FieldNumber(L, t, "lowpass2", &ly.lowpass2);
            FieldNumber(L, t, "highpass", &ly.highpass);
            FieldNumber(L, t, "duty", &ly.duty);
            FieldNumber(L, t, "tremolo", &ly.tremolo);
            FieldNumber(L, t, "tremoloDepth", &ly.tremoloDepth);
            spec.layers.push_back(ly);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        std::vector<int16_t> pcm = AudioSynth::Synthesize(spec);
        int clip = Audio::AddPcm(std::move(pcm), 1, std::max(4000, std::min(48000, spec.rate)), label);
        if (!clip)
        {
            lua_pushnil(L);
            lua_pushstring(L, "audio.synth: could not create the clip");
            return 2;
        }
        lua_pushinteger(L, clip);
        return 1;
    }

    // audio.config{ autoListener=, mirror=, heightFactor= } -> текущие значения
    int l_config(lua_State* L)
    {
        Audio::ListenerConfig c = Audio::GetListenerConfig();
        if (lua_istable(L, 1))
        {
            FieldBool(L, 1, "autoListener", &c.autoUpdate);
            FieldBool(L, 1, "mirror", &c.mirror);
            FieldNumber(L, 1, "heightFactor", &c.heightFactor);
            Audio::SetListenerConfig(c);
        }
        lua_newtable(L);
        lua_pushboolean(L, c.autoUpdate); lua_setfield(L, -2, "autoListener");
        lua_pushboolean(L, c.mirror);     lua_setfield(L, -2, "mirror");
        lua_pushnumber(L, c.heightFactor); lua_setfield(L, -2, "heightFactor");
        return 1;
    }

    int l_unload(lua_State* L)
    {
        Audio::Unload(static_cast<int>(luaL_checkinteger(L, 1)));
        return 0;
    }

    int l_clip(lua_State* L)
    {
        Audio::ClipInfo c = Audio::Info(static_cast<int>(luaL_checkinteger(L, 1)));
        if (!c.valid)
            return 0;
        lua_newtable(L);
        lua_pushnumber(L, c.seconds);     lua_setfield(L, -2, "seconds");
        lua_pushinteger(L, c.sampleRate); lua_setfield(L, -2, "rate");
        lua_pushinteger(L, c.channels);   lua_setfield(L, -2, "channels");
        lua_pushboolean(L, c.stream);     lua_setfield(L, -2, "stream");
        lua_pushstring(L, c.path.c_str()); lua_setfield(L, -2, "path");
        return 1;
    }

    // audio.play(clip, opts) -> voice | nil, error
    int l_play(lua_State* L)
    {
        int clip = static_cast<int>(luaL_checkinteger(L, 1));
        Audio::PlayParams p = ReadPlayParams(L, 2);
        int v = Audio::Play(clip, p);
        if (!v)
        {
            lua_pushnil(L);
            std::string e = Audio::LastError();
            lua_pushstring(L, e.empty() ? "not played" : e.c_str());
            return 2;
        }
        lua_pushinteger(L, v);
        return 1;
    }

    // audio.playGroup({ {clip, opts}, {clip, opts}, ... }) -> { voice, voice, ... }
    // Все голоса стартуют одним вызовом OpenAL — слои музыки не расходятся по фазе.
    int l_playGroup(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        int n = static_cast<int>(lua_rawlen(L, 1));
        if (n < 1 || n > 16)
            return luaL_error(L, "audio.playGroup: need from 1 to 16 items {clip, opts}");
        std::vector<Audio::GroupItem> items;
        for (int i = 1; i <= n; ++i)
        {
            lua_rawgeti(L, 1, i);
            if (!lua_istable(L, -1))
                return luaL_error(L, "audio.playGroup: item %d is not a table {clip, opts}", i);
            Audio::GroupItem it;
            lua_rawgeti(L, -1, 1);
            it.clip = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            lua_rawgeti(L, -1, 2);
            it.params = ReadPlayParams(L, lua_gettop(L));
            lua_pop(L, 2);
            items.push_back(it);
        }
        std::vector<int> ids = Audio::PlayGroup(items);
        lua_newtable(L);
        for (size_t i = 0; i < ids.size(); ++i)
        {
            if (ids[i])
                lua_pushinteger(L, ids[i]);
            else
                lua_pushboolean(L, 0);
            lua_rawseti(L, -2, static_cast<int>(i) + 1);
        }
        return 1;
    }

    int l_stop(lua_State* L)
    {
        Audio::Stop(static_cast<int>(luaL_checkinteger(L, 1)), static_cast<float>(luaL_optnumber(L, 2, 0.0)));
        return 0;
    }

    int l_stopAll(lua_State* L)
    {
        int bus = lua_isnoneornil(L, 1) ? -1 : BusArg(L, 1);
        Audio::StopAll(bus, static_cast<float>(luaL_optnumber(L, 2, 0.0)));
        return 0;
    }

    int l_pause(lua_State* L)
    {
        bool paused = lua_isnone(L, 2) ? true : lua_toboolean(L, 2) != 0;
        Audio::Pause(static_cast<int>(luaL_checkinteger(L, 1)), paused);
        return 0;
    }

    int l_alive(lua_State* L)
    {
        lua_pushboolean(L, Audio::Alive(static_cast<int>(luaL_checkinteger(L, 1))));
        return 1;
    }

    // audio.set(voice, { gain=, pitch=, pos=, minDist=, maxDist=, rolloff=, pan=, loop=, reverb=, gainTime= }) -> bool
    int l_set(lua_State* L)
    {
        int v = static_cast<int>(luaL_checkinteger(L, 1));
        luaL_checktype(L, 2, LUA_TTABLE);
        Audio::VoiceUpdate u;
        u.hasGain = FieldNumber(L, 2, "gain", &u.gain) || FieldNumber(L, 2, "volume", &u.gain);
        FieldNumber(L, 2, "gainTime", &u.gainTime);
        u.hasPitch = FieldNumber(L, 2, "pitch", &u.pitch);
        u.hasPos = FieldPos(L, 2, "pos", &u.x, &u.y, &u.z);
        bool a = FieldNumber(L, 2, "minDist", &u.minDist);
        bool b = FieldNumber(L, 2, "maxDist", &u.maxDist);
        bool c = FieldNumber(L, 2, "rolloff", &u.rolloff);
        u.hasDist = a || b || c;
        if (u.hasDist)
        {
            // не заданное оставляем как есть (движок читает отрицательное как «не менять»)
            if (!a) u.minDist = -1;
            if (!b) u.maxDist = -1;
            if (!c) u.rolloff = -1;
        }
        u.hasPan = FieldNumber(L, 2, "pan", &u.pan);
        u.hasReverb = FieldNumber(L, 2, "reverb", &u.reverb);
        u.hasLoop = FieldBool(L, 2, "loop", &u.loop);
        lua_pushboolean(L, Audio::Update(v, u));
        return 1;
    }

    int l_seek(lua_State* L)
    {
        lua_pushboolean(L, Audio::Seek(static_cast<int>(luaL_checkinteger(L, 1)), luaL_checknumber(L, 2)));
        return 1;
    }

    void PushVoice(lua_State* L, const Audio::VoiceInfo& i)
    {
        lua_newtable(L);
        lua_pushinteger(L, i.id);          lua_setfield(L, -2, "id");
        lua_pushinteger(L, i.clip);        lua_setfield(L, -2, "clip");
        lua_pushstring(L, Audio::BusName(i.bus)); lua_setfield(L, -2, "bus");
        lua_pushboolean(L, i.playing);     lua_setfield(L, -2, "playing");
        lua_pushboolean(L, i.paused);      lua_setfield(L, -2, "paused");
        lua_pushboolean(L, i.loop);        lua_setfield(L, -2, "loop");
        lua_pushboolean(L, i.spatial);     lua_setfield(L, -2, "spatial");
        lua_pushboolean(L, i.stream);      lua_setfield(L, -2, "stream");
        lua_pushboolean(L, i.fadingOut);   lua_setfield(L, -2, "fadingOut");
        lua_pushnumber(L, i.gain);         lua_setfield(L, -2, "gain");
        lua_pushnumber(L, i.effective);    lua_setfield(L, -2, "level");
        lua_pushnumber(L, i.pitch);        lua_setfield(L, -2, "pitch");
        lua_pushnumber(L, i.dist);         lua_setfield(L, -2, "dist");
        lua_pushnumber(L, i.time);         lua_setfield(L, -2, "time");
        lua_pushstring(L, i.path.c_str()); lua_setfield(L, -2, "path");
        if (i.spatial)
        {
            lua_newtable(L);
            lua_pushnumber(L, i.x); lua_setfield(L, -2, "x");
            lua_pushnumber(L, i.y); lua_setfield(L, -2, "y");
            lua_pushnumber(L, i.z); lua_setfield(L, -2, "z");
            lua_setfield(L, -2, "pos");
        }
    }

    int l_voice(lua_State* L)
    {
        Audio::VoiceInfo i = Audio::Query(static_cast<int>(luaL_checkinteger(L, 1)));
        if (!i.id)
            return 0;
        PushVoice(L, i);
        return 1;
    }

    int l_voices(lua_State* L)
    {
        lua_newtable(L);
        int n = 0;
        for (const Audio::VoiceInfo& i : Audio::Voices())
        {
            PushVoice(L, i);
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }

    // audio.poll() -> { id, id, ... } — голоса, закончившиеся с прошлого вызова.
    int l_poll(lua_State* L)
    {
        lua_newtable(L);
        int n = 0;
        for (int id : Audio::TakeFinished())
        {
            lua_pushinteger(L, id);
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }

    // audio.bus(name [, gain [, muted]]) -> gain, muted ; audio.master([gain])
    int l_bus(lua_State* L)
    {
        int bus = BusArg(L, 1);
        if (!lua_isnoneornil(L, 2) || !lua_isnoneornil(L, 3))
        {
            Audio::Stats cur = Audio::GetStats();
            float gain = lua_isnoneornil(L, 2) ? (bus == Audio::BusMaster ? cur.master : cur.busGain[bus])
                                               : static_cast<float>(luaL_checknumber(L, 2));
            int muted = lua_isnoneornil(L, 3) ? -1 : (lua_toboolean(L, 3) ? 1 : 0);
            Audio::SetBus(bus, gain, muted);
        }
        Audio::Stats s = Audio::GetStats();
        lua_pushnumber(L, bus == Audio::BusMaster ? s.master : s.busGain[bus]);
        lua_pushboolean(L, s.busMuted[bus]);
        return 2;
    }

    int l_master(lua_State* L)
    {
        if (!lua_isnoneornil(L, 1))
            Audio::SetMaster(static_cast<float>(luaL_checknumber(L, 1)));
        lua_pushnumber(L, Audio::GetStats().master);
        return 1;
    }

    // audio.duck(target, trigger, amount [, attack [, release]])
    int l_duck(lua_State* L)
    {
        Audio::SetDuck(BusArg(L, 1), BusArg(L, 2), static_cast<float>(luaL_checknumber(L, 3)),
                       static_cast<float>(luaL_optnumber(L, 4, 0.15)), static_cast<float>(luaL_optnumber(L, 5, 0.8)));
        return 0;
    }

    int l_unduck(lua_State* L)
    {
        Audio::ClearDuck(lua_isnoneornil(L, 1) ? -1 : BusArg(L, 1));
        return 0;
    }

    // audio.listener(fx, fy, fz, camx, camy, camz [, mirror [, heightFactor]])
    int l_listener(lua_State* L)
    {
        Audio::SetListener(static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
                           static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4)),
                           static_cast<float>(luaL_checknumber(L, 5)), static_cast<float>(luaL_checknumber(L, 6)),
                           lua_toboolean(L, 7) != 0, static_cast<float>(luaL_optnumber(L, 8, 0.5)));
        return 0;
    }

    int l_reverb(lua_State* L)
    {
        bool ok = Audio::SetReverb(luaL_optstring(L, 1, "none"), static_cast<float>(luaL_optnumber(L, 2, 0.5)));
        lua_pushboolean(L, ok);
        return 1;
    }

    int l_reverbAvailable(lua_State* L)
    {
        lua_pushboolean(L, Audio::ReverbAvailable());
        return 1;
    }

    int l_reverbPresets(lua_State* L)
    {
        lua_newtable(L);
        int n = 0;
        for (const std::string& s : Audio::ReverbPresets())
        {
            lua_pushstring(L, s.c_str());
            lua_rawseti(L, -2, ++n);
        }
        return 1;
    }

    // ---------- штатный звук игры (музыка и амбиент движка) ----------
    // Группы громкости движка: svgMusic, svgAmbient, svgSFX, svgVoice, svgInterface.
    // Мы лишь приглушаем их (например, пока играет наша музыка); сама игра их не включает обратно,
    // пока не открыть настройки звука (DoAmbientSound переприменяет mute по профилю).

    bool CallNative(const char* name, const std::vector<NativeCall::Value>& args, NativeCall::Value* out)
    {
        const NativeCall::Signature* sig = NativeCall::Find(name);
        if (!sig || !sig->error.empty() || sig->params.size() != args.size())
            return false;
        std::string error;
        return NativeCall::Invoke(*sig, args, out, &error);
    }

    bool ValidGroup(const std::string& g)
    {
        return g == "svgMusic" || g == "svgAmbient" || g == "svgSFX" || g == "svgVoice" || g == "svgInterface";
    }

    NativeCall::Value Str(const std::string& s)
    {
        NativeCall::Value v;
        v.type = NativeCall::Type::String;
        v.s = s;
        return v;
    }

    // audio.vanilla.mute(group, mute) — заглушить/вернуть группу движка
    int l_vanillaMute(lua_State* L)
    {
        std::string g = luaL_checkstring(L, 1);
        if (!ValidGroup(g))
            return luaL_error(L, "audio.vanilla: unknown group '%s' (svgMusic, svgAmbient, svgSFX, svgVoice, svgInterface)", g.c_str());
        NativeCall::Value mute;
        mute.type = NativeCall::Type::Bool;
        mute.b = lua_toboolean(L, 2) != 0;
        NativeCall::Value r;
        lua_pushboolean(L, CallNative("SetSoundManagerMuteMode", { Str(g), mute }, &r));
        return 1;
    }

    int l_vanillaMuted(lua_State* L)
    {
        std::string g = luaL_checkstring(L, 1);
        if (!ValidGroup(g))
            return luaL_error(L, "audio.vanilla: unknown group '%s'", g.c_str());
        NativeCall::Value r;
        if (!CallNative("GetSoundManagerMuteMode", { Str(g) }, &r))
            return 0;
        lua_pushboolean(L, r.b);
        return 1;
    }

    // audio.vanilla.volume(group, v) — громкость группы движка 0..1 (как ползунок настроек)
    int l_vanillaVolume(lua_State* L)
    {
        std::string g = luaL_checkstring(L, 1);
        if (!ValidGroup(g))
            return luaL_error(L, "audio.vanilla: unknown group '%s'", g.c_str());
        NativeCall::Value f;
        f.type = NativeCall::Type::Float;
        f.f = static_cast<float>(luaL_checknumber(L, 2));
        NativeCall::Value r;
        lua_pushboolean(L, CallNative("SetProjectOptionAsFloat", { Str(g), f }, &r));
        return 1;
    }

    void Set(lua_State* L, const char* name, lua_CFunction fn)
    {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, name);
    }
}

void AudioApi::Fill(lua_State* L)
{
    Set(L, "available", l_available);
    Set(L, "status", l_status);
    Set(L, "load", l_load);
    Set(L, "synth", l_synth);
    Set(L, "config", l_config);
    Set(L, "unload", l_unload);
    Set(L, "clip", l_clip);
    Set(L, "play", l_play);
    Set(L, "playGroup", l_playGroup);
    Set(L, "stop", l_stop);
    Set(L, "stopAll", l_stopAll);
    Set(L, "pause", l_pause);
    Set(L, "alive", l_alive);
    Set(L, "set", l_set);
    Set(L, "seek", l_seek);
    Set(L, "voice", l_voice);
    Set(L, "voices", l_voices);
    Set(L, "poll", l_poll);
    Set(L, "bus", l_bus);
    Set(L, "master", l_master);
    Set(L, "duck", l_duck);
    Set(L, "unduck", l_unduck);
    Set(L, "listener", l_listener);
    Set(L, "reverb", l_reverb);
    Set(L, "reverbAvailable", l_reverbAvailable);
    Set(L, "reverbPresets", l_reverbPresets);

    lua_newtable(L); // audio.vanilla — штатный звук движка
    Set(L, "mute", l_vanillaMute);
    Set(L, "muted", l_vanillaMuted);
    Set(L, "volume", l_vanillaVolume);
    lua_setfield(L, -2, "vanilla");
}

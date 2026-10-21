// Стенд для ModelConvert без игры: .glb -> файлы игры, чтобы их можно было проверить независимо от кода.
//
//   model_test osm <in.glb> <outdir>      статичные части (GlbToOsm) + текстура: печатает хеши (проверка регрессий)
//   model_test oss <in.glb> <outdir> ...  скелетная/анимированная модель (GlbToOss): .oss, .aaf, текстура
//
// Сборка и запуск: tools/model_test/run.bat <режим> <in.glb> <outdir>
#ifndef MODEL_SRC
#define MODEL_SRC "../../Modloader For Cossacks 3/core/ModelConvert.cpp"
#endif
#include MODEL_SRC

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

static std::string ReadFile(const char* path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void WriteFile(const fs::path& p, const std::string& data)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(data.data(), static_cast<std::streamsize>(data.size()));
}

static unsigned long long Fnv(const std::string& s)
{
    unsigned long long h = 1469598103934665603ull;
    for (unsigned char c : s)
        h = (h ^ c) * 1099511628211ull;
    return h;
}

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::printf("usage: model_test osm|oss <in.glb> <outdir>\n");
        return 2;
    }
    std::string mode = argv[1];
    std::string glb = ReadFile(argv[2]);
    fs::path out = argv[3];
    if (glb.empty())
    {
        std::printf("cannot read %s\n", argv[2]);
        return 2;
    }

    if (mode == "osm")
    {
        // model_test osm <in.glb> <outdir> [--yaw <градусы>]
        for (int i = 4; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--yaw")
                ModelConvert::SetYaw(std::atof(argv[i + 1]));
        ModelConvert::Atlas atlas;
        bool first = true;
        for (const std::string& part : ModelConvert::GlbParts(glb))
        {
            std::string osm, err;
            ModelConvert::Stats st;
            ModelConvert::Atlas partAtlas;
            if (!ModelConvert::GlbToOsm(glb, part, &osm, &partAtlas, 0, &st, &err))
            {
                std::printf("part '%s': ERROR %s\n", part.c_str(), err.c_str());
                continue;
            }
            if (first)
                atlas = std::move(partAtlas), first = false;
            std::printf("part '%s': osm %zu bytes hash %016llx (%d verts, %d tris)\n", part.c_str(), osm.size(), Fnv(osm), st.verts, st.tris);
            WriteFile(out / ((part.empty() ? "main" : part) + ".osm"), osm);
        }
        std::string dds, err;
        if (!atlas.images.empty() && ModelConvert::AtlasToDds(atlas, false, &dds, &err))
        {
            std::printf("texture: dds %zu bytes hash %016llx (%ux%u)\n", dds.size(), Fnv(dds), atlas.w, atlas.h);
            WriteFile(out / "texture.dds", dds);
        }
        else
            std::printf("texture: %s\n", err.empty() ? "none" : err.c_str());
        return 0;
    }
    if (mode == "oss")
    {
        // model_test oss <in.glb> <outdir> [part] [scale] [--fill <parent.aaf>] [--yaw <градусы>]
        // Позиционные [part] [scale] идут до опций (--fill, --yaw), у опций есть значение — его за позиционный не считаем.
        auto isOption = [&](int i) { return i < argc && std::string(argv[i]).rfind("--", 0) == 0; };
        std::string part = argc > 4 && !isOption(4) ? argv[4] : "";
        float scale = argc > 5 && !isOption(4) && !isOption(5) ? static_cast<float>(std::atof(argv[5])) : 1.f;
        std::string fillFrom;
        for (int i = 4; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--yaw")
                ModelConvert::SetYaw(std::atof(argv[i + 1]));
        for (int i = 4; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--fill")
                fillFrom = ReadFile(argv[i + 1]);
        // Настройки клипов персонажа (как model = { clips = ..., animations = ... } в content.lua):
        //   --unit                    включить их (угадывание ролей, «на месте», падение при смерти)
        //   --role walk=Running       роль игры = анимация файла (можно несколько)
        //   --extra walk=file.glb[:Имя анимации]   анимация из другого .glb на том же скелете (можно несколько)
        //   --no-guess --keep-drift --no-fall      выключить угадывание / «на месте» / падение
        ModelConvert::AnimOptions anim;
        bool useAnim = false;
        for (int i = 4; i < argc; ++i)
        {
            std::string a = argv[i];
            if (a == "--unit")
                useAnim = true;
            else if (a == "--no-guess")
                useAnim = true, anim.guessRoles = false;
            else if (a == "--keep-drift")
                useAnim = true, anim.inPlace = false;
            else if (a == "--no-fall")
                useAnim = true, anim.fallDeath = false;
            else if ((a == "--role" || a == "--extra") && i + 1 < argc)
            {
                useAnim = true;
                std::string v = argv[++i];
                size_t eq = v.find('=');
                if (eq == std::string::npos)
                    continue;
                if (a == "--role")
                    anim.roles.push_back({ v.substr(0, eq), v.substr(eq + 1) });
                else
                {
                    std::string file = v.substr(eq + 1), name;
                    if (size_t colon = file.find(':', 2); colon != std::string::npos) // после диска (C:\...) двоеточие не считаем
                        name = file.substr(colon + 1), file.resize(colon);
                    anim.extra.push_back({ v.substr(0, eq), ReadFile(file.c_str()), name, file });
                }
            }
        }
        std::string oss, err;
        std::vector<ModelConvert::Clip> clips;
        std::vector<std::string> notes;
        ModelConvert::SkelStats st;
        ModelConvert::Atlas atlas;
        if (!ModelConvert::GlbToOss(glb, part, &oss, &clips, &atlas, 0, scale, &st, &notes, &err, useAnim ? &anim : nullptr))
        {
            std::printf("ERROR %s\n", err.c_str());
            return 1;
        }
        for (const std::string& i : anim.info)
            std::printf("info: %s\n", i.c_str());
        if (!fillFrom.empty())
        {
            std::vector<std::string> filled;
            ModelConvert::FillClips(&clips, ModelConvert::AafNames(fillFrom), &filled);
            for (const std::string& f : filled)
                std::printf("filled: %s\n", f.c_str());
        }
        std::printf("oss %zu bytes hash %016llx: %d verts, %d tris, %d bones, %d frames, %d clips, %d blended, %d skinned mesh(es)\n",
                    oss.size(), Fnv(oss), st.verts, st.tris, st.bones, st.frames, st.clips, st.blended, st.skinnedMeshes);
        for (const auto& c : clips)
            std::printf("  clip %-10s frames %d..%d\n", c.name.c_str(), c.first, c.last);
        for (const std::string& n : notes)
            std::printf("  note: %s\n", n.c_str());
        WriteFile(out / "model.oss", oss);
        WriteFile(out / "model.aaf", ModelConvert::ClipsToAaf(clips));
        std::string dds;
        if (!atlas.images.empty() && ModelConvert::AtlasToDds(atlas, true, &dds, &err))
            WriteFile(out / "texture.dds", dds);
        return 0;
    }
    std::printf("unknown mode %s\n", mode.c_str());
    return 2;
}

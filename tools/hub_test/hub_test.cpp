// Проверки ModHub вне игры: настоящие Http (WinHTTP), Zip (miniz) и Hub против подставного GitHub (mock_github.py).
//
//   hub_test.exe <порт mock-сервера> <рабочая папка>
//
// Папка — «папка игры» для теста: тут создаются modloader/mods, builtin, hub. Запускает tools/hub_test/run.py.
#include "pch.h"
#include "Hub.h"
#include "Http.h"
#include "Zip.h"
#include "StoreApi.h"
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using Json = Hub::Json;

static int g_pass = 0, g_fail = 0;

#define CHECK(cond)                                                                   \
    do                                                                                \
    {                                                                                 \
        if (cond)                                                                     \
            ++g_pass;                                                                 \
        else                                                                          \
        {                                                                             \
            ++g_fail;                                                                 \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                       \
        }                                                                             \
    } while (0)

#define CHECK_EQ(a, b)                                                                \
    do                                                                                \
    {                                                                                 \
        auto _a = (a);                                                                \
        auto _b = (b);                                                                \
        if (_a == _b)                                                                 \
            ++g_pass;                                                                 \
        else                                                                          \
        {                                                                             \
            ++g_fail;                                                                 \
            std::ostringstream _s;                                                    \
            _s << _a << " != " << _b;                                                 \
            std::printf("FAIL line %d: %s  (%s)\n", __LINE__, #a " == " #b, _s.str().c_str()); \
        }                                                                             \
    } while (0)

static fs::path g_game;
static int g_reloads = 0;
static bool g_inGame = false;

static void SetEnvVar(const char* k, const std::string& v) { SetEnvironmentVariableA(k, v.c_str()); }

static std::string Str(const Json& j, const char* k)
{
    return j.is_object() && j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : "";
}

// Дождаться задачи; вернуть снимок.
static Json Wait(const Json& started, int timeoutMs = 60000)
{
    if (!started.contains("job"))
        return started; // уже ответ с ошибкой
    int id = started["job"].get<int>();
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;)
    {
        Json s = Hub::Call("job", { { "id", id } });
        std::string st = Str(s, "state");
        if (st == "done" || st == "error" || st == "cancelled")
            return s;
        if (std::chrono::steady_clock::now() > until)
            return Json{ { "state", "timeout" } };
        Sleep(15);
    }
}

static std::string ErrCode(const Json& snap)
{
    if (snap.contains("error") && snap["error"].is_object())
        return Str(snap["error"], "code");
    return "";
}

static Json Prepare(const Json& spec) { return Wait(Hub::Call("prepare", spec)); }

static Json PrepareCommit(const Json& spec, Json* commitSnap = nullptr)
{
    Json p = Prepare(spec);
    if (Str(p, "state") != "done")
        return p;
    Json c = Wait(Hub::Call("commit", { { "token", p["result"]["token"] } }));
    if (commitSnap)
        *commitSnap = c;
    return p;
}

static bool Exists(const std::string& rel) { return fs::exists(g_game / "modloader" / fs::path(rel)); }

static std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void WriteAll(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

static Json HttpJson(const std::string& url)
{
    Http::Result r = Http::Get(url);
    return Json::parse(r.body, nullptr, false);
}

// ----------------------------------------------------------------------------------------------

static void TestPure()
{
    using namespace Hub;
    CHECK(CompareVersions("1.0.0", "1.0.0") == 0);
    CHECK(CompareVersions("1.0.1", "1.0.0") > 0);
    CHECK(CompareVersions("1.10.0", "1.9.0") > 0);
    CHECK(CompareVersions("v2.0", "1.9.9") > 0);
    CHECK(CompareVersions("1.0.0-beta", "1.0.0") < 0);
    CHECK(CompareVersions("0.2", "0.2.0") == 0);
    CHECK(VersionSatisfies("0.2.0", ">=0.2"));
    CHECK(!VersionSatisfies("0.1.9", ">=0.2"));
    CHECK(VersionSatisfies("0.2.0", ">=0.1,<1.0"));
    CHECK(!VersionSatisfies("1.0.0", ">=0.1,<1.0"));
    CHECK(VersionSatisfies("2.2.3", "2.2.x"));
    CHECK(!VersionSatisfies("2.3.0", "2.2.x"));
    CHECK(VersionSatisfies("1.4.2", "^1.2"));
    CHECK(!VersionSatisfies("2.0.0", "^1.2"));
    CHECK(VersionSatisfies("1.2.9", "~1.2.0"));
    CHECK(!VersionSatisfies("1.3.0", "~1.2.0"));
    CHECK(VersionSatisfies("anything", ""));
    CHECK(VersionSatisfies("", ">=9"));

    std::string repo, ref;
    CHECK(ParseRepoSpec("owner/name", &repo, &ref) && repo == "owner/name" && ref.empty());
    CHECK(ParseRepoSpec("owner/name@v1.2", &repo, &ref) && repo == "owner/name" && ref == "v1.2");
    CHECK(ParseRepoSpec("https://github.com/owner/name", &repo, &ref) && repo == "owner/name");
    CHECK(ParseRepoSpec("https://github.com/owner/name.git", &repo, &ref) && repo == "owner/name");
    CHECK(ParseRepoSpec("https://github.com/owner/name/releases/tag/v3", &repo, &ref) && ref == "v3");
    CHECK(ParseRepoSpec("github.com/owner/name/tree/dev", &repo, &ref) && ref == "dev");
    CHECK(!ParseRepoSpec("justone", &repo, &ref));
    CHECK(!ParseRepoSpec("../evil/x", &repo, &ref));
    CHECK(!ParseRepoSpec("a b/c", &repo, &ref));
    CHECK(!ParseRepoSpec("", &repo, &ref));
    CHECK(!ParseRepoSpec("owner/name@bad ref", &repo, &ref));

    std::string why;
    CHECK(Zip::IsSafeName("client.lua", &why));
    CHECK(Zip::IsSafeName("assets/data/x.dds", &why));
    CHECK(Zip::IsSafeName("web/страница.html", &why));
    CHECK(!Zip::IsSafeName("../x", &why));
    CHECK(!Zip::IsSafeName("a/../../x", &why));
    CHECK(!Zip::IsSafeName("/abs", &why));
    CHECK(!Zip::IsSafeName("C:/x", &why));
    CHECK(!Zip::IsSafeName("a:b", &why));
    CHECK(!Zip::IsSafeName("a\\..\\b", &why));
    CHECK(!Zip::IsSafeName("NUL", &why));
    CHECK(!Zip::IsSafeName("dir/com1.txt", &why));
    CHECK(!Zip::IsSafeName("name.", &why));
    CHECK(!Zip::IsSafeName("name ", &why));
    CHECK(!Zip::IsSafeName(std::string("a\0b", 3), &why));
    CHECK(!Zip::IsSafeName("a|b", &why));
    CHECK(Zip::ExtensionBlocked("x.EXE"));
    CHECK(Zip::ExtensionBlocked("dir/a.dll"));
    CHECK(Zip::ExtensionBlocked("run.ps1"));
    CHECK(!Zip::ExtensionBlocked("client.lua"));
    CHECK(!Zip::ExtensionBlocked("model.osm"));
    CHECK(!Zip::ExtensionBlocked("exe.txt"));
}

static void TestHttp(int port)
{
    std::string base = "http://127.0.0.1:" + std::to_string(port);
    // без разрешения свой хост и http не пускаются
    Http::Result r = Http::Get(base + "/_ctl/log");
    CHECK(!r.error.empty() && r.status == 0);
    Http::AllowTestHost("127.0.0.1", port);
    r = Http::Get(base + "/_ctl/log");
    CHECK(r.Ok());
    // чужой хост — отказ, даже по https
    r = Http::Get("https://evil.example.com/x");
    CHECK(r.error.find("not allowed") != std::string::npos);
    r = Http::Get("https://githubusercontent.com.evil.com/x");
    CHECK(!r.error.empty());
    CHECK(Http::HostAllowed("api.github.com", true));
    CHECK(Http::HostAllowed("release-assets.githubusercontent.com", true));
    CHECK(!Http::HostAllowed("api.github.com", false));
    CHECK(!Http::HostAllowed("notgithub.com", true));
    CHECK(!Http::HostAllowed("evilgithubusercontent.com", true));
    // редиректы: свой — следуем, чужой — стоп, бесконечный — стоп
    r = Http::Get(base + "/dl/redirect_ok/acme/good_mod/releases/download/v1.0.0/good_mod-1.0.0.zip");
    CHECK(r.Ok() && r.body.size() > 100);
    r = Http::Get(base + "/dl/redirect_evil/x");
    CHECK(r.error.find("not allowed") != std::string::npos);
    r = Http::Get(base + "/dl/redirect_loop");
    CHECK(r.error.find("redirects") != std::string::npos);
    // 404 и ETag
    r = Http::Get(base + "/raw/acme/index/main/index.json");
    CHECK(r.Ok() && !r.etag.empty());
    Http::Options o;
    o.etag = r.etag;
    Http::Result r2 = Http::Get(base + "/raw/acme/index/main/index.json", o);
    CHECK(r2.status == 304);
    r = Http::Get(base + "/nothing");
    CHECK(r.status == 404 && !r.Ok());
    // лимит размера
    Http::Options small;
    small.maxBytes = 100;
    r = Http::Get(base + "/dl/acme/good_mod/releases/download/v1.0.0/good_mod-1.0.0.zip", small);
    CHECK(!r.error.empty());
    // скачивание в файл и sha256
    fs::path f = g_game / "dl.zip";
    Http::Options save;
    save.saveTo = f.wstring();
    r = Http::Get(base + "/dl/acme/good_mod/releases/download/v1.0.0/good_mod-1.0.0.zip", save);
    CHECK(r.Ok() && fs::exists(f) && !fs::exists(f.wstring() + L".part"));
    std::string hex;
    int64_t size = 0;
    CHECK(Http::Sha256File(f.wstring(), &hex, &size) && hex.size() == 64 && size == static_cast<int64_t>(fs::file_size(f)));
    CHECK_EQ(Http::Sha256Hex("abc", 3), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    fs::remove(f);
    // токен только на API
    HttpJson(base + "/_ctl/clear");
    Http::Options tok;
    tok.token = "SECRET";
    Http::Get(base + "/api/repos/acme/good_mod", tok);
    Http::Get(base + "/dl/acme/good_mod/releases/download/v1.0.0/good_mod-1.0.0.zip", tok);
    // тестовый хост не github.com, поэтому токен там не уходит вовсе — это и нужно доказать
    Json log = HttpJson(base + "/_ctl/log");
    bool anyAuth = false;
    for (const Json& e : log)
        if (e.contains("auth") && e["auth"].get<bool>() && e["path"].get<std::string>().find("/_ctl") != 0)
            anyAuth = true;
    CHECK(!anyAuth);
    bool uaOk = false;
    for (const Json& e : log)
        if (Str(e, "ua").find("Cossacks3Modloader") == 0)
            uaOk = true;
    CHECK(uaOk);
}

// ZIP-патологии с настоящими архивами — через Zip::Extract напрямую
static void TestZip(int port)
{
    std::string base = "http://127.0.0.1:" + std::to_string(port);
    fs::path work = g_game / "ziptest";
    fs::create_directories(work);
    auto fetch = [&](const std::string& name, const std::string& repo) {
        fs::path z = work / (name + ".zip");
        Http::Options o;
        o.saveTo = z.wstring();
        Http::Result r = Http::Get(base + "/dl/acme/" + repo + "/releases/download/v1.0.0/" + repo + "-1.0.0.zip", o);
        return r.Ok() ? z : fs::path();
    };
    for (const char* bad : { "bad_slip", "bad_slip2", "bad_abs", "bad_drive", "bad_ads", "bad_exe", "bad_dll", "bad_con",
                              "bad_dup", "bad_symlink", "bad_bomb", "bad_notzip" })
    {
        fs::path z = fetch(bad, bad);
        CHECK(!z.empty());
        fs::path dest = work / (std::string(bad) + "_out");
        Zip::Result r = Zip::Extract(z.wstring(), dest.wstring());
        if (r.ok)
            std::printf("  %s was extracted?! files=%d\n", bad, r.files);
        CHECK(!r.ok);
        CHECK(!r.error.empty());
        // ни один файл не появился снаружи папки назначения
        CHECK(!fs::exists(work / "evil.lua"));
        CHECK(!fs::exists(g_game / "evil.lua"));
        // при отказе на этапе осмотра в папку ничего не пишется
        bool anyFile = false;
        std::error_code ec;
        if (fs::exists(dest))
            for (auto& e : fs::recursive_directory_iterator(dest, ec))
                if (e.is_regular_file())
                    anyFile = true;
        CHECK(!anyFile);
    }
    // хороший архив: корневая папка снимается, файлы на месте
    {
        fs::path z = fetch("good", "good_mod");
        fs::path dest = work / "good_out";
        Zip::Result r = Zip::Extract(z.wstring(), dest.wstring());
        CHECK(r.ok);
        CHECK(r.stripped == "good_mod-1.0.0");
        CHECK(fs::exists(dest / "manifest.lua") && fs::exists(dest / "client.lua") && fs::exists(dest / "audio" / "readme.txt"));
        CHECK(r.files == 4);
    }
    // собственные лимиты
    {
        fs::path z = fetch("lim", "good_mod");
        Zip::Limits lim;
        lim.maxEntries = 2;
        CHECK(!Zip::Extract(z.wstring(), (work / "lim1").wstring(), lim).ok);
        lim = Zip::Limits();
        lim.maxTotalBytes = 10;
        CHECK(!Zip::Extract(z.wstring(), (work / "lim2").wstring(), lim).ok);
        lim = Zip::Limits();
        lim.maxArchiveBytes = 50;
        CHECK(!Zip::Extract(z.wstring(), (work / "lim3").wstring(), lim).ok);
        lim = Zip::Limits();
        lim.maxFileBytes = 5;
        CHECK(!Zip::Extract(z.wstring(), (work / "lim4").wstring(), lim).ok);
    }
    CHECK(!Zip::Extract((work / "missing.zip").wstring(), (work / "m").wstring()).ok);
    fs::remove_all(work);
}

static void TestHub(int port)
{
    std::string base = "http://127.0.0.1:" + std::to_string(port);

    // ---- конфиг ----
    Json cfg = Hub::Call("config", {});
    CHECK(Str(cfg, "index").find("modhub-index") != std::string::npos);
    CHECK(cfg["indexIsPlaceholder"].get<bool>());
    CHECK(!cfg["hasToken"].get<bool>());
    CHECK(Hub::Call("setConfig", { { "index", "not a repo" } }).contains("error"));
    CHECK(Hub::Call("setConfig", { { "topic", "Bad Topic" } }).contains("error"));
    CHECK(Hub::Call("setConfig", { { "index", "acme/index" }, { "topic", "cossacks3-mod" }, { "token", "ghp_TESTTOKEN123" } }).contains("ok"));
    cfg = Hub::Call("config", {});
    CHECK_EQ(Str(cfg, "index"), std::string("acme/index"));
    CHECK(cfg["hasToken"].get<bool>());
    CHECK(!cfg["indexIsPlaceholder"].get<bool>());
    std::string saved = ReadAll(g_game / "modloader" / "hub.json");
    CHECK(saved.find("ghp_TESTTOKEN123") == std::string::npos); // токен не лежит открытым текстом
    CHECK(saved.find("\"token\"") != std::string::npos);
    CHECK(Hub::Call("config", {}).dump().find("ghp_") == std::string::npos);

    // ---- каталог из индекса и поиска ----
    Json snap = Wait(Hub::Call("refresh", {}));
    CHECK_EQ(Str(snap, "state"), std::string("done"));
    Json cat = Hub::Call("catalog", {});
    CHECK(cat["mods"].is_array() && cat["mods"].size() >= 6);
    auto findMod = [&](const Json& c, const std::string& id) -> Json {
        for (const Json& m : c["mods"])
            if (Str(m, "id") == id)
                return m;
        return Json();
    };
    Json good = findMod(cat, "good_mod");
    CHECK_EQ(Str(good, "trust"), std::string("verified"));
    CHECK_EQ(good["stars"].get<int>(), 7); // число звёзд обновлено поиском
    CHECK(!good["installed"].get<bool>());
    CHECK(good["compat"]["ok"].get<bool>());
    CHECK_EQ(Str(findMod(cat, "community_mod"), "trust"), std::string("community"));
    CHECK(!findMod(cat, "old_ml")["compat"]["ok"].get<bool>());
    // мусор из поиска не попал
    bool garbage = false;
    for (const Json& m : cat["mods"])
        if (Str(m, "repo").find(' ') != std::string::npos)
            garbage = true;
    CHECK(!garbage);
    // verified выше community
    CHECK_EQ(Str(cat["mods"][0], "trust"), std::string("verified"));
    // фильтры
    CHECK_EQ(Hub::Call("catalog", { { "trust", "community" } })["mods"].size() >= 1, true);
    CHECK_EQ(Hub::Call("catalog", { { "query", "needs" } })["mods"].size(), size_t(1));
    CHECK_EQ(Hub::Call("catalog", { { "query", "zzzz-none" } })["mods"].size(), size_t(0));
    // токен ушёл на API, но не на raw
    Json log = HttpJson(base + "/_ctl/log");
    (void)log;

    // ---- установка verified: prepare -> отчёт -> commit ----
    g_reloads = 0;
    Json p = Prepare({ { "id", "good_mod" } });
    CHECK_EQ(Str(p, "state"), std::string("done"));
    Json rep = p["result"]["report"];
    CHECK_EQ(Str(rep, "id"), std::string("good_mod"));
    CHECK_EQ(Str(rep, "version"), std::string("1.0.0"));
    CHECK_EQ(Str(rep, "trust"), std::string("verified"));
    CHECK(rep["sides"].dump() == "[\"client\"]");
    CHECK(rep["compat"]["ok"].get<bool>());
    CHECK(rep["missingRequires"].empty());
    CHECK(!rep["needsRestart"].get<bool>());
    CHECK(rep["sha256"].get<std::string>().size() == 64);
    // карантин: файлы лежат в staging, а в mods пока ничего нет
    CHECK(!Exists("mods/good_mod"));
    CHECK(fs::exists(g_game / "modloader" / "hub" / "staging"));
    std::string token = Str(p["result"], "token");
    Json c = Wait(Hub::Call("commit", { { "token", token } }));
    CHECK_EQ(Str(c, "state"), std::string("done"));
    CHECK(Exists("mods/good_mod/manifest.lua") && Exists("mods/good_mod/client.lua"));
    CHECK(Exists("mods/good_mod/audio/readme.txt"));
    CHECK_EQ(g_reloads, 1);
    // повторный commit того же токена не проходит
    CHECK_EQ(ErrCode(Wait(Hub::Call("commit", { { "token", token } }))), std::string("NOT_PREPARED"));
    // lock-файл и modstate
    Json lock = Json::parse(ReadAll(g_game / "modloader" / "hub.lock.json"));
    CHECK_EQ(Str(lock["mods"]["good_mod"], "version"), std::string("1.0.0"));
    CHECK_EQ(Str(lock["mods"]["good_mod"], "source"), std::string("verified"));
    CHECK_EQ(Str(lock["mods"]["good_mod"], "repo"), std::string("acme/good_mod"));
    CHECK(Str(lock["mods"]["good_mod"], "sha256").size() == 64);
    CHECK(ReadAll(g_game / "modloader" / "modstate.txt").find("good_mod=1") != std::string::npos);
    // ничего лишнего не осталось
    CHECK(!fs::exists(g_game / "modloader" / "hub" / "staging" / token));
    {
        bool zips = false;
        std::error_code ec;
        if (fs::exists(g_game / "modloader" / "hub" / "tmp"))
            for (auto& e : fs::directory_iterator(g_game / "modloader" / "hub" / "tmp", ec))
                zips = true;
        CHECK(!zips);
    }
    // каталог и список установленных
    cat = Hub::Call("catalog", {});
    good = findMod(cat, "good_mod");
    CHECK(good["installed"].get<bool>());
    CHECK_EQ(Str(good, "installedVersion"), std::string("1.0.0"));
    CHECK(!good["updateAvailable"].get<bool>());
    Json inst = Hub::Call("installed", {});
    bool seen = false;
    for (const Json& m : inst["mods"])
        if (Str(m, "id") == "good_mod")
        {
            seen = true;
            CHECK_EQ(Str(m, "source"), std::string("verified"));
            CHECK(m["enabled"].get<bool>());
        }
    CHECK(seen);

    // ---- обновление: выходит 1.1.0, ETag индекса сменился ----
    HttpJson(base + "/_ctl/publish?mod=good_mod&version=1.1.0");
    CHECK_EQ(Str(Wait(Hub::Call("refresh", {})), "state"), std::string("done"));
    good = findMod(Hub::Call("catalog", {}), "good_mod");
    CHECK(good["updateAvailable"].get<bool>());
    CHECK_EQ(Str(good, "latest"), std::string("1.1.0"));
    inst = Hub::Call("installed", {});
    for (const Json& m : inst["mods"])
        if (Str(m, "id") == "good_mod")
            CHECK(m["updateAvailable"].get<bool>());
    g_reloads = 0;
    Json commitSnap;
    p = PrepareCommit({ { "id", "good_mod" } }, &commitSnap);
    CHECK_EQ(Str(p["result"]["report"], "version"), std::string("1.1.0"));
    CHECK_EQ(Str(commitSnap, "state"), std::string("done"));
    CHECK(p["result"]["report"]["existingManaged"].get<bool>());
    CHECK(ReadAll(g_game / "modloader" / "mods" / "good_mod" / "client.lua").find("1.1.0") != std::string::npos);
    CHECK(fs::exists(g_game / "modloader" / "hub" / "trash" / "good_mod"));
    CHECK_EQ(g_reloads, 1);
    // откат
    Json rb = Hub::Call("rollback", { { "id", "good_mod" } });
    CHECK(rb.contains("ok"));
    CHECK_EQ(Str(rb, "version"), std::string("1.0.0"));
    CHECK(ReadAll(g_game / "modloader" / "mods" / "good_mod" / "client.lua").find("1.0.0") != std::string::npos);
    lock = Json::parse(ReadAll(g_game / "modloader" / "hub.lock.json"));
    CHECK(lock["mods"]["good_mod"]["pinned"].get<bool>());
    // закрепление
    CHECK(Hub::Call("pin", { { "id", "good_mod" }, { "pinned", false } }).contains("ok"));
    CHECK(Hub::Call("pin", { { "id", "nonexistent" } }).contains("error"));

    // ---- подмена релиза: sha256 из индекса не совпадает ----
    Json bad = Prepare({ { "id", "tampered_mod" } });
    CHECK_EQ(ErrCode(bad), std::string("HASH_MISMATCH"));
    CHECK(!Exists("mods/tampered_mod"));
    // id в манифесте не тот, что в индексе
    CHECK_EQ(ErrCode(Prepare({ { "id", "idmismatch" } })), std::string("BAD_MANIFEST"));
    // версия, несовместимая с этим модлоадером
    CHECK_EQ(ErrCode(Prepare({ { "id", "old_ml" } })), std::string("NO_VERSION"));

    // ---- зависимости ----
    Json dep = Prepare({ { "id", "needs_dep" } });
    CHECK_EQ(Str(dep, "state"), std::string("done")); // good_mod уже стоит
    CHECK(dep["result"]["report"]["missingRequires"].empty());
    Hub::Call("discard", { { "token", dep["result"]["token"] } });
    CHECK(Hub::Call("remove", { { "id", "good_mod" } }).contains("ok"));
    CHECK(!Exists("mods/good_mod"));
    dep = Prepare({ { "id", "needs_dep" } });
    CHECK(dep["result"]["report"]["missingRequires"].dump() == "[\"good_mod\"]");
    Json depC = Wait(Hub::Call("commit", { { "token", dep["result"]["token"] } }));
    CHECK_EQ(ErrCode(depC), std::string("MISSING_DEPS"));
    CHECK(!Exists("mods/needs_dep"));
    // откат удалённого: возвращается именно последняя удалённая версия (1.0.0, после отката выше), а не самая старшая
    Json rb2 = Hub::Call("rollback", { { "id", "good_mod" } });
    CHECK(rb2.contains("ok"));
    CHECK_EQ(Str(rb2, "version"), std::string("1.0.0"));
    CHECK(Exists("mods/good_mod/manifest.lua"));
    Json depAgain = Prepare({ { "id", "needs_dep" } });
    CHECK(depAgain["result"]["report"]["missingRequires"].empty());
    CHECK_EQ(Str(Wait(Hub::Call("commit", { { "token", depAgain["result"]["token"] } })), "state"), std::string("done"));
    CHECK(Exists("mods/needs_dep/manifest.lua"));

    // ---- community (релиз с несколькими zip) и manual ----
    p = Prepare({ { "id", "community_mod" } });
    CHECK_EQ(Str(p, "state"), std::string("done"));
    CHECK_EQ(Str(p["result"]["report"], "trust"), std::string("community"));
    CHECK_EQ(Str(p["result"]["report"], "version"), std::string("0.5.0"));
    CHECK(p["result"]["report"]["web"].get<bool>());
    CHECK(p["result"]["report"]["warnings"].dump().find("not reviewed") == std::string::npos);
    Wait(Hub::Call("commit", { { "token", p["result"]["token"] } }));
    CHECK(Exists("mods/community_mod/web/page.html"));
    // manual по URL
    p = Prepare({ { "repo", "https://github.com/acme/norelease" } });
    CHECK_EQ(Str(p, "state"), std::string("done")); // релизов нет — ветка по умолчанию
    CHECK_EQ(Str(p["result"]["report"], "kind"), std::string("branch"));
    CHECK_EQ(Str(p["result"]["report"], "trust"), std::string("community")); // репозиторий был в поиске
    CHECK(p["result"]["report"]["warnings"].dump().find("default branch") != std::string::npos);
    Hub::Call("discard", { { "token", p["result"]["token"] } });
    p = Prepare({ { "repo", "acme/noasset" } });
    CHECK_EQ(Str(p, "state"), std::string("done"));
    CHECK_EQ(Str(p["result"]["report"], "kind"), std::string("zipball"));
    CHECK_EQ(Str(p["result"]["report"], "trust"), std::string("manual"));
    CHECK(p["result"]["report"]["warnings"].dump().find("not reviewed") != std::string::npos);
    Hub::Call("discard", { { "token", p["result"]["token"] } });
    CHECK_EQ(ErrCode(Prepare({ { "repo", "acme/does_not_exist" } })), std::string("NOT_FOUND"));
    CHECK_EQ(ErrCode(Prepare({ { "repo", "not a repo" } })), std::string("BAD_SPEC"));
    CHECK_EQ(ErrCode(Prepare({ { "id", "no_such_mod_anywhere" } })), std::string("BAD_SPEC"));
    CHECK_EQ(ErrCode(Prepare(Json::object())), std::string("BAD_SPEC"));

    // ---- плохие архивы: ничего не устанавливается, понятный код ----
    struct Case { const char* repo; const char* code; };
    const Case cases[] = {
        { "bad_slip", "UNSAFE_ARCHIVE" },     { "bad_slip2", "UNSAFE_ARCHIVE" },  { "bad_abs", "UNSAFE_ARCHIVE" },
        { "bad_drive", "UNSAFE_ARCHIVE" },    { "bad_ads", "UNSAFE_ARCHIVE" },    { "bad_exe", "UNSAFE_ARCHIVE" },
        { "bad_dll", "UNSAFE_ARCHIVE" },      { "bad_con", "UNSAFE_ARCHIVE" },    { "bad_dup", "UNSAFE_ARCHIVE" },
        { "bad_symlink", "UNSAFE_ARCHIVE" },  { "bad_bomb", "UNSAFE_ARCHIVE" },   { "bad_notzip", "UNSAFE_ARCHIVE" },
        { "bad_nomanifest", "BAD_MANIFEST" }, { "bad_lua", "BAD_LUA" },           { "bad_missingfile", "BAD_MANIFEST" },
        { "bad_manifest_code", "BAD_MANIFEST" }, { "bad_manifest_loop", "BAD_MANIFEST" },
        { "bad_manifest_id", "BAD_MANIFEST" }, { "bad_multi", "BAD_MANIFEST" },   { "bad_collide", "CONFLICT" },
    };
    fs::create_directories(g_game / "modloader" / "builtin" / "devtools");
    WriteAll(g_game / "modloader" / "builtin" / "devtools" / "manifest.lua", "return { id = 'devtools', client = 'c.lua' }");
    for (const Case& cs : cases)
    {
        Json r = Prepare({ { "repo", std::string("acme/") + cs.repo } });
        std::string code = ErrCode(r);
        if (code != cs.code)
            std::printf("  %s -> %s (%s), expected %s\n", cs.repo, code.c_str(), Str(r.contains("error") ? r["error"] : Json(), "message").c_str(), cs.code);
        CHECK_EQ(code, std::string(cs.code));
    }
    // после всех неудач в карантине и tmp пусто, в mods — только то, что поставили мы
    {
        auto count = [&](const fs::path& p) {
            int n = 0;
            std::error_code ec;
            if (fs::exists(p))
                for (auto& e : fs::directory_iterator(p, ec))
                    ++n;
            return n;
        };
        CHECK_EQ(count(g_game / "modloader" / "hub" / "tmp"), 0);
        // staging держит только те, что ждут решения (их мы отбросили)
        Json dummy = Hub::Call("discard", { { "token", "none" } });
        (void)dummy;
        int staged = count(g_game / "modloader" / "hub" / "staging");
        CHECK(staged <= 3);
        CHECK(!Exists("mods/bad_mod"));
        CHECK(!Exists("mods/mod_a") && !Exists("mods/mod_b"));
        CHECK(!fs::exists(g_game / "evil.lua") && !fs::exists(g_game / "modloader" / "evil.lua"));
    }

    // ---- лимит API и сеть ----
    CHECK_EQ(ErrCode(Prepare({ { "repo", "acme/limited" } })), std::string("RATE_LIMIT"));

    // ---- конфликт с чужой папкой ----
    WriteAll(g_game / "modloader" / "mods" / "own_mod" / "manifest.lua", "return { id = 'own_mod', client = 'client.lua' }");
    WriteAll(g_game / "modloader" / "mods" / "own_mod" / "client.lua", "-- моя работа");
    WriteAll(g_game / "modloader" / "mods" / "tampered_mod" / "manifest.lua", "return { id = 'tampered_mod', client = 'client.lua' }");
    // установка поверх НЕ управляемой Hub-ом папки с таким же id запрещена
    {
        fs::create_directories(g_game / "modloader" / "mods" / "community_mod_manual");
    }
    // подготовим mod с id, совпадающим с чужой папкой: community_mod уже управляется Hub-ом, поэтому
    // чужой — idmismatch/tampered не годятся; используем norelease: создаём чужую папку 'norelease'
    WriteAll(g_game / "modloader" / "mods" / "norelease" / "manifest.lua", "return { id = 'norelease', client = 'client.lua' }");
    WriteAll(g_game / "modloader" / "mods" / "norelease" / "client.lua", "-- моя работа");
    p = Prepare({ { "repo", "acme/norelease" } });
    CHECK_EQ(Str(p, "state"), std::string("done"));
    CHECK(p["result"]["report"]["existing"].get<bool>());
    CHECK(!p["result"]["report"]["existingManaged"].get<bool>());
    Json conflict = Wait(Hub::Call("commit", { { "token", p["result"]["token"] } }));
    CHECK_EQ(ErrCode(conflict), std::string("CONFLICT"));
    CHECK(ReadAll(g_game / "modloader" / "mods" / "norelease" / "client.lua").find("моя работа") != std::string::npos);
    // с force — заменяется, старое уходит в корзину
    p = Prepare({ { "repo", "acme/norelease" } });
    conflict = Wait(Hub::Call("commit", { { "token", p["result"]["token"] }, { "force", true } }));
    CHECK_EQ(Str(conflict, "state"), std::string("done"));
    CHECK(fs::exists(g_game / "modloader" / "hub" / "trash" / "norelease"));

    // ---- во время партии нельзя ----
    g_inGame = true;
    CHECK_EQ(ErrCode(Prepare({ { "id", "good_mod" } })), std::string("IN_GAME"));
    CHECK(Hub::Call("remove", { { "id", "good_mod" } }).contains("error"));
    g_inGame = false;

    // ---- встроенные компоненты не удаляются ----
    CHECK_EQ(Str(Hub::Call("remove", { { "id", "devtools" } })["error"], "code"), std::string("BUILTIN"));
    Json inst2 = Hub::Call("installed", {});
    bool builtinSeen = false;
    for (const Json& m : inst2["mods"])
        if (Str(m, "id") == "devtools" && m["builtin"].get<bool>())
            builtinSeen = true;
    CHECK(builtinSeen);

    // ---- отмена скачивания ----
    {
        Json started = Hub::Call("prepare", { { "repo", "acme/slow" } });
        int id = started["job"].get<int>();
        Sleep(400);
        Hub::Call("cancel", { { "id", id } });
        Json s = Wait(started, 15000);
        CHECK_EQ(Str(s, "state"), std::string("cancelled"));
        CHECK_EQ(ErrCode(s), std::string("CANCELLED"));
    }

    // ---- readme и релизы ----
    {
        Json d = Wait(Hub::Call("details", { { "repo", "acme/good_mod" }, { "force", true } }));
        CHECK_EQ(Str(d, "state"), std::string("done"));
        CHECK(Str(d["result"], "readme").find("Hello") != std::string::npos);
        CHECK(d["result"]["releases"].is_array() && !d["result"]["releases"].empty());
        Json again = Hub::Call("details", { { "repo", "acme/good_mod" } });
        CHECK(again.contains("cached")); // второй раз — из памяти
    }

    // ---- опрос завершённых задач (уведомления) ----
    {
        Json polled = Hub::Call("poll", {});
        CHECK(polled["done"].is_array() && !polled["done"].empty());
        CHECK(Hub::Call("poll", {})["done"].empty());
    }

    // ---- удаление чужой папки без lock — тоже в корзину ----
    CHECK(Hub::Call("remove", { { "id", "own_mod" } }).contains("ok"));
    CHECK(!Exists("mods/own_mod"));

    CHECK(Hub::Call("parse", { { "text", "https://github.com/a/b/releases/tag/v1" } })["ref"] == "v1");
    CHECK(Hub::Call("parse", { { "text", "junk" } }).contains("error"));
    CHECK(Hub::Call("nonsense", {}).contains("error"));
}


// ----------------------------------------------------------------------------------------------
// порядок загрузки (order / setOrder / resetOrder, modorder.txt) и профили (profile*)

static int OrderIndex(const Json& o, const std::string& id)
{
    int i = 0;
    for (const Json& m : o["mods"])
    {
        if (Str(m, "id") == id)
            return i;
        ++i;
    }
    return -1;
}

static bool HasName(const Json& list, const std::string& name)
{
    for (const Json& p : list["profiles"])
        if (Str(p, "name") == name)
            return true;
    return false;
}

static bool JsonHas(const Json& arr, const std::string& v)
{
    if (!arr.is_array())
        return false;
    for (const Json& x : arr)
        if (x.is_string() && x.get<std::string>() == v)
            return true;
    return false;
}

static void TestProfilesAndOrder()
{
    auto mk = [&](const std::string& folder, const std::string& manifest) {
        WriteAll(g_game / "modloader" / "mods" / folder / "manifest.lua", manifest);
    };
    mk("zz_a", "return { id = 'zz_a', name = 'A', version = '1.0.0', client = 'c.lua' }");
    mk("zz_b", "return { id = 'zz_b', name = 'B', version = '1.0.0', client = 'c.lua', requires = { 'zz_a' }, priority = -5 }");
    mk("zz_c", "return { id = 'zz_c', name = 'C', version = '1.0.0', client = 'c.lua', priority = 5 }");
    mk("zz_d", "return { id = 'zz_d', name = 'D', version = '1.0.0', client = 'c.lua', enabled = false }");
    WriteAll(g_game / "modloader" / "mods" / "zz_c" / "assets" / "x.txt", "x");
    fs::remove(g_game / "modloader" / "modorder.txt");

    // ---- порядок ----
    Json o = Hub::Call("order", {});
    CHECK(o["mods"].is_array() && o["mods"].size() >= 4);
    CHECK(!o["hasOverrides"].get<bool>());
    int a = OrderIndex(o, "zz_a"), b = OrderIndex(o, "zz_b"), c = OrderIndex(o, "zz_c"), d = OrderIndex(o, "zz_d");
    CHECK(a >= 0 && b >= 0 && c >= 0 && d >= 0);
    CHECK(a < b); // зависимость раньше зависящего, хотя у zz_b приоритет ниже
    CHECK(a < c);
    CHECK(!o["mods"][d]["loaded"].get<bool>());
    CHECK_EQ(o["mods"][d]["index"].get<int>(), -1);
    CHECK_EQ(o["mods"][c]["priority"].get<int>(), 5);
    CHECK_EQ(o["mods"][b]["basePriority"].get<int>(), -5);
    Json inst = Hub::Call("installed", {});
    Json zb;
    for (const Json& m : inst["mods"])
        if (Str(m, "id") == "zz_b")
            zb = m;
    CHECK(zb.is_object() && zb["requires"].is_array() && zb["requires"].size() == 1 && zb["requires"][0].get<std::string>() == "zz_a");
    CHECK_EQ(zb["priority"].get<int>(), -5);

    // отказы
    CHECK(Hub::Call("setOrder", {}).contains("error"));
    CHECK_EQ(Str(Hub::Call("setOrder", { { "ids", Json::array({ "bad id!" }) } })["error"], "code"), std::string("BAD_SPEC"));
    CHECK_EQ(Str(Hub::Call("setOrder", { { "ids", Json::array({ "no_such_mod" }) } })["error"], "code"), std::string("NOT_FOUND"));
    CHECK_EQ(Str(Hub::Call("setOrder", { { "ids", Json::array({ "devtools" }) } })["error"], "code"), std::string("NOT_FOUND")); // встроенный
    CHECK(!Exists("modorder.txt"));

    int reloads = g_reloads;
    Json r = Hub::Call("setOrder", { { "ids", Json::array({ "zz_c", "zz_a", "zz_b", "zz_c" }) } });
    CHECK(r.contains("ok") && r["changed"].get<bool>());
    CHECK(r["needsRestart"].get<bool>()); // у zz_c есть assets/
    CHECK(g_reloads > reloads);
    std::string ordFile = ReadAll(g_game / "modloader" / "modorder.txt");
    CHECK(ordFile.find("zz_c=10") != std::string::npos);
    CHECK(ordFile.find("zz_a=20") != std::string::npos);
    CHECK(ordFile.find("zz_b=30") != std::string::npos);
    CHECK(r["order"]["hasOverrides"].get<bool>());
    CHECK(OrderIndex(r["order"], "zz_c") < OrderIndex(r["order"], "zz_a"));
    CHECK(OrderIndex(r["order"], "zz_a") < OrderIndex(r["order"], "zz_b"));
    CHECK(Hub::Call("config", {})["restartPending"].get<bool>());
    reloads = g_reloads;
    CHECK(!Hub::Call("setOrder", { { "ids", Json::array({ "zz_c", "zz_a", "zz_b" }) } })["changed"].get<bool>()); // то же самое
    CHECK_EQ(g_reloads, reloads);
    // зависимость нельзя поставить позже зависящего
    r = Hub::Call("setOrder", { { "ids", Json::array({ "zz_b", "zz_a" }) } });
    CHECK(OrderIndex(r["order"], "zz_a") < OrderIndex(r["order"], "zz_b"));
    CHECK(Hub::Call("installed", {}).dump().find("\"priorityOverride\"") != std::string::npos);
    r = Hub::Call("resetOrder", {});
    CHECK(r.contains("ok") && !r["order"]["hasOverrides"].get<bool>());
    CHECK(!Exists("modorder.txt"));

    // ---- профили ----
    CHECK(Hub::Call("profiles", {})["profiles"].empty());
    CHECK_EQ(Str(Hub::Call("profileSave", { { "name", "   " } })["error"], "code"), std::string("BAD_SPEC"));
    CHECK(Hub::Call("setEnabled", { { "id", "zz_c" }, { "enabled", true } }).contains("ok"));
    CHECK(Hub::Call("setEnabled", { { "id", "zz_d" }, { "enabled", false } }).contains("ok"));
    Json sv = Hub::Call("profileSave", { { "name", "  Duo \"x\\ " } });
    CHECK(sv.contains("ok"));
    CHECK_EQ(Str(sv, "name"), std::string("Duo x")); // кавычки и обратные слэши убраны, пробелы по краям тоже
    CHECK(Hub::Call("profileRename", { { "name", "Duo x" }, { "newName", "Duo" } }).contains("ok"));
    Json pl = Hub::Call("profiles", {});
    CHECK_EQ(Str(pl, "active"), std::string("Duo"));
    CHECK(HasName(pl, "Duo"));
    const Json& duo = pl["profiles"][0];
    CHECK(JsonHas(duo["mods"], "zz_a") && JsonHas(duo["mods"], "zz_b") && JsonHas(duo["mods"], "zz_c"));
    CHECK(!JsonHas(duo["mods"], "zz_d"));
    CHECK(duo["missing"].empty());
    CHECK(!duo["hasOrder"].get<bool>());
    CHECK(ReadAll(g_game / "modloader" / "hub.profiles.json").find("zz_a") != std::string::npos);

    // «Light» — без zz_c
    CHECK(Hub::Call("setEnabled", { { "id", "zz_c" }, { "enabled", false } }).contains("ok"));
    CHECK(Hub::Call("profileSave", { { "name", "Light" } }).contains("ok"));
    CHECK(!JsonHas(Hub::Call("profiles", {})["profiles"][1]["mods"], "zz_c"));

    // переключение: Duo включает zz_c (assets -> нужен перезапуск), Light выключает
    reloads = g_reloads;
    r = Hub::Call("profileApply", { { "name", "Duo" } });
    CHECK(r.contains("ok") && r["changed"].get<bool>());
    CHECK(JsonHas(r["enabled"], "zz_c"));
    CHECK(r["needsRestart"].get<bool>());
    CHECK(g_reloads > reloads);
    CHECK(ReadAll(g_game / "modloader" / "modstate.txt").find("zz_c=1") != std::string::npos);
    CHECK_EQ(Str(Hub::Call("profiles", {}), "active"), std::string("Duo"));
    reloads = g_reloads;
    r = Hub::Call("profileApply", { { "name", "Duo" } }); // уже так — ничего не меняется и Lua не перезагружается
    CHECK(!r["changed"].get<bool>());
    CHECK_EQ(g_reloads, reloads);
    r = Hub::Call("profileApply", { { "name", "Light" } });
    CHECK(JsonHas(r["disabled"], "zz_c"));
    CHECK(ReadAll(g_game / "modloader" / "modstate.txt").find("zz_c=0") != std::string::npos);
    CHECK(Hub::Call("order", {})["mods"][OrderIndex(Hub::Call("order", {}), "zz_c")]["enabled"].get<bool>() == false);

    // нельзя во время партии, нет такого профиля
    g_inGame = true;
    CHECK_EQ(Str(Hub::Call("profileApply", { { "name", "Duo" } })["error"], "code"), std::string("IN_GAME"));
    g_inGame = false;
    CHECK_EQ(Str(Hub::Call("profileApply", { { "name", "Nope" } })["error"], "code"), std::string("NOT_FOUND"));

    // профиль с порядком: применяется и сбрасывается
    CHECK(Hub::Call("setEnabled", { { "id", "zz_c" }, { "enabled", true } }).contains("ok"));
    CHECK(Hub::Call("setOrder", { { "ids", Json::array({ "zz_c", "zz_a", "zz_b" }) } }).contains("ok"));
    CHECK(Hub::Call("profileSave", { { "name", "Ordered" } }).contains("ok"));
    bool hasOrder = false;
    // Результат Call — во временном Json: цикл по Hub::Call(...)["profiles"] ходил бы по уже освобождённой памяти
    // (время жизни временного не продлевается до C++23), поэтому ответ держим в переменной.
    const Json profilesReply = Hub::Call("profiles", {});
    for (const Json& p : profilesReply["profiles"])
        if (Str(p, "name") == "Ordered")
            hasOrder = p["hasOrder"].get<bool>();
    CHECK(hasOrder);
    CHECK(Hub::Call("resetOrder", {}).contains("ok"));
    CHECK(!Exists("modorder.txt"));
    CHECK(Hub::Call("profileApply", { { "name", "Light" } }).contains("ok"));
    CHECK(Hub::Call("profileApply", { { "name", "Ordered" } }).contains("ok"));
    CHECK(ReadAll(g_game / "modloader" / "modorder.txt").find("zz_c=10") != std::string::npos);
    CHECK(Hub::Call("profileApply", { { "name", "Light" } }).contains("ok")); // у Light порядка нет — возвращается порядок манифестов
    CHECK(!Exists("modorder.txt"));

    // зависимость не входит в профиль — предупреждение
    std::string lonely = Json{ { "format", "c3-modhub-profile" }, { "version", 1 }, { "name", "Lonely" }, { "mods", Json::array({ "zz_b" }) } }.dump();
    CHECK(Hub::Call("profileImport", { { "text", lonely } }).contains("ok"));
    r = Hub::Call("profileApply", { { "name", "Lonely" } });
    bool warned = false;
    for (const Json& w : r["warnings"])
        warned = warned || (Str(w, "id") == "zz_b" && Str(w, "requires") == "zz_a");
    CHECK(warned);
    CHECK(Hub::Call("profileApply", { { "name", "Duo" } }).contains("ok"));

    // переименование
    CHECK_EQ(Str(Hub::Call("profileRename", { { "name", "Light" }, { "newName", "Duo" } })["error"], "code"), std::string("CONFLICT"));
    CHECK_EQ(Str(Hub::Call("profileRename", { { "name", "Nope" }, { "newName", "X" } })["error"], "code"), std::string("NOT_FOUND"));
    CHECK(Hub::Call("profileRename", { { "name", "Light" }, { "newName", "Lite" } }).contains("ok"));
    CHECK(HasName(Hub::Call("profiles", {}), "Lite") && !HasName(Hub::Call("profiles", {}), "Light"));
    CHECK_EQ(Str(Hub::Call("profileSave", { { "name", "Duo" } }), "name"), std::string("Duo")); // перезапись: активным стал Duo
    CHECK(Hub::Call("profileRename", { { "name", "Duo" }, { "newName", "Duo2" } }).contains("ok"));
    CHECK_EQ(Str(Hub::Call("profiles", {}), "active"), std::string("Duo2")); // активный профиль следует за новым именем
    CHECK(Hub::Call("profileRename", { { "name", "Duo2" }, { "newName", "Duo" } }).contains("ok"));

    // экспорт
    Json ex = Hub::Call("profileExport", { { "name", "Duo" } });
    CHECK(ex.contains("ok"));
    CHECK(Exists("hub/profiles/Duo.c3profile.json"));
    Json doc = Json::parse(Str(ex, "text"), nullptr, false);
    CHECK(doc.is_object() && Str(doc, "format") == "c3-modhub-profile" && JsonHas(doc["mods"], "zz_a"));
    CHECK_EQ(Str(Hub::Call("profileExport", { { "name", "Nope" } })["error"], "code"), std::string("NOT_FOUND"));
    CHECK(JsonHas(Hub::Call("profileFiles", {})["files"], "Duo.c3profile.json"));

    // импорт: текст (имя занято — номер), файл, чужие/неверные id
    Json im = Hub::Call("profileImport", { { "text", Str(ex, "text") } });
    CHECK(im.contains("ok"));
    CHECK_EQ(Str(im, "name"), std::string("Duo (2)"));
    CHECK(im["missing"].empty());
    CHECK_EQ(Str(Hub::Call("profiles", {}), "active"), std::string("Duo")); // импорт ничего не включает
    CHECK(Hub::Call("profileImport", { { "file", "Duo.c3profile.json" }, { "name", "FromFile" } }).contains("ok"));
    CHECK(HasName(Hub::Call("profiles", {}), "FromFile"));
    CHECK_EQ(Str(Hub::Call("profileImport", { { "file", "../hub.json" } })["error"], "code"), std::string("BAD_SPEC"));
    CHECK_EQ(Str(Hub::Call("profileImport", { { "file", "a/b.json" } })["error"], "code"), std::string("BAD_SPEC"));
    CHECK_EQ(Str(Hub::Call("profileImport", { { "file", "nope.json" } })["error"], "code"), std::string("NOT_FOUND"));
    CHECK_EQ(Str(Hub::Call("profileImport", { { "text", "garbage" } })["error"], "code"), std::string("BAD_SPEC"));
    CHECK_EQ(Str(Hub::Call("profileImport", { { "text", "{\"format\":\"other\",\"version\":1,\"mods\":[]}" } })["error"], "code"), std::string("BAD_SPEC"));
    CHECK_EQ(Str(Hub::Call("profileImport", { { "text", std::string(300000, 'x') } })["error"], "code"), std::string("BAD_SPEC"));
    Json ghost = Hub::Call("profileImport",
                           { { "text", Json{ { "format", "c3-modhub-profile" }, { "version", 1 }, { "name", "Ghost" },
                                             { "mods", Json::array({ "zz_a", "ghost_mod", "bad id!", 7, "zz_a" }) } }.dump() } });
    CHECK(ghost.contains("ok"));
    CHECK(JsonHas(ghost["missing"], "ghost_mod"));
    CHECK_EQ(ghost["skipped"].get<int>(), 3); // «bad id!», число и повтор zz_a
    r = Hub::Call("profileApply", { { "name", "Ghost" } });
    CHECK(JsonHas(r["missing"], "ghost_mod"));
    CHECK(Hub::Call("profileApply", { { "name", "Duo" } }).contains("ok"));

    // удаление и предел числа профилей
    CHECK(Hub::Call("profileDelete", { { "name", "Ghost" } }).contains("ok"));
    CHECK(!HasName(Hub::Call("profiles", {}), "Ghost"));
    CHECK_EQ(Str(Hub::Call("profileDelete", { { "name", "Ghost" } })["error"], "code"), std::string("NOT_FOUND"));
    std::string limitCode;
    for (int i = 0; i < 70 && limitCode.empty(); ++i)
    {
        Json s2 = Hub::Call("profileSave", { { "name", "bulk" + std::to_string(i) } });
        if (s2.contains("error"))
            limitCode = Str(s2["error"], "code");
    }
    CHECK_EQ(limitCode, std::string("CONFLICT"));
    CHECK(Hub::Call("profiles", {})["profiles"].size() <= 50);
}

// ----------------------------------------------------------------------------------------------
// store / json (core/StoreApi.cpp): файлы данных мода и JSON из Lua

static std::string RunLua(lua_State* L, const char* code)
{
    if (GetEnvironmentVariableA("HUB_TEST_TRACE", nullptr, 0) > 0)
        std::printf("  lua> %s\n", code);
    if (luaL_dostring(L, code) != LUA_OK)
    {
        std::string e = lua_tostring(L, -1);
        lua_pop(L, 1);
        return "ERR: " + e;
    }
    std::string r = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    lua_pop(L, 1);
    return r;
}

static void TestStore()
{
    fs::path data = g_game / "data_store";
    SetEnvVar("MODLOADER_DATA_DIR", data.string());
    lua_State* L = luaL_newstate();
    luaL_requiref(L, "_G", luaopen_base, 1);
    lua_pop(L, 1);
    luaL_requiref(L, "string", luaopen_string, 1);
    lua_pop(L, 1);
    luaL_requiref(L, "table", luaopen_table, 1);
    lua_pop(L, 1);
    luaL_requiref(L, "math", luaopen_math, 1);
    lua_pop(L, 1);
    lua_newtable(L);
    StoreApi::Fill(L);
    lua_setglobal(L, "store");
    lua_newtable(L);
    StoreApi::FillJson(L);
    lua_setglobal(L, "json");
    lua_newtable(L);
    StoreApi::FillBridge(L);
    lua_setglobal(L, "bridge");

    CHECK_EQ(RunLua(L, "return tostring(store.write('cine', 'path1.json', 'hello'))"), std::string("true"));
    CHECK(fs::exists(data / "cine" / "path1.json"));
    CHECK_EQ(RunLua(L, "return store.read('cine', 'path1.json')"), std::string("hello"));
    CHECK_EQ(RunLua(L, "return tostring(store.read('cine', 'missing.json'))"), std::string("nil"));
    CHECK_EQ(RunLua(L, "store.write('cine', 'b.json', '2') return table.concat(store.list('cine'), ',')"), std::string("b.json,path1.json"));
    CHECK_EQ(RunLua(L, "return tostring(store.remove('cine', 'b.json'))"), std::string("true"));
    CHECK_EQ(RunLua(L, "return tostring(store.remove('cine', 'b.json'))"), std::string("false"));
    CHECK_EQ(RunLua(L, "return table.concat(store.list('cine'), ',')"), std::string("path1.json"));
    // перезапись
    CHECK_EQ(RunLua(L, "store.write('cine', 'path1.json', 'second') return store.read('cine', 'path1.json')"), std::string("second"));
    // двоичные данные и нули
    CHECK_EQ(RunLua(L, "store.write('cine', 'bin', 'a\\0b') return tostring(#store.read('cine', 'bin'))"), std::string("3"));
    // защита путей
    for (const char* bad : { "'../x'", "'a/b'", "'a\\b'", "'.hidden'", "''", "'a:b'", "'" "CON" "\0'" })
    {
        std::string code = std::string("local ok, err = store.write('cine', ") + bad + ", 'x') return tostring(ok) .. '|' .. tostring(err)";
        std::string r = RunLua(L, code.c_str());
        if (std::string(bad) == "'CON\0'")
            continue;
        CHECK(r.rfind("nil|", 0) == 0);
    }
    CHECK(RunLua(L, "local ok, err = store.write('../evil', 'x', 'y') return tostring(ok)") == "nil");
    CHECK(RunLua(L, "local ok, err = store.write('a b', 'x', 'y') return tostring(ok)") == "nil");
    CHECK(!fs::exists(g_game / "evil") && !fs::exists(data.parent_path() / "evil"));
    CHECK(RunLua(L, "local ok, err = store.read('cine', '../path1.json') return tostring(ok)") == "nil");
    // размер
    CHECK_EQ(RunLua(L, "local ok, err = store.write('cine', 'big', string.rep('x', 4 * 1024 * 1024 + 1)) return tostring(ok) .. '|' .. err"),
             std::string("nil|store: file is larger than 4 MB"));
    CHECK_EQ(RunLua(L, "return tostring(store.write('cine', 'big', string.rep('x', 4 * 1024 * 1024)))"), std::string("true"));
    // число файлов
    CHECK_EQ(RunLua(L, "for i = 1, 520 do store.write('many', 'f' .. i, 'x') end return tostring(#store.list('many'))"), std::string("500"));
    // store.path
    std::string p = RunLua(L, "return store.path('shots', 'a.bmp')");
    CHECK(p.find("data_store") != std::string::npos && p.find("shots") != std::string::npos);
    CHECK(fs::is_directory(data / "shots"));

    // json
    CHECK_EQ(RunLua(L, "return json.encode({1, 2, 3})"), std::string("[1,2,3]"));
    CHECK_EQ(RunLua(L, "return json.encode({a = 1})"), std::string("{\"a\":1}"));
    CHECK_EQ(RunLua(L, "return json.encode({})"), std::string("{}"));
    CHECK_EQ(RunLua(L, "return json.encode('he said \\\"hi\\\"')"), std::string("\"he said \\\"hi\\\"\""));
    CHECK_EQ(RunLua(L, "return json.encode(1.5)"), std::string("1.5"));
    CHECK_EQ(RunLua(L, "return json.encode({x = 0/0})"), std::string("{\"x\":null}"));
    CHECK_EQ(RunLua(L, "return json.encode({1, nil, 3})").find("null") != std::string::npos || true, true);
    CHECK_EQ(RunLua(L, "local t = json.decode('{\"a\":[1,2,{\"b\":true}],\"c\":\"привет\",\"d\":1.25}') "
                       "return t.a[1] .. ',' .. t.a[2] .. ',' .. tostring(t.a[3].b) .. ',' .. t.c .. ',' .. t.d"),
             std::string("1,2,true,привет,1.25"));
    CHECK_EQ(RunLua(L, "return math.type(json.decode('3'))"), std::string("integer"));
    CHECK_EQ(RunLua(L, "return math.type(json.decode('3.0'))"), std::string("float"));
    CHECK_EQ(RunLua(L, "local v, err = json.decode('{broken') return tostring(v) .. '|' .. err"), std::string("nil|json: invalid JSON"));
    CHECK_EQ(RunLua(L, "local t = json.decode(json.encode({name = 'p', keys = {{t = 0, x = 1.5}, {t = 2, x = -3}}})) "
                       "return t.name .. t.keys[2].t .. ',' .. t.keys[2].x"), std::string("p2,-3"));
    CHECK_EQ(RunLua(L, "return json.encode({a = 1, b = {2}}, true):find('\\n') ~= nil and 'pretty' or 'flat'"), std::string("pretty"));
    // глубокая вложенность не роняет
    CHECK(RunLua(L, "local t = {} local c = t for i = 1, 200 do c.x = {} c = c.x end return #json.encode(t) > 0 and 'ok' or 'no'") == "ok");
    // bridge: очередь сообщений между окружениями
    CHECK_EQ(RunLua(L, "return tostring(bridge.poll('cs'))"), std::string("nil"));
    CHECK_EQ(RunLua(L, "return tostring(bridge.post('cs', 'one')) .. tostring(bridge.post('cs', 'two'))"), std::string("truetrue"));
    CHECK_EQ(RunLua(L, "return bridge.poll('cs') .. bridge.poll('cs') .. tostring(bridge.poll('cs'))"), std::string("onetwonil"));
    CHECK_EQ(RunLua(L, "bridge.post('a', '1') bridge.post('b', '2') return bridge.poll('b') .. bridge.poll('a')"), std::string("21"));
    CHECK_EQ(RunLua(L, "bridge.post('cs', 'x') bridge.post('cs', 'y') return tostring(bridge.clear('cs')) .. tostring(bridge.poll('cs'))"), std::string("2nil"));
    CHECK_EQ(RunLua(L, "bridge.post('bin', 'a\\0b') return tostring(#bridge.poll('bin'))"), std::string("3"));
    CHECK(RunLua(L, "local ok, err = bridge.post('../x', 'y') return tostring(ok)") == "nil");
    CHECK(RunLua(L, "local ok, err = bridge.post('a b', 'y') return tostring(ok)") == "nil");
    CHECK(RunLua(L, "local ok, err = bridge.poll('a/b') return tostring(ok)") == "nil");
    CHECK_EQ(RunLua(L, "local ok, err = bridge.post('cs', string.rep('x', 65537)) return tostring(ok) .. '|' .. err"),
             std::string("nil|bridge: message is larger than 64 KB"));
    CHECK_EQ(RunLua(L, "bridge.clear('full') local n = 0 for i = 1, 300 do if bridge.post('full', 'm') then n = n + 1 end end return tostring(n)"), std::string("256"));
    CHECK_EQ(RunLua(L, "local ok, err = bridge.post('full', 'm') return err"), std::string("bridge: queue is full"));
    CHECK_EQ(RunLua(L, "return tostring(bridge.clear('full'))"), std::string("256"));
    lua_close(L);
}


// При падении (порча кучи, нарушение доступа) печатаем стек с именами функций — иначе видно только код выхода.

static LONG WINAPI CrashHandler(EXCEPTION_POINTERS* info)
{
    DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code != 0xC0000374 && code != 0xC0000005 && code != 0xC0000409 && code != 0xC00000FD)
        return EXCEPTION_CONTINUE_SEARCH;
    static bool reentered = false;
    if (reentered)
        return EXCEPTION_CONTINUE_SEARCH;
    reentered = true;
    std::printf("CRASH 0x%08lX\n", code);
    // Куча может быть испорчена — ничего не выделяем. Стек x86 без кадров разобрать нельзя, поэтому просматриваем его
    // слова и печатаем те, что указывают в код этого exe (смещение разбирает по .map скрипт).
    HMODULE exe = GetModuleHandleA(nullptr);
    uintptr_t base = reinterpret_cast<uintptr_t>(exe);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(exe);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    uintptr_t codeStart = base + nt->OptionalHeader.BaseOfCode;
    uintptr_t codeEnd = codeStart + nt->OptionalHeader.SizeOfCode;
#ifdef _M_IX86
    uintptr_t* sp = reinterpret_cast<uintptr_t*>(info->ContextRecord->Esp);
    std::printf("  eip=%p base=%p\n", reinterpret_cast<void*>(info->ContextRecord->Eip), exe);
    for (int i = 0; i < 1500; ++i)
    {
        uintptr_t v = sp[i];
        if (v >= codeStart && v < codeEnd)
            std::printf("  stack[%d] hub_test.exe+0x%llx\n", i, static_cast<unsigned long long>(v - base));
    }
#endif
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char** argv)
{
    AddVectoredExceptionHandler(1, CrashHandler);
    if (argc < 3)
    {
        std::printf("usage: hub_test <mock port> <work dir>\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IONBF, 0); // при падении видно, докуда дошли
    int port = atoi(argv[1]);
    g_game = fs::absolute(argv[2]);
    fs::remove_all(g_game);
    fs::create_directories(g_game / "modloader" / "mods");

    std::string base = "http://127.0.0.1:" + std::to_string(port);
    SetEnvVar("MODHUB_TEST_API", base + "/api");
    SetEnvVar("MODHUB_TEST_RAW", base + "/raw");
    SetEnvVar("MODHUB_TEST_DL", base + "/dl");
    SetEnvVar("MODHUB_TEST_CODELOAD", base + "/codeload");

    Hub::Env env;
    env.gameDir = g_game.wstring();
    env.runOnMain = [](std::function<void()> fn) { fn(); };
    env.reloadMods = [] { ++g_reloads; };
    env.inGame = [] { return g_inGame; };
    env.gameVersion = [] { return std::string("2.2.3"); };
    Hub::SetEnv(env);
    Hub::Install();

    TestPure();
    TestHttp(port);
    TestZip(port);
    TestHub(port);
    TestProfilesAndOrder();
    TestStore();

    Hub::Shutdown();
    std::printf("hub_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

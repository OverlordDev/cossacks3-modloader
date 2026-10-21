#include <windows.h>
#include <filesystem>
#include <string>
#include <set>
#include <mutex>
#include <cstdio>
namespace fs = std::filesystem;
namespace Console { static bool g_dev = false; bool Dev() { return g_dev; } }
#define LOG_WARN(...) do { std::printf("[WARN] "); std::printf(__VA_ARGS__); std::printf("\n"); } while (0)
static fs::path ModloaderDir() { return fs::path("C:/game/modloader"); }
#include "guard_extract.inc"
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
int main()
{
    CHECK(TrustOf("https://evil.example/x.html") == Trust::Remote);
    CHECK(TrustOf("http://localhost/x") == Trust::Remote);
    CHECK(TrustOf("file:///C:/game/modloader/mods/a/web/p.html") == Trust::Mod);
    CHECK(TrustOf("file:///C:/game/modloader/builtin/devtools/web/devtools.html") == Trust::Builtin);
    CHECK(TrustOf("file:///c:/GAME/ModLoader/Builtin/devtools/web/devtools.html?x=1#y") == Trust::Builtin); // регистр, query
    CHECK(TrustOf("file:///C:/game/modloader/web/test.html") == Trust::Builtin);
    CHECK(TrustOf("file:///C:/game/modloader/builtin/../mods/evil/web/p.html") == Trust::Mod); // ../ раскрывается до проверки      // подъём через ..
    CHECK(TrustOf("file:///C:/game/modloader/builtin%2F..%2Fmods/x.html") != Trust::Remote);
    CHECK(TrustOf("file:///C:/game/modloader/builtin_evil/web/p.html") == Trust::Remote);              // общий префикс имени
    CHECK(TrustOf("file:///C:/game/modloader/mods/a/web/..%5C..%5C..%5Cbuiltin%5Cdevtools%5Cweb%5Cd.html") == Trust::Builtin); // это и есть builtin по факту пути
    CHECK(TrustOf("file:///C:/Users/x/Downloads/evil.html") == Trust::Remote);     // чужая папка на диске
    CHECK(TrustOf("file:///C:/game/modloader/mods_evil/a/p.html") == Trust::Remote); // общий префикс имени
    CHECK(TrustOf("file:///C:/game/modloader/p.html") == Trust::Remote);
    CHECK(TrustOf("about:blank") == Trust::Remote);
    // ApiAllowed
    CHECK(!ApiAllowed("saves.delete", Trust::Mod));       // стирает файлы игрока - не страницам модов
    CHECK(!ApiAllowed("saves.delete", Trust::Remote));
    CHECK(ApiAllowed("saves.delete", Trust::Builtin));
    CHECK(ApiAllowed("saves.load", Trust::Mod));
    CHECK(ApiAllowed("saves.list", Trust::Mod));
    CHECK(ApiAllowed("camera.moveTo", Trust::Mod));
    CHECK(ApiAllowed("bridge.post", Trust::Mod));
    CHECK(!ApiAllowed("game.exec", Trust::Mod));
    CHECK(!ApiAllowed("native.GameObjectDestroy", Trust::Mod));
    CHECK(!ApiAllowed("mem.u32", Trust::Mod));
    CHECK(!ApiAllowed("state.set", Trust::Mod));
    CHECK(!ApiAllowed("buildings.produce", Trust::Mod));
    CHECK(!ApiAllowed("hub.install", Trust::Mod));
    CHECK(!ApiAllowed("saves.list", Trust::Remote));
    CHECK(ApiAllowed("hub.install", Trust::Builtin));
    CHECK(!ApiAllowed("game.exec", Trust::Builtin));          // без dev.txt и встроенным нельзя
    Console::g_dev = true;
    CHECK(ApiAllowed("game.exec", Trust::Builtin));           // инспектор в режиме разработчика
    CHECK(!ApiAllowed("game.exec", Trust::Mod));              // а моду и в dev нельзя
    CHECK(!ApiAllowed("game.exec", Trust::Remote));
    // Хитрые имена
    for (const char* bad : { "", ".", "a..b", "a.", ".a", "saves.list ", "saves.list;os.exit()", "saves['list']", "saves.list()", "1a.b", "a b", "saves\n.list", "a.b-c" })
    {
        CHECK(!IsApiName(bad));
        CHECK(!ApiAllowed(bad, Trust::Mod));
        CHECK(!ApiAllowed(bad, Trust::Builtin));
    }
    CHECK(!ApiAllowed(std::string(200, 'a'), Trust::Builtin));
    CHECK(IsApiName("saves.replays.list"));
    CHECK(IsApiName("a_b.C9"));
    std::printf(fails ? "FAILED: %d\n" : "all ok\n", fails);
    return fails != 0;
}

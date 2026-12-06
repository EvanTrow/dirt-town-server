// Unit tests for the shared code. Run: build/dt_tests.exe (exit code 0 = all passed).
#include <winsock2.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../client/serverlist.h"
#include "../common/aob.h"
#include "../common/filehash.h"
#include "../common/modstate.h"
#include "../common/sidechannel.h"
#include "../common/steamid_codec.h"
#include "../common/toml_lite.h"

static int g_failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

static void TestCodec() {
    dt::Endpoint ep{(203u << 24) | (0u << 16) | (113u << 8) | 10u, 27015};
    auto id = dt::EncodeId(dt::IdKind::Server, ep);
    // The game's join box takes exactly 17 decimal digits (RE ledger Q3).
    CHECK(std::to_string(id).size() == 17);
    CHECK(dt::DecodeId(id, dt::IdKind::Server) == ep);
    CHECK(!dt::DecodeId(id, dt::IdKind::AddressOnlyPeer));
    // Highest and lowest encodable values stay 17 digits.
    CHECK(std::to_string(dt::EncodeId(dt::IdKind::AddressOnlyPeer, {0xFFFFFFFFu, 0xFFFF})).size() == 17);
    CHECK(std::to_string(dt::EncodeId(dt::IdKind::Server, {1, 1})).size() == 17);
    // A real individual SteamID is never taken for a server.
    CHECK(!dt::IsServerId(76561198000000000ull));
    CHECK(dt::FormatEndpoint(ep) == "203.0.113.10:27015");
    CHECK(dt::ParseEndpoint("203.0.113.10", 27015) == ep);
    CHECK(dt::ParseEndpoint("203.0.113.10:27015", 1) == ep);
    CHECK(!dt::ParseEndpoint("203.0.113.300", 1));
    CHECK(!dt::ParseEndpoint("not an ip", 1));
    CHECK(dt::ParseServerRef(std::to_string(id), 1) == ep);
    CHECK(!dt::ParseServerRef("76561198000000000", 1));
}

static void TestSideChannel() {
    dt::sc::Frame f{dt::sc::Type::Hello, {"Player One", "0.1.0", ""}};
    auto bytes = dt::sc::Encode(f);
    CHECK(dt::sc::IsFrame(bytes.data(), bytes.size()));
    auto back = dt::sc::Decode(bytes.data(), bytes.size());
    CHECK(back && back->type == dt::sc::Type::Hello && back->fields == f.fields);
    bytes.pop_back();  // a truncated length prefix is rejected
    CHECK(!dt::sc::Decode(bytes.data(), bytes.size()));
    const char game[] = "\x78\x9c\x01\x02\x03\x04\x05\x06\x07";  // a deflate header
    CHECK(!dt::sc::IsFrame(game, sizeof game));
}

static void TestToml() {
    std::string err;
    auto doc = dt::toml::Parse(R"(
# comment
top = 1
[server]
name = "Dirt \"Town\""   # trailing comment
port = 27_015
ratio = 0.5
on = true
path = 'C:\games'
[autohost]
steps = [
  "key:RETURN",  # first
  "wait:500",
]
[[server_list]]
address = "a:1"
[[server_list]]
address = "b:2"
)", &err);
    CHECK(doc.has_value());
    if (!doc) {
        std::printf("  toml error: %s\n", err.c_str());
        return;
    }
    CHECK(doc->root.GetInt("top") == 1);
    const auto& s = doc->Get("server");
    CHECK(s.GetString("name") == "Dirt \"Town\"");
    CHECK(s.GetInt("port") == 27015);
    CHECK(s.GetFloat("ratio") == 0.5);
    CHECK(s.GetBool("on"));
    CHECK(s.GetString("path") == "C:\\games");
    auto steps = doc->Get("autohost").GetStrings("steps");
    CHECK(steps.size() == 2 && steps[0] == "key:RETURN" && steps[1] == "wait:500");
    CHECK(doc->arrays["server_list"].size() == 2);
    CHECK(doc->arrays["server_list"][1].GetString("address") == "b:2");
    auto bom = dt::toml::Parse("\xEF\xBB\xBFkey = 2\n", &err);
    CHECK(bom && bom->root.GetInt("key") == 2);
    CHECK(!dt::toml::Parse("a = \"unterminated\n", &err));
    CHECK(err.find("line 1") == 0);
}

static void TestAob() {
    auto p = dt::aob::ParsePattern("48 8D ?? 24 ? 03");
    CHECK(p && p->bytes.size() == 6 && !p->mask[2] && !p->mask[4] && p->mask[5]);
    CHECK(!dt::aob::ParsePattern("?? 48"));
    CHECK(!dt::aob::ParsePattern("4G"));
    unsigned char buf[] = {0x00, 0x48, 0x8D, 0x11, 0x24, 0x99, 0x03, 0x48, 0x8D, 0x22, 0x24, 0x00, 0x03};
    auto hits = dt::aob::FindAll({buf, sizeof buf}, *p);
    CHECK(hits.size() == 2 && hits[0] == buf + 1 && hits[1] == buf + 7);
}

static void TestFileHash() {
    // A file hashed in 1 MB reads equals the same bytes hashed at once, odd sizes included.
    std::vector<unsigned char> bytes((1 << 20) * 2 + 13);
    for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<unsigned char>(i * 131 + (i >> 9));
    char tmp[MAX_PATH], path[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    GetTempFileNameA(tmp, "dth", 0, path);
    if (std::FILE* f = std::fopen(path, "wb")) {
        std::fwrite(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
    }
    auto h = dt::HashFile(path);
    CHECK(h && *h == dt::HashBytes(bytes.data(), bytes.size()));
    bytes[bytes.size() / 2] ^= 1;  // one bit differs
    CHECK(h && *h != dt::HashBytes(bytes.data(), bytes.size()));
    CHECK(dt::HashBytes("ab", 2) != dt::HashBytes("ab\0", 3));  // the length counts
    CHECK(dt::HashHex(0x1234).size() == 16 && dt::HashHex(0x1234) == "0000000000001234");
    DeleteFileA(path);
    CHECK(!dt::HashFile(path));
}

static void TestModState() {
    // As the Dirt Town Mod Manager writes it (json.dump, indent=2, ASCII only).
    std::string state = R"({
  "order": [
    "enabled",
    "Big Tires",
    "W900 \u00c9dition"
  ],
  "enabled": [
    "Big Tires",
    "W900 \u00c9dition",
    "Emoji \ud83d\ude9c"
  ]
})";
    auto mods = dt::ParseEnabledMods(state);
    CHECK(mods.has_value());
    CHECK(mods && mods->size() == 3);
    CHECK(mods && (*mods)[0] == "Big Tires");
    CHECK(mods && (*mods)[1] == "W900 \xC3\x89" "dition");
    CHECK(mods && (*mods)[2] == "Emoji \xF0\x9F\x9A\x9C");
    auto none = dt::ParseEnabledMods(R"({"order": [], "enabled": []})");
    CHECK(none && none->empty());
    CHECK(!dt::ParseEnabledMods(R"({"order": ["a"]})"));      // no list
    CHECK(!dt::ParseEnabledMods(R"({"enabled": ["a", 3]})"));  // not names
    CHECK(!dt::ParseEnabledMods("not json"));
    CHECK(dt::ParseEnabledMods(R"({"x": {"y": [1, true, null, -2.5e3]}, "enabled": ["a"]})")->size() == 1);

    std::vector<std::string> list{"alpha", "beta", "gamma"};
    std::size_t fit = 0;
    CHECK(dt::JoinMods(list, 100, &fit) == "alpha|beta|gamma" && fit == 3);
    CHECK(dt::JoinMods(list, 12, &fit) == "alpha|beta" && fit == 2);  // whole names only
    CHECK(dt::JoinMods(list, 3, &fit).empty() && fit == 0);
    CHECK(dt::SplitMods("alpha|beta|gamma") == list);
    CHECK(dt::SplitMods("").empty());
    CHECK(dt::ModStatePath(R"(C:\game\)") == R"(C:\game\_ModCache\mod_manager_state.json)");
}

static void TestServerList() {
    using namespace dt::client;
    std::string json = R"({"name":"Dirt \"Town\" 1","site":"flower_hill","players":2,"cap":4,"hosting":true,"data":"00ff"})";
    CHECK(JsonField(json, "name") == "Dirt \"Town\" 1");
    CHECK(JsonField(json, "players") == "2");
    CHECK(JsonField(json, "hosting") == "true");
    CHECK(JsonField(json, "data") == "00ff");
    CHECK(JsonField(json, "missing").empty());
    std::string withMods = R"({"data":"00ff","mods":"Big Tires|W900","modcount":2})";
    CHECK(dt::SplitMods(JsonField(withMods, "mods")) == (std::vector<std::string>{"Big Tires", "W900"}));
    CHECK(JsonField(withMods, "modcount") == "2");

    dt::Endpoint ep{(203u << 24) | (0u << 16) | (113u << 8) | 10u, 27015};
    CHECK(ResolveAddress("203.0.113.10:27015") == ep);
    CHECK(ResolveAddress(" 203.0.113.10 ") == ep);  // default port
    CHECK(ResolveAddress(std::to_string(dt::EncodeId(dt::IdKind::Server, ep))) == ep);
    CHECK(!ResolveAddress(""));
    CHECK(!ResolveAddress("203.0.113.10:99999"));

    char tmp[MAX_PATH], path[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    GetTempFileNameA(tmp, "dts", 0, path);
    std::vector<ServerEntry> list(2);
    list[0].label = R"(Quote " and \ back)";
    list[0].address = "203.0.113.10:27015";
    list[1].address = "example.com:27025";
    list[1].infoPort = 27030;
    CHECK(SaveServers(path, list));
    auto back = LoadServers(path);
    CHECK(back.size() == 2);
    if (back.size() == 2) {
        CHECK(back[0].label == list[0].label && back[0].address == list[0].address && back[0].infoPort == 0);
        CHECK(back[1].label.empty() && back[1].address == list[1].address && back[1].infoPort == 27030);
    }
    DeleteFileA(path);
}

int main(int argc, char** argv) {
    TestFileHash();
    TestServerList();
    TestModState();
    TestCodec();
    TestSideChannel();
    TestToml();
    TestAob();
    // Any arguments are config files that must parse (the shipped examples).
    for (int i = 1; i < argc; ++i) {
        std::string err;
        bool ok = dt::toml::ParseFile(argv[i], &err).has_value();
        if (!ok) std::printf("  %s: %s\n", argv[i], err.c_str());
        CHECK(ok);
    }
    if (g_failures) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}

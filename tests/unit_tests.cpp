// Unit tests for the shared code. Run: build/dt_tests.exe (exit code 0 = all passed).
#include <winsock2.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../client/serverlist.h"
#include "../common/aob.h"
#include "../common/asphalt_patch.h"
#include "../common/sidechannel.h"
#include "../common/steamid_codec.h"
#include "../common/toml_lite.h"
#include "../common/version.h"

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

static void TestVersion() {
    CHECK(dt::CompareVersions("0.5.0", "0.5.0") == 0);
    CHECK(dt::CompareVersions("0.4.0", "0.5.0") < 0);
    CHECK(dt::CompareVersions("0.10.0", "0.9.0") > 0);
    CHECK(dt::CompareVersions("1.0", "1.0.0") == 0);
    CHECK(dt::CompareVersions("0.5.1", "0.5") > 0);
    CHECK(dt::CompareVersions("", "0.5.0") < 0);
    CHECK(dt::CompareVersions("x", "0.0.1") < 0);  // ends, though not a version
    // A welcome with the crew field still decodes, as dtclient 0.4.0 reads it: fields by index.
    dt::sc::Frame w{dt::sc::Type::Welcome, {"Server", "motd", "1"}};
    auto bytes = dt::sc::Encode(w);
    auto back = dt::sc::Decode(bytes.data(), bytes.size());
    CHECK(back && back->fields.size() == 3 && back->fields[1] == "motd");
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

static void TestServerList() {
    using namespace dt::client;
    std::string json = R"({"name":"Dirt \"Town\" 1","site":"flower_hill","players":2,"cap":4,"hosting":true})";
    CHECK(JsonField(json, "name") == "Dirt \"Town\" 1");
    CHECK(JsonField(json, "players") == "2");
    CHECK(JsonField(json, "hosting") == "true");
    CHECK(JsonField(json, "missing").empty());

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

void TestAsphaltPatch() {
    const char* sampleMat =
        "[[material]]\nname = \"gravel\"\nbulk_density = 1600\nswell = 0.15\n\n"
        "[[material]]\nname = \"asphalt\"\nhard = true\n\n"
        "[[material]]\nname = \"concrete\"\n";
    auto pMat = dt::asphalt::PatchTomlText("materials/materials.toml", sampleMat);
    CHECK(pMat.has_value());
    if (pMat) {
        CHECK(pMat->find("repose_deg = 28.0") != std::string::npos);
        CHECK(pMat->find("grain_cohesion = 0.0") != std::string::npos);
        CHECK(pMat->find("hard = true") == std::string::npos);
        CHECK(pMat->find("name = \"concrete\"") != std::string::npos);
        CHECK(pMat->find("bulk_density = 950") != std::string::npos);
        CHECK(pMat->find("bulk_density = 1600") == std::string::npos);
        CHECK(pMat->find("swell = 0.55") != std::string::npos);
        CHECK(pMat->find("swell = 0.15") == std::string::npos);
    }
    const char* sampleScr = "overs_s = 6\ndraw_lps = 120\n[screen.split.moraine]\novers = \"gravel\"\n";
    auto pScr = dt::asphalt::PatchTomlText("machines/screener.toml", sampleScr);
    CHECK(pScr.has_value());
    if (pScr) {
        CHECK(pScr->find("[screen.split.gravel]") != std::string::npos);
        CHECK(pScr->find("[screen.split.roadmix]") == std::string::npos);
        CHECK(pScr->find("[screen.split.moraine]") != std::string::npos);
        CHECK(pScr->find("_unused_moraine") == std::string::npos);
        CHECK(pScr->find("draw_lps = 360") != std::string::npos);
    }
    CHECK(!dt::asphalt::PatchTomlText("other/file.toml", sampleMat).has_value());
}

void TestIpv4Cidr() {
    auto c24 = dt::ParseIpv4Cidr("203.0.113.55/24");
    CHECK(c24.has_value());
    if (c24) {
        CHECK(c24->Contains((203u << 24) | (0u << 16) | (113u << 8) | 0u));
        CHECK(c24->Contains((203u << 24) | (0u << 16) | (113u << 8) | 255u));
        CHECK(!c24->Contains((203u << 24) | (0u << 16) | (114u << 8) | 1u));
    }
    auto c32 = dt::ParseIpv4Cidr("10.0.0.1/32");
    CHECK(c32.has_value());
    if (c32) {
        CHECK(c32->Contains((10u << 24) | 1u));
        CHECK(!c32->Contains((10u << 24) | 2u));
    }
    auto c0 = dt::ParseIpv4Cidr("0.0.0.0/0");
    CHECK(c0.has_value());
    if (c0) {
        CHECK(c0->mask == 0u);
        CHECK(c0->Contains((192u << 24) | (168u << 16) | (1u << 8) | 1u));
    }
    // Malformed CIDRs must be rejected strictly
    CHECK(!dt::ParseIpv4Cidr("203.0.113.0").has_value());
    CHECK(!dt::ParseIpv4Cidr("203.0.113.0/33").has_value());
    CHECK(!dt::ParseIpv4Cidr("203.0.113.0/-1").has_value());
    CHECK(!dt::ParseIpv4Cidr("203.0.113.0/+24").has_value());
    CHECK(!dt::ParseIpv4Cidr("203.0.113.0/24junk").has_value());
    CHECK(!dt::ParseIpv4Cidr("203.0.113.0junk/24").has_value());
    CHECK(!dt::ParseIpv4Cidr("203.0.113.0:27015/24").has_value());
    CHECK(!dt::ParseIpv4Cidr("999.0.0.1/24").has_value());
    CHECK(!dt::ParseIpv4Cidr("/24").has_value());
    CHECK(!dt::ParseIpv4Cidr("10.0.0.1/").has_value());
}

int main(int argc, char** argv) {
    TestServerList();
    TestCodec();
    TestIpv4Cidr();
    TestSideChannel();
    TestVersion();
    TestToml();
    TestAob();
    TestAsphaltPatch();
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

// The one version of dtserver (the shim) and dtclient (the mod). They are released together, and a
// server lets in only a client of its own version: it turns any other away with a reason that
// says which version to get (server/net.cpp), and the in-game browser says so before joining.
#pragma once
#include <cstdlib>
#include <string>

namespace dt {

constexpr const char* kVersion = "0.5.0";

// Compares dotted versions number by number ("0.10.0" is after "0.9.0"): < 0, 0 or > 0.
inline int CompareVersions(const std::string& a, const std::string& b) {
    const char* p = a.c_str();
    const char* q = b.c_str();
    while (*p || *q) {  // a missing number counts as 0; each pass moves past one number and its dot
        char* pe;
        char* qe;
        long x = std::strtol(p, &pe, 10), y = std::strtol(q, &qe, 10);
        if (x != y) return x < y ? -1 : 1;
        p = *pe ? pe + 1 : pe;
        q = *qe ? qe + 1 : qe;
    }
    return 0;
}

// Where players get the client mod.
constexpr const char* kReleasesUrl = "github.com/EvanTrow/dirt-town-server/releases/latest";

}  // namespace dt

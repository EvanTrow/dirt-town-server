#include "modstate.h"

#include <cctype>
#include <fstream>
#include <sstream>

namespace dt {

namespace {

// Just enough JSON for the manager's file: a top-level object whose "enabled" member is an array
// of strings. Other members are skipped whatever they hold.
struct Reader {
    const std::string& s;
    std::size_t p = 0;

    void Ws() {
        while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
    }
    bool Eat(char c) {
        Ws();
        if (p < s.size() && s[p] == c) {
            ++p;
            return true;
        }
        return false;
    }
    static void Utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) {
            o += char(cp);
        } else if (cp < 0x800) {
            o += char(0xC0 | cp >> 6);
            o += char(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            o += char(0xE0 | cp >> 12);
            o += char(0x80 | (cp >> 6 & 0x3F));
            o += char(0x80 | (cp & 0x3F));
        } else {
            o += char(0xF0 | cp >> 18);
            o += char(0x80 | (cp >> 12 & 0x3F));
            o += char(0x80 | (cp >> 6 & 0x3F));
            o += char(0x80 | (cp & 0x3F));
        }
    }
    bool Hex4(unsigned& v) {
        if (p + 4 > s.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s[p++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= unsigned(c - '0');
            else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    std::optional<std::string> Str() {
        if (!Eat('"')) return std::nullopt;
        std::string o;
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') return o;
            if (c != '\\') {
                o += c;
                continue;
            }
            if (p >= s.size()) return std::nullopt;
            char e = s[p++];
            switch (e) {
                case 'n': o += '\n'; break;
                case 't': o += '\t'; break;
                case 'r': o += '\r'; break;
                case 'b': o += '\b'; break;
                case 'f': o += '\f'; break;
                case 'u': {
                    unsigned cp;
                    if (!Hex4(cp)) return std::nullopt;
                    if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= s.size() && s[p] == '\\' && s[p + 1] == 'u') {
                        std::size_t save = p;
                        p += 2;
                        unsigned lo;
                        if (Hex4(lo) && lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        else p = save;
                    }
                    Utf8(o, cp);
                    break;
                }
                default: o += e;  // \" \\ \/
            }
        }
        return std::nullopt;
    }
    bool Skip(int depth = 0) {
        Ws();
        if (p >= s.size() || depth > 64) return false;
        char c = s[p];
        if (c == '"') return Str().has_value();
        if (c == '[' || c == '{') {
            char close = c == '[' ? ']' : '}';
            ++p;
            if (Eat(close)) return true;
            do {
                if (c == '{' && (!Str() || !Eat(':'))) return false;
                if (!Skip(depth + 1)) return false;
            } while (Eat(','));
            return Eat(close);
        }
        std::size_t start = p;  // number, true, false, null
        while (p < s.size() && (std::isalnum(static_cast<unsigned char>(s[p])) || s[p] == '-' || s[p] == '+' ||
                                s[p] == '.'))
            ++p;
        return p > start;
    }
};

}  // namespace

std::string ModStatePath(const std::string& gameDir) { return gameDir + "_ModCache\\mod_manager_state.json"; }

std::optional<std::vector<std::string>> ParseEnabledMods(const std::string& json) {
    Reader r{json};
    if (!r.Eat('{')) return std::nullopt;
    std::optional<std::vector<std::string>> found;
    if (r.Eat('}')) return found;
    do {
        auto key = r.Str();
        if (!key || !r.Eat(':')) return std::nullopt;
        if (*key == "enabled") {
            if (!r.Eat('[')) return std::nullopt;
            std::vector<std::string> names;
            if (!r.Eat(']')) {
                do {
                    auto n = r.Str();
                    if (!n) return std::nullopt;
                    names.push_back(*n);
                } while (r.Eat(','));
                if (!r.Eat(']')) return std::nullopt;
            }
            found = std::move(names);
        } else if (!r.Skip()) {
            return std::nullopt;
        }
    } while (r.Eat(','));
    if (!r.Eat('}')) return std::nullopt;
    return found;
}

std::optional<std::vector<std::string>> ReadEnabledMods(const std::string& gameDir) {
    std::ifstream f(ModStatePath(gameDir), std::ios::binary);
    if (!f) return std::nullopt;
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string text = ss.str();
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    return ParseEnabledMods(text);
}

std::string JoinMods(const std::vector<std::string>& mods, std::size_t maxBytes, std::size_t* included) {
    std::string out;
    std::size_t n = 0;
    for (auto& m : mods) {
        std::size_t add = m.size() + (n ? 1 : 0);
        if (out.size() + add > maxBytes) break;
        if (n) out += '|';
        out += m;
        ++n;
    }
    if (included) *included = n;
    return out;
}

std::vector<std::string> SplitMods(const std::string& joined) {
    std::vector<std::string> out;
    if (joined.empty()) return out;
    std::size_t start = 0;
    for (;;) {
        auto bar = joined.find('|', start);
        out.push_back(joined.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
        if (bar == std::string::npos) break;
        start = bar + 1;
    }
    return out;
}

}  // namespace dt

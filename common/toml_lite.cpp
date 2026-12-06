#include "toml_lite.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace dt::toml {

const Value* Table::Find(const std::string& key) const {
    auto it = values.find(key);
    return it == values.end() ? nullptr : &it->second;
}

std::string Table::GetString(const std::string& key, const std::string& def) const {
    auto v = Find(key);
    return v && v->kind == Value::Kind::String ? v->s : def;
}

std::int64_t Table::GetInt(const std::string& key, std::int64_t def) const {
    auto v = Find(key);
    if (!v) return def;
    if (v->kind == Value::Kind::Int) return v->i;
    if (v->kind == Value::Kind::Float) return std::int64_t(v->f);
    return def;
}

double Table::GetFloat(const std::string& key, double def) const {
    auto v = Find(key);
    if (!v) return def;
    if (v->kind == Value::Kind::Float) return v->f;
    if (v->kind == Value::Kind::Int) return double(v->i);
    return def;
}

bool Table::GetBool(const std::string& key, bool def) const {
    auto v = Find(key);
    return v && v->kind == Value::Kind::Bool ? v->b : def;
}

std::vector<std::string> Table::GetStrings(const std::string& key) const {
    std::vector<std::string> out;
    auto v = Find(key);
    if (!v) return out;
    if (v->kind == Value::Kind::String) out.push_back(v->s);
    if (v->kind == Value::Kind::Array)
        for (auto& e : v->arr)
            if (e.kind == Value::Kind::String) out.push_back(e.s);
    return out;
}

const Table& Document::Get(const std::string& name) const {
    static const Table empty;
    if (name.empty()) return root;
    auto it = tables.find(name);
    return it == tables.end() ? empty : it->second;
}

namespace {

struct Parser {
    const std::string& t;
    std::size_t i = 0;
    int line = 1;
    std::string err;

    bool Fail(const std::string& m) {
        if (err.empty()) err = "line " + std::to_string(line) + ": " + m;
        return false;
    }
    bool End() const { return i >= t.size(); }
    char Peek() const { return End() ? '\0' : t[i]; }
    void SkipSpace() {
        while (!End() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r')) ++i;
    }
    void SkipComment() {
        if (Peek() == '#')
            while (!End() && t[i] != '\n') ++i;
    }
    // Skips whitespace, newlines and comments (inside arrays).
    void SkipAll() {
        for (;;) {
            SkipSpace();
            SkipComment();
            if (Peek() == '\n') {
                ++i;
                ++line;
                continue;
            }
            break;
        }
    }
    bool EndOfLine() {
        SkipSpace();
        SkipComment();
        if (End()) return true;
        if (t[i] == '\n') {
            ++i;
            ++line;
            return true;
        }
        return Fail("expected end of line");
    }

    bool ParseKey(std::string& out) {
        SkipSpace();
        out.clear();
        if (Peek() == '"' || Peek() == '\'') {
            Value v;
            if (!ParseString(v)) return false;
            out = v.s;
            return true;
        }
        while (!End() && (std::isalnum((unsigned char)t[i]) || t[i] == '_' || t[i] == '-' || t[i] == '.'))
            out += t[i++];
        if (out.empty()) return Fail("expected a key");
        return true;
    }

    bool ParseString(Value& v) {
        v.kind = Value::Kind::String;
        char q = t[i++];
        std::string s;
        while (!End() && t[i] != q) {
            char c = t[i++];
            if (c == '\n') return Fail("unterminated string");
            if (q == '"' && c == '\\') {
                if (End()) return Fail("bad escape");
                char e = t[i++];
                switch (e) {
                    case 'n': s += '\n'; break;
                    case 't': s += '\t'; break;
                    case 'r': s += '\r'; break;
                    case '"': s += '"'; break;
                    case '\\': s += '\\'; break;
                    default: return Fail(std::string("unsupported escape \\") + e);
                }
                continue;
            }
            s += c;
        }
        if (End()) return Fail("unterminated string");
        ++i;
        v.s = std::move(s);
        return true;
    }

    bool ParseValue(Value& v) {
        SkipSpace();
        char c = Peek();
        if (c == '"' || c == '\'') return ParseString(v);
        if (c == '[') {
            ++i;
            v.kind = Value::Kind::Array;
            for (;;) {
                SkipAll();
                if (Peek() == ']') {
                    ++i;
                    return true;
                }
                Value e;
                if (!ParseValue(e)) return false;
                v.arr.push_back(std::move(e));
                SkipAll();
                if (Peek() == ',') {
                    ++i;
                    continue;
                }
                if (Peek() == ']') {
                    ++i;
                    return true;
                }
                return Fail("expected , or ] in array");
            }
        }
        std::string tok;
        while (!End() && !std::isspace((unsigned char)t[i]) && t[i] != ',' && t[i] != ']' && t[i] != '#')
            tok += t[i++];
        if (tok == "true" || tok == "false") {
            v.kind = Value::Kind::Bool;
            v.b = tok == "true";
            return true;
        }
        std::string clean;
        for (char ch : tok)
            if (ch != '_') clean += ch;
        if (clean.empty()) return Fail("expected a value");
        char* endp = nullptr;
        bool isFloat = clean.find_first_of(".eE") != std::string::npos && clean.rfind("0x", 0) != 0;
        if (isFloat) {
            v.kind = Value::Kind::Float;
            v.f = std::strtod(clean.c_str(), &endp);
        } else {
            v.kind = Value::Kind::Int;
            v.i = std::strtoll(clean.c_str(), &endp, 0);
        }
        if (!endp || *endp) return Fail("bad value '" + tok + "'");
        return true;
    }

    bool Run(Document& doc) {
        Table* cur = &doc.root;
        while (!End()) {
            SkipSpace();
            SkipComment();
            if (End()) break;
            if (t[i] == '\n') {
                ++i;
                ++line;
                continue;
            }
            if (t[i] == '[') {
                bool arr = i + 1 < t.size() && t[i + 1] == '[';
                i += arr ? 2 : 1;
                std::string name;
                if (!ParseKey(name)) return false;
                SkipSpace();
                if (Peek() != ']') return Fail("expected ]");
                ++i;
                if (arr) {
                    if (Peek() != ']') return Fail("expected ]]");
                    ++i;
                    doc.arrays[name].emplace_back();
                    cur = &doc.arrays[name].back();
                } else {
                    cur = &doc.tables[name];
                }
                if (!EndOfLine()) return false;
                continue;
            }
            std::string key;
            if (!ParseKey(key)) return false;
            SkipSpace();
            if (Peek() != '=') return Fail("expected =");
            ++i;
            Value v;
            if (!ParseValue(v)) return false;
            cur->values[key] = std::move(v);
            if (!EndOfLine()) return false;
        }
        return true;
    }
};

}  // namespace

std::optional<Document> Parse(const std::string& text, std::string* error) {
    Document doc;
    Parser p{text};
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) p.i = 3;  // UTF-8 BOM, as Notepad and PowerShell 5 write it
    if (!p.Run(doc)) {
        if (error) *error = p.err;
        return std::nullopt;
    }
    return doc;
}

std::optional<Document> ParseFile(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot open " + path;
        return std::nullopt;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return Parse(ss.str(), error);
}

}  // namespace dt::toml

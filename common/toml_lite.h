// A small TOML subset reader for dtserver.toml, dtclient.toml and servers.toml.
//
// Supported: comments, [table], [[array.of.tables]], bare and quoted keys, basic and literal
// strings, integers, floats, booleans and (possibly multi-line) arrays of those scalars.
// Not supported: inline tables, dotted keys, dates, multi-line strings.
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dt::toml {

struct Value {
    enum class Kind { String, Int, Float, Bool, Array } kind = Kind::String;
    std::string s;
    std::int64_t i = 0;
    double f = 0;
    bool b = false;
    std::vector<Value> arr;
};

struct Table {
    std::map<std::string, Value> values;

    const Value* Find(const std::string& key) const;
    std::string GetString(const std::string& key, const std::string& def = "") const;
    std::int64_t GetInt(const std::string& key, std::int64_t def = 0) const;
    double GetFloat(const std::string& key, double def = 0) const;
    bool GetBool(const std::string& key, bool def = false) const;
    std::vector<std::string> GetStrings(const std::string& key) const;
};

struct Document {
    Table root;
    std::map<std::string, Table> tables;
    std::map<std::string, std::vector<Table>> arrays;

    // Name "" is the root table. Returns an empty table if absent.
    const Table& Get(const std::string& name) const;
};

// Returns nullopt and sets *error ("line N: ...") on a syntax error.
std::optional<Document> Parse(const std::string& text, std::string* error);
std::optional<Document> ParseFile(const std::string& path, std::string* error);

}  // namespace dt::toml

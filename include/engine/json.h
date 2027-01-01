#pragma once
// Minimal JSON parser + writer, written from scratch (no dependencies).
// Why our own: the API server must stay tiny and fast on old computers;
// a big JSON library is not needed for OpenAI-style requests.
// Safety: input size and nesting depth are limited; malformed input gives
// a clean error with a position, never a crash or a hang.
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace engine {

// Numbers are double only: integers above 2^53 lose precision (ids/counts in
// this protocol are far below that). Strings are validated UTF-8 on parse;
// dump() replaces invalid UTF-8 bytes with U+FFFD so output is always valid.
struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string str;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object; // insertion order kept

    static Json make_bool(bool b) { Json j; j.type = Type::Bool; j.boolean = b; return j; }
    static Json make_number(double n) { Json j; j.type = Type::Number; j.number = n; return j; }
    static Json make_string(std::string s) { Json j; j.type = Type::String; j.str = std::move(s); return j; }
    static Json make_array() { Json j; j.type = Type::Array; return j; }
    static Json make_object() { Json j; j.type = Type::Object; return j; }

    bool is_null() const { return type == Type::Null; }
    bool is_bool() const { return type == Type::Bool; }
    bool is_number() const { return type == Type::Number; }
    bool is_string() const { return type == Type::String; }
    bool is_array() const { return type == Type::Array; }
    bool is_object() const { return type == Type::Object; }

    // Object lookup; nullptr if not an object or key missing.
    const Json* find(const std::string& key) const;
    // Helpers with defaults (for request fields).
    std::string get_string(const std::string& key, const std::string& dflt = "") const;
    double get_number(const std::string& key, double dflt) const;
    bool get_bool(const std::string& key, bool dflt) const;
    bool has(const std::string& key) const { return find(key) != nullptr; }

    void set(const std::string& key, Json value); // converts to object if needed
    void push(Json value); // converts to array if needed

    std::string dump() const; // serialize, compact
};

// Parse. On error returns false and fills `error` (with byte position).
// Limits protect weak machines from hostile/huge inputs.
bool json_parse(const std::string& text, Json& out, std::string& error,
                size_t max_bytes = 1u << 20, int max_depth = 64);

// Escape a string for inclusion inside JSON quotes (no surrounding quotes).
std::string json_escape(const std::string& s);

} // namespace engine

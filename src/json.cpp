#include "engine/json.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <string_view>

namespace engine {

const Json* Json::find(const std::string& key) const {
    if (type != Type::Object) return nullptr;
    for (const auto& [k, v] : object)
        if (k == key) return &v;
    return nullptr;
}
std::string Json::get_string(const std::string& key, const std::string& dflt) const {
    const Json* v = find(key);
    return (v && v->is_string()) ? v->str : dflt;
}
double Json::get_number(const std::string& key, double dflt) const {
    const Json* v = find(key);
    return (v && v->is_number()) ? v->number : dflt;
}
bool Json::get_bool(const std::string& key, bool dflt) const {
    const Json* v = find(key);
    return (v && v->is_bool()) ? v->boolean : dflt;
}
void Json::set(const std::string& key, Json value) {
    if (type != Type::Object) {
        // Reset every member so no stale array/str/number survives.
        *this = Json::make_object();
    }
    for (auto& [k, v] : object)
        if (k == key) { v = std::move(value); return; }
    object.emplace_back(key, std::move(value));
}
void Json::push(Json value) {
    if (type != Type::Array) *this = Json::make_array();
    array.push_back(std::move(value));
}

namespace {
// Length of the valid UTF-8 sequence starting at s[i], or 0 if invalid
// (overlong, surrogate, > U+10FFFF, bad continuation, truncated).
size_t utf8_seq_len(const std::string& s, size_t i) {
    uint8_t c = static_cast<uint8_t>(s[i]);
    if (c < 0x80) return 1;
    size_t len = (c >= 0xc2 && c <= 0xdf) ? 2
                 : (c >= 0xe0 && c <= 0xef) ? 3
                 : (c >= 0xf0 && c <= 0xf4) ? 4 : 0;
    if (len == 0 || i + len > s.size()) return 0;
    uint8_t c1 = static_cast<uint8_t>(s[i + 1]);
    if ((c1 & 0xc0) != 0x80) return 0;
    if (len == 3 && ((c == 0xe0 && c1 < 0xa0) || (c == 0xed && c1 > 0x9f)))
        return 0;
    if (len == 4 && ((c == 0xf0 && c1 < 0x90) || (c == 0xf4 && c1 > 0x8f)))
        return 0;
    for (size_t k = 2; k < len; ++k)
        if ((static_cast<uint8_t>(s[i + k]) & 0xc0) != 0x80) return 0;
    return len;
}
} // namespace

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 0x80) {
            size_t len = utf8_seq_len(s, i);
            if (len == 0) { out += "\\ufffd"; ++i; continue; }
            out.append(s, i, len);
            i += len;
            continue;
        }
        ++i;
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c); // UTF-8 bytes pass through
                }
        }
    }
    return out;
}

namespace {
void dump_into(const Json& j, std::string& out, int depth = 0) {
    if (depth > 128) { out += "null"; return; } // programmatically-built cycles/depth
    switch (j.type) {
        case Json::Type::Null: out += "null"; break;
        case Json::Type::Bool: out += j.boolean ? "true" : "false"; break;
        case Json::Type::Number: {
            if (!std::isfinite(j.number)) { out += "null"; break; }
            char buf[40];
            // Locale-independent conversion (snprintf/strtod break under a
            // comma-decimal locale). Integers print without ".0".
            std::to_chars_result r;
            if (j.number == std::floor(j.number) && std::fabs(j.number) < 1e15) {
                r = std::to_chars(buf, buf + sizeof(buf),
                                  static_cast<int64_t>(j.number));
            } else {
                r = std::to_chars(buf, buf + sizeof(buf), j.number);
            }
            if (r.ec == std::errc()) out.append(buf, r.ptr);
            else out += "null";
            break;
        }
        case Json::Type::String:
            out += '"'; out += json_escape(j.str); out += '"';
            break;
        case Json::Type::Array:
            out += '[';
            for (size_t i = 0; i < j.array.size(); ++i) {
                if (i) out += ',';
                dump_into(j.array[i], out, depth + 1);
            }
            out += ']';
            break;
        case Json::Type::Object:
            out += '{';
            for (size_t i = 0; i < j.object.size(); ++i) {
                if (i) out += ',';
                out += '"'; out += json_escape(j.object[i].first); out += "\":";
                dump_into(j.object[i].second, out, depth + 1);
            }
            out += '}';
            break;
    }
}

struct Parser {
    const char* p;
    const char* end;
    const char* start;
    int max_depth;
    std::string error;

    bool fail(const std::string& msg) {
        error = msg + " at byte " + std::to_string(static_cast<long long>(p - start));
        return false;
    }
    void skip_ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool consume(const char* word) {
        size_t n = std::char_traits<char>::length(word);
        if (static_cast<size_t>(end - p) >= n && std::string(p, p + n) == word) {
            p += n; return true;
        }
        return false;
    }
    bool parse_value(Json& out, int depth) {
        if (depth > max_depth) return fail("JSON nested too deep");
        skip_ws();
        if (p >= end) return fail("unexpected end of JSON");
        char c = *p;
        if (c == '{') return parse_object(out, depth);
        if (c == '[') return parse_array(out, depth);
        if (c == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out = Json::make_string(std::move(s));
            return true;
        }
        if (c == 't') { if (consume("true")) { out = Json::make_bool(true); return true; } return fail("bad literal"); }
        if (c == 'f') { if (consume("false")) { out = Json::make_bool(false); return true; } return fail("bad literal"); }
        if (c == 'n') { if (consume("null")) { out = Json{}; return true; } return fail("bad literal"); }
        return parse_number(out);
    }
    bool parse_object(Json& out, int depth) {
        ++p; // {
        out = Json::make_object();
        skip_ws();
        if (p < end && *p == '}') { ++p; return true; }
        while (true) {
            skip_ws();
            if (p >= end || *p != '"') return fail("expected object key string");
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (p >= end || *p != ':') return fail("expected ':' in object");
            ++p;
            Json value;
            if (!parse_value(value, depth + 1)) return false;
            // Append now, dedupe once below: Json::set per key is O(n^2)
            // for a hostile object with tens of thousands of keys.
            out.object.emplace_back(std::move(key), std::move(value));
            skip_ws();
            if (p >= end) return fail("unexpected end in object");
            if (*p == ',') { ++p; continue; }
            if (*p == '}') { ++p; break; }
            return fail("expected ',' or '}' in object");
        }
        // Dedupe last-wins, keeping first-occurrence order (Json::set
        // semantics), in O(n) for large objects.
        if (out.object.size() > 1) {
            std::unordered_map<std::string, size_t> first;
            first.reserve(out.object.size() * 2);
            std::vector<char> drop(out.object.size(), 0);
            bool any_dup = false;
            for (size_t i = 0; i < out.object.size(); ++i) {
                auto [it, inserted] = first.emplace(out.object[i].first, i);
                if (!inserted) {
                    out.object[it->second].second = std::move(out.object[i].second);
                    drop[i] = 1;
                    any_dup = true;
                }
            }
            if (any_dup) {
                size_t w = 0;
                for (size_t r = 0; r < out.object.size(); ++r)
                    if (!drop[r]) {
                        if (w != r) out.object[w] = std::move(out.object[r]);
                        ++w;
                    }
                out.object.resize(w);
            }
        }
        return true;
    }
    bool parse_array(Json& out, int depth) {
        ++p; // [
        out = Json::make_array();
        skip_ws();
        if (p < end && *p == ']') { ++p; return true; }
        while (true) {
            Json value;
            if (!parse_value(value, depth + 1)) return false;
            out.push(std::move(value));
            skip_ws();
            if (p >= end) return fail("unexpected end in array");
            if (*p == ',') { ++p; continue; }
            if (*p == ']') { ++p; return true; }
            return fail("expected ',' or ']' in array");
        }
    }
    bool hex4(uint32_t& cp) {
        if (end - p < 4) return fail("bad \\u escape");
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            char c = *p++;
            cp <<= 4;
            if (c >= '0' && c <= '9') cp |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') cp |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') cp |= static_cast<uint32_t>(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        return true;
    }
    static void append_utf8(std::string& s, uint32_t cp) {
        if (cp < 0x80) {
            s += static_cast<char>(cp);
        } else if (cp < 0x800) {
            s += static_cast<char>(0xC0 | (cp >> 6));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            s += static_cast<char>(0xE0 | (cp >> 12));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            s += static_cast<char>(0xF0 | (cp >> 18));
            s += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    bool parse_string(std::string& out) {
        ++p; // opening quote
        out.clear();
        while (true) {
            if (p >= end) return fail("unterminated string");
            unsigned char c = static_cast<unsigned char>(*p);
            if (c == '"') { ++p; return true; }
            if (c < 0x20) return fail("control character in string");
            if (c != '\\') {
                if (c < 0x80) { out += static_cast<char>(c); ++p; continue; }
                // Raw multibyte: must be valid UTF-8 (not overlong/surrogate).
                std::string_view rest(p, static_cast<size_t>(end - p));
                size_t len = utf8_seq_len(std::string(rest.substr(0, 4)), 0);
                if (len == 0 || len > rest.size())
                    return fail("invalid UTF-8 in string");
                out.append(p, len);
                p += len;
                continue;
            }
            ++p; // backslash
            if (p >= end) return fail("unterminated escape");
            char e = *p++;
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) { // high surrogate
                        if (end - p >= 2 && p[0] == '\\' && p[1] == 'u') {
                            p += 2;
                            uint32_t lo = 0;
                            if (!hex4(lo)) return false;
                            if (lo < 0xDC00 || lo > 0xDFFF) return fail("bad surrogate pair");
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            return fail("lone high surrogate");
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return fail("lone low surrogate");
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return fail("bad escape");
            }
        }
    }
    bool parse_number(Json& out) {
        const char* s = p;
        if (p < end && *p == '-') ++p;
        if (p >= end) return fail("bad number");
        if (*p == '0') ++p;
        else if (*p >= '1' && *p <= '9') { while (p < end && *p >= '0' && *p <= '9') ++p; }
        else return fail("bad number");
        if (p < end && *p == '.') {
            ++p;
            if (p >= end || *p < '0' || *p > '9') return fail("bad number fraction");
            while (p < end && *p >= '0' && *p <= '9') ++p;
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            ++p;
            if (p < end && (*p == '+' || *p == '-')) ++p;
            if (p >= end || *p < '0' || *p > '9') return fail("bad number exponent");
            while (p < end && *p >= '0' && *p <= '9') ++p;
        }
        // Locale-independent; from_chars also reports underflow (1e-999)
        // as out_of_range instead of silently returning 0.
        double v = 0;
        auto r = std::from_chars(s, p, v);
        if (r.ec != std::errc() || r.ptr != p || !std::isfinite(v))
            return fail("number out of range");
        out = Json::make_number(v);
        return true;
    }
};
} // namespace

std::string Json::dump() const {
    std::string out;
    dump_into(*this, out);
    return out;
}

bool json_parse(const std::string& text, Json& out, std::string& error,
                size_t max_bytes, int max_depth) {
    if (text.size() > max_bytes) {
        error = "JSON too large (" + std::to_string(text.size()) + " bytes, limit " +
                std::to_string(max_bytes) + ")";
        return false;
    }
    Parser ps{text.data(), text.data() + text.size(), text.data(), max_depth, ""};
    if (!ps.parse_value(out, 0)) { error = ps.error; return false; }
    ps.skip_ws();
    if (ps.p != ps.end) {
        error = "trailing characters after JSON at byte " +
                std::to_string(static_cast<long long>(ps.p - ps.start));
        return false;
    }
    return true;
}

} // namespace engine

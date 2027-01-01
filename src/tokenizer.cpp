#include "engine/tokenizer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <cstring>
#include <queue>

namespace engine {
namespace {

// GPT-2 byte <-> unicode mapping: printable bytes map to themselves, the
// rest map to codepoints 256+. This is the standard byte-level BPE alphabet.
struct ByteMap {
    uint32_t byte_to_cp[256];
    std::unordered_map<uint32_t, int> cp_to_byte;
    ByteMap() {
        bool printable[256] = {};
        for (int b = '!'; b <= '~'; ++b) printable[b] = true;
        for (int b = 0xa1; b <= 0xac; ++b) printable[b] = true;
        for (int b = 0xae; b <= 0xff; ++b) printable[b] = true;
        int next = 256;
        for (int b = 0; b < 256; ++b) {
            byte_to_cp[b] = printable[b] ? static_cast<uint32_t>(b)
                                         : static_cast<uint32_t>(next++);
            cp_to_byte[byte_to_cp[b]] = b;
        }
    }
};
const ByteMap& byte_map() { static const ByteMap m; return m; }

std::string utf8_encode(uint32_t cp) {
    std::string s;
    if (cp < 0x80) {
        s += static_cast<char>(cp);
    } else if (cp < 0x800) {
        s += static_cast<char>(0xc0 | (cp >> 6));
        s += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        s += static_cast<char>(0xe0 | (cp >> 12));
        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        s += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
        s += static_cast<char>(0xf0 | (cp >> 18));
        s += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        s += static_cast<char>(0x80 | (cp & 0x3f));
    }
    return s;
}

// Split UTF-8 into codepoints (invalid bytes become their byte value).
std::vector<uint32_t> utf8_decode(const std::string& s) {
    std::vector<uint32_t> out;
    size_t i = 0;
    while (i < s.size()) {
        uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) { out.push_back(c); ++i; continue; }
        int len = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
        if (len == 0 || i + static_cast<size_t>(len) > s.size()) {
            out.push_back(c); ++i; continue;
        }
        uint32_t cp = c & (0x7f >> len);
        bool bad = false;
        for (int k = 1; k < len; ++k) {
            uint8_t cc = static_cast<uint8_t>(s[i + k]);
            if ((cc & 0xc0) != 0x80) { bad = true; break; }
            cp = (cp << 6) | (cc & 0x3f);
        }
        if (bad) { out.push_back(c); ++i; continue; }
        out.push_back(cp);
        i += static_cast<size_t>(len);
    }
    return out;
}

bool is_space_cp(uint32_t cp) {
    // ASCII whitespace + Unicode space separators (\p{Zs} and friends).
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x0b ||
           cp == 0x0c || cp == 0x85 || cp == 0xa0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200a) || cp == 0x2028 || cp == 0x2029 ||
           cp == 0x202f || cp == 0x205f || cp == 0x3000;
}
bool is_alpha_cp(uint32_t cp) {
    // Approximation of Unicode \p{L} covering the scripts real vocabs use.
    // (Previously every cp >= 0x80 counted as a letter, including CJK
    // punctuation and emoji, which merged them into word chunks.)
    if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z')) return true;
    if (cp < 0xc0) return false;
    if (cp <= 0xff) return cp != 0xd7 && cp != 0xf7; // Latin-1 letters
    if (cp <= 0x24f) return true;                    // Latin Extended
    if (cp >= 0x370 && cp <= 0x3ff) return true;     // Greek
    if (cp >= 0x400 && cp <= 0x52f) return true;     // Cyrillic
    if (cp >= 0x531 && cp <= 0x58f) return cp != 0x55a && cp != 0x55b; // Armenian
    if (cp >= 0x5d0 && cp <= 0x5ea) return true;     // Hebrew
    if (cp >= 0x621 && cp <= 0x64a) return true;     // Arabic
    if (cp >= 0x900 && cp <= 0x97f) return true;     // Devanagari
    if (cp >= 0x3041 && cp <= 0x30ff) return true;   // Hiragana/Katakana
    if (cp >= 0x3400 && cp <= 0x4dbf) return true;   // CJK ext A
    if (cp >= 0x4e00 && cp <= 0x9fff) return true;   // CJK
    if (cp >= 0xac00 && cp <= 0xd7a3) return true;   // Hangul syllables
    if (cp >= 0xf900 && cp <= 0xfaff) return true;   // CJK compat
    if (cp >= 0x20000 && cp <= 0x2fa1f) return true; // CJK ext B+
    return false;
}
bool is_digit_cp(uint32_t cp) {
    // ASCII + common Unicode decimal digit blocks (\p{Nd} subset).
    return (cp >= '0' && cp <= '9') || (cp >= 0x660 && cp <= 0x669) ||
           (cp >= 0x6f0 && cp <= 0x6f9) || (cp >= 0x966 && cp <= 0x96f) ||
           (cp >= 0xff10 && cp <= 0xff19);
}

// Priority-queue BPE over a doubly linked list: O(n log n) merges instead
// of rescanning/erasing the whole symbol list per merge (quadratic-to-cubic
// on long no-space chunks / whole llama prompts). `key_of(a,b)` returns a
// priority where SMALLER merges first, or kNoMerge. Ties break by leftmost
// position, exactly like the original left-to-right scan.
constexpr int64_t kNoMerge = std::numeric_limits<int64_t>::max();
template <typename KeyFn>
std::vector<std::string> bpe_merge(std::vector<std::string> syms, KeyFn key_of) {
    size_t n = syms.size();
    if (n < 2) return syms;
    std::vector<int64_t> prev(n), next(n);
    std::vector<char> alive(n, 1);
    std::vector<uint32_t> version(n, 0); // bumped when a symbol grows
    for (size_t i = 0; i < n; ++i) {
        prev[i] = static_cast<int64_t>(i) - 1;
        next[i] = i + 1 < n ? static_cast<int64_t>(i + 1) : -1;
    }
    struct Item {
        int64_t key;
        size_t left;
        size_t right; // identity+version check: stale if either symbol grew
        uint32_t left_ver;
        uint32_t right_ver;
        bool operator<(const Item& o) const {
            // priority_queue pops the "largest": invert for min-heap.
            if (key != o.key) return key > o.key;
            return left > o.left;
        }
    };
    std::priority_queue<Item> pq;
    auto push_pair = [&](size_t left) {
        int64_t r = next[left];
        if (r < 0) return;
        int64_t key = key_of(syms[left], syms[static_cast<size_t>(r)]);
        if (key != kNoMerge)
            pq.push({key, left, static_cast<size_t>(r), version[left],
                     version[static_cast<size_t>(r)]});
    };
    for (size_t i = 0; i + 1 < n; ++i) push_pair(i);
    while (!pq.empty()) {
        Item it = pq.top();
        pq.pop();
        size_t l = it.left;
        if (!alive[l] || next[l] != static_cast<int64_t>(it.right) ||
            !alive[it.right] || version[l] != it.left_ver ||
            version[it.right] != it.right_ver)
            continue; // stale entry (a symbol grew since it was queued)
        size_t r = it.right;
        syms[l] += syms[r];
        ++version[l];
        alive[r] = 0;
        next[l] = next[r];
        if (next[l] >= 0) prev[static_cast<size_t>(next[l])] =
            static_cast<int64_t>(l);
        if (prev[l] >= 0) push_pair(static_cast<size_t>(prev[l]));
        push_pair(l);
    }
    std::vector<std::string> out;
    out.reserve(n);
    for (size_t i = 0; i < n; ++i)
        if (alive[i]) out.push_back(std::move(syms[i]));
    return out;
}

// GPT-2 style pre-tokenization split (simplified regex equivalent):
// contractions, optional-space+letters, optional-space+digits,
// optional-space+punctuation, whitespace runs (last space attaches to next).
std::vector<std::string> pretokenize(const std::string& text) {
    std::vector<uint32_t> cps = utf8_decode(text);
    std::vector<std::string> out;
    size_t i = 0, n = cps.size();
    auto emit = [&](size_t a, size_t b) {
        std::string s;
        for (size_t k = a; k < b; ++k) s += utf8_encode(cps[k]);
        out.push_back(std::move(s));
    };
    const char* contractions[] = {"'s", "'t", "'re", "'ve", "'m", "'ll", "'d",
                                  "'S", "'T", "'RE", "'VE", "'M", "'LL", "'D"};
    while (i < n) {
        // contraction
        if (cps[i] == '\'') {
            bool matched = false;
            for (const char* c : contractions) {
                size_t len = std::string(c).size();
                if (i + len <= n) {
                    bool eq = true;
                    for (size_t k = 0; k < len; ++k)
                        if (cps[i + k] != static_cast<uint8_t>(c[k])) eq = false;
                    if (eq) { emit(i, i + len); i += len; matched = true; break; }
                }
            }
            if (matched) continue;
        }
        size_t start = i;
        bool lead_space = false;
        if (cps[i] == ' ' && i + 1 < n && !is_space_cp(cps[i + 1])) {
            lead_space = true;
            ++i;
        }
        if (i < n && is_alpha_cp(cps[i])) {
            while (i < n && is_alpha_cp(cps[i])) ++i;
        } else if (i < n && is_digit_cp(cps[i])) {
            // Qwen/SmolLM2 split digits one by one (cl100k style: up to 3).
            // Single-digit split is safe: BPE merges can only join tokens
            // that exist; splitting finer never creates invalid ids, it can
            // only miss a merge across the split. Digits in these vocabs
            // merge within numbers rarely; correctness of decode is kept.
            ++i;
        } else if (i < n && !is_space_cp(cps[i])) {
            while (i < n && !is_space_cp(cps[i]) && !is_alpha_cp(cps[i]) &&
                   !is_digit_cp(cps[i]))
                ++i;
        } else {
            // whitespace run: keep all but last space together if followed
            // by non-space (so the last space can attach to the next word)
            i = start;
            size_t j = i;
            while (j < n && is_space_cp(cps[j])) ++j;
            if (j < n && j - i > 1) { emit(i, j - 1); i = j - 1; }
            else { emit(i, j); i = j; }
            continue;
        }
        (void)lead_space;
        emit(start, i);
    }
    return out;
}

} // namespace

Tokenizer::Tokenizer(const GgufFile& gguf) {
    model_ = gguf.meta_string("tokenizer.ggml.model", "");
    const MetaValue* toks = gguf.meta("tokenizer.ggml.tokens");
    if (toks && toks->type == MetaType::Array) {
        if (toks->array.size() > (1u << 22))
            throw GgufError("tokenizer vocab is unreasonably large");
        tokens_.reserve(toks->array.size());
        for (const auto& v : toks->array)
            tokens_.push_back(v.as_string() ? *v.as_string() : std::string());
    }
    const MetaValue* scores = gguf.meta("tokenizer.ggml.scores");
    if (scores && scores->type == MetaType::Array) {
        scores_.reserve(scores->array.size());
        for (const auto& v : scores->array) {
            float s = static_cast<float>(v.as_f64(0));
            if (std::isnan(s)) s = -std::numeric_limits<float>::infinity();
            scores_.push_back(s);
        }
    }
    const MetaValue* types = gguf.meta("tokenizer.ggml.token_type");
    if (types && types->type == MetaType::Array) {
        token_types_.reserve(types->array.size());
        for (const auto& v : types->array) {
            int64_t ty = v.as_i64(1);
            token_types_.push_back(ty >= 0 && ty <= 6 ? static_cast<int32_t>(ty) : 1);
        }
    }
    const MetaValue* merges = gguf.meta("tokenizer.ggml.merges");
    if (merges && merges->type == MetaType::Array) {
        int32_t rank = 0;
        for (const auto& v : merges->array) {
            if (!v.as_string()) continue;
            const std::string& m = *v.as_string();
            size_t sp = m.find(' ');
            if (sp == std::string::npos) continue;
            std::string key = m.substr(0, sp) + '\x01' + m.substr(sp + 1);
            merge_rank_[key] = rank++;
        }
    }
    token_to_id_.reserve(tokens_.size() * 2);
    for (size_t i = 0; i < tokens_.size(); ++i)
        token_to_id_.emplace(tokens_[i], static_cast<int32_t>(i));
    // Range-check special ids against the vocab (no int64->int32 truncation:
    // 2^32+5 must not become 5). Out-of-range becomes "none".
    auto checked_id = [&](const char* key) -> int32_t {
        int64_t v = gguf.meta_i64(key, -1);
        if (v < 0 || v >= static_cast<int64_t>(tokens_.size())) return -1;
        return static_cast<int32_t>(v);
    };
    bos_ = checked_id("tokenizer.ggml.bos_token_id");
    eos_ = checked_id("tokenizer.ggml.eos_token_id");
    unk_ = checked_id("tokenizer.ggml.unknown_token_id");
    const MetaValue* add_bos = gguf.meta("tokenizer.ggml.add_bos_token");
    add_bos_ = add_bos ? add_bos->as_bool(false) : (model_ == "llama");
    if (const MetaValue* v = gguf.meta("tokenizer.ggml.add_dummy_prefix"))
        add_dummy_prefix_ = v->as_bool(true);
    if (const MetaValue* v = gguf.meta("tokenizer.ggml.remove_extra_whitespaces"))
        remove_extra_whitespaces_ = v->as_bool(false);
}

const std::string& Tokenizer::token_text(int32_t id) const {
    static const std::string empty;
    if (id < 0 || static_cast<size_t>(id) >= tokens_.size()) return empty;
    return tokens_[static_cast<size_t>(id)];
}

std::vector<int32_t> Tokenizer::encode(const std::string& text, bool use_add_bos) const {
    if (text.size() > 8u * 1024 * 1024)
        throw GgufError("prompt text too large to tokenize");
    std::vector<int32_t> ids;
    if (use_add_bos && add_bos_ && bos_ >= 0) ids.push_back(bos_);
    std::vector<int32_t> body =
        (model_ == "llama") ? encode_llama(text) : encode_gpt2(text);
    ids.insert(ids.end(), body.begin(), body.end());
    return ids;
}

std::vector<int32_t> Tokenizer::encode_gpt2(const std::string& text) const {
    std::vector<int32_t> out;
    for (const std::string& chunk : pretokenize(text)) {
        if (chunk.size() <= 256) {
            std::lock_guard<std::mutex> lk(cache_mu_);
            auto it = chunk_cache_.find(chunk);
            if (it != chunk_cache_.end()) {
                out.insert(out.end(), it->second.begin(), it->second.end());
                continue;
            }
        }
        std::vector<int32_t> chunk_ids;
        // Map chunk bytes to byte-level alphabet symbols.
        std::vector<std::string> syms;
        syms.reserve(chunk.size());
        for (uint8_t b : chunk)
            syms.push_back(utf8_encode(byte_map().byte_to_cp[b]));
        syms = bpe_merge(std::move(syms),
                         [&](const std::string& a, const std::string& b) -> int64_t {
                             auto it = merge_rank_.find(a + '\x01' + b);
                             return it == merge_rank_.end() ? kNoMerge : it->second;
                         });
        for (const std::string& s : syms) {
            auto it = token_to_id_.find(s);
            if (it != token_to_id_.end()) { chunk_ids.push_back(it->second); continue; }
            // Unknown merged symbol: fall back to its individual bytes
            // instead of silently dropping the text.
            for (uint32_t cp : utf8_decode(s)) {
                auto bit = byte_map().cp_to_byte.find(cp);
                bool emitted = false;
                if (bit != byte_map().cp_to_byte.end()) {
                    auto sit = token_to_id_.find(
                        utf8_encode(byte_map().byte_to_cp[bit->second]));
                    if (sit != token_to_id_.end()) {
                        chunk_ids.push_back(sit->second);
                        emitted = true;
                    }
                }
                if (!emitted && unk_ >= 0) chunk_ids.push_back(unk_);
            }
        }
        if (chunk.size() <= 256) {
            std::lock_guard<std::mutex> lk(cache_mu_);
            if (chunk_cache_.size() >= 4096) chunk_cache_.clear();
            chunk_cache_.emplace(chunk, chunk_ids);
        }
        out.insert(out.end(), chunk_ids.begin(), chunk_ids.end());
    }
    return out;
}

std::vector<int32_t> Tokenizer::encode_llama(const std::string& text) const {
    // SentencePiece style: spaces become U+2581, then score-guided merges
    // over UTF-8 characters; unknown chars fall back to byte tokens <0xXX>.
    if (text.empty()) return {}; // no dummy-prefix token for empty text
    std::string src = text;
    if (remove_extra_whitespaces_) {
        // SentencePiece: collapse whitespace runs, trim both ends.
        std::string collapsed;
        bool in_ws = true; // trims leading
        for (char c : src) {
            bool ws = c == ' ' || c == '\t' || c == '\n' || c == '\r';
            if (ws) { in_ws = true; continue; }
            if (in_ws && !collapsed.empty()) collapsed += ' ';
            in_ws = false;
            collapsed += c;
        }
        src = std::move(collapsed);
        if (src.empty()) return {};
    }
    std::string norm;
    for (char c : src) {
        if (c == ' ') norm += "\xe2\x96\x81"; // U+2581
        else norm += c;
    }
    if (add_dummy_prefix_ && norm.rfind("\xe2\x96\x81", 0) != 0)
        norm = "\xe2\x96\x81" + norm;
    std::vector<std::string> syms;
    for (uint32_t cp : utf8_decode(norm)) syms.push_back(utf8_encode(cp));
    auto score_of = [&](const std::string& s) -> float {
        auto it = token_to_id_.find(s);
        if (it == token_to_id_.end()) return -std::numeric_limits<float>::infinity();
        size_t id = static_cast<size_t>(it->second);
        return id < scores_.size() ? scores_[id] : 0.0f;
    };
    // Highest score merges first; map to a smaller-is-better int64 key.
    // Scores are float; ordering by negated float bits is exact for
    // non-NaN values (NaN scores were sanitized to -inf at load).
    syms = bpe_merge(std::move(syms),
                     [&](const std::string& a, const std::string& b) -> int64_t {
                         float sc = score_of(a + b);
                         if (sc == -std::numeric_limits<float>::infinity())
                             return kNoMerge;
                         // Monotonic float->int64 transform, negated.
                         int32_t bits;
                         std::memcpy(&bits, &sc, 4);
                         int64_t ordered = bits >= 0
                             ? static_cast<int64_t>(bits)
                             : static_cast<int64_t>(INT32_MIN) - bits;
                         return -ordered;
                     });
    std::vector<int32_t> out;
    for (const std::string& s : syms) {
        auto it = token_to_id_.find(s);
        if (it != token_to_id_.end()) { out.push_back(it->second); continue; }
        // byte fallback
        for (uint8_t b : s) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "<0x%02X>", b);
            auto bit = token_to_id_.find(buf);
            if (bit != token_to_id_.end()) out.push_back(bit->second);
            else if (unk_ >= 0) out.push_back(unk_);
        }
    }
    return out;
}

std::string Tokenizer::decode_one(int32_t id) const {
    if (id < 0 || static_cast<size_t>(id) >= tokens_.size()) return "";
    int32_t type = static_cast<size_t>(id) < token_types_.size()
                       ? token_types_[static_cast<size_t>(id)] : 1;
    const std::string& tok = tokens_[static_cast<size_t>(id)];
    if (id == eos_) return ""; // EOS has no visible text, whatever its type
    if (type == 3) return ""; // control token: no visible text
    if (type == 6) {          // byte token <0xXX>, strict form only
        auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        if (tok.size() == 6 && tok[0] == '<' && tok[1] == '0' &&
            (tok[2] == 'x' || tok[2] == 'X') && tok[5] == '>' &&
            hex(tok[3]) >= 0 && hex(tok[4]) >= 0)
            return std::string(1, static_cast<char>(hex(tok[3]) * 16 + hex(tok[4])));
        return "";
    }
    if (model_ == "llama") {
        std::string s = tok;
        // U+2581 -> space
        std::string out;
        for (size_t i = 0; i < s.size();) {
            if (i + 2 < s.size() && static_cast<uint8_t>(s[i]) == 0xe2 &&
                static_cast<uint8_t>(s[i + 1]) == 0x96 &&
                static_cast<uint8_t>(s[i + 2]) == 0x81) {
                out += ' ';
                i += 3;
            } else {
                out += s[i++];
            }
        }
        return out;
    }
    // gpt2 byte-level: map codepoints back to bytes.
    std::string out;
    for (uint32_t cp : utf8_decode(tok)) {
        auto it = byte_map().cp_to_byte.find(cp);
        if (it != byte_map().cp_to_byte.end())
            out += static_cast<char>(it->second);
        else
            out += utf8_encode(cp);
    }
    return out;
}

std::string Tokenizer::decode(const std::vector<int32_t>& ids) const {
    std::string out;
    for (int32_t id : ids) out += decode_one(id);
    return out;
}

} // namespace engine

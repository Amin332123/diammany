#include "engine/gguf.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace engine {

// GGUF is a little-endian format and scalars are read with memcpy; refuse to
// build (rather than silently misparse) on a big-endian host.
static_assert(std::endian::native == std::endian::little,
              "GGUF parser requires a little-endian host");

namespace {
// Portable checked arithmetic (no __uint128_t: unavailable in MSVC / 32-bit).
bool mul_overflows(uint64_t a, uint64_t b) {
    return a != 0 && b > std::numeric_limits<uint64_t>::max() / a;
}
bool add_overflows(uint64_t a, uint64_t b) {
    return b > std::numeric_limits<uint64_t>::max() - a;
}
} // namespace

const char* tensor_type_name(TensorType t) {
    switch (t) {
        case TensorType::F32: return "F32";
        case TensorType::F16: return "F16";
        case TensorType::Q4_0: return "Q4_0";
        case TensorType::Q4_1: return "Q4_1";
        case TensorType::Q5_0: return "Q5_0";
        case TensorType::Q5_1: return "Q5_1";
        case TensorType::Q8_0: return "Q8_0";
        case TensorType::Q8_1: return "Q8_1";
        case TensorType::Q2_K: return "Q2_K";
        case TensorType::Q3_K: return "Q3_K";
        case TensorType::Q4_K: return "Q4_K";
        case TensorType::Q5_K: return "Q5_K";
        case TensorType::Q6_K: return "Q6_K";
        case TensorType::Q8_K: return "Q8_K";
        case TensorType::I8: return "I8";
        case TensorType::I16: return "I16";
        case TensorType::I32: return "I32";
        case TensorType::I64: return "I64";
        case TensorType::F64: return "F64";
        case TensorType::BF16: return "BF16";
    }
    return "UNKNOWN";
}

uint64_t tensor_block_elems(TensorType t) {
    switch (t) {
        case TensorType::F32: case TensorType::F16: case TensorType::BF16:
        case TensorType::I8: case TensorType::I16: case TensorType::I32:
        case TensorType::I64: case TensorType::F64:
            return 1;
        case TensorType::Q4_0: case TensorType::Q4_1: case TensorType::Q5_0:
        case TensorType::Q5_1: case TensorType::Q8_0: case TensorType::Q8_1:
            return 32;
        case TensorType::Q2_K: case TensorType::Q3_K: case TensorType::Q4_K:
        case TensorType::Q5_K: case TensorType::Q6_K: case TensorType::Q8_K:
            return 256;
    }
    return 0;
}

uint64_t tensor_block_bytes(TensorType t) {
    // Layouts from the GGUF spec: scale(s) are F16 unless noted.
    switch (t) {
        case TensorType::F32: case TensorType::I32: return 4;
        case TensorType::F16: case TensorType::BF16: case TensorType::I16: return 2;
        case TensorType::I8: return 1;
        case TensorType::I64: case TensorType::F64: return 8;
        case TensorType::Q4_0: return 2 + 16;          // d + 32 nibbles
        case TensorType::Q4_1: return 2 + 2 + 16;      // d + m + nibbles
        case TensorType::Q5_0: return 2 + 4 + 16;      // d + qh + nibbles
        case TensorType::Q5_1: return 2 + 2 + 4 + 16;  // d + m + qh + nibbles
        case TensorType::Q8_0: return 2 + 32;          // d + 32 int8
        case TensorType::Q8_1: return 2 + 2 + 32;      // d + s + 32 int8
        case TensorType::Q2_K: return 16 + 16 + 64 + 2 + 2;   // scales,mins,qs,d,dmin
        case TensorType::Q3_K: return 32 + 64 + 12 + 2;       // hmask,qs,scales,d
        case TensorType::Q4_K: return 2 + 2 + 12 + 128;       // d,dmin,scales,qs
        case TensorType::Q5_K: return 2 + 2 + 12 + 32 + 128;  // d,dmin,scales,qh,qs
        case TensorType::Q6_K: return 128 + 64 + 16 + 2;      // ql,qh,scales,d
        case TensorType::Q8_K: return 4 + 256 + 32;           // d(F32),qs,bsums
    }
    return 0;
}

uint64_t tensor_bytes(TensorType t, uint64_t n_elems) {
    uint64_t be = tensor_block_elems(t);
    uint64_t bb = tensor_block_bytes(t);
    if (be == 0 || bb == 0)
        throw GgufError(std::string("unknown tensor type ") +
                        std::to_string(static_cast<uint32_t>(t)));
    if (n_elems % be != 0)
        throw GgufError(std::string("tensor element count ") + std::to_string(n_elems) +
                        " not divisible by block size " + std::to_string(be) +
                        " for type " + tensor_type_name(t));
    if (mul_overflows(n_elems / be, bb))
        throw GgufError("tensor byte size overflow");
    return (n_elems / be) * bb;
}

int64_t MetaValue::as_i64(int64_t dflt) const {
    if (auto* v = std::get_if<int64_t>(&scalar)) return *v;
    if (auto* v = std::get_if<uint64_t>(&scalar))
        return *v <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                   ? static_cast<int64_t>(*v) : dflt;
    if (auto* v = std::get_if<double>(&scalar)) {
        // Casting NaN/inf/out-of-range double to int64 is UB; use default.
        // (double)INT64_MAX rounds up to 2^63, hence the strict upper bound.
        if (!std::isfinite(*v) || *v < -9223372036854775808.0 ||
            *v >= 9223372036854775808.0)
            return dflt;
        return static_cast<int64_t>(*v);
    }
    return dflt;
}
uint64_t MetaValue::as_u64(uint64_t dflt) const {
    if (auto* v = std::get_if<uint64_t>(&scalar)) return *v;
    if (auto* v = std::get_if<int64_t>(&scalar))
        return *v >= 0 ? static_cast<uint64_t>(*v) : dflt;
    if (auto* v = std::get_if<double>(&scalar)) {
        if (!std::isfinite(*v) || *v < 0.0 || *v >= 18446744073709551616.0)
            return dflt;
        return static_cast<uint64_t>(*v);
    }
    return dflt;
}
double MetaValue::as_f64(double dflt) const {
    if (auto* v = std::get_if<double>(&scalar)) return *v;
    if (auto* v = std::get_if<int64_t>(&scalar)) return static_cast<double>(*v);
    if (auto* v = std::get_if<uint64_t>(&scalar)) return static_cast<double>(*v);
    return dflt;
}
bool MetaValue::as_bool(bool dflt) const {
    if (auto* v = std::get_if<bool>(&scalar)) return *v;
    return dflt;
}
const std::string* MetaValue::as_string() const {
    return std::get_if<std::string>(&scalar);
}

namespace {

// Bounds-checked cursor over the mapped file. Every read checks remaining
// bytes; running out throws GgufError("truncated ...").
// Anti-amplification budget for metadata: a small crafted file must not
// expand into gigabytes of MetaValue/string objects on a low-end machine.
// Real models stay far below these caps (largest vocabs ~256k tokens plus
// ~256k merges plus scores/types is ~1M array elements total).
struct MetaBudget {
    uint64_t array_elems = 0;
    uint64_t string_bytes = 0;
    static constexpr uint64_t kMaxArrayElems = 4ull * 1024 * 1024;
    static constexpr uint64_t kMaxStringBytes = 256ull * 1024 * 1024;
};

struct Cursor {
    const uint8_t* p;
    const uint8_t* end;
    const char* what;
    MetaBudget* budget = nullptr;

    uint64_t remaining() const { return static_cast<uint64_t>(end - p); }

    void need(uint64_t n) const {
        if (static_cast<uint64_t>(end - p) < n)
            throw GgufError(std::string("truncated file while reading ") + what);
    }
    template <typename T> T read() {
        need(sizeof(T));
        T v;
        std::memcpy(&v, p, sizeof(T));
        p += sizeof(T);
        return v;
    }
    std::string read_string() {
        uint64_t len = read<uint64_t>();
        if (len > 64ull * 1024 * 1024)
            throw GgufError(std::string("unreasonable string length in ") + what);
        need(len);
        if (budget) {
            budget->string_bytes += len;
            if (budget->string_bytes > MetaBudget::kMaxStringBytes)
                throw GgufError("metadata strings exceed total size budget");
        }
        std::string s(reinterpret_cast<const char*>(p), static_cast<size_t>(len));
        p += len;
        return s;
    }
};

MetaValue read_meta_value(Cursor& c, MetaType type, int depth);

MetaValue read_scalar(Cursor& c, MetaType type) {
    MetaValue v;
    v.type = type;
    switch (type) {
        case MetaType::U8: v.scalar = static_cast<uint64_t>(c.read<uint8_t>()); break;
        case MetaType::I8: v.scalar = static_cast<int64_t>(c.read<int8_t>()); break;
        case MetaType::U16: v.scalar = static_cast<uint64_t>(c.read<uint16_t>()); break;
        case MetaType::I16: v.scalar = static_cast<int64_t>(c.read<int16_t>()); break;
        case MetaType::U32: v.scalar = static_cast<uint64_t>(c.read<uint32_t>()); break;
        case MetaType::I32: v.scalar = static_cast<int64_t>(c.read<int32_t>()); break;
        case MetaType::F32: v.scalar = static_cast<double>(c.read<float>()); break;
        case MetaType::Bool: {
            uint8_t b = c.read<uint8_t>();
            if (b > 1) throw GgufError("invalid bool byte in metadata");
            v.scalar = b != 0;
            break;
        }
        case MetaType::String: v.scalar = c.read_string(); break;
        case MetaType::U64: v.scalar = c.read<uint64_t>(); break;
        case MetaType::I64: v.scalar = c.read<int64_t>(); break;
        case MetaType::F64: v.scalar = c.read<double>(); break;
        case MetaType::Array:
            throw GgufError("internal: array read as scalar");
    }
    return v;
}

MetaValue read_meta_value(Cursor& c, MetaType type, int depth) {
    if (type != MetaType::Array) return read_scalar(c, type);
    if (depth > 0) throw GgufError("nested metadata arrays are not supported");
    MetaValue v;
    v.type = MetaType::Array;
    uint32_t elem = c.read<uint32_t>();
    if (elem > static_cast<uint32_t>(MetaType::F64))
        throw GgufError("invalid metadata array element type " + std::to_string(elem));
    if (static_cast<MetaType>(elem) == MetaType::Array)
        throw GgufError("nested metadata arrays are not supported");
    v.array_elem_type = static_cast<MetaType>(elem);
    uint64_t count = c.read<uint64_t>();
    // Each element occupies at least min_elem_bytes in the file, so a count
    // larger than the remaining bytes can hold is certainly corrupt; reject
    // before allocating anything. The global budget caps total expansion.
    uint64_t min_elem_bytes = 1;
    switch (v.array_elem_type) {
        case MetaType::U16: case MetaType::I16: min_elem_bytes = 2; break;
        case MetaType::U32: case MetaType::I32: case MetaType::F32:
            min_elem_bytes = 4; break;
        case MetaType::U64: case MetaType::I64: case MetaType::F64:
        case MetaType::String: min_elem_bytes = 8; break;
        default: break;
    }
    if (count > c.remaining() / min_elem_bytes)
        throw GgufError("metadata array length " + std::to_string(count) +
                        " exceeds remaining file size (truncated or corrupt)");
    if (c.budget) {
        c.budget->array_elems += count;
        if (c.budget->array_elems > MetaBudget::kMaxArrayElems)
            throw GgufError("metadata arrays exceed total element budget");
    }
    // Bounded reserve: vector growth is amortized; never pre-allocate for a
    // count we have not read yet.
    v.array.reserve(static_cast<size_t>(std::min<uint64_t>(count, 65536)));
    for (uint64_t i = 0; i < count; ++i)
        v.array.push_back(read_meta_value(c, v.array_elem_type, depth + 1));
    return v;
}

uint64_t align_up(uint64_t v, uint64_t a) {
    // a is a power of two <= 4096 (validated); v <= file size.
    if (add_overflows(v, a - 1)) throw GgufError("alignment overflow");
    return (v + a - 1) / a * a;
}

// UTF-8 -> UTF-16 for CreateFileW so non-ANSI model paths open on Windows.
#ifdef _WIN32
std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) throw GgufError("model path is not valid UTF-8: " + s);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                        static_cast<int>(s.size()), w.data(), n);
    return w;
}
#endif

} // namespace

GgufFile::GgufFile(const std::string& path) {
#ifdef _WIN32
    // Windows: CreateFile + CreateFileMapping + MapViewOfFile (mmap twin).
    std::wstring wpath = utf8_to_wide(path);
    HANDLE fh = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fh == INVALID_HANDLE_VALUE) throw GgufError("cannot open file: " + path);
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(fh, &sz) || sz.QuadPart < 0) {
        CloseHandle(fh); throw GgufError("cannot stat file: " + path);
    }
    file_size_ = static_cast<uint64_t>(sz.QuadPart);
    if (file_size_ < 24) {
        CloseHandle(fh); throw GgufError("file too small to be GGUF: " + path);
    }
    HANDLE mh = CreateFileMappingW(fh, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mh) { CloseHandle(fh); throw GgufError("cannot map file: " + path); }
    void* m = MapViewOfFile(mh, FILE_MAP_READ, 0, 0, 0);
    if (!m) {
        CloseHandle(mh); CloseHandle(fh);
        throw GgufError("cannot map file: " + path);
    }
    file_handle_ = fh; mapping_handle_ = mh;
    map_ = static_cast<const uint8_t*>(m);
#else
    fd_ = ::open(path.c_str(), O_RDONLY);
    if (fd_ < 0) throw GgufError("cannot open file: " + path);
    struct stat st {};
    if (::fstat(fd_, &st) != 0 || st.st_size < 0) {
        ::close(fd_); fd_ = -1;
        throw GgufError("cannot stat file: " + path);
    }
    file_size_ = static_cast<uint64_t>(st.st_size);
    if (file_size_ < 24) {
        ::close(fd_); fd_ = -1;
        throw GgufError("file too small to be GGUF: " + path);
    }
    void* m = ::mmap(nullptr, file_size_, PROT_READ, MAP_PRIVATE, fd_, 0);
    if (m == MAP_FAILED) {
        ::close(fd_); fd_ = -1;
        throw GgufError("cannot mmap file: " + path);
    }
    map_ = static_cast<const uint8_t*>(m);
#endif

    try {
        MetaBudget budget;
        Cursor c{map_, map_ + file_size_, "header", &budget};
        uint32_t magic = c.read<uint32_t>();
        if (magic != 0x46554747u) // "GGUF" little-endian
            throw GgufError("bad magic: not a GGUF file: " + path);
        version_ = c.read<uint32_t>();
        if (version_ < 2 || version_ > 3)
            throw GgufError("unsupported GGUF version " + std::to_string(version_));
        uint64_t tensor_count = c.read<uint64_t>();
        uint64_t kv_count = c.read<uint64_t>();
        // Counts must be plausible for the file size: each metadata entry
        // is >= 13 bytes on disk, each tensor info >= 24 bytes. This stops
        // a 24-byte header from claiming a million entries.
        if (tensor_count > 1000000 || kv_count > 1000000 ||
            kv_count > file_size_ / 13 || tensor_count > file_size_ / 24)
            throw GgufError("unreasonable tensor/metadata count in header");

        c.what = "metadata";
        for (uint64_t i = 0; i < kv_count; ++i) {
            std::string key = c.read_string();
            uint32_t vt = c.read<uint32_t>();
            if (vt > static_cast<uint32_t>(MetaType::F64))
                throw GgufError("invalid metadata value type " + std::to_string(vt) +
                                " for key '" + key + "'");
            if (meta_.find(key) != meta_.end())
                throw GgufError("duplicate metadata key '" + key + "'");
            meta_.emplace(key, read_meta_value(c, static_cast<MetaType>(vt), 0));
        }

        if (const MetaValue* al = meta("general.alignment")) {
            // Wrong-typed alignment must not silently default: offsets in
            // the file were computed with the real value.
            switch (al->type) {
                case MetaType::U8: case MetaType::I8: case MetaType::U16:
                case MetaType::I16: case MetaType::U32: case MetaType::I32:
                case MetaType::U64: case MetaType::I64: break;
                default:
                    throw GgufError("general.alignment has non-integer type");
            }
            alignment_ = al->as_u64(0);
        }
        if (alignment_ == 0 || alignment_ > 4096 || (alignment_ & (alignment_ - 1)) != 0)
            throw GgufError("invalid general.alignment " + std::to_string(alignment_));

        c.what = "tensor info";
        // Reserve only what the remaining bytes could actually contain.
        tensors_.reserve(static_cast<size_t>(
            std::min<uint64_t>(tensor_count, c.remaining() / 24 + 1)));
        for (uint64_t i = 0; i < tensor_count; ++i) {
            TensorInfo t;
            t.name = c.read_string();
            uint32_t n_dims = c.read<uint32_t>();
            if (n_dims > 4)
                throw GgufError("tensor '" + t.name + "' has too many dims: " +
                                std::to_string(n_dims));
            // n_dims == 0 is a scalar tensor (1 element), as in ggml.
            uint64_t elems = 1;
            for (uint32_t d = 0; d < n_dims; ++d) {
                uint64_t dim = c.read<uint64_t>();
                if (dim == 0 || dim > (1ull << 40))
                    throw GgufError("tensor '" + t.name + "' has invalid dim " +
                                    std::to_string(dim));
                t.dims.push_back(dim);
                if (mul_overflows(elems, dim) || elems * dim > (1ull << 62))
                    throw GgufError("tensor '" + t.name + "' element count overflow");
                elems *= dim;
            }
            t.n_elems = elems;
            uint32_t tt = c.read<uint32_t>();
            t.type = static_cast<TensorType>(tt);
            if (tensor_block_elems(t.type) == 0)
                throw GgufError("tensor '" + t.name + "' has unknown type " +
                                std::to_string(tt));
            t.offset = c.read<uint64_t>();
            if (t.offset % alignment_ != 0)
                throw GgufError("tensor '" + t.name +
                                "' offset is not aligned to general.alignment");
            t.byte_size = tensor_bytes(t.type, t.n_elems);
            if (!tensor_index_.emplace(t.name, tensors_.size()).second)
                throw GgufError("duplicate tensor name '" + t.name + "'");
            tensors_.push_back(std::move(t));
        }

        uint64_t header_end = static_cast<uint64_t>(c.p - map_);
        uint64_t data_start = align_up(header_end, alignment_);
        if (data_start > file_size_ && !tensors_.empty())
            throw GgufError("truncated file: tensor data starts past end of file");
        for (auto& t : tensors_) {
            if (add_overflows(data_start, t.offset) ||
                add_overflows(data_start + t.offset, t.byte_size) ||
                data_start + t.offset + t.byte_size > file_size_)
                throw GgufError("tensor '" + t.name + "' data runs past end of file "
                                "(truncated or corrupt)");
            t.data = map_ + data_start + t.offset;
        }
        // Tensor data ranges must not partially overlap (one tensor aliasing
        // part of another is corrupt/confusing). An exact alias -- same
        // offset, size, type and dims, e.g. tied embeddings written twice --
        // is allowed.
        {
            std::vector<const TensorInfo*> by_off;
            by_off.reserve(tensors_.size());
            for (const auto& t : tensors_) by_off.push_back(&t);
            std::sort(by_off.begin(), by_off.end(),
                      [](const TensorInfo* a, const TensorInfo* b) {
                          return a->offset < b->offset;
                      });
            for (size_t i = 1; i < by_off.size(); ++i) {
                const TensorInfo* prev = by_off[i - 1];
                const TensorInfo* cur = by_off[i];
                if (cur->offset < prev->offset + prev->byte_size) {
                    bool exact_alias = cur->offset == prev->offset &&
                                       cur->byte_size == prev->byte_size &&
                                       cur->type == prev->type &&
                                       cur->dims == prev->dims;
                    if (!exact_alias)
                        throw GgufError("tensor '" + cur->name +
                                        "' data overlaps tensor '" + prev->name + "'");
                }
            }
        }
    } catch (...) {
        unmap();
        throw;
    }
}

void GgufFile::unmap() {
    if (!map_) return;
#ifdef _WIN32
    UnmapViewOfFile(map_);
    if (mapping_handle_) CloseHandle(static_cast<HANDLE>(mapping_handle_));
    if (file_handle_) CloseHandle(static_cast<HANDLE>(file_handle_));
    mapping_handle_ = file_handle_ = nullptr;
#else
    ::munmap(const_cast<uint8_t*>(map_), file_size_);
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
#endif
    map_ = nullptr;
}

GgufFile::~GgufFile() { unmap(); }

const TensorInfo* GgufFile::find_tensor(const std::string& name) const {
    auto it = tensor_index_.find(name);
    return it == tensor_index_.end() ? nullptr : &tensors_[it->second];
}

const MetaValue* GgufFile::meta(const std::string& key) const {
    auto it = meta_.find(key);
    return it == meta_.end() ? nullptr : &it->second;
}
std::string GgufFile::meta_string(const std::string& key, const std::string& dflt) const {
    const MetaValue* v = meta(key);
    if (v && v->as_string()) return *v->as_string();
    return dflt;
}
int64_t GgufFile::meta_i64(const std::string& key, int64_t dflt) const {
    const MetaValue* v = meta(key);
    return v ? v->as_i64(dflt) : dflt;
}
double GgufFile::meta_f64(const std::string& key, double dflt) const {
    const MetaValue* v = meta(key);
    return v ? v->as_f64(dflt) : dflt;
}

} // namespace engine

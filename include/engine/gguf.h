#pragma once
// GGUF file parser, written from scratch from the GGUF format specification.
// Supports: header, metadata key/values (all types), tensor infos, alignment,
// memory-mapped tensor data. All corrupt/truncated input produces a clean
// error (exception with message), never a crash.
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace engine {

struct GgufError : std::runtime_error { using std::runtime_error::runtime_error; };

// GGUF metadata value types (spec order).
enum class MetaType : uint32_t {
    U8 = 0, I8 = 1, U16 = 2, I16 = 3, U32 = 4, I32 = 5, F32 = 6, Bool = 7,
    String = 8, Array = 9, U64 = 10, I64 = 11, F64 = 12
};

// GGUF tensor element types we know the byte layout of.
enum class TensorType : uint32_t {
    F32 = 0, F16 = 1, Q4_0 = 2, Q4_1 = 3, Q5_0 = 6, Q5_1 = 7, Q8_0 = 8,
    Q8_1 = 9, Q2_K = 10, Q3_K = 11, Q4_K = 12, Q5_K = 13, Q6_K = 14,
    Q8_K = 15, I8 = 24, I16 = 25, I32 = 26, I64 = 27, F64 = 28, BF16 = 30
};

const char* tensor_type_name(TensorType t);
// Elements per quantization block (1 for plain types), 0 if unknown type.
uint64_t tensor_block_elems(TensorType t);
// Bytes per block, 0 if unknown type.
uint64_t tensor_block_bytes(TensorType t);
// Total bytes for n elements, or throws GgufError if type unknown / n not
// divisible by block size.
uint64_t tensor_bytes(TensorType t, uint64_t n_elems);

struct MetaValue {
    MetaType type = MetaType::U32;
    // Scalar payload (ints widened to int64/uint64, floats to double).
    std::variant<int64_t, uint64_t, double, bool, std::string> scalar;
    // Array payload.
    MetaType array_elem_type = MetaType::U32;
    std::vector<MetaValue> array; // elements are scalars (no nested arrays in spec use)

    int64_t as_i64(int64_t dflt) const;
    uint64_t as_u64(uint64_t dflt) const;
    double as_f64(double dflt) const;
    bool as_bool(bool dflt) const;
    const std::string* as_string() const;
};

struct TensorInfo {
    std::string name;
    std::vector<uint64_t> dims; // GGUF order: dims[0] is the contiguous dim
    TensorType type = TensorType::F32;
    uint64_t offset = 0;        // relative to data start
    uint64_t n_elems = 0;
    uint64_t byte_size = 0;
    const uint8_t* data = nullptr; // into the mmap, valid while GgufFile lives
};

// Lifetime: TensorInfo::data points into this object's memory map, so a
// GgufFile must outlive every Model/Tokenizer built from it and must not be
// moved while they exist (copy/move are deleted). The GGUF format is
// little-endian; big-endian hosts are rejected at compile time in gguf.cpp.
// Note (POSIX): if the file is truncated by another process after mapping,
// touching the missing pages raises SIGBUS -- do not truncate a model file
// while it is loaded. (Windows opens with FILE_SHARE_READ, which prevents
// truncation/deletion while mapped.)
class GgufFile {
public:
    // Opens and parses. Throws GgufError on any problem.
    explicit GgufFile(const std::string& path);
    ~GgufFile();
    GgufFile(const GgufFile&) = delete;
    GgufFile& operator=(const GgufFile&) = delete;
    GgufFile(GgufFile&&) = delete;
    GgufFile& operator=(GgufFile&&) = delete;

    uint32_t version() const { return version_; }
    uint64_t alignment() const { return alignment_; }
    uint64_t file_size() const { return file_size_; }
    const std::map<std::string, MetaValue>& metadata() const { return meta_; }
    const std::vector<TensorInfo>& tensors() const { return tensors_; }
    const TensorInfo* find_tensor(const std::string& name) const;

    // Metadata convenience getters with defaults.
    std::string meta_string(const std::string& key, const std::string& dflt = "") const;
    int64_t meta_i64(const std::string& key, int64_t dflt) const;
    double meta_f64(const std::string& key, double dflt) const;
    const MetaValue* meta(const std::string& key) const;

private:
    void unmap();
#ifdef _WIN32
    void* file_handle_ = nullptr;    // HANDLE
    void* mapping_handle_ = nullptr; // HANDLE
#else
    int fd_ = -1;
#endif
    const uint8_t* map_ = nullptr;
    uint64_t file_size_ = 0;
    uint32_t version_ = 0;
    uint64_t alignment_ = 32;
    std::map<std::string, MetaValue> meta_;
    std::vector<TensorInfo> tensors_;
    std::unordered_map<std::string, size_t> tensor_index_; // name -> tensors_ idx
};

} // namespace engine

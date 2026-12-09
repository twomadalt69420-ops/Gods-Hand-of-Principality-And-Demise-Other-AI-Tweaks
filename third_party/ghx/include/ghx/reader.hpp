#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace ghx {
struct NoteRecord {
    std::uint32_t section;
    // Exact decoded JSON array, valid only during the callback.
    std::string_view json;
};
// Validate a single JSON note array without numeric rounding.
void validate_note_json(std::string_view);
using NoteVisitor = std::function<void(const NoteRecord&)>;
inline constexpr std::uint64_t default_note_budget = 10000000;
class Reader {
public:
    explicit Reader(const std::filesystem::path& path);
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    unsigned revision() const noexcept { return revision_; }
    const std::vector<std::array<std::string,3>>& temporal_index() const noexcept { return temporal_; }
    std::uint64_t declared_notes() const noexcept { return total_; }
    std::size_t blocks() const noexcept { return offsets_.size(); }
    const std::string& manifest_json() const noexcept { return manifest_; }
    // Visit one block, checking its hash, framing and records. Does not
    // establish integrity of other blocks or the declared global count.
    std::uint64_t visit_block(std::size_t index, const NoteVisitor& visitor = {},
                              std::uint64_t budget = default_note_budget);
    // Verify every block and the global count/order. Streaming callbacks are
    // not transactional: a later error can invalidate the whole operation.
    std::uint64_t visit_all(const NoteVisitor& visitor = {},
                            std::uint64_t budget = default_note_budget);
private:
    std::ifstream file_;
    unsigned revision_ = 1;
    std::vector<std::array<std::string,3>> temporal_;
    std::uint64_t manifest_offset_ = 0, total_ = 0;
    std::string manifest_;
    std::vector<std::uint64_t> offsets_;
    std::vector<bool> section_notes_;
};
}

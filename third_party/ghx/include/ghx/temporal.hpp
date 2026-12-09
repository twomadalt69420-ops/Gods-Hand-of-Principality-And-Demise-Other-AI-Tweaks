#pragma once
#include "ghx/reader.hpp"
#include <memory>

namespace ghx {
// Exact min start, max start, max endpoint for a raw record block.
std::array<std::string,3> temporal_bounds(std::string_view raw);
// Incremental exact bounds over structurally validated note arrays.
// Only the three extrema are retained, independent of the record count.
class TemporalBoundsAccumulator {
public:
    TemporalBoundsAccumulator();
    ~TemporalBoundsAccumulator();
    TemporalBoundsAccumulator(const TemporalBoundsAccumulator&)=delete;
    TemporalBoundsAccumulator& operator=(const TemporalBoundsAccumulator&)=delete;
    void add(std::string_view note);
    std::array<std::string,3> finish() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
void validate_temporal_bounds(const std::array<std::string,3>& bounds);
void compare_temporal_bounds(const std::array<std::string,3>& expected,const std::array<std::string,3>& actual);
struct StreamingOptions {
    std::uint64_t max_notes = default_note_budget;
    std::size_t cache_bytes = 32u << 20;
    std::size_t index_bytes = 64u << 20;
    bool trust_embedded_index = false; // opt-in, not full validation
    unsigned workers = 2; // bounded to 1..4
    bool reuse_decoded_blocks = true; // one exact decoded window, separate from query LRU
    unsigned validation_workers=1; // opt-in parallel paged admission
    std::size_t validation_buffer_bytes=64u<<20;
};
enum class QueryMode { starts, overlaps };
// Shift only the timestamp token, using bounded exact decimal arithmetic.
std::string shift_note_time(std::string_view note,std::int64_t delta_ms);
// Exact relative edits to the first three fields. Unchanged tokens and all
// other bytes are preserved. Lane and resulting duration must be nonnegative
// if edited; no gameplay lane wrapping or section reassignment is implicit.
std::string transform_note(std::string_view note,std::int64_t time_delta,
                           std::int64_t lane_delta,std::int64_t sustain_delta);
// Match one structurally validated note with the archive's exact decimal semantics.
bool note_matches_interval(std::string_view note,std::string_view begin,
                           std::string_view end,QueryMode mode=QueryMode::starts);
// Physical identity within an immutable GHX archive. No timestamp-based
// deduplication: equal notes have distinct block/row addresses.
struct RecordAddress { std::size_t block=0; std::uint64_t row=0; };
struct PagePosition {
    RecordAddress next{};
    bool done=false;
    std::size_t byte_offset=0; // continuation token, returned by page()
};
using PageVisitor=std::function<void(RecordAddress,const NoteRecord&)>;
// Called once with the same reader's manifest before full record admission.
using ManifestVisitor=std::function<void(std::string_view)>;
struct StreamingStats {
    std::uint64_t hits=0, misses=0, decoded_blocks=0, evictions=0;
    std::size_t cached_bytes=0, cached_blocks=0;
    std::size_t page_summaries=0; // zero if no summary or budget fallback
};
class TemporalReader {
public:
    // Builds and validates an in-memory index by scanning every original
    // record once. The archive must remain immutable for this object's life.
    // The optional visitor sees every record in physical order during full
    // admission. Results are provisional until construction succeeds. It is
    // incompatible with trust_embedded_index; it is not called on queries.
    explicit TemporalReader(const std::filesystem::path&, StreamingOptions = {}, const NoteVisitor& admission = {}, const AddressedVisitor& addressed = {}, const ManifestVisitor& metadata = {}, const SectionPageVisitor& sections = {});
    ~TemporalReader();
    TemporalReader(const TemporalReader&) = delete;
    TemporalReader& operator=(const TemporalReader&) = delete;
    bool fully_verified() const noexcept;
    std::uint64_t notes() const noexcept; // declared count when not fully verified
    std::size_t blocks() const noexcept;
    const std::string& manifest_json() const noexcept;
    unsigned revision() const noexcept;
    std::uint64_t sections() const noexcept;
    std::uint64_t section_pages() const noexcept;
    std::size_t section_page_rows() const noexcept;
    std::string section_page_json(std::uint64_t page);
    // Exact decimal timestamp comparison, [begin,end), archive order.
    // Includes duplicates and unsorted notes; overlaps includes active positive sustains.
    std::uint64_t query(std::string_view begin, std::string_view end,
                        const NoteVisitor& visitor = {},
                        std::uint64_t budget = default_note_budget,
                        QueryMode mode = QueryMode::starts);
    // Continue a single [begin,end) query in physical archive order. Position
    // starts at {0,0,false}; reuse only with the same interval/mode. Stop before
    // the first unreturned match, even if it shares a timestamp. Byte budget
    // charges canonical raw framing (8 bytes) plus exact JSON per record.
    // An individually oversized record is an error, not an empty infinite page.
    PagePosition page(std::string_view begin,std::string_view end,PagePosition position,
                      std::uint64_t max_records,std::size_t max_bytes,
                      const PageVisitor& visitor,QueryMode mode=QueryMode::starts);
    // Explicit, synchronous look-ahead: up to max_blocks candidates,
    // decoded concurrently in bounded batches. No persistent background task.
    void prefetch(std::string_view begin, std::string_view end,
                  std::size_t max_blocks = 4, QueryMode mode = QueryMode::starts);
    StreamingStats stats() const noexcept;
    DecodedWindowStats decoded_window_stats() const noexcept;
    void clear_cache() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

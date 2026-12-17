#pragma once
#include <array>
#include "ghx/codec.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace ghx {
namespace research { class GhxoReader; }
struct NoteRecord {
    std::uint32_t section;
    // Exact decoded JSON array, valid only during the callback.
    std::string_view json;
};
// Validate a single JSON note array without numeric rounding.
void validate_note_json(std::string_view);
std::vector<bool> chart_section_layout(std::string_view, std::size_t);
void validate_json_object(std::string_view, std::size_t);
void validate_json_value(std::string_view);
void validate_event_json(std::string_view);
void validate_events_json(std::string_view);
using NoteVisitor = std::function<void(const NoteRecord&)>;
using SectionPageVisitor = std::function<void(std::uint64_t,std::string_view)>;
using AddressedVisitor = std::function<void(std::size_t block,std::uint64_t row,std::size_t byte_offset,const NoteRecord&)>;
// A bounded, verified block snapshot produced only by Reader. Its original
// compressed bytes and validated raw records cannot be changed by callers.
class VerifiedBlock {
public:
    VerifiedBlock(VerifiedBlock&&)=default;
    VerifiedBlock& operator=(VerifiedBlock&&)=default;
    std::uint64_t notes() const noexcept {return count_;}
    std::uint32_t first_section() const noexcept {return first_;}
    std::uint32_t last_section() const noexcept {return last_;}
    void visit(const NoteVisitor&) const;
    bool reusable() const noexcept {return encoded_.size()>=52 && static_cast<unsigned char>(encoded_[4])!=27;}
    std::string_view raw_records() const noexcept {return raw_;}
private:
    VerifiedBlock()=default;
    friend class Reader;
    friend class Writer;
    std::string encoded_,raw_;
    std::shared_ptr<const ModelBank> source_models_;
    std::array<std::string,3> bounds_{};
    bool bounds_verified_=false;
    std::uint64_t count_=0;
    std::uint32_t first_=0,last_=0;
};
inline constexpr std::uint64_t default_note_budget = 10000000;
struct DecodedWindowStats {std::uint64_t hits=0,misses=0;};
class Reader {
public:
    explicit Reader(const std::filesystem::path& path,bool reuse_decoded_blocks=true);
    DecodedWindowStats decoded_window_stats() const noexcept {return decoded_stats_;}
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    unsigned revision() const noexcept { return wire_revision_; }
    unsigned base_revision() const noexcept { return revision_; }
    std::size_t directory_group_width() const noexcept { return group_width_; }
    std::string directory_entry(std::size_t page);
    std::uint64_t directory_offset() const noexcept {return directory_;}
    // Exact end of the contiguous physical note-block region in every revision.
    std::uint64_t note_region_end() const noexcept {return manifest_offset_;}
    std::string chart_json() const;
    const ModelBank& model_bank() const noexcept {return models_;}
    struct StoredSectionPage {std::string bytes;std::size_t raw_size;};
    StoredSectionPage stored_section_page(std::uint64_t page);
    const std::vector<std::array<std::string,3>>& temporal_index() const noexcept { return temporal_; }
    std::uint64_t declared_notes() const noexcept { return total_; }
    std::size_t blocks() const noexcept { return revision_>=3?paged_blocks_:offsets_.size(); }
    bool indexed() const noexcept { return revision_==2 || (revision_>=3 && paged_indexed_); }
    // Returns a copy, independent of the page cache lifetime.
    std::array<std::string,3> block_bounds(std::size_t index);
    std::size_t directory_pages() const noexcept { return page_count_; }
    std::size_t directory_page_rows() const noexcept { return page_rows_; }
    std::uint64_t sections() const noexcept {return revision_>=6?section_count_:section_notes_.size();}
    std::uint64_t section_pages() const noexcept {return section_pages_;}
    std::size_t section_page_rows() const noexcept {return section_rows_;}
    bool section_has_notes(std::uint64_t index);
    std::string section_page_json(std::uint64_t page);
    void validate_sections(const SectionPageVisitor& visitor={});
    // Rev6/7 root contains empty song.notes; sections live in authenticated pages.
    const std::string& manifest_json() const noexcept { return manifest_; }
    // Visit one block, checking its hash, framing and records. Does not
    // establish integrity of other blocks or the declared global count.
    std::uint64_t visit_block(std::size_t index, const NoteVisitor& visitor = {},
                              std::uint64_t budget = default_note_budget);
    VerifiedBlock read_verified_block(std::size_t index,std::uint64_t budget=default_note_budget);
    // Owned exact raw framing, only returned after full block validation.
    // Unlike VerifiedBlock, does not retain or reconstruct compressed bytes.
    std::string read_verified_raw_block(std::size_t index,std::uint64_t budget=default_note_budget);
    // Verify every block and the global count/order. Streaming callbacks are
    // not transactional: a later error can invalidate the whole operation.
    std::uint64_t visit_all(const NoteVisitor& visitor = {},
                            std::uint64_t budget = default_note_budget);
    std::uint64_t visit_all_addressed(const AddressedVisitor&,std::uint64_t budget=default_note_budget,const SectionPageVisitor& sections={});
    // Workers verify local frames; callbacks and global order are checked on caller thread.
    std::uint64_t visit_all_addressed_parallel(const AddressedVisitor&,std::uint64_t budget,
        unsigned workers,std::size_t byte_budget,const SectionPageVisitor& sections={});
private:
    friend class research::GhxoReader;
    Reader(const std::filesystem::path&,bool,std::uint64_t logical_size);
    struct Frame {
        unsigned codec;
        std::uint64_t count;
        std::size_t raw_size;
        std::string checksum,packed,header;
    };
    Frame read_frame(std::size_t,std::uint64_t,bool load_payload=true);
    std::uint64_t read_block(std::size_t,const NoteVisitor&,std::uint64_t,VerifiedBlock*,std::string* raw_result=nullptr);
    std::ifstream file_;
    unsigned revision_ = 1,wire_revision_=1;
    std::vector<std::array<std::string,3>> temporal_;
    std::uint64_t manifest_offset_ = 0, total_ = 0;
    std::string manifest_;
    std::vector<std::uint64_t> offsets_;
    std::vector<bool> section_notes_;
    struct PageRow { std::uint64_t offset; std::array<std::string,3> bounds; };
    std::vector<PageRow> page_cache_;
    std::size_t paged_blocks_=0,page_rows_=0,page_count_=0,cached_page_=static_cast<std::size_t>(-1);
    std::uint64_t directory_=0,directory_end_=0;
    std::size_t group_width_=0,group_count_=0,cached_group_=static_cast<std::size_t>(-1);
    std::vector<std::string> group_cache_;
    void load_group(std::size_t group);
    bool paged_indexed_=false;
    ModelBank models_{};
    std::shared_ptr<const ModelBank> snapshot_models_;
    bool reuse_decoded_blocks_=true;
    unsigned decoded_codec_=0;
    std::size_t decoded_size_=0;
    std::string decoded_packed_;
    std::shared_ptr<const std::string> decoded_window_;
    DecodedWindowStats decoded_stats_;
    std::uint64_t section_count_=0,section_pages_=0,section_start_=0,section_directory_=0;
    std::size_t section_rows_=0;
    std::uint64_t cached_section_page_=static_cast<std::uint64_t>(-1);
    std::vector<bool> section_page_notes_;
    std::string section_page_json_;
    void load_section_page(std::uint64_t page);
    void load_page(std::size_t page);
    std::uint64_t block_offset(std::size_t index);
};
}

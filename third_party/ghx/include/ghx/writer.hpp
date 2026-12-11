#pragma once
#include "ghx/encoder.hpp"
#include "ghx/reader.hpp"
#include <memory>
#include <ostream>
#include <vector>
namespace ghx {
// Internal optional cache of exact page-compression candidates. An empty
// result denotes that the ordinary encoder retained raw bytes.
using PageCompressionCache=std::function<std::string(unsigned,std::uint64_t,std::string_view,const std::function<std::string()>&)>;
struct WriterOptions {
    CompressionProfile profile=CompressionProfile::balanced;
    std::size_t block_size=1u<<20;
    unsigned workers=1;
    bool indexed=false;
    std::uint64_t max_notes=default_note_budget;
    bool compressed_manifest=false;
    std::size_t page_rows=0; // 0: flat revision 1/2, 1..4096: revision 3
    bool adaptive_blocks=false;
    bool compact_blocks=false; // revision 4, requires page_rows>0
    std::shared_ptr<const ModelBank> models; // revision 5/7, compact paged only
    std::size_t section_rows=0; // 1..4096: paged section metadata (revision 6/7)
    std::size_t directory_groups=0; // 0 or 16/64/256, compact paged revision 8
    bool reuse_identical_blocks=true; // exact encoder window cache, no wire change
    // Internal fixed-window checkpoint hook; single worker, no bank or cache.
    std::function<EncodedBlock(std::string_view,std::uint64_t)> checkpoint_encoder;
    std::function<std::vector<std::string>(std::string_view,std::uint64_t)> checkpoint_recover;
    std::function<void(std::string_view,std::uint64_t,const std::vector<std::string>&)> checkpoint_commit;
    PageCompressionCache page_compression_cache;
};
// Writes to a fresh binary stream. Caller owns publication/rollback and must
// discard output on failure. finish() takes a Psych JSON skeleton (empty
// sectionNotes arrays); append() takes one explicit JSON array per note.
struct WindowCacheStats {std::uint64_t hits=0,misses=0;};
class Writer {
public:
    explicit Writer(std::ostream&, WriterOptions={});
    ~Writer();
    Writer(const Writer&)=delete;
    Writer& operator=(const Writer&)=delete;
    void append(std::uint32_t section, std::string_view note);
    // Preserve a Reader-verified standalone compressed payload; reframe header
    // if needed, rebuild index and offsets. With preserve_model_payload,
    // copy a trained archive's exact payload only if the immutable source
    // bank equals the destination bank. Without it, trained blocks must
    // be re-encoded. The destination skeleton must support the section IDs.
    void append_verified_block(const VerifiedBlock&,bool preserve_model_payload=false);
    // Internal prefix recovery: decode, verify and reframe one ordinary BLK1.
    void append_checkpoint_frame(std::string_view frame);
    // Append one section skeleton in ordinal order. In paged mode finish()
    // takes a root skeleton with empty song.notes. Caller must verify output.
    void append_section(std::uint32_t section,std::string_view skeleton);
    std::uint64_t finish(std::string_view skeleton);
    // Counts raw encoding windows, not physical blocks or individual notes.
    WindowCacheStats window_cache_stats() const noexcept;
private:
    friend class research::GhxoReader;
    // Research-only reframe of an already verified source block. The caller
    // verifies the replacement inverse and the finished research archive.
    void append_indexed_research_block(const VerifiedBlock&,unsigned,std::string_view);
    // Private GHXO directory-only replay; caller verifies source and output.
    // Must not be mixed with ordinary append operations.
    void append_research_frame(unsigned,std::uint64_t,std::size_t,std::string_view,std::string_view);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Convert a Psych JSON source incrementally to a new GHX path. Destination
// must not exist. Validates the completed temporary file before publication.
struct JsonScanResult {std::uint64_t notes;std::string skeleton;};
using SectionVisitor=std::function<void(std::uint32_t,std::string_view)>;
// Stream validated exact note arrays; skeleton retains numeric/string tokens
// and object order, but removes insignificant metadata whitespace.
JsonScanResult scan_json(const std::filesystem::path&,const NoteVisitor&,
                         std::uint64_t budget=default_note_budget,const SectionVisitor& sections={});
std::uint64_t pack_json(const std::filesystem::path&, const std::filesystem::path&, WriterOptions={},
                        std::size_t verify_index_bytes=64u<<20,std::size_t verify_cache_bytes=32u<<20,
                        bool train_models=false,bool force_models=false);
struct ResumeResult {std::uint64_t notes=0,reused_blocks=0,new_blocks=0;bool paused=false,repaired_tail=false;
    std::uint64_t trained_reused_blocks=0,trained_new_blocks=0;bool training_started=false;
    bool histogram_reused=false;std::uint64_t histogram_blocks_scanned=0;
    std::uint64_t histogram_blocks_reused=0;bool histogram_paused=false,histogram_repaired_tail=false;
};
ResumeResult resume_pack_json(const std::filesystem::path&,const std::filesystem::path&,
                             const std::filesystem::path& journal,WriterOptions={},std::uint64_t stop_after=0,
                             std::size_t verify_index_bytes=64u<<20,std::size_t verify_cache_bytes=32u<<20,
                             bool train_models=false,bool force_models=false,
                             const std::filesystem::path& stage={},bool force_window_mode=false,std::uint64_t stop_after_histogram_blocks=0);
struct StageResult {std::uint64_t notes=0,sections=0;std::uintmax_t bytes=0;};
StageResult build_stage(const std::filesystem::path& source,const std::filesystem::path& destination,
                        std::uint64_t budget=default_note_budget);
struct StageIndexResult {std::uint64_t notes=0,sections=0,chunks=0,chunks_read=0,event_bytes_read=0;std::uintmax_t bytes=0;};
StageIndexResult build_stage_index(const std::filesystem::path& source,const std::filesystem::path& stage,
    const std::filesystem::path& index,std::uint64_t target=1048576,std::uint64_t budget=default_note_budget);
StageIndexResult verify_stage_index(const std::filesystem::path& source,const std::filesystem::path& stage,
    const std::filesystem::path& index,std::uint64_t budget=default_note_budget);
StageIndexResult extract_stage_records(const std::filesystem::path& source,const std::filesystem::path& stage,
    const std::filesystem::path& index,const std::filesystem::path& destination,std::uint64_t begin,std::uint64_t end,
    std::uint64_t budget=default_note_budget,bool trusted=false);
// Internal chunk encoder: returns exact ordinary BLK1 frames for a bounded input window.
std::vector<std::string> encode_checkpoint_window(std::string_view raw,std::uint64_t rows,WriterOptions);
struct PrefixResult {std::uint64_t notes=0,reused_chunks=0,new_chunks=0,blocks=0;bool paused=false;
    std::uint64_t reused_page_candidates=0,new_page_candidates=0;
    bool final_candidate_reused=false,final_candidate_saved=false;
    std::uint64_t encoded_windows=0,worker_threads_started=0;
};
PrefixResult prefix_pack_json(const std::filesystem::path& source,const std::filesystem::path& stage,
    const std::filesystem::path& index,const std::filesystem::path& destination,const std::filesystem::path& workspace,
    WriterOptions={},std::uint64_t stop_after=0,std::size_t verify_index_bytes=64u<<20,std::size_t verify_cache_bytes=32u<<20,bool persist_pages=false,bool persist_final=false,bool stop_before_validation=false);
// Write a candidate using histograms from an independently verified rev4
// baseline. Caller owns the private temporary stream and must verify the
// output against the intended ordered records before publication.
std::uint64_t write_trained_candidate(const std::filesystem::path& baseline,
                                      std::ostream&,std::string_view skeleton,WriterOptions);
struct GroupResult {
    std::uint64_t notes;
    std::uintmax_t source_bytes,bytes;
    int width; // -1 means unchanged source
    std::vector<std::pair<std::size_t,std::uintmax_t>> candidates;
};
// Reframe only the authenticated directory; keep the compressed note blocks.
void write_grouped_archive(Reader&,const std::filesystem::path&,std::ostream&,std::size_t width);
GroupResult reframe_groups(const std::filesystem::path&,const std::filesystem::path&,
                           std::vector<std::size_t> widths={0,16,64,256},
                           std::uint64_t max_notes=default_note_budget,bool force=false);
struct OptimizationResult {
    std::uint64_t notes=0;
    std::size_t block_size=0;
    std::uintmax_t bytes=0;
    std::size_t page_rows=0,section_rows=0,directory_groups=0;
    unsigned revision=0,base_revision=0;
    CompressionProfile profile=CompressionProfile::balanced;
    bool adaptive=false,compressed_manifest=false;
    std::uint64_t candidates=0,compression_passes=0,reused_layouts=0;
    std::uint64_t training_passes=0,reused_trained_layouts=0;
    std::uint64_t source_parse_passes=0,source_hash_passes=0;
    std::uint64_t checkpoint_reused=0,checkpoint_saved=0;bool paused=false;
    std::uint64_t checkpoint_windows_reused=0,checkpoint_windows_saved=0,checkpoint_histograms_reused=0;
    bool paused_inside_candidate=false,paused_inside_histogram=false;
    std::uint64_t checkpoint_histogram_blocks_reused=0,checkpoint_histogram_blocks_scanned=0;
    std::uint64_t checkpoint_journals_pruned=0,checkpoint_journal_bytes_removed=0;
    std::uint64_t checkpoint_objects_saved=0,checkpoint_objects_reused=0,checkpoint_object_bytes_saved=0,checkpoint_object_bytes_reused=0;
    std::uint64_t checkpoint_object_candidates_restored=0;
    std::uint64_t checkpoint_object_verify_only_passes=0,checkpoint_object_verify_only_bytes=0;
    std::uint64_t checkpoint_object_inline_hash_passes=0,checkpoint_object_inline_hash_bytes=0;
    std::uint64_t checkpoint_restore_cache_hits=0,checkpoint_restore_cache_hit_bytes=0,checkpoint_restore_cache_peak_bytes=0;
    std::uint64_t checkpoint_restore_cache_bypasses=0,checkpoint_restore_cache_bypass_bytes=0;
    std::uint64_t checkpoint_restore_prefix_hits=0,checkpoint_restore_prefix_bytes=0;
    std::uint64_t checkpoint_objects_pruned=0,checkpoint_object_bytes_removed=0;
};
struct OptimizationSearch {
    std::vector<std::size_t> block_sizes,page_targets,section_targets,group_targets;
    std::vector<CompressionProfile> profiles;
    bool compare_segments=false,compare_headers=false,compare_manifests=false,train=false;
    bool reuse_compressed_blocks=true; // false: independent full packs for regression/reference
    bool cache_source_metadata=true; // one verified metadata spool, no uncompressed note spool
    std::filesystem::path checkpoint_workspace;
    std::uint64_t stop_after_candidates=0;
    bool checkpoint_windows=false;
    bool prune_completed_journals=false;
    bool share_candidate_objects=false;
    bool prune_orphan_objects=false;
    std::uint64_t stop_after_windows=0,stop_after_histogram_blocks=0;
    std::uint64_t restore_object_cache_bytes=0; // opt-in, invocation-local verified payload cache
    bool restore_cache_protect_prefix=true; // avoid scan pollution from oversized archives
    bool restore_previous_prefix=false; // opt-in reuse of the previous private reconstructed archive
    std::size_t verify_index_bytes=64u<<20,verify_cache_bytes=32u<<20;
};
// Finite exhaustive search of compatible configurations; empty vectors use
// the supplied WriterOptions. No heuristic candidate pruning.
OptimizationResult optimize_json(const std::filesystem::path&, const std::filesystem::path&,
                                 WriterOptions, const OptimizationSearch&);
OptimizationResult optimize_json(const std::filesystem::path&, const std::filesystem::path&,
                                 WriterOptions, std::vector<std::size_t> block_sizes);
}

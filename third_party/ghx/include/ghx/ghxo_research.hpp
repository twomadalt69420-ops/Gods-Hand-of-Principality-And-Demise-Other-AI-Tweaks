#pragma once
#include "ghx/reader.hpp"
#include "ghx/compact_entropy_index_research.hpp"
#include "ghx/indexed_entropy_research.hpp"
#include "ghx/explicit_id_research.hpp"
#include <utility>
namespace ghx::research {
// Research-only GHXO v1–v5 reader. Immutable local file required.
// Full verification on construction; one bounded index page and note block cached.
class GhxoReader {
    using U=std::uint64_t;
public:
    struct CodecAudit {U blocks=0,notes=0,raw_bytes=0,payload_bytes=0,header_bytes=0;};
    struct PhysicalAudit {
        std::array<CodecAudit,256> codecs{};
        U notes=0,blocks=0,raw_bytes=0,payload_bytes=0,header_bytes=0,
          prefix_other_bytes=0,index_bytes=0,trailer_bytes=0,total_bytes=0,indexed_notes=0;
        U explicit_ids=0,logical_id_bits=0,packed_id_bytes=0,stored_page_bytes=0,
          explicit_directory_bytes=0,explicit_dictionary_bytes=0,explicit_header_bytes=0;
        std::array<U,13> width_counts{};
        std::array<U,5> stride_counts{}; // block counts at 256,1024,4096,16384,65536
        U max_raw_page_bytes=0,verified_id_pages=0;
        bool verified=false;
    };
private:
    PhysicalAudit audit_;
    std::filesystem::path path_;
    std::unique_ptr<Reader> reader_;
    unsigned version_=0,stride_=0;
    U physical_=0,prefix_=0,index_=0,entries_=0,pages_=0,directory_=0;
    std::filesystem::file_time_type mtime_;
    std::string record_hash_;
    // Invocation-local proof, created only after complete native validation.
    // No serialized trust token and no public bypass of archive verification.
    struct PrefixProof {U bytes,notes,blocks;std::string prefix_sha256,record_sha256;};
    struct FrameProof {U notes,blocks;std::string frames_sha256,metadata_sha256,record_sha256;};
    std::string frames_hash_,metadata_hash_;
    GhxoReader(const std::filesystem::path&,U budget,U authentication_bytes,const PrefixProof*,const FrameProof* = nullptr);
    struct VerifiedFrame {U first,count;std::array<unsigned char,32> digest;};
    std::vector<VerifiedFrame> verified_;
    bool authenticate_=false;
    U authenticated_loads_=0,replayed_loads_=0;
    using Pair=std::pair<U,U>;
    std::vector<Pair> page_;
    U page_id_=~U(0),cache_first_=0,cache_count_=0;
    std::unique_ptr<CompactEntropyView> entropy_;
    std::unique_ptr<IndexedEntropyView> multisymbol_;
    std::unique_ptr<ExplicitIdView> explicit_;
    std::string raw_;
    std::vector<std::size_t> offsets_;
    void stable() const;
    std::string bytes(U offset,std::size_t n);
    U page_offset(U);
    void load_page(U);
    Pair locator(U);
    static U append_global_index(Reader&,const std::filesystem::path& candidate,
                                 const std::filesystem::path& spool,U prefix_bytes,std::string_view prefix_hash,std::string_view record_hash,unsigned stride,U budget,unsigned version);

public:
    struct Location { U block,first,count,headers; };
    // Optional bounded metadata acceleration, never a chart-size restriction.
    // Zero disables the table and keeps sequential verification on cold loads.
    explicit GhxoReader(const std::filesystem::path&,U budget=default_note_budget,
                        U authentication_bytes=64ull*1024*1024);
    bool authenticated() const noexcept{return authenticate_;}
    U authentication_bytes() const noexcept{return U(verified_.capacity())*sizeof(VerifiedFrame);}
    U authenticated_loads() const noexcept{return authenticated_loads_;}
    U replayed_loads() const noexcept{return replayed_loads_;}
    struct WriteReport { U notes,blocks,prefix_bytes,index_bytes,total_bytes;std::string record_sha256; };
    // Research-only exact v1 wrapper. No overwriting an existing destination.
    static WriteReport embed_v1(const std::filesystem::path& source,const std::filesystem::path& destination,
                                unsigned stride=1024,U budget=default_note_budget);
    struct V2Report { WriteReport archive;U indexed_blocks,indexed_notes;std::string prefix_sha256,frames_sha256,metadata_sha256; };
    static V2Report embed_v2(const std::filesystem::path&,const std::filesystem::path&,
                            unsigned global_stride,unsigned local_stride,U budget=default_note_budget,
                            bool force_indexed=false,std::size_t page_rows=0);
    // Strict versions 3–5: explicit ID blocks only. Local stride 0 selects per block.
    // Page budget limits packed ID bytes, not total decoder memory.
    static WriteReport embed_v3(const std::filesystem::path&,const std::filesystem::path&,
                                unsigned global_stride,unsigned local_stride,U budget=default_note_budget,
                                std::size_t raw_target=4u<<20,unsigned version=3,std::size_t max_page_bytes=98304,
                                unsigned partition_tiles=1,unsigned adaptive_max_stride=65536);
    struct StrictCandidate {std::size_t raw_target;unsigned global_stride,local_stride;WriteReport report;unsigned partition_tiles=1;};
    struct StrictOptimization {StrictCandidate winner;std::vector<StrictCandidate> candidates;U prefix_builds=0,index_reuses=0;};
    static StrictOptimization optimize_v3(const std::filesystem::path&,const std::filesystem::path&,
        unsigned max_global_stride,unsigned max_local_stride,U budget=default_note_budget,unsigned version=3,
        unsigned max_partition_tiles=1);
    struct Candidate {std::size_t source_index,page_rows;unsigned global_stride,local_stride;V2Report report;};
private:
    static std::vector<V2Report> embed_v2_batch(const std::filesystem::path& source,
        const std::vector<std::filesystem::path>& destinations,unsigned global_stride,
        const std::vector<unsigned>& local_strides,U budget,bool force,std::size_t page_rows);
    static V2Report repage_v2(const std::filesystem::path&,const std::filesystem::path&,
                              unsigned global_stride,std::size_t page_rows,U budget,const V2Report& verified);
public:
    struct OptimizationReport {
        Candidate winner;std::vector<Candidate> candidates;
        U prefix_builds=0,global_index_builds=0,reused_prefixes=0,avoided_prefix_bytes=0;
        U entropy_selection_passes=0,repage_passes=0,reused_frames=0;
        U model_generation_passes=0,model_block_generations=0,model_block_reuses=0;
        U verified_prefix_reuses=0,avoided_record_visits=0;
        U verified_repage_reuses=0,avoided_repage_record_visits=0;
    };
    // Finite exhaustive search of complete physical files. All sources must
    // represent identical ordered records and chart metadata.
    static OptimizationReport optimize_v2(const std::vector<std::filesystem::path>& sources,
        const std::filesystem::path& destination,unsigned max_global_stride,unsigned max_local_stride,
        U budget=default_note_budget,bool force_indexed=false);
    // Bounded entropy-proxy partition proposal, followed by exact physical
    // GHXO comparison. Never substitutes a heuristic size for archive bytes.
    struct PartitionReport {U notes,source_blocks,blocks,windows,split_windows,bytes;std::string record_sha256;U exact_edges=0,exact_frame_bytes=0,coarse_frame_bytes=0,edge_cache_hits=0,refined_windows=0;};
    static PartitionReport repartition_source(const std::filesystem::path& source,
        const std::filesystem::path& destination,std::size_t window_bytes,unsigned tile_rows,U budget=default_note_budget,
        unsigned exact_local_stride=0,bool refine=false);
    // Jointly build coarse and refined seeds in one source traversal.
    static std::pair<PartitionReport,PartitionReport> repartition_pair(const std::filesystem::path& source,
        const std::filesystem::path& coarse,const std::filesystem::path& refined,std::size_t window_bytes,
        unsigned tile_rows,U budget,unsigned exact_local_stride);
private:
    static PartitionReport repartition_impl(const std::filesystem::path&,const std::filesystem::path&,
        std::size_t,unsigned,U,unsigned,bool,const std::filesystem::path*,PartitionReport*);
public:
    struct AdaptiveReport {PartitionReport partition;OptimizationReport optimization;};
    static AdaptiveReport optimize_adaptive_v2(const std::filesystem::path& source,
        const std::filesystem::path& destination,std::size_t window_bytes,unsigned tile_rows,
        unsigned max_global_stride,unsigned max_local_stride,U budget=default_note_budget,bool force=false,
        bool exact_partition=false,bool refine_partition=false);
    static void extract_v1(const std::filesystem::path& source,const std::filesystem::path& destination,
                           U budget=default_note_budget);
    // Produced only during full native record verification, not private proofs.
    const PhysicalAudit& physical_audit() const;
    // Strict structural evidence bound to a trusted, externally supplied source.
    // Does not certify acceptance by a leaderboard or gameplay completion.
    const PhysicalAudit& verify_individual_notes(U expected_notes,std::string_view expected_record_sha256) const;
    U notes() const;
    unsigned version() const noexcept{return version_;}
    unsigned stride() const noexcept{return stride_;}
    const std::string& record_hash() const noexcept{return record_hash_;}
    Location locate(U);
    std::pair<std::uint32_t,std::string> record_at(U);
};
}

#pragma once
#include "ghx/reader.hpp"
#include "ghx/compact_entropy_index_research.hpp"
#include <utility>
namespace ghx::research {
// Research-only GHXO v1/v2 reader. Immutable local file required.
// Full verification on construction; one bounded index page and note block cached.
class GhxoReader {
    using U=std::uint64_t;
    std::filesystem::path path_;
    std::unique_ptr<Reader> reader_;
    unsigned version_=0,stride_=0;
    U physical_=0,prefix_=0,index_=0,entries_=0,pages_=0,directory_=0;
    std::filesystem::file_time_type mtime_;
    std::string record_hash_;
    using Pair=std::pair<U,U>;
    std::vector<Pair> page_;
    U page_id_=~U(0),cache_first_=0,cache_count_=0;
    std::unique_ptr<CompactEntropyView> entropy_;
    std::string raw_;
    std::vector<std::size_t> offsets_;
    void stable() const;
    std::string bytes(U offset,std::size_t n);
    U page_offset(U);
    void load_page(U);
    Pair locator(U);
public:
    struct Location { U block,first,count,headers; };
    explicit GhxoReader(const std::filesystem::path&,U budget=default_note_budget);
    U notes() const;
    unsigned version() const noexcept{return version_;}
    unsigned stride() const noexcept{return stride_;}
    const std::string& record_hash() const noexcept{return record_hash_;}
    Location locate(U);
    std::pair<std::uint32_t,std::string> record_at(U);
};
}

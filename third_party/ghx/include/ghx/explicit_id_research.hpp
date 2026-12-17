#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace ghx::research {
// Encoder-only exact generic component memoization. No wire references.
// Budget counts retained input/output bytes, not allocator overhead.
class ExplicitCompressionCache {
public:
    struct Stats {
        std::uint64_t requests=0,hits=0,misses=0,evictions=0,entries=0,
            retained_bytes=0,peak_retained_bytes=0,byte_budget=0;
    };
    explicit ExplicitCompressionCache(std::size_t budget=4u<<20,bool tuned=false);
    ~ExplicitCompressionCache();
    ExplicitCompressionCache(const ExplicitCompressionCache&)=delete;
    ExplicitCompressionCache& operator=(const ExplicitCompressionCache&)=delete;
    std::pair<unsigned,std::string> compress(std::string_view raw);
    Stats stats() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Encode one bounded exact record block as GHE4/GHE5, or return empty if ineligible.
std::string encode_explicit_ids(std::string_view raw,unsigned stride,bool adaptive_dictionary=false,
                                ExplicitCompressionCache* shared_cache=nullptr);
// GHE6 is the compact header component registered by GHXO v5.
// Requires a fully verified GHE4/GHE5 parent, retains all bytes following its header.
std::string compact_explicit_header(std::string_view parent,std::string_view raw);
// Immutable owned or mapped GHE1..6 payload. Record views remain valid
// until destruction. Verification is linear; queries cache one ID page.
std::string decode_explicit_bytes(unsigned mode, std::string_view data, std::size_t size);
std::string decode_ghe6_id_page(std::string_view page, std::size_t bits);
class ExplicitIdView {
public:
    struct Record { std::uint32_t section; std::string_view note; };
    ExplicitIdView(std::string payload, std::size_t expected);
    ExplicitIdView(const std::filesystem::path&, std::uint64_t offset,
                   std::size_t length, std::size_t expected);
    ~ExplicitIdView();
    ExplicitIdView(const ExplicitIdView&) = delete;
    ExplicitIdView& operator=(const ExplicitIdView&) = delete;
    using Visitor = std::function<void(const Record&)>;
    void verify(std::string_view digest, const Visitor& visitor = {});
    std::string restore_records(const std::function<void(std::string_view)>& validate);
    Record record_at(std::size_t ordinal);
    std::size_t rows() const noexcept;
    std::size_t stride() const noexcept;
    unsigned width() const noexcept;
    struct Audit {std::uint64_t explicit_ids,logical_id_bits,packed_id_bytes,stored_page_bytes,
                                directory_bytes,dictionary_bytes,header_bytes,verified_pages;};
    Audit audit() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

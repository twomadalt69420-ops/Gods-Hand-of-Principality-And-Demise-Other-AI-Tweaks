#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace ghx::research {
// Encode one bounded exact record block as GHE4, or return empty if ineligible.
std::string encode_explicit_ids(std::string_view raw,unsigned stride,bool adaptive_dictionary=false);
// GHE6 is a component-only experiment until the upstream container profile is registered.
// Requires a fully verified GHE4/GHE5 parent, retains all bytes following its header.
std::string compact_explicit_header(std::string_view parent,std::string_view raw);
// Immutable owned or mapped GHE1..4 payload. Record views remain valid
// until destruction. Verification is linear; queries cache one ID page.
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
    Record record_at(std::size_t ordinal);
    std::size_t rows() const noexcept;
    std::size_t stride() const noexcept;
    unsigned width() const noexcept;
    struct Audit {std::uint64_t explicit_ids,logical_id_bits,packed_id_bytes,stored_page_bytes,
                                directory_bytes,dictionary_bytes,header_bytes;};
    Audit audit() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

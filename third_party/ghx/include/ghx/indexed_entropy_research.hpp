#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <cstdint>
#include <vector>
namespace ghx::research {
class IndexedEntropyView {
public:
    IndexedEntropyView(unsigned tag,std::string payload,std::size_t expected);
    IndexedEntropyView(unsigned tag,const std::filesystem::path& path,std::uint64_t offset,
                       std::size_t length,std::size_t expected);
    ~IndexedEntropyView();
    IndexedEntropyView(const IndexedEntropyView&)=delete;
    IndexedEntropyView& operator=(const IndexedEntropyView&)=delete;
    struct Record {std::uint32_t section;std::string_view note;};
    using Visitor=std::function<void(const Record&)>;
    void verify(std::string_view sha256,const Visitor& visitor={});
    // Validates a family of owned tag-45 payloads. The densest index is
    // fully verified against raw SHA-256; every other body and checkpoint
    // must match that verified model. Empty entries represent omitted candidates.
    static void verify_multisymbol_family(const std::vector<std::string>& payloads,
                                         std::size_t expected,std::string_view sha256);
    Record record_at(std::size_t ordinal) const;
    std::size_t rows() const;
    std::size_t stride() const;
private:
    friend class GhxoReader;
    // Only the archive reader may authorize a previously verified exact
    // owned frame, after matching its retained SHA-256 proof.
    void accept_authenticated_frame();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

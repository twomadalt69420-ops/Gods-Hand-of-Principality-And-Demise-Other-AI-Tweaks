#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <memory>
#include <functional>
#include <utility>
#include <vector>
namespace ghx::research {
// Tag 43, research only. Owns the payload; construction verifies every
// record and every checkpoint before any lookup can be performed.
// Verification retains only constant-size state in addition to the owned
// compressed payload; it does not allocate the decoded record or ID stream.
class CompactEntropyView {
    struct Impl;
    std::unique_ptr<Impl> p;
    friend class GhxoReader;
    friend std::vector<std::pair<std::string,std::string>> binary_checkpoint_batch(
        std::string_view,std::size_t,const std::vector<unsigned>&);
    // Private only: caller has checked the exact frame against the digest
    // retained during full verification of this same archive.
    CompactEntropyView(std::string_view,std::size_t,bool,bool authenticated);
public:
    // adaptive=true selects experimental tag 44 explicitly.
    CompactEntropyView(std::string_view wire,std::size_t expected,bool adaptive=false);
    ~CompactEntropyView();
    CompactEntropyView(const CompactEntropyView&)=delete;
    CompactEntropyView& operator=(const CompactEntropyView&)=delete;
    std::size_t notes() const;
    unsigned stride() const;
    void visit_records(const std::function<void(std::uint32_t,std::string_view)>&) const;
    std::pair<std::uint32_t,std::string> record_at(std::size_t ordinal) const;
};
// Convert a valid tag 40 payload to its unwrapped, indexed tag 43 body.
std::string compact_entropy_index(std::string_view binary_payload,std::size_t expected,unsigned stride);
// Converts a verified tag 43 body to tag 44. May be larger; compare sizes.
std::string adaptive_entropy_index(std::string_view compact,std::size_t expected);
// One generation replay per model. Empty pair means the tag-43 budget
// fails; empty second member means the adaptive candidate exceeds its budget.
std::vector<std::pair<std::string,std::string>> binary_checkpoint_batch(
    std::string_view binary_payload,std::size_t expected,const std::vector<unsigned>& strides);
}

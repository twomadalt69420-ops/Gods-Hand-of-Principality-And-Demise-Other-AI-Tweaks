#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
namespace ghx::research {
std::vector<std::string> indexed_multisymbol_candidates(std::string_view raw,unsigned stride);
// Reuse the complete stored-model set; each generated candidate is still verified against raw.
std::vector<std::string> indexed_multisymbol_from_models(std::string_view raw,unsigned stride,const std::vector<std::string>& models);
// One generation replay of a single stored model, returning one payload
// per requested stride (empty when the payload exceeds its extent budget).
std::vector<std::string> multisymbol_checkpoint_batch(std::string_view raw,
    std::string_view stored,const std::vector<unsigned>& strides);
// Transform exact tag-45 model and dictionary metadata; independently
// verify each nonempty result against the explicit raw record sequence.
std::pair<std::string,std::string> compact_multisymbol_metadata(
    std::string_view raw,std::string_view tag45);
// Outer vector follows requested strides, inner vector follows model order
// (12,2), (16,2), (12,3); omitted oversized candidates are empty.
std::vector<std::vector<std::string>> higher_order_candidates(
    std::string_view raw,const std::vector<unsigned>& strides);
// Tags 49/50: one explicit 16-bit ID per source record during training;
// one order-0 rANS transition per ID on disk. Pair per requested stride.
std::vector<std::pair<std::string,std::string>> wide_entropy_candidates(
    std::string_view raw,const std::vector<unsigned>& strides);
// Tag 51: sparse contextual wide rANS, configurations order 1 and 2.
std::vector<std::vector<std::string>> sparse_wide_candidates(
    std::string_view raw,const std::vector<unsigned>& strides,bool compact=false);
// Joint sparse family: wide tags 51/52 share one training and replay;
 // small alphabets use tag53. Each row corresponds to one requested stride.
std::vector<std::vector<std::pair<unsigned,std::string>>> sparse_entropy_family(
    std::string_view raw,const std::vector<unsigned>& strides);
std::string encode_adaptive_checkpoint_column(const std::vector<std::uint64_t>& values,std::uint64_t limit);
}

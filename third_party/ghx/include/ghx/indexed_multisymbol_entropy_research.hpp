#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace ghx::research {
std::vector<std::string> indexed_multisymbol_candidates(std::string_view raw,unsigned stride);
// Reuse the complete stored-model set; each generated candidate is still verified against raw.
std::vector<std::string> indexed_multisymbol_from_models(std::string_view raw,unsigned stride,const std::vector<std::string>& models);
// One generation replay of a single stored model, returning one payload
// per requested stride (empty when the payload exceeds its extent budget).
std::vector<std::string> multisymbol_checkpoint_batch(std::string_view raw,
    std::string_view stored,const std::vector<unsigned>& strides);
std::string encode_adaptive_checkpoint_column(const std::vector<std::uint64_t>& values,std::uint64_t limit);
}

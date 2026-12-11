#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace ghx::research {
std::vector<std::string> indexed_multisymbol_candidates(std::string_view raw,unsigned stride);
// Reuse the complete stored-model set; each generated candidate is still verified against raw.
std::vector<std::string> indexed_multisymbol_from_models(std::string_view raw,unsigned stride,const std::vector<std::string>& models);
std::string encode_adaptive_checkpoint_column(const std::vector<std::uint64_t>& values,std::uint64_t limit);
}

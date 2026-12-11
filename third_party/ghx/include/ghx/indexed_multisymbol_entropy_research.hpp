#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace ghx::research {
std::vector<std::string> indexed_multisymbol_candidates(std::string_view raw,unsigned stride);
std::string encode_adaptive_checkpoint_column(const std::vector<std::uint64_t>& values,std::uint64_t limit);
}

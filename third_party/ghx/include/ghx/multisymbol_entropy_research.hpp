#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ghx::research {
// Research tag 41 only, matching the standalone Python v0.87 framing.
std::string encode_multisymbol_entropy(std::string_view raw);
std::vector<std::string> multisymbol_entropy_stored_candidates(std::string_view raw);
std::string decode_multisymbol_entropy(std::string_view payload,std::size_t expected);
}

#pragma once
#include <cstddef>
#include <string>
#include <string_view>
namespace ghx::research {
// Parsed v10 transport header only; the body binding is not verified here.
struct V10TransportHeader {
    unsigned stride, outer_mode, projection;
    bool ranked, paired, layered;
    std::string body_binding;
};
V10TransportHeader parse_v10_transport_header(std::string_view header);
// Exact inverse of the GHXS v10 metadata syntax transform and v8 key
// tokenization. Both stages enforce canonical encodings and caller limits.
std::string expand_v10_syntax(std::string_view wire,std::size_t limit);
std::string expand_v10_metadata(std::string_view wire,std::size_t limit);
// Rebuild the hash-free GHE6 frame header only. The returned dictionary and
// page stream are still filtered/unverified and MUST be passed to the
// remaining inverse transforms and independent record verifier.
std::string expand_v10_frame(std::string_view wire,bool paired);
}

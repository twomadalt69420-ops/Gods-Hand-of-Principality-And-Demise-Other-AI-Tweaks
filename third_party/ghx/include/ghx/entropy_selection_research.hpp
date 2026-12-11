#pragma once
#include "ghx/encoder.hpp"

namespace ghx::research {
// An isolated experiment, never a production archive encoder.
// Empty experimental candidates have zero size; ties retain the native codec.
struct EntropySelection {
    EncodedBlock selected;
    unsigned native_codec=0;
    std::size_t native_bytes=0,binary_bytes=0,multisymbol_bytes=0;
};
EntropySelection select_entropy(std::string_view raw,CompressionProfile profile);
std::string decode_entropy_selection(unsigned codec,std::string_view payload,std::size_t expected);
}

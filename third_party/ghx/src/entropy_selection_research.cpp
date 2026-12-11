#include "ghx/entropy_selection_research.hpp"
#include "ghx/binary_entropy_research.hpp"
#include "ghx/multisymbol_entropy_research.hpp"
#include <stdexcept>
#include <utility>

namespace ghx::research {
std::string decode_entropy_selection(unsigned codec,std::string_view payload,std::size_t expected){
    if(codec==40)return decode_binary_entropy(payload,expected);
    if(codec==41)return decode_multisymbol_entropy(payload,expected);
    return decode_block(codec,payload,expected);
}
EntropySelection select_entropy(std::string_view raw,CompressionProfile profile){
    auto native=encode_block(raw,profile);
    if(native.codec>=40||decode_block(native.codec,native.payload,raw.size())!=raw)
        throw std::runtime_error("invalid native baseline");
    EntropySelection result;
    result.native_codec=native.codec;result.native_bytes=native.payload.size();
    result.selected=std::move(native);
    auto offer=[&](unsigned tag,std::string candidate,std::size_t& bytes){
        bytes=candidate.size();
        if(candidate.empty())return;
        if(decode_entropy_selection(tag,candidate,raw.size())!=raw)
            throw std::runtime_error("research candidate inverse mismatch");
        if(candidate.size()<result.selected.payload.size())
            result.selected={tag,std::move(candidate)};
    };
    offer(40,encode_binary_entropy(raw),result.binary_bytes);
    offer(41,encode_multisymbol_entropy(raw),result.multisymbol_bytes);
    if(result.binary_bytes&&result.multisymbol_bytes)
        throw std::runtime_error("overlapping entropy alphabets");
    if(decode_entropy_selection(result.selected.codec,result.selected.payload,raw.size())!=raw)
        throw std::runtime_error("selected inverse mismatch");
    return result;
}
}

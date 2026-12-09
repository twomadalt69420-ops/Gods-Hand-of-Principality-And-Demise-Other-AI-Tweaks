// libFuzzer input: codec byte, little-endian u32 expanded size, payload.
// Uniform immutable trained bank; all other codecs use ordinary dispatch.
#include "ghx/codec.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,std::size_t size){
    if(size<6 || size>65536)return 0;
    unsigned codec=data[0];
    std::uint32_t expected=0;
    for(unsigned j=0;j<4;++j)expected|=std::uint32_t(data[1+j])<<(8*j);
    // Bound fuzz-time CPU; full production bounds tested separately.
    if(!expected || expected>65536)return 0;
    std::string_view payload(reinterpret_cast<const char*>(data+5),size-5);
    try{
        std::string result;
        if(codec==27){
            ghx::ModelBank bank{};for(auto& row:bank)row.fill(16);
            result=ghx::decode_trained(payload,expected,bank);
        }else result=ghx::decode_block(codec,payload,expected);
        if(result.size()!=expected)std::abort();
    }catch(const std::runtime_error&){ /* malformed data is expected */ }
    return 0;
}

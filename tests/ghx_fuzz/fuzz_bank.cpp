// Input: u32 expanded size, 1280 little-endian uint16 frequencies,
// then trained payload. Invalid as well as valid banks are exercised.
#include "ghx/codec.hpp"
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,std::size_t n){
    constexpr std::size_t header=4+5*256*2;
    if(n<=header || n>65536)return 0;
    std::uint32_t expected=0;
    for(unsigned j=0;j<4;++j)expected|=std::uint32_t(data[j])<<(8*j);
    if(!expected || expected>65536)return 0;
    ghx::ModelBank bank{};std::size_t p=4;
    for(auto& row:bank)for(auto& f:row){f=unsigned(data[p])|(unsigned(data[p+1])<<8);p+=2;}
    bool valid=true;
    for(const auto& row:bank){
        unsigned sum=0;for(auto f:row){if(!f || f>4096)valid=false;sum+=f;}
        if(sum!=4096)valid=false;
    }
    try{
        auto raw=ghx::decode_trained(std::string_view(reinterpret_cast<const char*>(data+p),n-p),expected,bank);
        if(!valid || raw.size()!=expected)std::abort();
    }catch(const std::runtime_error&){}
    return 0;
}

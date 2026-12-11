#include "ghx/binary_entropy_research.hpp"
#include "ghx/multisymbol_entropy_research.hpp"
#include "ghx/entropy_selection_research.hpp"
#include "ghx/codec.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
std::string read(const char* path){
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    if(!in)throw std::runtime_error("cannot open fixture");
    auto n=in.tellg();
    if(n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("fixture extent");
    std::string s(static_cast<std::size_t>(n),'\0');in.seekg(0);
    if(!in.read(s.data(),static_cast<std::streamsize>(s.size())))throw std::runtime_error("cannot read fixture");
    return s;
}
}
int main(int argc,char** argv){
    try{
        if(argc!=4)throw std::runtime_error("usage: --encode RAW PAYLOAD or --decode PAYLOAD RAW");
        std::string mode(argv[1]);
        // Isolated fixture wire: one codec byte followed by the raw payload.
        // This is NOT a GHX archive.
        if(mode=="--select-fast"||mode=="--select-absolute"||mode=="--baseline-fast"||mode=="--baseline-absolute"){
            auto raw=read(argv[2]);
            auto profile=mode.ends_with("-fast")?ghx::CompressionProfile::fast:ghx::CompressionProfile::absolute;
            ghx::EncodedBlock block;
            if(mode.starts_with("--select")){
                auto r=ghx::research::select_entropy(raw,profile);
                std::cout<<"{\"native_codec\":"<<r.native_codec<<",\"native_bytes\":"<<r.native_bytes
                         <<",\"binary_bytes\":"<<r.binary_bytes<<",\"multisymbol_bytes\":"<<r.multisymbol_bytes
                         <<",\"selected_codec\":"<<r.selected.codec<<",\"selected_bytes\":"<<r.selected.payload.size()<<"}\n";
                block=std::move(r.selected);
            }else block=ghx::encode_block(raw,profile);
            std::ofstream out(argv[3],std::ios::binary|std::ios::trunc);
            out.put(static_cast<char>(block.codec));
            out.write(block.payload.data(),static_cast<std::streamsize>(block.payload.size()));
            out.close();if(!out)throw std::runtime_error("fixture write failed");
            return 0;
        }
        if(mode=="--decode-selected"){
            auto data=read(argv[2]),raw=read(argv[3]);
            if(ghx::research::decode_entropy_selection(static_cast<unsigned char>(data[0]),
                    std::string_view(data).substr(1),raw.size())!=raw)
                throw std::runtime_error("selected bytes differ");
            return 0;
        }
        const bool multi=mode.ends_with("-multi");
        if(multi)mode.resize(mode.size()-6);
        const auto encode=multi?ghx::research::encode_multisymbol_entropy:ghx::research::encode_binary_entropy;
        const auto decode=multi?ghx::research::decode_multisymbol_entropy:ghx::research::decode_binary_entropy;
        if(mode=="--encode"){
            auto raw=read(argv[2]);auto payload=encode(raw);
            if(payload.empty())throw std::runtime_error("ineligible research alphabet");
            std::ofstream out(argv[3],std::ios::binary|std::ios::trunc);
            out.write(payload.data(),static_cast<std::streamsize>(payload.size()));
            out.close();if(!out)throw std::runtime_error("fixture write failed");
        }else if(mode=="--decode"){
            auto payload=read(argv[2]),raw=read(argv[3]);
            if(decode(payload,raw.size())!=raw)throw std::runtime_error("decoded bytes differ");
        }else if(mode=="--reject-production"){
            auto payload=read(argv[2]),raw=read(argv[3]);
            // Positive research control: the input really is decodable.
            if(decode(payload,raw.size())!=raw)
                throw std::runtime_error("invalid research fixture");
            try{(void)ghx::decode_block(multi?41:40,payload,raw.size());}
            catch(const std::runtime_error&){return 0;}
            throw std::runtime_error("production decoder accepted research tag");
        }else throw std::runtime_error("unknown mode");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

#include "ghx/indexed_entropy_research.hpp"
#include "ghx/indexed_multisymbol_entropy_research.hpp"
#include "ghx/codec.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <openssl/evp.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
namespace {
std::string read(const char* path){
    std::ifstream in(path,std::ios::binary|std::ios::ate);auto n=in.tellg();
    if(!in||n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("fixture extent");
    std::string s(static_cast<std::size_t>(n),'\0');in.seekg(0);
    if(!in.read(s.data(),static_cast<std::streamsize>(s.size())))throw std::runtime_error("fixture read");return s;
}
}
int main(int argc,char** argv){
    try{
#ifdef _WIN32
        _setmode(_fileno(stdout),_O_BINARY);
#endif
        if(argc==5&&std::string_view(argv[1])=="encode"){
            auto raw=read(argv[2]);auto candidates=ghx::research::indexed_multisymbol_candidates(raw,static_cast<unsigned>(std::stoul(argv[3])));
            std::ofstream out(argv[4],std::ios::binary);if(!out)throw std::runtime_error("output");
            for(const auto& s:candidates){for(unsigned j=0;j<4;++j)out.put(char((s.size()>>(8*j))&255));out.write(s.data(),static_cast<std::streamsize>(s.size()));}
            out.close();if(!out)throw std::runtime_error("output close");return 0;
        }
        if(argc==4&&std::string_view(argv[1])=="query"){
            auto raw=read(argv[2]),wire=read(argv[3]);std::string hash(32,'\0');unsigned n=0;
            if(EVP_Digest(raw.data(),raw.size(),reinterpret_cast<unsigned char*>(hash.data()),&n,EVP_sha256(),nullptr)!=1||n!=32)throw std::runtime_error("digest");
            ghx::research::IndexedEntropyView view(45,std::move(wire),raw.size());view.verify(hash);
            std::size_t ordinal;
            while(std::cin>>ordinal){auto r=view.record_at(ordinal);
                for(auto x:{std::uint64_t(r.section),std::uint64_t(r.note.size())})for(unsigned j=0;j<4;++j)std::cout.put(char((x>>(8*j))&255));
                std::cout.write(r.note.data(),static_cast<std::streamsize>(r.note.size()));}
            return 0;
        }
        throw std::runtime_error("usage");
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

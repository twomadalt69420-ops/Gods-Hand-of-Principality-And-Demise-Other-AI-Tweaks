#include "ghx/compact_entropy_index_research.hpp"
#include "ghx/codec.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
namespace {
std::string read(const char* path){
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    if(!in)throw std::runtime_error("fixture open");
    auto n=in.tellg();if(n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("fixture size");
    std::string s(static_cast<std::size_t>(n),'\0');in.seekg(0);
    if(!in.read(s.data(),static_cast<std::streamsize>(s.size())))throw std::runtime_error("fixture read");
    return s;
}
}
int main(int argc,char** argv){
    try{
        if(argc<4)throw std::runtime_error("usage");
        std::string mode(argv[1]);auto raw=read(argv[2]),wire=read(argv[3]);
        if(mode=="--compact"&&argc==6){
            auto result=ghx::research::compact_entropy_index(wire,raw.size(),static_cast<unsigned>(std::stoul(argv[5])));
            std::ofstream out(argv[4],std::ios::binary);out.write(result.data(),static_cast<std::streamsize>(result.size()));
            out.close();if(!out)throw std::runtime_error("fixture write");
        }else if(mode=="--adapt"&&argc==5){
            auto result=ghx::research::adaptive_entropy_index(wire,raw.size());
            if(result.empty())throw std::runtime_error("adaptive budget");
            std::ofstream out(argv[4],std::ios::binary);out.write(result.data(),static_cast<std::streamsize>(result.size()));
            out.close();if(!out)throw std::runtime_error("fixture write");
        }else if((mode=="--check"||mode=="--check-adaptive")&&argc==4){
            using Clock=std::chrono::steady_clock;
            auto begin=Clock::now();ghx::research::CompactEntropyView view(wire,raw.size(),mode=="--check-adaptive");
            auto verified=Clock::now();
            std::vector<std::pair<std::uint32_t,std::string_view>> rows;
            std::size_t p=0;
            auto le=[&](){if(raw.size()-p<4)throw std::runtime_error("raw extent");std::uint32_t n=0;
                for(unsigned j=0;j<4;++j)n|=std::uint32_t(static_cast<unsigned char>(raw[p++]))<<(8*j);return n;};
            while(p<raw.size()){auto sec=le(),n=le();if(n>raw.size()-p)throw std::runtime_error("raw record");rows.emplace_back(sec,std::string_view(raw).substr(p,n));p+=n;}
            if(rows.size()!=view.notes())throw std::runtime_error("note count");
            std::size_t i,queries=0;double elapsed=0;
            while(std::cin>>i){
                auto start=Clock::now();auto result=view.record_at(i);
                elapsed+=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
                if(i>=rows.size()||result.first!=rows[i].first||result.second!=rows[i].second)throw std::runtime_error("ordinal mismatch");
                ++queries;
            }
            if(!queries)throw std::runtime_error("no queries");
            std::cout<<"{\"queries\":"<<queries<<",\"verify_seconds\":"<<std::chrono::duration<double>(verified-begin).count()
                     <<",\"mean_lookup_us\":"<<elapsed/queries<<"}\n";
            try{(void)view.record_at(rows.size());}catch(const std::out_of_range&){return 0;}
            throw std::runtime_error("invalid ordinal accepted");
        }else throw std::runtime_error("unknown mode");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

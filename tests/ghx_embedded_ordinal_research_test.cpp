#include "ghx/ghxo_research.hpp"
#include <iostream>
#include <iomanip>
#include <stdexcept>
int main(int argc,char** argv){
    try{
        if(argc!=3)throw std::runtime_error("usage: GHXO BUDGET");
        ghx::research::GhxoReader reader(argv[1],std::stoull(argv[2]));
        std::cout<<reader.version()<<' '<<reader.notes()<<' '<<reader.record_hash()<<'\n';
        std::uint64_t i;
        while(std::cin>>i){
            auto loc=reader.locate(i);auto [section,note]=reader.record_at(i);
            std::cout<<loc.block<<' '<<loc.first<<' '<<loc.count<<' '<<loc.headers<<' '<<section<<' ';
            for(unsigned char c:note)std::cout<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(c);
            std::cout<<std::dec<<'\n';
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

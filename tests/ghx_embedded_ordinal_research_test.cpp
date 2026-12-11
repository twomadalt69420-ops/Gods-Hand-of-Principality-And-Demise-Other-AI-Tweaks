#include "ghx/ghxo_research.hpp"
#include <iostream>
#include <iomanip>
#include <stdexcept>
int main(int argc,char** argv){
    try{
        if(argc>=8&&std::string_view(argv[1])=="--optimize-v2"){
            std::string_view mode=argv[5];if(mode!="minimum"&&mode!="force")throw std::runtime_error("invalid mode");
            std::vector<std::filesystem::path> sources;for(int j=7;j<argc;++j)sources.emplace_back(argv[j]);
            auto r=ghx::research::GhxoReader::optimize_v2(sources,argv[2],static_cast<unsigned>(std::stoul(argv[3])),static_cast<unsigned>(std::stoul(argv[4])),std::stoull(argv[6]),mode=="force");
            auto emit=[](const char* kind,const ghx::research::GhxoReader::Candidate& c){
                auto& a=c.report.archive;
                std::cout<<kind<<' '<<c.source_index<<' '<<c.page_rows<<' '<<c.global_stride<<' '<<c.local_stride<<' '<<a.notes<<' '<<a.blocks<<' '<<a.prefix_bytes<<' '<<a.index_bytes<<' '<<a.total_bytes<<' '<<a.record_sha256<<' '<<c.report.indexed_notes<<'\n';
            };
            for(const auto& c:r.candidates)emit("candidate",c);emit("winner",r.winner);
            std::cerr<<"OPT "<<r.prefix_builds<<' '<<r.global_index_builds<<' '<<r.reused_prefixes<<' '<<r.avoided_prefix_bytes<<' '<<r.entropy_selection_passes<<' '<<r.repage_passes<<' '<<r.reused_frames<<' '<<r.model_generation_passes<<' '<<r.model_block_generations<<' '<<r.model_block_reuses<<' '<<r.verified_prefix_reuses<<' '<<r.avoided_record_visits<<' '<<r.verified_repage_reuses<<' '<<r.avoided_repage_record_visits<<'\n';
            return 0;
        }
        if((argc==8||argc==9)&&std::string_view(argv[1])=="--embed-v2"){
            auto r=ghx::research::GhxoReader::embed_v2(argv[2],argv[3],static_cast<unsigned>(std::stoul(argv[4])),static_cast<unsigned>(std::stoul(argv[5])),std::stoull(argv[6]),std::string_view(argv[7])=="force",argc==9?std::stoull(argv[8]):0);
            auto& a=r.archive;
            std::cout<<a.notes<<' '<<a.blocks<<' '<<a.prefix_bytes<<' '<<a.index_bytes<<' '<<a.total_bytes<<' '<<a.record_sha256<<' '<<r.indexed_blocks<<' '<<r.indexed_notes<<'\n';return 0;
        }
        if(argc==6&&std::string_view(argv[1])=="--embed-v1"){
            auto r=ghx::research::GhxoReader::embed_v1(argv[2],argv[3],static_cast<unsigned>(std::stoul(argv[4])),std::stoull(argv[5]));
            std::cout<<r.notes<<' '<<r.blocks<<' '<<r.prefix_bytes<<' '<<r.index_bytes<<' '<<r.total_bytes<<' '<<r.record_sha256<<'\n';
            return 0;
        }
        if(argc==5&&std::string_view(argv[1])=="--extract-v1"){
            ghx::research::GhxoReader::extract_v1(argv[2],argv[3],std::stoull(argv[4]));return 0;
        }
        if(argc!=3&&argc!=4)throw std::runtime_error("usage: GHXO BUDGET [AUTH_BYTES]");
        ghx::research::GhxoReader reader(argv[1],std::stoull(argv[2]),argc==4?std::stoull(argv[3]):64ull*1024*1024);
        std::cout<<reader.version()<<' '<<reader.notes()<<' '<<reader.record_hash()<<std::endl;
        std::uint64_t i;
        while(std::cin>>i){
            auto loc=reader.locate(i);auto [section,note]=reader.record_at(i);
            std::cout<<loc.block<<' '<<loc.first<<' '<<loc.count<<' '<<loc.headers<<' '<<section<<' ';
            for(unsigned char c:note)std::cout<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(c);
            std::cout<<std::dec<<std::endl;
        }
        std::cerr<<"AUTH "<<reader.authenticated()<<' '<<reader.authentication_bytes()<<' '
                 <<reader.authenticated_loads()<<' '<<reader.replayed_loads()<<'\n';
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

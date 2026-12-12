#include "ghx/ghxo_research.hpp"
#include "ghx/binary_entropy_research.hpp"
#include "ghx/multisymbol_entropy_research.hpp"
#include "ghx/indexed_multisymbol_entropy_research.hpp"
#include "ghx/codec.hpp"
#include <fstream>
#include <openssl/evp.h>
#include <iostream>
#include <iomanip>
#include <stdexcept>
int main(int argc,char** argv){
    try{
        if(argc==6&&std::string_view(argv[1])=="--compact-explicit-header"){
            auto read=[](const char* path){
                std::ifstream in(path,std::ios::binary|std::ios::ate);auto n=in.tellg();
                if(!in||n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("header input extent");
                std::string s(static_cast<std::size_t>(n),'\0');in.seekg(0);
                if(!in.read(s.data(),static_cast<std::streamsize>(s.size())))throw std::runtime_error("header input");
                return s;
            };
            auto raw=read(argv[2]),parent=read(argv[3]);
            auto result=ghx::research::compact_explicit_header(parent,raw);
            std::ofstream out(argv[4],std::ios::binary|std::ios::trunc);
            out.write(result.data(),static_cast<std::streamsize>(result.size()));
            if(!out)throw std::runtime_error("header output");
            std::string digest(32,'\0');unsigned len=0;
            if(EVP_Digest(raw.data(),raw.size(),reinterpret_cast<unsigned char*>(digest.data()),&len,EVP_sha256(),nullptr)!=1||len!=32)
                throw std::runtime_error("header SHA");
            ghx::research::ExplicitIdView view(read(argv[5]),raw.size());view.verify(digest);
            const auto stats=view.audit();
            std::cout<<stats.explicit_ids<<' '<<stats.logical_id_bits<<' '<<stats.packed_id_bytes<<' '
                <<stats.stored_page_bytes<<' '<<stats.directory_bytes<<' '<<stats.dictionary_bytes<<' '<<stats.header_bytes<<'\n';
            return 0;
        }
        if(argc==4&&(std::string_view(argv[1])=="--sparse-candidates"||std::string_view(argv[1])=="--compact-sparse-candidates"||std::string_view(argv[1])=="--small-sparse-candidates")){
            std::ifstream in(argv[2],std::ios::binary|std::ios::ate);auto n=in.tellg();
            if(!in||n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("sparse file extent");
            std::string raw(static_cast<std::size_t>(n),'\0');in.seekg(0);
            if(!in.read(raw.data(),static_cast<std::streamsize>(raw.size())))throw std::runtime_error("sparse file read");
            const auto mode=std::string_view(argv[1]);
            const unsigned tag=mode=="--small-sparse-candidates"?53u:mode=="--compact-sparse-candidates"?52u:51u;
            auto candidates=ghx::research::sparse_entropy_family(raw,{256,1024,4096});
            std::ofstream out(argv[3],std::ios::binary|std::ios::trunc);
            for(const auto& row:candidates)for(const auto& candidate:row)if(candidate.first==tag){
                const auto& wire=candidate.second;
                for(unsigned j=0;j<4;++j)out.put(char((wire.size()>>(8*j))&255));
                out.write(wire.data(),static_cast<std::streamsize>(wire.size()));
            }
            if(!out)throw std::runtime_error("sparse file output");return 0;
        }
        if(argc==4&&std::string_view(argv[1])=="--wide-candidates"){
            std::ifstream in(argv[2],std::ios::binary|std::ios::ate);auto n=in.tellg();
            if(!in||n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("wide file extent");
            std::string raw(static_cast<std::size_t>(n),'\0');in.seekg(0);
            if(!in.read(raw.data(),static_cast<std::streamsize>(raw.size())))throw std::runtime_error("wide file read");
            auto candidates=ghx::research::wide_entropy_candidates(raw,{256,1024,4096});
            std::ofstream out(argv[3],std::ios::binary|std::ios::trunc);
            for(const auto& row:candidates){
                for(auto candidate:{std::pair{49u,&row.first},std::pair{50u,&row.second}}){
                    if(candidate.second->empty())continue;
                    out.put(char(candidate.first));
                    for(unsigned j=0;j<4;++j)out.put(char((candidate.second->size()>>(8*j))&255));
                    out.write(candidate.second->data(),static_cast<std::streamsize>(candidate.second->size()));
                }
            }
            if(!out)throw std::runtime_error("wide file output");
            return 0;
        }
        if(argc==4&&std::string_view(argv[1])=="--higher-candidates"){
            std::ifstream in(argv[2],std::ios::binary|std::ios::ate);auto n=in.tellg();
            if(!in||n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("higher file extent");
            std::string raw(static_cast<std::size_t>(n),'\0');in.seekg(0);
            if(!in.read(raw.data(),static_cast<std::streamsize>(raw.size())))throw std::runtime_error("higher file read");
            auto candidates=ghx::research::higher_order_candidates(raw,{256,1024,4096});
            std::ofstream out(argv[3],std::ios::binary|std::ios::trunc);
            for(const auto& row:candidates)for(const auto& wire:row)if(!wire.empty()){
                for(unsigned j=0;j<4;++j)out.put(char((wire.size()>>(8*j))&255));
                out.write(wire.data(),static_cast<std::streamsize>(wire.size()));
            }
            if(!out)throw std::runtime_error("higher file output");
            return 0;
        }
        if(argc==6&&std::string_view(argv[1])=="--compact-metadata"){
            auto read=[](const char* path){
                std::ifstream in(path,std::ios::binary|std::ios::ate);auto n=in.tellg();
                if(!in||n<=0||n>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("metadata file extent");
                std::string s(static_cast<std::size_t>(n),'\0');in.seekg(0);
                if(!in.read(s.data(),static_cast<std::streamsize>(s.size())))throw std::runtime_error("metadata file read");
                return s;
            };
            auto result=ghx::research::compact_multisymbol_metadata(read(argv[2]),read(argv[3]));
            for(auto pair:{std::pair{argv[4],&result.first},std::pair{argv[5],&result.second}}){
                std::ofstream out(pair.first,std::ios::binary|std::ios::trunc);
                out.write(pair.second->data(),static_cast<std::streamsize>(pair.second->size()));
                if(!out)throw std::runtime_error("metadata output");
            }
            return 0;
        }
        if(argc==3&&std::string_view(argv[1])=="--check-checkpoint-batch"){
            std::ifstream in(argv[2],std::ios::binary|std::ios::ate);auto size=in.tellg();
            if(!in||size<=0||size>static_cast<std::streamoff>(ghx::max_block))throw std::runtime_error("raw extent");
            std::string raw(static_cast<std::size_t>(size),'\0');in.seekg(0);
            if(!in.read(raw.data(),static_cast<std::streamsize>(raw.size())))throw std::runtime_error("raw read");
            const auto binary=ghx::research::binary_entropy_stored_candidates(raw);
            const auto multi=ghx::research::multisymbol_entropy_stored_candidates(raw);
            std::size_t count=0;
            for(const auto& strides:std::vector<std::vector<unsigned>>{{256,1024,4096},{1024,4096},{256,4096},{4096}}){
                for(const auto& model:binary){
                    auto batch=ghx::research::binary_checkpoint_batch(model,raw.size(),strides);
                    for(std::size_t j=0;j<strides.size();++j){
                        auto compact=ghx::research::compact_entropy_index(model,raw.size(),strides[j]);
                        auto adaptive=ghx::research::adaptive_entropy_index(compact,raw.size());
                        if(batch[j].first!=compact||batch[j].second!=adaptive)throw std::runtime_error("binary checkpoint byte mismatch");
                        count+=2;
                    }
                }
                for(const auto& model:multi){
                    auto batch=ghx::research::multisymbol_checkpoint_batch(raw,model,strides);
                    std::string hash(32,'\0');unsigned hash_size=0;
                    if(EVP_Digest(raw.data(),raw.size(),reinterpret_cast<unsigned char*>(hash.data()),&hash_size,EVP_sha256(),nullptr)!=1||hash_size!=32)
                        throw std::runtime_error("batch fixture digest");
                    auto rejected=[&](const std::vector<std::string>& bad){
                        bool threw=false;
                        try{ghx::research::IndexedEntropyView::verify_multisymbol_family(bad,raw.size(),hash);}
                        catch(const std::runtime_error&){threw=true;}
                        if(!threw)throw std::runtime_error("invalid checkpoint family accepted");
                    };
                    if(batch.size()>1){
                        auto bad=batch;bad.back().push_back('\0');rejected(bad);
                        bad=batch;bad.back()=bad.front();rejected(bad);
                        bad=batch;bad.back()[8]^=1;rejected(bad);
                        // If there are checkpoint bytes, alter the serialized
                        // table, not the entropy body or record digest.
                        std::size_t body=0;
                        for(unsigned x=0;x<4;++x)body|=std::size_t(static_cast<unsigned char>(bad.back()[4+x]))<<(8*x);
                        bad=batch;
                        if(bad.back().size()>8+body){bad.back().back()^=1;rejected(bad);}
                    }
                    for(std::size_t j=0;j<strides.size();++j){
                        auto ref=ghx::research::indexed_multisymbol_from_models(raw,strides[j],{model});
                        if(ref.size()!=1||batch[j]!=ref.front())throw std::runtime_error("multisymbol checkpoint byte mismatch");
                        ++count;
                    }
                }
            }
            std::cout<<binary.size()<<' '<<multi.size()<<' '<<count<<'\n';return 0;
        }
        if(argc==9&&std::string_view(argv[1])=="--repartition-pair"){
            auto pair=ghx::research::GhxoReader::repartition_pair(argv[2],argv[3],argv[4],std::stoull(argv[5]),
                static_cast<unsigned>(std::stoul(argv[6])),std::stoull(argv[7]),static_cast<unsigned>(std::stoul(argv[8])));
            for(const auto* r:{&pair.first,&pair.second})
                std::cout<<r->notes<<' '<<r->source_blocks<<' '<<r->blocks<<' '<<r->windows<<' '<<r->split_windows<<' '<<r->bytes<<' '<<r->record_sha256<<' '
                    <<r->exact_edges<<' '<<r->exact_frame_bytes<<' '<<r->coarse_frame_bytes<<' '<<r->edge_cache_hits<<' '<<r->refined_windows<<'\n';
            return 0;
        }
        if((argc==7&&std::string_view(argv[1])=="--repartition-source")||
           (argc==8&&(std::string_view(argv[1])=="--repartition-exact"||std::string_view(argv[1])=="--repartition-refined"))){
            auto r=ghx::research::GhxoReader::repartition_source(argv[2],argv[3],std::stoull(argv[4]),
                static_cast<unsigned>(std::stoul(argv[5])),std::stoull(argv[6]),argc==8?static_cast<unsigned>(std::stoul(argv[7])):0,
                std::string_view(argv[1])=="--repartition-refined");
            std::cout<<r.notes<<' '<<r.source_blocks<<' '<<r.blocks<<' '<<r.windows<<' '<<r.split_windows<<' '<<r.bytes<<' '<<r.record_sha256;
            if(argc==8)std::cout<<' '<<r.exact_edges<<' '<<r.exact_frame_bytes;
            if(std::string_view(argv[1])=="--repartition-refined")std::cout<<' '<<r.coarse_frame_bytes<<' '<<r.edge_cache_hits<<' '<<r.refined_windows;
            std::cout<<'\n';
            return 0;
        }
        if(argc==10&&(std::string_view(argv[1])=="--optimize-adaptive-v2"||std::string_view(argv[1])=="--optimize-exact-adaptive-v2"||std::string_view(argv[1])=="--optimize-refined-adaptive-v2")){
            const auto mode=std::string_view(argv[8]);if(mode!="minimum"&&mode!="force")throw std::runtime_error("invalid mode");
            auto r=ghx::research::GhxoReader::optimize_adaptive_v2(argv[2],argv[3],std::stoull(argv[4]),
                static_cast<unsigned>(std::stoul(argv[5])),static_cast<unsigned>(std::stoul(argv[6])),
                static_cast<unsigned>(std::stoul(argv[7])),std::stoull(argv[9]),mode=="force",std::string_view(argv[1])!="--optimize-adaptive-v2",
                std::string_view(argv[1])=="--optimize-refined-adaptive-v2");
            const auto& p=r.partition;const auto& w=r.optimization.winner;
            std::cout<<p.notes<<' '<<p.source_blocks<<' '<<p.blocks<<' '<<p.windows<<' '<<p.split_windows<<' '<<p.bytes<<' '<<p.record_sha256<<'\n';
            std::cout<<w.source_index<<' '<<w.page_rows<<' '<<w.global_stride<<' '<<w.local_stride<<' '<<w.report.archive.total_bytes<<' '<<w.report.archive.record_sha256<<' '<<r.optimization.candidates.size()<<'\n';
            return 0;
        }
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
        if((argc==7||argc==8)&&(std::string_view(argv[1])=="--optimize-v3"||std::string_view(argv[1])=="--optimize-v4"||std::string_view(argv[1])=="--optimize-v5")){
            auto r=ghx::research::GhxoReader::optimize_v3(argv[2],argv[3],static_cast<unsigned>(std::stoul(argv[4])),
                static_cast<unsigned>(std::stoul(argv[5])),std::stoull(argv[6]),std::string_view(argv[1])=="--optimize-v5"?5:std::string_view(argv[1])=="--optimize-v4"?4:3,
                argc==8?static_cast<unsigned>(std::stoul(argv[7])):1);
            auto emit=[&](const char* kind,const ghx::research::GhxoReader::StrictCandidate& c){
                const auto& a=c.report;
                std::cout<<kind<<' '<<c.raw_target<<' '<<c.global_stride<<' '<<c.local_stride<<' '
                    <<a.notes<<' '<<a.blocks<<' '<<a.prefix_bytes<<' '<<a.index_bytes<<' '<<a.total_bytes<<' '<<a.record_sha256;
                if(argc==8)std::cout<<' '<<c.partition_tiles;
                std::cout<<'\n';
            };
            for(const auto& c:r.candidates)emit("candidate",c);emit("winner",r.winner);
            std::cerr<<"STRICT "<<r.prefix_builds<<' '<<r.index_reuses<<'\n';return 0;
        }
        if((argc>=7&&argc<=11)&&(std::string_view(argv[1])=="--embed-v3"||std::string_view(argv[1])=="--embed-v4"||std::string_view(argv[1])=="--embed-v5")){
            auto r=ghx::research::GhxoReader::embed_v3(argv[2],argv[3],static_cast<unsigned>(std::stoul(argv[4])),
                static_cast<unsigned>(std::stoul(argv[5])),std::stoull(argv[6]),argc>=8?std::stoull(argv[7]):4u<<20,std::string_view(argv[1])=="--embed-v5"?5:std::string_view(argv[1])=="--embed-v4"?4:3,
                argc>=9?std::stoull(argv[8]):98304,argc>=10?static_cast<unsigned>(std::stoul(argv[9])):1,argc==11?static_cast<unsigned>(std::stoul(argv[10])):65536);
            std::cout<<r.notes<<' '<<r.blocks<<' '<<r.prefix_bytes<<' '<<r.index_bytes<<' '<<r.total_bytes<<' '<<r.record_sha256<<'\n';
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
        if(argc==5&&std::string_view(argv[1])=="--verify-individual-notes"){
            const auto count=std::stoull(argv[3]);
            ghx::research::GhxoReader reader(argv[2],count,0);
            const auto& a=reader.verify_individual_notes(count,argv[4]);
            std::cout<<"individual "<<reader.version()<<' '<<a.notes<<' '<<a.explicit_ids<<' '
                <<a.logical_id_bits<<' '<<a.packed_id_bytes<<' '<<a.verified_id_pages<<' '
                <<a.blocks<<' '<<a.total_bytes<<' '<<reader.record_hash()<<'\n';
            return 0;
        }
        if(argc==4&&std::string_view(argv[1])=="--audit-ghxo"){
            ghx::research::GhxoReader reader(argv[2],std::stoull(argv[3]),0);
            const auto& a=reader.physical_audit();
            std::cout<<"audit "<<a.notes<<' '<<a.blocks<<' '<<a.raw_bytes<<' '<<a.payload_bytes<<' '<<a.header_bytes<<' '
                <<a.prefix_other_bytes<<' '<<a.index_bytes<<' '<<a.trailer_bytes<<' '<<a.total_bytes<<' '<<a.indexed_notes<<' '
                <<reader.record_hash()<<'\n';
            if(reader.version()>=3){
                std::cout<<"explicit "<<a.explicit_ids<<' '<<a.logical_id_bits<<' '<<a.packed_id_bytes<<' '
                    <<a.stored_page_bytes<<' '<<a.explicit_directory_bytes<<' '<<a.explicit_dictionary_bytes<<' '<<a.explicit_header_bytes<<'\n';
                for(unsigned width=1;width<a.width_counts.size();++width)if(a.width_counts[width])
                    std::cout<<"width "<<width<<' '<<a.width_counts[width]<<'\n';
                std::cout<<"max-page "<<a.max_raw_page_bytes<<'\n';
                std::cout<<"verified-id-pages "<<a.verified_id_pages<<'\n';
                for(unsigned id=0;id<a.stride_counts.size();++id)if(a.stride_counts[id])
                    std::cout<<"stride "<<(256u<<(2*id))<<' '<<a.stride_counts[id]<<'\n';
            }
            for(unsigned tag=0;tag<a.codecs.size();++tag){
                const auto& c=a.codecs[tag];if(c.blocks)
                    std::cout<<"codec "<<tag<<' '<<c.blocks<<' '<<c.notes<<' '<<c.raw_bytes<<' '<<c.payload_bytes<<' '<<c.header_bytes<<'\n';
            }
            return 0;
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

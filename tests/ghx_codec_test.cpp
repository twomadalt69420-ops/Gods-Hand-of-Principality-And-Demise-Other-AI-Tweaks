#include "ghx/encoder.hpp"
#include "ghx/temporal.hpp"
#include <vector>
#include <iostream>
#include <stdexcept>
#include <string>
#include <cstdint>
using namespace ghx;
void check(bool v,const char* m){if(!v)throw std::runtime_error(m);}
void le(std::string& s,uint32_t n){for(unsigned i=0;i<4;++i)s.push_back(char((n>>(8*i))&255));}
int main(){
    try{
        // Test the SAX fast path and DOM fallback against exact decimal
        // bounds with signs, exponents, whitespace and nested metadata.
        const std::vector<std::string> valid{
            "[0,0,0]"," [ -1.25e1 , 2 , 1.25e1 ] ",
            "[1.000000000000000000000001,3,2e-24,\"Normal\"]",
            "[1,0,0,true]","[1,0,0,null]","[1,0,0,12]",
            "[1,0,0,{\"x\":[1,2],\"y\":true},\"extra\"]",
            "[-5,0,-1]","[0,0,0]"
        };
        TemporalBoundsAccumulator bounds;std::string framed;
        for(const auto& n:valid){
            validate_note_json(n);bounds.add(n);
            le(framed,0);le(framed,uint32_t(n.size()));framed+=n;
        }
        check(bounds.finish()==temporal_bounds(framed),"incremental bounds differ");
        compare_temporal_bounds(bounds.finish(),{"-12.5","1.000000000000000000000001","1.000000000000000000000003"});
        for(const auto& n:std::vector<std::string>{"[0,0]","[0,0.0,0]","[0,0e0,0]","[true,0,0]","[0,0,null]","[01,0,0]","[0,0,0,]","[0,0,0] trailing","[0,0,0,{\"x\":1,\"x\":2}]","[0,0,0,\"\\uD800\"]",std::string("[0,0,0]\0x",10)}){
            bool rejected=false;try{validate_note_json(n);}catch(const std::runtime_error&){rejected=true;}
            check(rejected,"invalid note accepted by fast path");
        }
        {TemporalBoundsAccumulator empty;bool rejected=false;try{empty.finish();}catch(const std::runtime_error&){rejected=true;}check(rejected,"empty bounds accepted");}
        // Integer extrema, checked overflow, signed cancellation, and
        // promotion to arbitrary-precision decimal arithmetic mid-block.
        auto exact=[](std::initializer_list<std::string> notes,std::array<std::string,3> expected){
            TemporalBoundsAccumulator acc;
            for(const auto& note:notes){validate_note_json(note);acc.add(note);}
            compare_temporal_bounds(acc.finish(),expected);
        };
        exact({"[-9223372036854775808,0,9223372036854775807]","[-1,0,1]","[9223372036854775807,0,0]"},
              {"-9223372036854775808","9223372036854775807","9223372036854775807"});
        exact({"[9223372036854775807,0,1]","[-9223372036854775808,0,0]"},
              {"-9223372036854775808","9223372036854775807","9223372036854775808"});
        exact({"[100,0,50]","[-2,0,-1]","[150.000000000000000000001,0,2e-21]","[151,0,1]"},
              {"-2","151","152"});
        exact({"[-0,0,-0]","[0,0,0]","[-1,0,1]"},{"-1","0","0"});
        exact({"[100,0,1]","[101.000000000000000000001,0,1e-21]"},
              {"100","101.000000000000000000001","101.000000000000000000002"});
        std::string raw;
        for(unsigned i=0;i<500;++i){
            auto note="["+std::to_string(i*125)+","+std::to_string(i%8)+",0,\"Normal\",{\"tag\":\"a,b\"}]";
            if(i<2)note="[0,3,0,\"same\"]";
            if(i==2)note="[-0.000,2,1E-20]";
            if(i==3)note="[1.234567890123456789,3,100000000000000000000000]";
            le(raw,i/250);le(raw,static_cast<uint32_t>(note.size()));raw+=note;
        }
        for(unsigned codec=0;codec<27;++codec){
            auto packed=encode_block_as(codec,raw);
            check(decode_block(codec,packed,raw.size())==raw,"forced codec exact roundtrip");
            bool rejected=false;
            try{(void)decode_block(codec,{},raw.size());}catch(const std::runtime_error&){rejected=true;}
            check(rejected,"empty compressed input accepted");
            std::cout<<"codec "<<codec<<" passed, "<<packed.size()<<" bytes\n";
        }
        // Codec 30 exact higher-order predictor on polynomial clocks,
        // varying lanes, duplicate heads and sustain lengths.
        std::string polynomial;
        for(uint32_t i=0;i<4096;++i){
            const auto t=uint64_t(i/2)*uint64_t(i/2)+17;
            const auto note="["+std::to_string(t)+","+std::to_string(i%8)+","+std::to_string(i%13)+"]";
            le(polynomial,i/1024);le(polynomial,uint32_t(note.size()));polynomial+=note;
        }
        auto predicted=encode_block_as(30,polynomial);
        check(!predicted.empty()&&decode_block(30,predicted,polynomial.size())==polynomial,"codec 30 polynomial exact roundtrip");
        bool rejected=false;try{(void)decode_block(30,{},polynomial.size());}catch(const std::runtime_error&){rejected=true;}
        check(rejected,"codec 30 empty input");
        auto previous=encode_block(polynomial,CompressionProfile::v26_absolute);
        auto latest=encode_block(polynomial,CompressionProfile::absolute);
        check(latest.payload.size()<=previous.payload.size()&&decode_block(latest.codec,latest.payload,polynomial.size())==polynomial,
              "codec 30 absolute profile");
        TrainingHistogram overflow{};
        overflow[0][0]=UINT64_MAX-1;overflow[0][1]=1;
        auto edge=normalize_training(overflow);
        check(edge[0][0]==3841&&edge[0][1]==1&&edge[1][0]==16,"wide training normalization");
        overflow[0][1]=2;rejected=false;
        try{(void)normalize_training(overflow);}catch(const std::runtime_error&){rejected=true;}
        check(rejected,"training histogram overflow accepted");
        std::cout<<"codec 30 polynomial bytes "<<predicted.size()<<" absolute "<<latest.payload.size()<<'\n';
        ModelHistogram hist{};collect_models(raw,hist);
        auto bank=normalize_models(hist);
        for(const auto& model:bank){unsigned sum=0;for(auto n:model){check(n>0,"zero model frequency");sum+=n;}check(sum==4096,"model sum");}
        auto trained=encode_trained(raw,bank);
        check(!trained.empty()&&decode_trained(trained,raw.size(),bank)==raw,"trained exact roundtrip");
        // Invalid frequencies must fail even for payloads using only stored columns.
        std::string stored="\x01";
        for(unsigned n:{1u,2u,2u,2u,1u}){stored.push_back(0);stored.push_back(char(n));}
        stored.append(8,'\0');
        auto uniform=normalize_models(ModelHistogram{});
        std::string one;le(one,0);le(one,7);one+="[0,0,0]";
        check(decode_trained(stored,one.size(),uniform)==one,"stored trained fixture");
        for(unsigned column=0;column<5;++column){
            for(unsigned invalid:{0u,4097u,17u}){
                auto bad=uniform;bad[column][0]=invalid;
                bool refused=false;try{(void)decode_trained(stored,one.size(),bad);}catch(const std::runtime_error&){refused=true;}
                check(refused,"invalid unused trained bank accepted");
            }
        }
        auto emptyBank=normalize_models(ModelHistogram{});
        check(emptyBank[0][0]==16&&emptyBank[4][255]==16,"empty histogram uniform model");
        auto old=encode_block(raw,CompressionProfile::v23_absolute);
        auto now=encode_block(raw,CompressionProfile::absolute);
        check(now.payload.size()<=old.payload.size(),"absolute regressed against codec 22 profile");
        check(decode_block(now.codec,now.payload,raw.size())==raw,"absolute roundtrip");
        std::cout<<"absolute codec "<<now.codec<<" bytes "<<now.payload.size()<<" vs previous "<<old.payload.size()<<"\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

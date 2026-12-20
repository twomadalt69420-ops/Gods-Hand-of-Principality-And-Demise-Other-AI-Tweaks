#ifdef GH_GHX_PORTABLE_READER
#include "ghx/codec.hpp"
#include "ghx_authored.hpp"
#include "editor_save.hpp"
#else
#include "ghx/encoder.hpp"
#endif
#include "../third_party/ghx/src/limits.hpp"
#include "ghx/temporal.hpp"
#include <vector>
#include <iostream>
#include <stdexcept>
#include <string>
#include <cstdint>
using namespace ghx;
void check(bool v,const char* m){if(!v)throw std::runtime_error(m);}
void le(std::string& s,uint32_t n){for(unsigned i=0;i<4;++i)s.push_back(char((n>>(8*i))&255));}
// Fixed inputs from the independent Python packer a16892bb. Exercise the
// same dispatcher as Reader, even when research targets are disabled.
static void testOrdinaryRecordCodecs(){
    std::string raw;
    for(unsigned i=0;i<5;++i){
        std::string note=i<3?"[100.00,0,0]":"[200,1,25]";
        le(raw,i<3?0:2);le(raw,static_cast<uint32_t>(note.size()));raw+=note;
    }
    constexpr unsigned char joint[]{
        0x00,0x00,0x2f,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
        0x10,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x5b,0x31,0x30,0x30,0x2e,0x30,
        0x30,0x2c,0x30,0x2c,0x30,0x5d,0x0e,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
        0x5b,0x32,0x30,0x30,0x2c,0x31,0x2c,0x32,0x35,0x5d,0x18,
    };
    constexpr unsigned char separate[]{
        0x01,0x00,0x3b,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
        0x0c,0x00,0x00,0x00,0x5b,0x31,0x30,0x30,0x2e,0x30,0x30,0x2c,0x30,0x2c,
        0x30,0x5d,0x0a,0x00,0x00,0x00,0x5b,0x32,0x30,0x30,0x2c,0x31,0x2c,0x32,
        0x35,0x5d,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
        0x02,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x18,
    };
    constexpr unsigned char dictionary[]{
        0x00,0x01,0x2f,0x00,0x00,0x00,0x78,0xda,0x63,0x65,0x60,0x60,0x60,0x02,
        0x62,0x01,0x06,0x08,0x88,0x36,0x34,0x30,0xd0,0x33,0x30,0xd0,0x01,0xc2,
        0x58,0x3e,0xa8,0x5c,0xb4,0x11,0x50,0xc0,0x50,0xc7,0xc8,0x34,0x56,0x02,
        0x00,0x54,0xcd,0x05,0x09,
    };
    constexpr unsigned char binary[]{
        0x01,0x34,0x00,0x00,0x00,0x78,0xda,0xe3,0x61,0x64,0x65,0x00,0x02,0x1e,
        0x46,0x06,0x01,0x06,0x08,0x88,0x36,0x34,0x30,0xd0,0x33,0x30,0xd0,0x01,
        0xc2,0x58,0x3e,0x20,0x9f,0x09,0x24,0x66,0x04,0x14,0x30,0xd4,0x31,0x32,
        0x8d,0x65,0x64,0xd9,0xc7,0x02,0x00,0x69,0xa9,0x05,0xd0,
    };

    auto bytes=[](const auto& buf){
        return std::string(reinterpret_cast<const char*>(buf),sizeof(buf));
    };
    auto refuse=[](unsigned tag,const std::string& wire,std::size_t extent){
        try{(void)decode_block(tag,wire,extent);}
        catch(const std::runtime_error&){return;}
        throw std::runtime_error("invalid record block accepted");
    };
    auto verify=[&](unsigned tag,const std::string& wire){
        check(decode_block(tag,wire,raw.size())==raw,"record bytes or occurrence order changed");
        refuse(tag,wire,raw.size()-1);
        refuse(tag,wire,raw.size()+1);
        refuse(tag,wire.substr(0,wire.size()-1),raw.size());
        refuse(tag,wire+'\0',raw.size());
    };
    // Raw LZMA2 signals lc/lp/pb in the compressed chunk. Both the
    // portable and full readers must accept both small-column presets.
    constexpr unsigned char lc0[]{
        0x00,0xe0,0x00,0x5f,0x00,0x23,0x00,0x00,0x00,0x69,0x3d,0x61,
        0xf7,0xd4,0x21,0xf7,0x3f,0x03,0x5c,0x24,0xfa,0xbe,0x00,0x79,
        0xf0,0x0c,0x3b,0xcf,0x51,0xac,0x93,0xcb,0xb3,0xf4,0x48,0xd6,
        0x1b,0x42,0x13,0x1d,0x60,0x94,0x00,0x00,
    };
    verify(21,bytes(lc0));
    constexpr unsigned char lc1[]{
        0x00,0xe0,0x00,0x5f,0x00,0x23,0x01,0x00,0x00,0x69,0x3d,0x61,
        0xf7,0xd4,0x21,0xf7,0x3f,0x03,0x5c,0x24,0xfa,0xbe,0x00,0x79,
        0xf0,0x0c,0x3b,0xcf,0x51,0xac,0x93,0xcb,0xb3,0xf4,0x48,0xd6,
        0x1b,0x42,0x13,0x1d,0x60,0x94,0x00,0x00,
    };
    verify(21,bytes(lc1));
    verify(35,bytes(joint));
    verify(35,bytes(separate));
    verify(35,bytes(dictionary));
    verify(40,bytes(binary));
    for(unsigned ids:{0x19u,0x98u,0u}){ // wrong first use, nonzero padding, unused key
        auto bad=bytes(joint);bad.back()=static_cast<char>(ids);refuse(35,bad,raw.size());
    }
    auto recursive=bytes(binary);recursive[0]=40;
    refuse(40,recursive,raw.size());
    refuse(41,bytes(binary),raw.size());
    std::cout<<"ordinary codecs 35 and 40 preserve individual source records\n";
}
#ifdef GH_GHX_PORTABLE_READER
static void testPortableAuthoring() {
    // All files live in a private staging directory removed by Save.
    gh::editor_files::Save scratch;
    const auto path = scratch.stage(std::filesystem::current_path() / "portable-test.ghx");
    const std::string metadata = R"({"song":{"song":"Created","bpm":120,"notes":[{"sectionNotes":[]},{"sectionNotes":[]}]}})";
    const std::string typed = R"([10,1,25.25,"Alt Animation"])";
    const std::string tap = "[100,3,0]";
    auto generate = [&](const gh::AuthoredNoteSink& emit) {
        for (unsigned i = 0; i < 70003; ++i) emit(i < 1000 ? 0 : 1, i < 1000 ? typed : tap);
        return metadata;
    };
    gh::authored::save(path, 70003, generate);
    Reader reader(path);
    check(reader.blocks() > 1 && reader.chart_json() == metadata, "portable GHX directory");
    unsigned i = 0;
    reader.visit_all([&](const NoteRecord& row) {
        check(row.section == (i < 1000 ? 0u : 1u) && row.json == (i < 1000 ? typed : tap),
              "portable GHX record mismatch");
        ++i;
    });
    check(i == 70003, "portable GHX count changed");
    bool refused = false;
    try { gh::authored::save(path, 70003, generate); }
    catch (const std::runtime_error&) { refused = true; }
    check(refused, "portable GHX overwrote an occupied staging path");
}
#endif
int main(){
    try{
        const auto cap=std::min<std::uint64_t>(std::string().max_size(),std::numeric_limits<std::streamsize>::max());
        check(ghx::limits::checked_read_size(cap)==cap,"process read boundary");
        bool oversized=false;
        try{(void)ghx::limits::checked_read_size(cap+1);}catch(const std::runtime_error&){oversized=true;}
        check(oversized,"unrepresentable read size accepted");
        testOrdinaryRecordCodecs();
#ifdef GH_GHX_PORTABLE_READER
        testPortableAuthoring();
#endif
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
        for(const auto& n:std::vector<std::string>{"[0,0]","[0,0.0,0]","[0,0e0,0]","[true,0,0]","[0,0,null]","[01,0,0]","[0,0,0,]","[0,0,0.]","[0,0,1e+]","[0,0,-]","[+1,0,0]","[0,-01,0]","[0,0,0] trailing","[0,0,0,{\"x\":1,\"x\":2}]","[0,0,0,\"\\uD800\"]",std::string("[0,0,0]\0x",10)}){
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
        // Both parsers must validate strings and duplicate keys as strictly
        // as the full archive reader, including escaped surrogate pairs.
        validate_note_json(R"([1,0,0,"\uD83C\uDFB5"])");
        validate_note_json(R"([1,0,0,"\\uDC01"])");
        validate_note_json(R"([1,0,0,"\udbff\udfff"])");
        validate_json_value(R"({"\ud800\udc00":"\uD7FF\uE000"})");
        validate_note_json("[1,0,0,\"S\xc3\xa3o\"]");
        for(const auto& bad:std::vector<std::string>{
                R"([1,0,0,"\uD800"])",R"([1,0,0,"\uDC01"])",R"([1,0,0,"\uD800\u0000"])",
                R"([1,0,0,{"\udc00":1}])",R"([1,0,0,"\uD800\\uDC00"])",
                R"([1,0,0,{"a":1,"\u0061":2}])","[1,0,0,\"\xc0\x80\"]","[1,0,0,\"\xf4\x90\x80\x80\"]"}){
            bool rejected=false;
            try{validate_note_json(bad);}catch(const std::runtime_error&){rejected=true;}
            if(!rejected)throw std::runtime_error("invalid JSON note accepted: "+bad);
        }
#ifdef GH_GHX_PORTABLE_READER
        std::cout<<"Portable GHX record and exact time checks passed\n";
#else
        std::string raw;
        for(unsigned i=0;i<500;++i){
            auto note="["+std::to_string(i*125)+","+std::to_string(i%8)+",0,\"Normal\",{\"tag\":\"a,b\"}]";
            if(i<2)note="[0,3,0,\"same\"]";
            if(i==2)note="[-0.000,2,1E-20]";
            if(i==3)note="[1.234567890123456789,3,100000000000000000000000]";
            if(i==4)note="[-0.000000000001,4,0.000000000001]";
            if(i==5)note="[-999999999999999999,5,1000000000000000000]";
            if(i==6)note="[0.0010,6,12.3400]";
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
#endif
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

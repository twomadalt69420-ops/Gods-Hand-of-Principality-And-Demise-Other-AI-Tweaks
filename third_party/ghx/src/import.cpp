#include "ghx/writer.hpp"
#include "ghx/temporal.hpp"
#include "ghx/codec.hpp"
#include "limits.hpp"
#include <rapidjson/document.h>
#include <algorithm>
#include <chrono>
#include <openssl/evp.h>
#include <array>
#include <fstream>
#include <functional>
#include <random>
#include <set>
#include <stdexcept>
#include <system_error>

namespace ghx {
namespace {
using S=std::string;
using V=std::string_view;
using U=std::uint64_t;
constexpr std::size_t max_meta=64u<<20;
void check(bool b,const char* msg) {if(!b) throw std::runtime_error(msg);}
void append(S& out,V value,std::size_t limit) {
    check(out.size()<=limit && value.size()<=limit-out.size(),"JSON value exceeds limit");out.append(value);
}
bool ws(int c) {return c==' ' || c=='\n' || c=='\r' || c=='\t';}
class RecordDigest {
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(),EVP_MD_CTX_free};
public:
    RecordDigest(){check(ctx && EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"record hash init failed");}
    void add(std::uint32_t section,V note){
        std::array<unsigned char,8> header{};
        for(unsigned i=0;i<4;++i){header[i]=static_cast<unsigned char>(section>>(8*i));
            header[4+i]=static_cast<unsigned char>(note.size()>>(8*i));}
        check(EVP_DigestUpdate(ctx.get(),header.data(),header.size())==1 &&
              EVP_DigestUpdate(ctx.get(),note.data(),note.size())==1,"record hash update failed");
    }
    std::array<unsigned char,32> finish(){
        std::array<unsigned char,32> result{};unsigned len=0;
        check(EVP_DigestFinal_ex(ctx.get(),result.data(),&len)==1 && len==32,"record hash failed");return result;
    }
};
class Parser {
    std::istream& in;
    const NoteVisitor& visitor;
    U budget,total=0;
    const std::size_t meta_limit=limits::manifest_bytes();
    int peek() {while(ws(in.peek())) in.get();return in.peek();}
    void expect(char c) {check(peek()==c,"unexpected JSON token");in.get();}
    void ch(S& out,char c,std::size_t limit) {check(out.size()<limit,"JSON value exceeds limit");out.push_back(c);}
    S string(std::size_t limit) {
        expect('"');S out="\"";bool escape=false;
        while(true) {
            int c=in.get();check(c!=EOF && c>=32,"invalid JSON string");
            ch(out,char(c),limit);
            if(escape) escape=false;
            else if(c=='\\') escape=true;
            else if(c=='"') return out;
        }
    }
    S key_name(const S& raw) {
        rapidjson::Document d;d.Parse<rapidjson::kParseValidateEncodingFlag>(raw.data(),raw.size());
        check(!d.HasParseError() && d.IsString(),"invalid JSON key");
        return S(d.GetString(),d.GetStringLength());
    }
    template<class F> S object(F member,std::size_t limit) {
        expect('{');S out="{";std::set<S> keys;
        if(peek()=='}') {in.get();return "{}";}
        while(true) {
            auto raw=string(limit);auto name=key_name(raw);
            check(keys.insert(name).second,"duplicate JSON key");
            expect(':');append(out,raw,limit);ch(out,':',limit);
            append(out,member(name),limit);
            if(peek()=='}') {in.get();ch(out,'}',limit);return out;}
            expect(',');ch(out,',',limit);
        }
    }
    S value(std::size_t limit,unsigned depth=0) {
        check(depth<128,"JSON depth exceeds limit");
        int c=peek();
        if(c=='"') return string(limit);
        if(c=='{') return object([&](const S&){return value(limit,depth+1);},limit);
        if(c=='[') {
            in.get();S out="[";
            if(peek()==']') {in.get();return "[]";}
            while(true) {
                append(out,value(limit,depth+1),limit);
                if(peek()==']') {in.get();ch(out,']',limit);return out;}
                expect(',');ch(out,',',limit);
            }
        }
        S out;
        while((c=in.peek())!=EOF && !ws(c) && c!=',' && c!=']' && c!='}') {
            ch(out,char(in.get()),limit);
        }
        check(!out.empty(),"expected JSON value");
        return out; // full native JSON validation rejects invalid literals
    }
    // Preserve all bytes inside a note array, including its whitespace.
    S raw_note(){
        expect('[');S out="[";unsigned depth=1;bool quoted=false,escape=false;
        while(depth){
            int c=in.get();check(c!=EOF,"truncated note array");ch(out,char(c),max_note);
            if(quoted){if(escape)escape=false;else if(c=='\\')escape=true;else if(c=='"')quoted=false;}
            else if(c=='"')quoted=true;
            else if(c=='['||c=='{'){check(depth<128,"note depth exceeds limit");++depth;}
            else if(c==']'||c=='}')--depth;
        }
        validate_note_json(out);return out;
    }
    S notes(std::uint32_t section) {
        expect('[');
        if(peek()==']') {in.get();return "[]";}
        while(true) {
            auto note=raw_note();check(total<budget,"JSON note budget exceeded");++total;if(visitor)visitor({section,note});
            if(peek()==']') {in.get();return "[]";}
            expect(',');
        }
    }
    S sections() {
        expect('[');S out="[";U section=0;
        if(peek()==']') {in.get();return "[]";}
        while(true) {
            check(section<=0xffffffffu,"section index overflow");
            append(out,object([&](const S& key){
                return key=="sectionNotes"?notes(static_cast<std::uint32_t>(section)):value(meta_limit);
            },meta_limit),meta_limit);
            ++section;
            if(peek()==']') {in.get();ch(out,']',meta_limit);return out;}
            expect(',');ch(out,',',meta_limit);
        }
    }
public:
    Parser(std::istream& input,const NoteVisitor& v,U max):in(input),visitor(v),budget(max){}
    U count()const{return total;}
    S parse() {
        bool song=false,found_notes=false;
        auto skeleton=object([&](const S& key) {
            if(key!="song") return value(meta_limit);
            song=true;
            return object([&](const S& field) {
                if(field!="notes") return value(meta_limit);
                found_notes=true;return sections();
            },meta_limit);
        },meta_limit);
        check(song && found_notes && peek()==EOF && in.eof() && !in.bad(),"invalid Psych chart or trailing data");
        return skeleton;
    }
};
struct Temp {
    std::filesystem::path dir;
    explicit Temp(const std::filesystem::path& destination) {
        auto parent=destination.parent_path();if(parent.empty()) parent=".";
        std::random_device random;
        for(unsigned i=0;i<32;++i) {
            auto path=parent/(".ghx-write-"+std::to_string(random())+"-"+std::to_string(random()));
            if(std::filesystem::create_directory(path)) {dir=std::move(path);return;}
        }
        throw std::runtime_error("could not create temporary directory");
    }
    ~Temp(){std::error_code ec;std::filesystem::remove_all(dir,ec);}
};
}
JsonScanResult scan_json(const std::filesystem::path& source,const NoteVisitor& visitor,U budget){
    std::ifstream in(source,std::ios::binary);check(bool(in),"cannot open source JSON");
    Parser parser(in,visitor,budget);auto skeleton=parser.parse();
    validate_json_value(skeleton);return {parser.count(),std::move(skeleton)};
}
U write_trained_candidate(const std::filesystem::path& source,std::ostream& out,V skeleton,WriterOptions options){
    check(options.compact_blocks&&options.page_rows&&!options.models,"training requires compact paged baseline");
    Reader baseline(source);
    check(baseline.revision()==4&&baseline.declared_notes()<=options.max_notes,"invalid training baseline");
    check(baseline.manifest_json().starts_with("{\"chart\":"+S(skeleton)+",\"notes\":"),"training skeleton mismatch");
    ModelHistogram histogram{};U count=0;
    for(std::size_t b=0;b<baseline.blocks();++b){
        auto block=baseline.read_verified_block(b,options.max_notes-count);
        collect_models(block.raw_records(),histogram);count+=block.notes();
    }
    check(count==baseline.declared_notes(),"training record count mismatch");
    options.models=std::make_shared<const ModelBank>(normalize_models(histogram));
    Writer writer(out,options);count=0;
    for(std::size_t b=0;b<baseline.blocks();++b){
        auto block=baseline.read_verified_block(b,options.max_notes-count);
        writer.append_verified_block(block);count+=block.notes();
    }
    check(count==baseline.declared_notes()&&writer.finish(skeleton)==count,"trained writer count mismatch");
    return count;
}
U pack_json(const std::filesystem::path& source,const std::filesystem::path& destination,WriterOptions options,
            std::size_t verify_index_bytes,std::size_t verify_cache_bytes,bool train_models,bool force_models) {
    check(!force_models||train_models,"force models requires training");
    check(!train_models||(options.compact_blocks&&options.page_rows&&!options.models),"training requires compact paged baseline");
    check(!std::filesystem::exists(destination),"destination already exists");
    Temp temp(destination);auto candidate=temp.dir/"chart.ghx";
    U total;RecordDigest source_records;S expectedSkeleton;
    {
        std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create temporary GHX");
        Writer writer(out,options);
        auto scan=scan_json(source,[&](const NoteRecord& n){writer.append(n.section,n.json);source_records.add(n.section,n.json);},options.max_notes);
        expectedSkeleton=std::move(scan.skeleton);
        total=writer.finish(expectedSkeleton);check(total==scan.notes,"writer count mismatch");
        out.close();check(bool(out),"could not close GHX");
    }
    // Each candidate is independently admitted against the source digest.
    const auto expected=source_records.finish();
    const auto prefix="{\"chart\":"+expectedSkeleton+(options.page_rows?",\"notes\":":",\"blocks\":[");
    auto verify=[&](const std::filesystem::path& file){
        RecordDigest decoded;
        auto visit=[&](const NoteRecord& n){decoded.add(n.section,n.json);};
        if(options.indexed){
            StreamingOptions o;o.max_notes=options.max_notes;o.index_bytes=verify_index_bytes;o.cache_bytes=verify_cache_bytes;o.workers=options.workers;
            TemporalReader reader(file,o,visit);
            check(reader.fully_verified()&&reader.notes()==total,"index verification failed");
            check(reader.manifest_json().starts_with(prefix),"import metadata mismatch");
        }else{
            Reader reader(file);
            check(reader.manifest_json().starts_with(prefix),"import metadata mismatch");
            check(reader.visit_all(visit,options.max_notes)==total,"verification failed");
        }
        check(decoded.finish()==expected,"ordered source record digest mismatch");
    };
    verify(candidate);
    if(train_models){
        auto trained=temp.dir/"trained.ghx";
        {
            std::ofstream out(trained,std::ios::binary);check(bool(out),"cannot create trained candidate");
            check(write_trained_candidate(candidate,out,expectedSkeleton,options)==total,"trained writer count mismatch");
            out.close();check(bool(out),"could not close trained candidate");
        }
        verify(trained);
        if(force_models||std::filesystem::file_size(trained)<std::filesystem::file_size(candidate))
            candidate=std::move(trained);
    }
    // Atomic no-overwrite publication on the same filesystem. Hard links must
    // be supported by the destination filesystem; no unsafe overwrite fallback.
    std::filesystem::create_hard_link(candidate,destination);
    return total;
}

}

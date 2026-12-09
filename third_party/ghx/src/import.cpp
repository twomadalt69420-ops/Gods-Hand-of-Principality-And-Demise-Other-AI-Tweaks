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
#include <limits>
#include <set>
#include <sstream>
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
    SectionVisitor sectionVisitor;
    U firstSection=0;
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
        expect('[');S out="[";U section=firstSection;
        if(peek()==']') {in.get();return "[]";}
        const auto limit=sectionVisitor?std::min(meta_limit,max_block):meta_limit;
        while(true) {
            check(section<=0xffffffffu,"section index overflow");
            auto item=object([&](const S& key){
                return key=="sectionNotes"?notes(static_cast<std::uint32_t>(section)):value(limit);
            },limit);
            if(sectionVisitor)sectionVisitor(static_cast<std::uint32_t>(section),item);
            else append(out,item,meta_limit);
            ++section;
            if(peek()==']') {in.get();ch(out,']',meta_limit);return out;}
            expect(',');if(!sectionVisitor)ch(out,',',meta_limit);
        }
    }
public:
    Parser(std::istream& input,const NoteVisitor& v,U max,SectionVisitor sections={},U first=0):in(input),visitor(v),sectionVisitor(std::move(sections)),firstSection(first),budget(max){}
    void parse_section_page(){sections();check(peek()==EOF&&in.eof()&&!in.bad(),"trailing section page data");}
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
void scan_section_page(V bytes,U first,const SectionVisitor& visitor){
    std::istringstream in{S(bytes)};const NoteVisitor noNotes;
    Parser parser(in,noNotes,0,visitor,first);parser.parse_section_page();
}
// Hash the exact source bytes, optionally only the note/page prefix.
std::array<unsigned char,32> source_digest(const std::filesystem::path& path,U start=0,U length=UINT64_MAX){
    std::ifstream in(path,std::ios::binary);check(bool(in),"cannot open archive for hashing");
    check(start<=U(std::numeric_limits<std::streamoff>::max()),"hash offset overflow");
    in.seekg(static_cast<std::streamoff>(start));check(bool(in),"hash seek failed");
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    check(ctx&&EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"source hash init failed");
    std::array<char,65536> buf{};
    while(length){
        auto n=static_cast<std::streamsize>(std::min<U>(length,buf.size()));
        in.read(buf.data(),n);auto got=in.gcount();check(!in.bad(),"source hash read failed");
        check(EVP_DigestUpdate(ctx.get(),buf.data(),static_cast<size_t>(got))==1,"source hash update failed");
        if(length!=UINT64_MAX){check(got==n,"truncated source prefix");length-=U(got);}
        else if(got!=n){check(in.eof(),"source hash incomplete");break;}
    }
    std::array<unsigned char,32> result{};unsigned len=0;
    check(EVP_DigestFinal_ex(ctx.get(),result.data(),&len)==1&&len==32,"source hash failed");return result;
}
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
JsonScanResult scan_json(const std::filesystem::path& source,const NoteVisitor& visitor,U budget,const SectionVisitor& sections){
    std::ifstream in(source,std::ios::binary);check(bool(in),"cannot open source JSON");
    Parser parser(in,visitor,budget,sections);auto skeleton=parser.parse();
    validate_json_value(skeleton);return {parser.count(),std::move(skeleton)};
}
U write_trained_candidate(const std::filesystem::path& source,std::ostream& out,V skeleton,WriterOptions options){
    check(options.compact_blocks&&options.page_rows&&!options.models,"training requires compact paged baseline");
    Reader baseline(source);
    check(baseline.base_revision()==(options.section_rows?6u:4u)&&baseline.directory_group_width()==options.directory_groups&&baseline.declared_notes()<=options.max_notes,"invalid training baseline");
    check(!options.section_rows||options.section_rows==baseline.section_page_rows(),"training section width mismatch");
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
    if(options.section_rows)baseline.validate_sections([&](U page,V data){
        scan_section_page(data,page*options.section_rows,[&](std::uint32_t id,V sec){writer.append_section(id,sec);});
    });
    check(count==baseline.declared_notes()&&writer.finish(skeleton)==count,"trained writer count mismatch");
    return count;
}
U pack_json(const std::filesystem::path& source,const std::filesystem::path& destination,WriterOptions options,
            std::size_t verify_index_bytes,std::size_t verify_cache_bytes,bool train_models,bool force_models) {
    check(!force_models||train_models,"force models requires training");
    check(!train_models||(options.compact_blocks&&options.page_rows&&!options.models),"training requires compact paged baseline");
    check(!std::filesystem::exists(destination),"destination already exists");
    Temp temp(destination);auto candidate=temp.dir/"chart.ghx";
    U total,sectionCount=0;RecordDigest source_records,source_sections;S expectedSkeleton;
    {
        std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create temporary GHX");
        Writer writer(out,options);
        std::ifstream in(source,std::ios::binary);check(bool(in),"cannot open source JSON");
        const NoteVisitor notes=[&](const NoteRecord& n){writer.append(n.section,n.json);source_records.add(n.section,n.json);};
        SectionVisitor sections;
        if(options.section_rows)sections=[&](std::uint32_t id,V sec){
            writer.append_section(id,sec);source_sections.add(id,sec);++sectionCount;
        };
        Parser parser(in,notes,options.max_notes,sections);
        expectedSkeleton=parser.parse();validate_json_value(expectedSkeleton);
        total=writer.finish(expectedSkeleton);check(total==parser.count(),"writer count mismatch");
        out.close();check(bool(out),"could not close GHX");
    }
    // Each candidate is independently admitted against the source digest.
    const auto expected=source_records.finish();
    const auto expectedSections=source_sections.finish();
    const auto prefix="{\"chart\":"+expectedSkeleton+(options.page_rows?",\"notes\":":",\"blocks\":[");
    auto verify=[&](const std::filesystem::path& file){
        RecordDigest decoded,decodedSections;U seenSections=0;
        SectionPageVisitor sections;
        if(options.section_rows)sections=[&](U page,V data){
            scan_section_page(data,page*options.section_rows,[&](std::uint32_t id,V sec){
                check(id==seenSections,"section ordinal mismatch");
                decodedSections.add(id,sec);++seenSections;
            });
        };
        auto visit=[&](const NoteRecord& n){decoded.add(n.section,n.json);};
        if(options.indexed){
            StreamingOptions o;o.max_notes=options.max_notes;o.index_bytes=verify_index_bytes;o.cache_bytes=verify_cache_bytes;o.workers=options.workers;
            TemporalReader reader(file,o,visit,{}, {},sections);
            check(reader.fully_verified()&&reader.notes()==total,"index verification failed");
            check(reader.manifest_json().starts_with(prefix),"import metadata mismatch");
        }else{
            Reader reader(file);
            check(reader.manifest_json().starts_with(prefix),"import metadata mismatch");
            check(reader.visit_all_addressed([&](std::size_t,U,std::size_t,const NoteRecord& n){visit(n);},options.max_notes,sections)==total,"verification failed");
        }
        check(decoded.finish()==expected,"ordered source record digest mismatch");
        check(seenSections==sectionCount&&decodedSections.finish()==expectedSections,"ordered section metadata digest mismatch");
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

GroupResult reframe_groups(const std::filesystem::path& source,const std::filesystem::path& destination,
                          std::vector<std::size_t> widths,U limit,bool force){
    check(!widths.empty() && !std::filesystem::exists(destination),"invalid widths or destination exists");
    for(auto w:widths)check(w==0 || w==16 || w==64 || w==256,"invalid group width");
    std::sort(widths.begin(),widths.end());widths.erase(std::unique(widths.begin(),widths.end()),widths.end());
    const auto fingerprint=source_digest(source);Temp temp(destination);
    auto winner=temp.dir/"best.ghx",candidate=temp.dir/"candidate.ghx";
    GroupResult result{};result.source_bytes=std::filesystem::file_size(source);result.bytes=result.source_bytes;result.width=-1;
    {
        Reader old(source);check(old.base_revision()>=4 && old.base_revision()<=7,"requires compact paged archive");
        RecordDigest expected;result.notes=old.visit_all([&](const NoteRecord& n){expected.add(n.section,n.json);},limit);
        auto digest=expected.finish();
        const auto prefix=source_digest(source,8,old.directory_offset()-8);
        for(auto width:widths){
            {std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create grouped candidate");
            write_grouped_archive(old,source,out,width);out.close();check(bool(out),"cannot close candidate");}
            {
                Reader next(candidate);RecordDigest actual;
                check(next.base_revision()==old.base_revision() && next.revision()==(width?8:old.base_revision()) &&
                      next.directory_group_width()==width && next.chart_json()==old.chart_json() &&
                      next.model_bank()==old.model_bank() && next.sections()==old.sections() &&
                      next.section_pages()==old.section_pages() && next.directory_pages()==old.directory_pages(),"grouped metadata mismatch");
                check(next.visit_all([&](const NoteRecord& n){actual.add(n.section,n.json);},limit)==result.notes &&
                      actual.finish()==digest,"grouped record digest mismatch");
                check(next.directory_offset()==old.directory_offset()&&source_digest(candidate,8,next.directory_offset()-8)==prefix,"compressed note/page prefix changed");
                for(std::size_t i=0;i<old.directory_pages();++i)check(old.directory_entry(i)==next.directory_entry(i),"directory entry changed");
                for(U i=0;i<old.section_pages();++i){auto a=old.stored_section_page(i),b=next.stored_section_page(i);check(a.bytes==b.bytes && a.raw_size==b.raw_size,"section bytes changed");}
            }
            auto size=std::filesystem::file_size(candidate);result.candidates.emplace_back(width,size);
            if((force && result.width<0) || size<result.bytes){
                if(result.width>=0)std::filesystem::remove(winner);
                std::filesystem::rename(candidate,winner);result.bytes=size;result.width=static_cast<int>(width);
            }else std::filesystem::remove(candidate);
        }
    }
    check(source_digest(source)==fingerprint,"source changed");
    if(result.width<0){check(std::filesystem::copy_file(source,winner),"cannot copy source");check(source_digest(winner)==fingerprint,"source copy changed");}
    std::filesystem::create_hard_link(winner,destination);return result;
}


}

#include "ghx/writer.hpp"
#include "ghx/temporal.hpp"
#include "ghx/codec.hpp"
#include "limits.hpp"
#include "worker_pool.hpp"
#include <rapidjson/document.h>
#include <algorithm>
#include <chrono>
#include <openssl/evp.h>
#include <array>
#include <fstream>
#include <functional>
#include <future>
#include <deque>
#include <list>
#include <map>
#include <random>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <cstdio>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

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
    void bytes(V value){check(EVP_DigestUpdate(ctx.get(),value.data(),value.size())==1,"stream hash failed");}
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
    bool wide_sections=false;
    const S* replacement_sections=nullptr;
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
        if(peek()==']') {in.get();return replacement_sections?*replacement_sections:"[]";}
        check(!replacement_sections,"metadata root must have an empty section list");
        const auto limit=sectionVisitor&&!wide_sections?std::min(meta_limit,max_block):meta_limit;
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
    Parser(std::istream& input,const NoteVisitor& v,U max,SectionVisitor sections={},U first=0,
           bool wide=false,const S* replacement=nullptr):in(input),visitor(v),sectionVisitor(std::move(sections)),
           firstSection(first),budget(max),wide_sections(wide),replacement_sections(replacement){}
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
// A private, bounded-memory snapshot of metadata and source record digests.
// The large note stream is not copied. Replaying sections independently
// checks their exact ordered digest before the candidate can be published.
struct SourceSnapshot {
    std::filesystem::path path;
    S root,flat;
    U notes=0,section_count=0;
    std::array<unsigned char,32> records{},sections{};
    explicit SourceSnapshot(const std::filesystem::path& source,const std::filesystem::path& spool,U budget,bool need_flat):path(spool){
        std::ifstream in(source,std::ios::binary);check(bool(in),"cannot open snapshot source");
        std::ofstream out(path,std::ios::binary);check(bool(out),"cannot create section snapshot");
        RecordDigest record_hash,section_hash;
        const NoteVisitor nv=[&](const NoteRecord& n){record_hash.add(n.section,n.json);};
        SectionVisitor sv=[&](uint32_t id,V sec){
            check(id==section_count,"snapshot section order mismatch");
            validate_json_value(sec);
            section_hash.add(id,sec);++section_count;
            U n=sec.size();for(unsigned i=0;i<8;++i)out.put(char(n>>(8*i)));
            out.write(sec.data(),static_cast<std::streamsize>(sec.size()));check(bool(out),"snapshot section write failed");
        };
        Parser parser(in,nv,budget,sv,0,true);
        root=parser.parse();validate_json_value(root);notes=parser.count();
        records=record_hash.finish();sections=section_hash.finish();
        out.close();check(bool(out),"snapshot close failed");
        if(need_flat){
            S array="[";
            replay([&](uint32_t id,V sec){
                if(id)append(array,",",limits::manifest_bytes());
                append(array,sec,limits::manifest_bytes());
            });
            append(array,"]",limits::manifest_bytes());
            std::istringstream input(root);const NoteVisitor no_notes;
            Parser flat_parser(input,no_notes,0,{},0,false,&array);
            flat=flat_parser.parse();validate_json_value(flat);
        }
    }
    void replay(const SectionVisitor& visitor) const{
        std::ifstream in(path,std::ios::binary);check(bool(in),"cannot read section snapshot");
        RecordDigest digest;
        for(U i=0;i<section_count;++i){
            U n=0;for(unsigned j=0;j<8;++j){auto c=in.get();check(c!=EOF,"truncated snapshot header");n|=U(static_cast<unsigned char>(c))<<(8*j);}
            check(n>0&&n<=limits::manifest_bytes()&&n<=U(std::numeric_limits<std::streamsize>::max()),"invalid snapshot length");
            S sec(static_cast<size_t>(n),'\0');check(bool(in.read(sec.data(),static_cast<std::streamsize>(n))),"truncated snapshot section");
            check(i<=UINT32_MAX,"snapshot ordinal overflow");digest.add(static_cast<uint32_t>(i),sec);
            if(visitor)visitor(static_cast<uint32_t>(i),sec);
        }
        check(in.peek()==EOF&&in.eof()&&!in.bad()&&digest.finish()==sections,"snapshot section digest mismatch");
    }
};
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
using StageReplay=std::function<JsonScanResult(const NoteVisitor&,const SectionVisitor&)>;
using HistogramProvider=std::function<ModelHistogram(const std::filesystem::path&,Reader&,U)>;
static ModelHistogram scan_training_histogram(Reader& baseline,U budget,U* scanned=nullptr){
    ModelHistogram histogram{};U count=0;
    for(std::size_t b=0;b<baseline.blocks();++b){
        auto block=baseline.read_verified_block(b,budget-count);
        collect_models(block.raw_records(),histogram);count+=block.notes();
        if(scanned)++*scanned;
    }
    check(count==baseline.declared_notes(),"training record count mismatch");
    return histogram;
}
static U write_trained_candidate_impl(const std::filesystem::path& source,std::ostream& out,V skeleton,WriterOptions options,
                                     const std::function<void(const std::filesystem::path&,WriterOptions&)>& configure,
                                     const HistogramProvider& load_histogram={}){
    check(options.compact_blocks&&options.page_rows&&!options.models,"training requires compact paged baseline");
    Reader baseline(source);
    check(baseline.base_revision()==(options.section_rows?6u:4u)&&baseline.directory_group_width()==options.directory_groups&&baseline.declared_notes()<=options.max_notes,"invalid training baseline");
    check(!options.section_rows||options.section_rows==baseline.section_page_rows(),"training section width mismatch");
    check(baseline.manifest_json().starts_with("{\"chart\":"+S(skeleton)+",\"notes\":"),"training skeleton mismatch");
    const auto histogram=load_histogram?load_histogram(source,baseline,options.max_notes):
        scan_training_histogram(baseline,options.max_notes);
    U count=0;
    options.models=std::make_shared<const ModelBank>(normalize_models(histogram));
    options.checkpoint_encoder={};options.checkpoint_recover={};options.checkpoint_commit={};
    if(configure)configure(source,options);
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
U write_trained_candidate(const std::filesystem::path& source,std::ostream& out,V skeleton,WriterOptions options){
    return write_trained_candidate_impl(source,out,skeleton,std::move(options),{});
}
static U pack_json_impl(const std::filesystem::path& source,const std::filesystem::path& destination,WriterOptions options,
            std::size_t verify_index_bytes,std::size_t verify_cache_bytes,bool train_models,bool force_models,
            const std::filesystem::path* reuse,bool preserve_trained=false,const SourceSnapshot* snapshot=nullptr,const std::function<void()>& before_publish={},
            const std::function<void(const std::filesystem::path&,WriterOptions&)>& configure_trained={},
            const HistogramProvider& load_histogram={},const StageReplay& staged={},
            const std::function<void(Writer&)>& replay_prefix={},
            const std::filesystem::path* completed_candidate=nullptr,
            const std::function<void(const std::filesystem::path&)>& save_candidate={}) {
    check((!completed_candidate&&!save_candidate)||(staged&&replay_prefix&&!reuse&&!snapshot&&!train_models),"invalid final candidate recovery configuration");
    check(!replay_prefix||(staged&&!reuse&&!snapshot&&!train_models),"invalid prefix replay configuration");
    check(!staged||(!reuse&&!snapshot),"staged input cannot use layout reuse");
    check(!force_models||train_models,"force models requires training");
    check((!options.checkpoint_encoder&&!options.checkpoint_recover&&!options.checkpoint_commit)||((!train_models||configure_trained)&&!reuse&&!snapshot),"checkpoint cannot use unconfigured training or layout reuse");
    check(!train_models||(options.compact_blocks&&options.page_rows&&!options.models),"training requires compact paged baseline");
    check(!preserve_trained||(reuse&&!train_models&&!options.models&&options.compact_blocks&&options.page_rows),
          "invalid trained baseline reuse");
    std::unique_ptr<Reader> baseline;
    if(reuse){
        baseline=std::make_unique<Reader>(*reuse);
        const auto base=baseline->base_revision();
        check((base==5||base==7)==preserve_trained&&baseline->indexed()==options.indexed&&
              baseline->declared_notes()<=options.max_notes,"incompatible compression baseline");
        if(preserve_trained)options.models=std::make_shared<const ModelBank>(baseline->model_bank());
    }
    check(!std::filesystem::exists(destination),"destination already exists");
    Temp temp(destination);auto candidate=temp.dir/"chart.ghx";
    U total,sectionCount=0;RecordDigest source_records,source_sections;S expectedSkeleton;
    if(completed_candidate){
        // Never publish a hard link to the persistent workspace archive.
        check(std::filesystem::copy_file(*completed_candidate,candidate),"cannot copy recovered candidate");
        SectionVisitor sections;
        if(options.section_rows)sections=[&](std::uint32_t id,V sec){
            check(id==sectionCount,"recovered section order mismatch");
            source_sections.add(id,sec);++sectionCount;
        };
        auto replay=staged([&](const NoteRecord& n){source_records.add(n.section,n.json);},sections);
        total=replay.notes;expectedSkeleton=std::move(replay.skeleton);validate_json_value(expectedSkeleton);
    }else{
        std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create temporary GHX");
        Writer writer(out,options);
        // Layout-only candidates retain exact verified compressed blocks.
        // A private source snapshot supplies independent expected digests
        // and metadata without another full parse of the original JSON.
        U reused_count=0;
        if(baseline){
            for(std::size_t b=0;b<baseline->blocks();++b){
                auto block=baseline->read_verified_block(b,options.max_notes-reused_count);
                writer.append_verified_block(block,preserve_trained);reused_count+=block.notes();
            }
            check(reused_count==baseline->declared_notes(),"reused baseline count mismatch");
        }
        if(replay_prefix)replay_prefix(writer);
        const NoteVisitor notes=[&](const NoteRecord& n){
            if(!reuse&&!replay_prefix)writer.append(n.section,n.json);
            source_records.add(n.section,n.json);
        };
        SectionVisitor sections;
        if(options.section_rows)sections=[&](std::uint32_t id,V sec){
            writer.append_section(id,sec);source_sections.add(id,sec);++sectionCount;
        };
        U parsed=0;
        if(snapshot&&reuse){
            expectedSkeleton=options.section_rows?snapshot->root:snapshot->flat;
            check(!expectedSkeleton.empty(),"missing cached skeleton");
            if(options.section_rows)snapshot->replay(sections);
            parsed=snapshot->notes;
        }else if(staged){
            auto replay=staged(notes,sections);expectedSkeleton=std::move(replay.skeleton);parsed=replay.notes;
            validate_json_value(expectedSkeleton);
        }else{
            std::ifstream in(source,std::ios::binary);check(bool(in),"cannot open source JSON");
            Parser parser(in,notes,options.max_notes,sections);
            expectedSkeleton=parser.parse();validate_json_value(expectedSkeleton);parsed=parser.count();
        }
        total=writer.finish(expectedSkeleton);check(total==parsed&&(!reuse||total==reused_count),"writer count mismatch");
        out.close();check(bool(out),"could not close GHX");
    }
    // Each candidate is independently admitted against the source digest.
    const auto scanned=source_records.finish();
    const auto expected=snapshot?snapshot->records:scanned;
    const auto expectedSections=source_sections.finish();
    if(snapshot){
        check(total==snapshot->notes&&expectedSkeleton==(options.section_rows?snapshot->root:snapshot->flat),
              "source snapshot root or count mismatch");
        if(!reuse)check(scanned==expected,"source snapshot record digest mismatch");
        if(options.section_rows)check(sectionCount==snapshot->section_count&&expectedSections==snapshot->sections,
                                      "source snapshot section digest mismatch");
    }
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
    if(save_candidate&&!completed_candidate)save_candidate(candidate);
    if(completed_candidate){
        Reader layout(candidate);
        check(layout.base_revision()==(options.section_rows?6u:options.compact_blocks?4u:3u)&&
              layout.directory_group_width()==options.directory_groups&&layout.directory_page_rows()==options.page_rows&&
              (!options.section_rows||layout.section_page_rows()==options.section_rows)&&layout.indexed()==options.indexed&&
              layout.declared_notes()==total,"recovered candidate layout mismatch");
    }
    verify(candidate);
    if(train_models){
        auto trained=temp.dir/"trained.ghx";
        {
            std::ofstream out(trained,std::ios::binary);check(bool(out),"cannot create trained candidate");
            check(write_trained_candidate_impl(candidate,out,expectedSkeleton,options,configure_trained,load_histogram)==total,"trained writer count mismatch");
            out.close();check(bool(out),"could not close trained candidate");
        }
        verify(trained);
        if(force_models||std::filesystem::file_size(trained)<std::filesystem::file_size(candidate))
            candidate=std::move(trained);
    }
    // Atomic no-overwrite publication on the same filesystem. Hard links must
    // be supported by the destination filesystem; no unsafe overwrite fallback.
    if(before_publish)before_publish();
    std::filesystem::create_hard_link(candidate,destination);
    return total;
}

U pack_json(const std::filesystem::path& source,const std::filesystem::path& destination,WriterOptions options,
            std::size_t verify_index_bytes,std::size_t verify_cache_bytes,bool train_models,bool force_models){
    return pack_json_impl(source,destination,options,verify_index_bytes,verify_cache_bytes,train_models,force_models,nullptr);
}

namespace {
namespace fs=std::filesystem;
S binary_digest(V value){
    std::array<unsigned char,32> result{};unsigned len=0;
    check(EVP_Digest(value.data(),value.size(),result.data(),&len,EVP_sha256(),nullptr)==1&&len==32,"journal hash failed");
    return S(reinterpret_cast<const char*>(result.data()),result.size());
}
void journal_le(S& out,U value,unsigned n){for(unsigned i=0;i<n;++i)out.push_back(char((value>>(8*i))&255));}
U journal_int(V data,std::size_t offset,unsigned n){
    check(offset<=data.size() && n<=data.size()-offset,"short journal integer");
    U value=0;for(unsigned i=0;i<n;++i)value|=U(static_cast<unsigned char>(data[offset+i]))<<(8*i);return value;
}
void different(const fs::path& a,const fs::path& b){
    check(fs::weakly_canonical(a)!=fs::weakly_canonical(b),"checkpoint paths must differ");
    if(fs::exists(a) && fs::exists(b))check(!fs::equivalent(a,b),"aliased checkpoint paths");
}
// GXST v1 is a source-bound, explicit-event cache; hashes are not signatures.
class StagedInput {
    std::ifstream in;
    U end=0,notes=0,sections=0;
    S root,events_hash,stage_header,stage_footer;
    U stage_size=0;
    S read(std::size_t n){
        check(n<=static_cast<std::uintmax_t>(std::numeric_limits<std::streamsize>::max()),"GXST read exceeds native range");
        S value(n,'\0');check(bool(in.read(value.data(),static_cast<std::streamsize>(n))),"truncated GXST");return value;
    }
    void seek(U offset){
        check(offset<=U(std::numeric_limits<std::streamoff>::max()),"GXST seek exceeds native range");
        in.clear();in.seekg(static_cast<std::streamoff>(offset));check(bool(in),"GXST seek failed");
    }
    static S digest_string(RecordDigest& d){
        auto bytes=d.finish();return S(reinterpret_cast<const char*>(bytes.data()),bytes.size());
    }
public:
    StagedInput(const fs::path& path,const std::array<unsigned char,32>& source,U limit,bool verify_events=true):in(path,std::ios::binary){
        check(bool(in),"cannot open GXST");
        in.seekg(0,std::ios::end);auto extent=in.tellg();
        check(extent>=std::streamoff(141),"truncated GXST");U length=static_cast<U>(extent);
        seek(0);auto header=read(40);
        check(V(header).substr(0,8)==V("GXST\x01\0\0\0",8)&&
              V(header).substr(8)==V(reinterpret_cast<const char*>(source.data()),source.size()),"GXST source mismatch");
        seek(length-100);auto footer=read(100);
        check(footer.substr(0,4)=="GXSE","invalid GXST footer");
        end=journal_int(footer,4,8);auto root_size=journal_int(footer,12,8);
        notes=journal_int(footer,20,8);sections=journal_int(footer,28,8);
        check(end>=40&&end<=length-100&&root_size>0&&root_size==length-100-end&&
              root_size<=limits::manifest_bytes()&&notes<=limit&&sections<=0x100000000ULL,"invalid GXST extent or budget");
        events_hash=footer.substr(36,32);seek(end);root=read(static_cast<std::size_t>(root_size));
        check(binary_digest(root)==footer.substr(68,32),"GXST root checksum mismatch");
        validate_json_value(root);
        S empty="[]";std::istringstream input(root);const NoteVisitor no_notes;
        Parser parser(input,no_notes,0,{},0,false,&empty);(void)parser.parse();
        stage_header=header;stage_footer=footer;stage_size=length;
        if(verify_events){
            seek(40);RecordDigest h;U remaining=end-40;
            while(remaining){auto n=static_cast<std::size_t>(std::min<U>(remaining,1u<<20));h.bytes(read(n));remaining-=n;}
            check(digest_string(h)==events_hash,"GXST event checksum mismatch");
        }
    }
    U section_count()const{return sections;}
    U note_count()const{return notes;}
    U event_end()const{return end;}
    S binding()const{
        S data;journal_le(data,stage_size,8);data+=stage_header;data+=stage_footer;return data;
    }
    struct State {U pos=40,note=0,section=0;bool pending=false;};
    struct Event {S head,data;unsigned kind=0;};
    Event next_event(State& s,U stop){
        check(s.pos<=stop&&stop-s.pos>=13,"truncated indexed event");
        auto head=read(13);s.pos+=13;
        unsigned kind=static_cast<unsigned char>(head[0]);
        auto ordinal=journal_int(head,1,4),n=journal_int(head,5,8);
        check(kind<=1&&ordinal==s.section&&s.section<sections&&n>0&&n<=stop-s.pos&&
              n<=(kind==0?max_note:limits::manifest_bytes()),"invalid indexed event");
        auto payload=read(static_cast<std::size_t>(n));s.pos+=n;
        if(kind==0){
            check(s.note<notes,"indexed note count exceeded");validate_note_json(payload);++s.note;s.pending=true;
        }else{
            validate_json_value(payload);
            S page="["+payload+"]";bool matched=false;
            scan_section_page(page,s.section,[&](std::uint32_t id,V sec){
                check(id==s.section&&sec==payload&&!matched,"invalid indexed section skeleton");matched=true;
            });
            check(matched,"missing indexed section skeleton");
            // Membership of notes in a section requires an empty sectionNotes
            // key; parse with numbers-as-strings to retain large lexical numbers.
            rapidjson::Document d;d.Parse<rapidjson::kParseValidateEncodingFlag|rapidjson::kParseNumbersAsStringsFlag>(payload.data(),payload.size());
            check(!d.HasParseError()&&d.IsObject()&&(!s.pending||d.HasMember("sectionNotes")),"indexed section membership mismatch");
            ++s.section;s.pending=false;
        }
        return {std::move(head),std::move(payload),kind};
    }
    static S entry(const State& a,const State& z,V digest){
        S row;for(U value:{a.pos,z.pos,a.note,z.note,a.section,z.section})journal_le(row,value,8);
        row.push_back(char(a.pending));row.push_back(char(z.pending));row.append(digest);return row;
    }
    static State boundary(V row,bool last){
        auto delta=last?8:0;
        return {journal_int(row,delta,8),journal_int(row,16+delta,8),journal_int(row,32+delta,8),
                static_cast<unsigned char>(row[last?49:48])!=0};
    }
    void scan_chunks(U target,const std::function<void(V)>& emit){
        seek(40);State s,a;RecordDigest all;auto chunk=std::make_unique<RecordDigest>();
        while(s.pos<end){
            auto e=next_event(s,end);all.bytes(e.head);all.bytes(e.data);chunk->bytes(e.head);chunk->bytes(e.data);
            if(s.pos-a.pos>=target||s.pos==end){
                emit(entry(a,s,digest_string(*chunk)));a=s;chunk=std::make_unique<RecordDigest>();
            }
        }
        check(s.note==notes&&s.section==sections&&!s.pending&&digest_string(all)==events_hash,"indexed stage count or digest mismatch");
    }
    U extract_chunk(V row,U begin,U finish,const NoteVisitor& emit){
        auto a=boundary(row,false),z=boundary(row,true);
        // Authenticate the entire selected interval before emitting any record.
        seek(a.pos);RecordDigest first;U remaining=z.pos-a.pos;
        while(remaining){auto n=static_cast<std::size_t>(std::min<U>(remaining,1u<<20));first.bytes(read(n));remaining-=n;}
        check(digest_string(first)==row.substr(50,32),"indexed chunk checksum mismatch");
        seek(a.pos);auto s=a;RecordDigest second;U emitted=0;
        while(s.pos<z.pos){
            auto ordinal=s.note,section=s.section;auto e=next_event(s,z.pos);
            second.bytes(e.head);second.bytes(e.data);
            check(s.note<=z.note&&s.section<=z.section,"indexed chunk count exceeded");
            if(e.kind==0&&ordinal>=begin&&ordinal<finish){emit({static_cast<std::uint32_t>(section),e.data});++emitted;}
        }
        check(s.pos==z.pos&&s.note==z.note&&s.section==z.section&&s.pending==z.pending&&
              digest_string(second)==row.substr(50,32),"indexed chunk coverage mismatch");
        return emitted;
    }
    JsonScanResult replay(const NoteVisitor& emit,const SectionVisitor& emit_section){
        seek(40);U pos=40,seen=0,section=0;bool has_notes=false;
        RecordDigest h;S skeletons="[";
        while(pos<end){
            check(end-pos>=13,"truncated GXST event");
            auto head=read(13);pos+=13;h.bytes(head);
            unsigned kind=static_cast<unsigned char>(head[0]);
            auto ordinal=journal_int(head,1,4),n=journal_int(head,5,8);
            check(kind<=1&&ordinal==section&&section<sections&&n>0&&n<=end-pos&&
                  n<=(kind==0?max_note:limits::manifest_bytes()),"invalid GXST event");
            auto payload=read(static_cast<std::size_t>(n));pos+=n;h.bytes(payload);
            if(kind==0){
                check(seen<notes,"GXST note count exceeded");validate_note_json(payload);
                if(emit)emit({static_cast<std::uint32_t>(ordinal),payload});
                ++seen;has_notes=true;
            }else{
                validate_json_value(payload);
                // Parse the lexical skeleton with the same bounded parser.
                S page="["+payload+"]";bool matched=false;
                scan_section_page(page,section,[&](std::uint32_t id,V sec){
                    check(id==section&&sec==payload&&!matched,"invalid GXST section skeleton");matched=true;
                });
                check(matched,"missing GXST section");
                // Section membership is independently checked by the final Reader.
                if(emit_section)emit_section(static_cast<std::uint32_t>(ordinal),payload);
                else{if(section)append(skeletons,",",limits::manifest_bytes());append(skeletons,payload,limits::manifest_bytes());}
                ++section;has_notes=false;
            }
        }
        check(seen==notes&&section==sections&&!has_notes&&digest_string(h)==events_hash,"GXST event count or digest mismatch");
        append(skeletons,"]",limits::manifest_bytes());
        std::istringstream input(root);const NoteVisitor no_notes;
        Parser parser(input,no_notes,0,{},0,false,&skeletons);
        auto result=parser.parse();validate_json_value(result);return {seen,std::move(result)};
    }
};
// GXSI v1 table is streamed and queried from disk, never resident per note.
constexpr U stage_index_header=196,stage_index_entry=82,stage_index_footer=44;
bool valid_stage_target(U t){return t==65536||t==1048576||t==8388608;}
S stream_exact(std::istream& in,std::size_t size){
    S result(size,'\0');check(bool(in.read(result.data(),static_cast<std::streamsize>(size))),"truncated GXSI");return result;
}
void stream_seek(std::istream& in,U pos){
    check(pos<=U(std::numeric_limits<std::streamoff>::max()),"GXSI seek exceeds native range");
    in.clear();in.seekg(static_cast<std::streamoff>(pos));check(bool(in),"GXSI seek failed");
}
std::array<unsigned char,32> stage_source_binding(const fs::path& stage){
    std::ifstream in(stage,std::ios::binary);check(bool(in),"cannot open GXST");
    auto head=stream_exact(in,40);check(V(head).substr(0,8)==V("GXST\x01\0\0\0",8),"invalid GXST magic");
    std::array<unsigned char,32> result{};
    for(std::size_t i=0;i<result.size();++i)result[i]=static_cast<unsigned char>(head[8+i]);
    return result;
}
S digest_text(const std::array<unsigned char,32>& hash){return S(reinterpret_cast<const char*>(hash.data()),hash.size());}
class StageIndex {
    std::ifstream in;
    U count=0,target=0;
    S stage_hash;
    StagedInput& stage;
public:
    StageIndex(const fs::path& path,StagedInput& staged):in(path,std::ios::binary),stage(staged){
        check(bool(in),"cannot open GXSI");
        in.seekg(0,std::ios::end);auto extent=in.tellg();
        check(extent>=std::streamoff(stage_index_header+stage_index_footer),"truncated GXSI");
        U size=static_cast<U>(extent);
        stream_seek(in,0);auto header=stream_exact(in,stage_index_header);
        check(V(header).substr(0,8)==V("GXSI\x01\0\0\0",8)&&V(header).substr(8,148)==stage.binding(),"GXSI stage binding mismatch");
        stage_hash=header.substr(156,32);target=journal_int(header,188,8);
        check(valid_stage_target(target),"invalid GXSI target");
        stream_seek(in,size-stage_index_footer);auto footer=stream_exact(in,stage_index_footer);
        count=journal_int(footer,4,8);
        check(footer.substr(0,4)=="GXIE"&&(size-stage_index_header-stage_index_footer)%stage_index_entry==0&&
              count==(size-stage_index_header-stage_index_footer)/stage_index_entry,"invalid GXSI extent");
        stream_seek(in,stage_index_header);RecordDigest digest;digest.bytes(header);
        StagedInput::State previous;
        for(U i=0;i<count;++i){
            auto row=stream_exact(in,stage_index_entry);digest.bytes(row);
            auto a=StagedInput::boundary(row,false),z=StagedInput::boundary(row,true);
            check(static_cast<unsigned char>(row[48])<=1&&static_cast<unsigned char>(row[49])<=1&&
                  a.pos==previous.pos&&a.note==previous.note&&a.section==previous.section&&a.pending==previous.pending&&
                  z.pos>a.pos&&z.pos<=stage.event_end()&&z.note>=a.note&&z.note<=stage.note_count()&&
                  z.section>=a.section&&z.section<=stage.section_count()&&(z.note>a.note||z.section>a.section)&&
                  (z.pos==stage.event_end()||z.pos-a.pos>=target),"invalid GXSI entry chain");
            previous=z;
        }
        check(previous.pos==stage.event_end()&&previous.note==stage.note_count()&&previous.section==stage.section_count()&&
              !previous.pending&&digest_text(digest.finish())==footer.substr(12,32),"GXSI coverage or checksum mismatch");
    }
    U chunks()const{return count;}
    S expected_stage_hash()const{return stage_hash;}
    S entry(U i){
        check(i<count,"GXSI entry out of range");
        stream_seek(in,stage_index_header+i*stage_index_entry);return stream_exact(in,stage_index_entry);
    }
    void verify(){
        U seen=0;stage.scan_chunks(target,[&](V row){check(seen<count&&row==entry(seen),"GXSI differs from full scan");++seen;});
        check(seen==count,"GXSI chunk count mismatch");
    }
    StageIndexResult extract(U begin,U end,const NoteVisitor& emit){
        check(begin<=end&&end<=stage.note_count(),"invalid GXSI ordinal range");
        StageIndexResult result{end-begin,stage.section_count(),count};
        if(begin==end)return result;
        U lo=0,hi=count;
        while(lo<hi){U mid=lo+(hi-lo)/2;auto row=entry(mid);if(journal_int(row,24,8)<=begin)lo=mid+1;else hi=mid;}
        check(lo<count,"missing GXSI ordinal");
        U emitted=0;
        for(U i=lo;i<count;++i){
            auto row=entry(i);auto a=StagedInput::boundary(row,false),z=StagedInput::boundary(row,true);
            if(a.note>=end)break;
            if(i==lo)check(a.note<=begin&&begin<z.note,"GXSI ordinal gap");
            emitted+=stage.extract_chunk(row,begin,end,emit);++result.chunks_read;
            check(z.pos-a.pos<=(UINT64_MAX-result.event_bytes_read)/2,"GXSI byte count overflow");
            result.event_bytes_read+=2*(z.pos-a.pos);
            if(z.note>=end)break;
        }
        check(emitted==end-begin,"GXSI output count mismatch");return result;
    }
};
struct ResumeLock {
    fs::path path;
    explicit ResumeLock(fs::path p):path(std::move(p)){check(fs::create_directory(path),"checkpoint locked");}
    ~ResumeLock(){std::error_code ec;fs::remove(path,ec);}
};
struct PauseResume {};
class NativeJournal {
    fs::path path;
    std::unique_ptr<std::FILE,decltype(&std::fclose)> f{nullptr,std::fclose};
    U position=0,old_end=0;
    void open(bool existing){
#ifdef _WIN32
        f.reset(_wfopen(path.c_str(),existing?L"r+b":L"w+b"));
#else
        f.reset(std::fopen(path.c_str(),existing?"r+b":"w+b"));
#endif
        check(bool(f),"cannot open native journal");
    }
    void seek(U offset){
        check(offset<=U(std::numeric_limits<std::int64_t>::max()),"journal offset exceeds native range");
#ifdef _WIN32
        check(_fseeki64(f.get(),static_cast<std::int64_t>(offset),SEEK_SET)==0,"journal seek failed");
#else
        check(::fseeko(f.get(),static_cast<off_t>(offset),SEEK_SET)==0,"journal seek failed");
#endif
        position=offset;
    }
    void sync(){
        check(std::fflush(f.get())==0,"journal flush failed");
#ifdef _WIN32
        check(_commit(_fileno(f.get()))==0,"journal commit failed");
#else
        check(::fsync(fileno(f.get()))==0,"journal sync failed");
#endif
    }
    S read(std::size_t n){
        S result(n,'\0');check(std::fread(result.data(),1,n,f.get())==n,"truncated journal");position+=n;return result;
    }
    void write(V data){
        check(data.size()<=std::numeric_limits<U>::max()-position,"journal overflow");
        check(std::fwrite(data.data(),1,data.size(),f.get())==data.size(),"journal write failed");position+=data.size();
    }
    void repair(U offset){
        f.reset();fs::resize_file(path,offset);open(true);seek(offset);sync();
        old_end=offset;repaired=true;
    }
public:
    U reused=0,added=0;bool repaired=false;
    NativeJournal(const fs::path& p,const S& header):path(p){
        auto status=fs::symlink_status(path);
        bool existing=status.type()!=fs::file_type::not_found;
        if(existing)check(fs::is_regular_file(status),"checkpoint must be a regular file");
        open(existing);
        if(existing){
            old_end=fs::file_size(path);
            check(old_end>=header.size() && read(header.size())==header,"checkpoint source or settings mismatch");
        }else{write(header);sync();old_end=position;}
    }
    EncodedBlock encode(V raw,U rows,CompressionProfile profile,U stop_after){
        constexpr std::size_t header_size=77;
        const auto start=position;
        if(start<old_end){
            if(old_end-start<header_size)repair(start);
            else{
                auto frame=read(header_size);auto codec=static_cast<unsigned char>(frame[0]);
                auto count=journal_int(frame,1,4),size=journal_int(frame,5,4),stored=journal_int(frame,9,4);
                check((codec<=26 || codec==30) && size>0 && size<=max_block && count>0 && count<=size/8 &&
                    stored>0 && stored<=max_block,"invalid journal frame");
                if(stored>old_end-position)repair(start);
                else{
                    auto packed=read(static_cast<std::size_t>(stored));
                    check(count==rows && size==raw.size() && frame.substr(13,32)==binary_digest(raw) &&
                          frame.substr(45,32)==binary_digest(packed),"journal hash or source mismatch");
                    check(decode_block(codec,packed,static_cast<std::size_t>(size))==raw,"journal decoded source mismatch");
                    ++reused;return EncodedBlock{codec,std::move(packed)};
                }
            }
        }
        check(position>=old_end,"journal has unconsumed frames");
        // Positioning between reads and writes is required for update streams.
        seek(position);
        auto result=encode_block(raw,profile);
        check((result.codec<=26 || result.codec==30) && !result.payload.empty() && result.payload.size()<=max_block &&
              decode_block(result.codec,result.payload,raw.size())==raw,"new journal compression mismatch");
        S frame;frame.push_back(char(result.codec));journal_le(frame,rows,4);journal_le(frame,raw.size(),4);
        journal_le(frame,result.payload.size(),4);frame+=binary_digest(raw);frame+=binary_digest(result.payload);
        write(frame);write(result.payload);sync();++added;
        if(stop_after && added>=stop_after)throw PauseResume{};
        return result;
    }
    std::vector<S> recover_window(V raw,U rows){
        constexpr std::size_t head_size=48; // u64 rows, u32 raw size, u32 parts, SHA-256
        auto start=position;
        if(start>=old_end)return {};
        if(old_end-start<head_size){repair(start);return {};}
        auto head=read(head_size);auto count=journal_int(head,0,8),size=journal_int(head,8,4),parts=journal_int(head,12,4);
        check(count==rows && size==raw.size() && parts>=1 && parts<=4 &&
              head.substr(16,32)==binary_digest(raw),"journal window/source mismatch");
        std::vector<S> frames;std::size_t aggregate=0;
        for(U i=0;i<parts;++i){
            if(old_end-position<36){repair(start);return {};}
            auto desc=read(36);auto stored=journal_int(desc,0,4);
            check(stored>32 && stored<=max_block+52 && stored<=max_block+4*52-aggregate,"invalid journal frame extent");
            if(stored>old_end-position){repair(start);return {};}
            auto frame=read(static_cast<std::size_t>(stored));aggregate+=frame.size();
            check(desc.substr(4,32)==binary_digest(frame),"journal physical frame checksum mismatch");
            frames.push_back(std::move(frame));
        }
        ++reused;return frames;
    }
    void commit_window(V raw,U rows,const std::vector<S>& frames,U stop_after){
        check(position>=old_end && !frames.empty() && frames.size()<=4,"invalid window commit");
        seek(position);S head;journal_le(head,rows,8);journal_le(head,raw.size(),4);journal_le(head,frames.size(),4);head+=binary_digest(raw);
        write(head);
        for(const auto& frame:frames){S desc;journal_le(desc,frame.size(),4);desc+=binary_digest(frame);write(desc);write(frame);}
        sync();++added;
        if(stop_after && added>=stop_after)throw PauseResume{};
    }
    S read_snapshot(std::size_t n){
        if(position>=old_end)return {};
        if(old_end-position<n){repair(position);return {};}
        return read(n);
    }
    void append_snapshot(V data){
        check(position>=old_end,"journal has unconsumed snapshots");
        seek(position);write(data);sync();
    }
    void finish(){check(position>=old_end,"journal contains excess frames");}
};
}
StageIndexResult build_stage_index(const fs::path& source,const fs::path& stage,const fs::path& index,U target,U budget){
    check(valid_stage_target(target),"invalid GXSI byte target");
    different(source,stage);different(source,index);different(stage,index);
    check(fs::symlink_status(index).type()==fs::file_type::not_found,"index destination exists");
    const auto source_hash=source_digest(source),stage_hash=source_digest(stage);
    Temp temp(index);auto candidate=temp.dir/"index";
    StagedInput staged(stage,source_hash,budget,false);
    U count=0;
    {
        std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create GXSI");
        auto write=[&](V data){out.write(data.data(),static_cast<std::streamsize>(data.size()));check(bool(out),"GXSI write failed");};
        S header("GXSI\x01\0\0\0",8);header+=staged.binding();header+=digest_text(stage_hash);journal_le(header,target,8);
        check(header.size()==stage_index_header,"GXSI header mismatch");
        RecordDigest digest;digest.bytes(header);write(header);
        staged.scan_chunks(target,[&](V row){write(row);digest.bytes(row);++count;});
        S footer="GXIE";journal_le(footer,count,8);footer+=digest_text(digest.finish());write(footer);
        out.close();check(bool(out),"GXSI close failed");
    }
    {StageIndex verify(candidate,staged);verify.verify();check(verify.chunks()==count,"GXSI verification mismatch");}
    check(source_digest(source)==source_hash&&source_digest(stage)==stage_hash,"source or stage changed during indexing");
    fs::create_hard_link(candidate,index);return {staged.note_count(),staged.section_count(),count,0,0,fs::file_size(index)};
}
StageIndexResult verify_stage_index(const fs::path& source,const fs::path& stage,const fs::path& index,U budget){
    const auto source_hash=source_digest(source),stage_hash=source_digest(stage),index_hash=source_digest(index);
    StagedInput staged(stage,source_hash,budget,false);StageIndex ix(index,staged);
    check(ix.expected_stage_hash()==digest_text(stage_hash),"GXSI full stage hash mismatch");ix.verify();
    check(source_digest(source)==source_hash&&source_digest(stage)==stage_hash&&source_digest(index)==index_hash,"source, stage or index changed");
    return {staged.note_count(),staged.section_count(),ix.chunks(),0,0,fs::file_size(index)};
}
StageIndexResult extract_stage_records(const fs::path& source,const fs::path& stage,const fs::path& index,
    const fs::path& destination,U begin,U end,U budget,bool trusted){
    different(source,destination);different(stage,destination);different(index,destination);
    check(fs::symlink_status(destination).type()==fs::file_type::not_found,"record destination exists");
    check(begin<=end&&end-begin<=budget,"invalid record range or budget");
    const auto source_hash=trusted?stage_source_binding(stage):source_digest(source);
    const auto index_hash=source_digest(index);
    StagedInput staged(stage,source_hash,trusted?UINT64_MAX:budget,false);StageIndex ix(index,staged);
    if(!trusted){check(digest_text(source_digest(stage))==ix.expected_stage_hash(),"GXSI full stage hash mismatch");ix.verify();}
    Temp temp(destination);auto candidate=temp.dir/"records";StageIndexResult result;
    {
        std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create record output");
        result=ix.extract(begin,end,[&](const NoteRecord& n){
            S head;journal_le(head,n.section,4);journal_le(head,n.json.size(),4);
            out.write(head.data(),static_cast<std::streamsize>(head.size()));
            out.write(n.json.data(),static_cast<std::streamsize>(n.json.size()));check(bool(out),"record output failed");
        });
        out.close();check(bool(out),"record output close failed");
    }
    check(source_digest(index)==index_hash,"index changed during extraction");
    if(!trusted)check(source_digest(source)==source_hash&&digest_text(source_digest(stage))==ix.expected_stage_hash(),"source or stage changed");
    result.bytes=fs::file_size(candidate);fs::create_hard_link(candidate,destination);return result;
}
// Each committed chunk is independently immutable, bound to the exact GXSI
// entry and all compression settings. Only uncommitted temp files may be lost.
namespace {
constexpr U prefix_chunk_header=130,prefix_chunk_footer=44;
S prefix_header(V config,U ordinal,V row){
    S h("GXPC\x01\0\0\0",8);h.append(config);journal_le(h,ordinal,8);h.append(row);
    check(h.size()==prefix_chunk_header,"prefix header size mismatch");return h;
}
U inspect_prefix_chunk(const fs::path& path,V header,U expected_notes,const std::function<void(V)>& emit={}){
    check(fs::is_regular_file(fs::symlink_status(path)),"prefix chunk must be a regular file");
    auto size=fs::file_size(path);check(size>=prefix_chunk_header+prefix_chunk_footer,"truncated prefix chunk");
    std::ifstream in(path,std::ios::binary);check(bool(in),"cannot open prefix chunk");
    check(stream_exact(in,prefix_chunk_header)==header,"prefix chunk binding mismatch");
    stream_seek(in,size-prefix_chunk_footer);auto footer=stream_exact(in,prefix_chunk_footer);
    check(footer.substr(0,4)=="GXPE"&&digest_text(source_digest(path,0,size-prefix_chunk_footer))==footer.substr(12,32),"prefix chunk checksum mismatch");
    U frames=journal_int(footer,4,8),seen=0,blocks=0,pos=prefix_chunk_header,end=size-prefix_chunk_footer;
    stream_seek(in,pos);
    while(pos<end){
        check(end-pos>=4,"truncated prefix frame length");auto n=journal_int(stream_exact(in,4),0,4);pos+=4;
        check(n>=53&&n<=max_block+52&&n<=end-pos,"invalid prefix frame extent");
        auto frame=stream_exact(in,static_cast<size_t>(n));pos+=n;
        check(frame.substr(0,4)=="BLK1"&&V(frame).substr(5,3)==V("\0\0\0",3),"invalid prefix block");
        auto count=journal_int(frame,8,4),raw=journal_int(frame,12,4),stored=journal_int(frame,16,4);
        check(count>0&&count<=raw/8&&raw<=max_block&&stored>0&&stored==n-52&&count<=expected_notes-seen,"invalid prefix block count");
        seen+=count;++blocks;if(emit)emit(frame);
    }
    check(pos==end&&seen==expected_notes&&blocks==frames,"prefix chunk coverage mismatch");
    return blocks;
}
void sync_prefix_file(const fs::path& path){
#ifdef _WIN32
    std::unique_ptr<std::FILE,decltype(&std::fclose)> f(_wfopen(path.c_str(),L"r+b"),std::fclose);
    check(f&&_commit(_fileno(f.get()))==0,"prefix file commit failed");
#else
    std::unique_ptr<std::FILE,decltype(&std::fclose)> f(std::fopen(path.c_str(),"r+b"),std::fclose);
    check(f&&::fsync(fileno(f.get()))==0,"prefix file sync failed");
#endif
}
}
PrefixResult prefix_pack_json(const fs::path& source,const fs::path& stage,const fs::path& index,
    const fs::path& destination,const fs::path& workspace,WriterOptions options,U stop_after,
    std::size_t verify_index_bytes,std::size_t verify_cache_bytes,bool persist_pages,bool persist_final,bool stop_before_validation){
    check(!stop_before_validation||persist_final,"final pause requires persistent final candidate");
    check(options.workers>=1&&options.workers<=4&&!options.models&&!options.checkpoint_encoder&&!options.checkpoint_recover&&!options.checkpoint_commit&&!options.page_compression_cache,
          "prefix recovery requires 1..4 workers without trained bank or external page cache");
    check(options.block_size>0&&options.block_size<=max_block&&options.page_rows>0&&options.page_rows<=4096&&
          options.section_rows<=4096&&(!options.section_rows||options.compact_blocks)&&
          (!options.directory_groups||(options.compact_blocks&&(options.directory_groups==16||options.directory_groups==64||options.directory_groups==256))),
          "invalid prefix layout");
    different(source,stage);different(source,index);different(stage,index);
    for(const auto& p:{source,stage,index,destination})different(p,workspace);
    different(source,destination);different(stage,destination);different(index,destination);
    check(fs::symlink_status(destination).type()==fs::file_type::not_found,"prefix destination exists");
    if(fs::symlink_status(workspace).type()==fs::file_type::not_found)check(fs::create_directory(workspace),"cannot create prefix workspace");
    check(fs::is_directory(fs::symlink_status(workspace)),"prefix workspace must be a directory");
    const auto lock_path=workspace/"lock",state=workspace/"config";
    for(const auto& p:{source,stage,index,destination}){different(p,lock_path);different(p,state);}
    ResumeLock lock(lock_path);
    const auto source_hash=source_digest(source),stage_hash=source_digest(stage),index_hash=source_digest(index);
    StagedInput staged(stage,source_hash,options.max_notes,false);StageIndex ix(index,staged);
    check(ix.expected_stage_hash()==digest_text(stage_hash),"prefix stage fingerprint mismatch");
    S config("GXPF\x01\0\0\0",8);
    config+=digest_text(source_hash);config+=digest_text(stage_hash);config+=digest_text(index_hash);
    for(U v:{U(options.profile),U(options.block_size),U(options.page_rows),U(options.indexed),U(options.compact_blocks),
             U(options.compressed_manifest),U(options.section_rows),U(options.directory_groups),options.max_notes,U(options.adaptive_blocks)})journal_le(config,v,8);
    config+=binary_digest(config);const auto config_hash=binary_digest(config);
    if(fs::symlink_status(state).type()==fs::file_type::not_found){
        ix.verify();
        Temp temp(state);auto candidate=temp.dir/"config";
        {NativeJournal initial(candidate,config);}
        fs::create_hard_link(candidate,state);
    }else{
        check(fs::is_regular_file(fs::symlink_status(state))&&fs::file_size(state)==config.size(),"invalid prefix config");
        std::ifstream in(state,std::ios::binary);check(bool(in)&&stream_exact(in,config.size())==config,"prefix source/settings mismatch");
    }
    auto unchanged=[&](){check(source_digest(source)==source_hash&&source_digest(stage)==stage_hash&&
        source_digest(index)==index_hash,"prefix input changed");};
    PrefixResult result;
    // Lazy pool survives all missing GXSI chunks; complete recovery needs none.
    std::unique_ptr<detail::WorkerPool> pool;
    for(U i=0;i<ix.chunks();++i){
        auto row=ix.entry(i);auto a=StagedInput::boundary(row,false),z=StagedInput::boundary(row,true);
        auto path=workspace/("chunk-"+std::to_string(i)+".bin");auto header=prefix_header(config_hash,i,row);
        for(const auto& p:{source,stage,index,destination,state,lock_path})different(p,path);
        if(fs::symlink_status(path).type()!=fs::file_type::not_found){
            result.blocks+=inspect_prefix_chunk(path,header,z.note-a.note);++result.reused_chunks;continue;
        }
        Temp temp(path);auto candidate=temp.dir/"chunk";U blocks=0,rows=0;S raw;
        {
            std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create prefix chunk");
            RecordDigest digest;
            auto write=[&](V data){out.write(data.data(),static_cast<std::streamsize>(data.size()));check(bool(out),"prefix chunk write failed");digest.bytes(data);};
            write(header);
            // The caller alone touches the stage, output and digest. Workers
            // own bounded raw windows and return frames; drain in source order.
            std::deque<std::future<std::vector<S>>> pending;
            auto publish=[&](const std::vector<S>& frames){
                for(const auto& frame:frames){
                    S length;journal_le(length,frame.size(),4);write(length);write(frame);++blocks;
                }
            };
            auto drain=[&](){
                auto frames=pending.front().get();pending.pop_front();publish(frames);
            };
            auto flush=[&](){
                if(!rows)return;
                auto count=rows;rows=0;++result.encoded_windows;
                if(options.workers==1){publish(encode_checkpoint_window(raw,count,options));raw.clear();return;}
                if(!pool){pool=std::make_unique<detail::WorkerPool>(options.workers);result.worker_threads_started=options.workers;}
                S data;data.swap(raw);
                auto opts=options;opts.workers=1;
                pending.push_back(pool->submit([data=std::move(data),count,opts](){
                    return encode_checkpoint_window(data,count,opts);
                }));
                if(pending.size()>=options.workers)drain();
            };
            auto emitted=staged.extract_chunk(row,a.note,z.note,[&](const NoteRecord& n){
                if(!raw.empty()&&raw.size()+8+n.json.size()>options.block_size)flush();
                check(raw.size()+8+n.json.size()<=max_block,"prefix record exceeds block capacity");
                journal_le(raw,n.section,4);journal_le(raw,n.json.size(),4);raw.append(n.json);++rows;
            });
            check(emitted==z.note-a.note,"prefix chunk source count mismatch");flush();while(!pending.empty())drain();
            S footer="GXPE";journal_le(footer,blocks,8);footer+=digest_text(digest.finish());
            out.write(footer.data(),static_cast<std::streamsize>(footer.size()));out.close();check(bool(out),"prefix chunk close failed");
        }
        sync_prefix_file(candidate);
        check(inspect_prefix_chunk(candidate,header,z.note-a.note)==blocks,"prefix candidate coverage mismatch");
        fs::create_hard_link(candidate,path);result.blocks+=blocks;++result.new_chunks;
        if(stop_after&&result.new_chunks>=stop_after){unchanged();result.paused=true;return result;}
    }
    pool.reset(); // no idle compression workers during final verification
    // Optional cache of completed page compression candidates, independent of
    // the GXPC chunks. Page rows and offsets are reconstructed as before.
    if(persist_pages){
        auto directory=workspace/"pages";
        for(const auto& p:{source,stage,index,destination,state,lock_path})different(p,directory);
        if(fs::symlink_status(directory).type()==fs::file_type::not_found)check(fs::create_directory(directory),"cannot create page cache");
        check(fs::is_directory(fs::symlink_status(directory)),"page cache must be a directory");
        options.page_compression_cache=[&,directory](unsigned kind,U ordinal,V raw,const std::function<S()>& compress){
            check(kind<=3&&raw.size()>0&&raw.size()<=max_block,"invalid page cache key");
            auto path=directory/(std::to_string(kind)+"-"+std::to_string(ordinal)+".bin");
            for(const auto& p:{source,stage,index,destination})different(p,path);
            S header("GXPG\x01\0\0\0",8);header+=config_hash;
            journal_le(header,kind,4);journal_le(header,ordinal,8);journal_le(header,raw.size(),8);header+=binary_digest(raw);
            const auto status=fs::symlink_status(path);
            if(status.type()!=fs::file_type::not_found){
                check(fs::is_regular_file(status),"page cache entry must be regular file");
                auto size=fs::file_size(path);
                check(size>=header.size()+8+32&&size<=header.size()+8+32+raw.size(),"invalid page cache extent");
                std::ifstream in(path,std::ios::binary);check(bool(in),"cannot open page cache");
                auto data=stream_exact(in,static_cast<std::size_t>(size));
                check(V(data).substr(0,header.size())==header&&
                      journal_int(data,header.size(),8)==size-header.size()-8-32&&
                      V(data).substr(size-32)==binary_digest(V(data).substr(0,size-32)),"page cache binding or checksum mismatch");
                ++result.reused_page_candidates;
                return data.substr(header.size()+8,size-header.size()-8-32);
            }
            auto packed=compress();check(packed.empty()||packed.size()<raw.size(),"invalid page compression result");
            S data=header;journal_le(data,packed.size(),8);data+=packed;data+=binary_digest(data);
            Temp temp(path);auto candidate=temp.dir/"page";
            {NativeJournal snapshot(candidate,data);}
            fs::create_hard_link(candidate,path);++result.new_page_candidates;return packed;
        };
    }
    // Final independent full stage replay supplies the source record/section
    // digests. Retained physical payloads are decoded and verified, not
    // re-encoded; ordinary Writer rebuilds rows and uses cached page candidates.
    auto replay=[&](const NoteVisitor& n,const SectionVisitor& s){return staged.replay(n,s);};
    auto append_prefix=[&](Writer& writer){
        U blocks=0;
        for(U i=0;i<ix.chunks();++i){
            auto row=ix.entry(i);auto a=StagedInput::boundary(row,false),z=StagedInput::boundary(row,true);
            blocks+=inspect_prefix_chunk(workspace/("chunk-"+std::to_string(i)+".bin"),prefix_header(config_hash,i,row),z.note-a.note,
                [&](V frame){writer.append_checkpoint_frame(frame);});
        }
        check(blocks==result.blocks,"prefix block count changed");
    };
    // Atomic directory installation under the existing workspace lock.
    const auto final_dir=workspace/"final-candidate";
    const auto final_archive=final_dir/"chart.ghx",final_seal=final_dir/"seal";
    const fs::path* completed=nullptr;
    auto seal_prefix=S("GXFC\x01\0\0\0",8)+config_hash;
    auto read_seal=[&](){
        check(fs::is_directory(fs::symlink_status(final_dir))&&
              fs::is_regular_file(fs::symlink_status(final_archive))&&
              fs::is_regular_file(fs::symlink_status(final_seal))&&fs::file_size(final_seal)==112,
              "invalid final candidate checkpoint");
        std::ifstream in(final_seal,std::ios::binary);check(bool(in),"cannot open final candidate seal");
        auto data=stream_exact(in,112);
        check(V(data).substr(0,40)==seal_prefix&&journal_int(data,40,8)==fs::file_size(final_archive)&&
              V(data).substr(48,32)==digest_text(source_digest(final_archive))&&
              V(data).substr(80,32)==binary_digest(V(data).substr(0,80)),"final candidate seal mismatch");
    };
    if(persist_final){
        for(const auto& p:{source,stage,index,destination,state,lock_path}){
            different(p,final_dir);different(p,final_archive);different(p,final_seal);
        }
        if(fs::symlink_status(final_dir).type()!=fs::file_type::not_found){
            read_seal();completed=&final_archive;result.final_candidate_reused=true;
        }
    }
    auto save_final=[&](const fs::path& candidate){
        Temp temp(final_dir);auto archive=temp.dir/"chart.ghx",seal=temp.dir/"seal";
        check(fs::copy_file(candidate,archive),"cannot save final candidate");sync_prefix_file(archive);
        S data=seal_prefix;journal_le(data,fs::file_size(archive),8);data+=digest_text(source_digest(archive));data+=binary_digest(data);
        {NativeJournal snapshot(seal,data);}
        unchanged();
        check(fs::symlink_status(final_dir).type()==fs::file_type::not_found,"final candidate already exists");
        fs::rename(temp.dir,final_dir);
        result.final_candidate_saved=true;
        if(stop_before_validation)throw PauseResume{};
    };
    if(completed&&stop_before_validation){unchanged();result.paused=true;return result;}
    try{
        result.notes=pack_json_impl(source,destination,options,verify_index_bytes,verify_cache_bytes,false,false,nullptr,false,nullptr,
            [&](){unchanged();if(persist_final)read_seal();}, {}, {},replay,append_prefix,completed,
            persist_final?std::function<void(const fs::path&)>(save_final):std::function<void(const fs::path&)>{});
    }catch(const PauseResume&){unchanged();result.paused=true;}
    return result;
}
StageResult build_stage(const fs::path& source,const fs::path& destination,U budget){
    different(source,destination);
    check(fs::symlink_status(destination).type()==fs::file_type::not_found,"stage destination exists");
    const auto fingerprint=source_digest(source);
    Temp temp(destination);auto candidate=temp.dir/"stage";
    U notes=0,sections=0,position=0;RecordDigest events,records,metadata;
    S root;
    {
        std::ifstream in(source,std::ios::binary);check(bool(in),"cannot open stage source");
        std::ofstream out(candidate,std::ios::binary);check(bool(out),"cannot create GXST");
        auto write=[&](V data){
            check(data.size()<=UINT64_MAX-position,"GXST extent overflow");
            out.write(data.data(),static_cast<std::streamsize>(data.size()));check(bool(out),"GXST write failed");position+=data.size();
        };
        S head("GXST\x01\0\0\0",8);head.append(reinterpret_cast<const char*>(fingerprint.data()),fingerprint.size());write(head);
        auto event=[&](unsigned kind,std::uint32_t ordinal,V data){
            check(!data.empty()&&data.size()<=(kind==0?max_note:limits::manifest_bytes()),"GXST event exceeds bounds");
            S h(1,char(kind));journal_le(h,ordinal,4);journal_le(h,data.size(),8);write(h);write(data);events.bytes(h);events.bytes(data);
        };
        const NoteVisitor nv=[&](const NoteRecord& n){
            check(n.section==sections&&notes<budget,"GXST source note order mismatch");
            event(0,n.section,n.json);records.add(n.section,n.json);++notes;
        };
        const SectionVisitor sv=[&](std::uint32_t id,V sec){
            check(id==sections,"GXST source section order mismatch");validate_json_value(sec);
            event(1,id,sec);metadata.add(id,sec);++sections;
        };
        Parser parser(in,nv,budget,sv,0,true);root=parser.parse();validate_json_value(root);
        check(parser.count()==notes,"GXST source count mismatch");
        auto event_end=position;write(root);
        S footer="GXSE";journal_le(footer,event_end,8);journal_le(footer,root.size(),8);journal_le(footer,notes,8);journal_le(footer,sections,8);
        auto digest=events.finish();footer.append(reinterpret_cast<const char*>(digest.data()),digest.size());footer+=binary_digest(root);write(footer);
        out.close();check(bool(out),"GXST close failed");
    }
    // A stage is disposable local cache state. Verify every event and both
    // ordered digests independently before exclusive publication.
    {
        StagedInput replay(candidate,fingerprint,budget);RecordDigest actual,actual_metadata;
        auto r=replay.replay([&](const NoteRecord& n){actual.add(n.section,n.json);},
            [&](std::uint32_t id,V sec){actual_metadata.add(id,sec);});
        check(r.notes==notes&&replay.section_count()==sections&&r.skeleton==root&&
              actual.finish()==records.finish()&&actual_metadata.finish()==metadata.finish(),"GXST roundtrip mismatch");
    }
    check(source_digest(source)==fingerprint,"source changed during staging");
    fs::create_hard_link(candidate,destination);return {notes,sections,fs::file_size(destination)};
}
// Shared histogram checkpoint for independently encoded and reused bases.
static ModelHistogram recover_training_histogram(const fs::path& histogram_path,V header,const fs::path& baseline,
    Reader& reader,U budget,ResumeResult& result,std::array<unsigned char,32>& histogram_baseline_hash,U stop_after=0){
    histogram_baseline_hash=source_digest(baseline);
    S prefix("GXHT\x01\0\0\0",8);
    prefix+=digest_text(histogram_baseline_hash);prefix+=binary_digest(header);
    journal_le(prefix,reader.declared_notes(),8);journal_le(prefix,reader.blocks(),8);
    check(reader.declared_notes()<=budget,"histogram baseline exceeds budget");
    constexpr std::size_t payload_bytes=5*256*8,record_bytes=16+payload_bytes+32;
    constexpr U interval=128;
    const auto size=prefix.size()+payload_bytes+32;
    auto decode=[&](V bytes,std::size_t pos){
        ModelHistogram histogram{};
        for(auto& row:histogram)for(auto& frequency:row){frequency=journal_int(bytes,pos,8);pos+=8;}
        for(const auto& row:histogram){
            U sum=0;for(auto frequency:row){check(frequency<=UINT64_MAX-sum,"histogram count overflow");sum+=frequency;}
            check(sum<=UINT64_MAX/4096,"histogram normalization overflow");
        }
        return histogram;
    };
    auto encode=[&](S& data,const ModelHistogram& histogram){
        for(const auto& row:histogram)for(auto frequency:row)journal_le(data,frequency,8);
    };
    auto unchanged=[&](){check(source_digest(baseline)==histogram_baseline_hash,"baseline changed during histogram scan");};
    auto partial_path=histogram_path;partial_path+=".partial";
    different(partial_path,histogram_path);different(partial_path,baseline);
    const auto status=fs::symlink_status(histogram_path);
    const bool complete=status.type()!=fs::file_type::not_found;
    ModelHistogram finished{};
    if(complete){
        check(fs::is_regular_file(status)&&fs::file_size(histogram_path)==size,"invalid histogram checkpoint extent");
        std::ifstream in(histogram_path,std::ios::binary);check(bool(in),"cannot open histogram checkpoint");
        auto data=stream_exact(in,size);
        check(in.peek()==EOF&&!in.bad()&&V(data).substr(0,prefix.size())==prefix&&
              V(data).substr(size-32)==binary_digest(V(data).substr(0,size-32)),"histogram checkpoint binding or checksum mismatch");
        finished=decode(data,prefix.size());result.histogram_reused=true;
    }
    const auto partial_status=fs::symlink_status(partial_path);
    if(complete&&partial_status.type()==fs::file_type::not_found)return finished;
    if(partial_status.type()!=fs::file_type::not_found)
        check(fs::is_regular_file(partial_status)&&fs::hard_link_count(partial_path)==1,"invalid partial histogram file");
    S partial_header("GXHP\x01\0\0\0",8);partial_header+=V(prefix).substr(8);
    partial_header+=binary_digest(partial_header);
    auto partial=std::make_unique<NativeJournal>(partial_path,partial_header);
    ModelHistogram histogram{};U cursor=0,count=0;
    for(;;){
        auto row=partial->read_snapshot(record_bytes);if(row.empty())break;
        check(V(row).substr(row.size()-32)==binary_digest(V(row).substr(0,row.size()-32)),"partial histogram checksum mismatch");
        U next=journal_int(row,0,8),notes=journal_int(row,8,8);
        check(next>cursor&&next<=reader.blocks()&&notes>count&&notes<=reader.declared_notes()&&
              notes-count>=next-cursor&&notes-count<=(next-cursor)*U(max_block/8)&&
              next-cursor<=interval,"partial histogram cursor mismatch");
        auto recovered=decode(row,16);
        for(std::size_t stream=0;stream<histogram.size();++stream)
            for(std::size_t symbol=0;symbol<histogram[stream].size();++symbol)
                check(recovered[stream][symbol]>=histogram[stream][symbol],"partial histogram count decreased");
        histogram=std::move(recovered);cursor=next;count=notes;
    }
    partial->finish();result.histogram_repaired_tail=partial->repaired;
    auto retire=[&](){
        partial.reset();
        check(fs::is_regular_file(fs::symlink_status(partial_path))&&fs::hard_link_count(partial_path)==1&&
              fs::remove(partial_path),"cannot retire completed partial histogram");
    };
    if(complete){
        check(cursor==reader.blocks()&&count==reader.declared_notes()&&histogram==finished,"partial and completed histogram disagree");
        unchanged();retire();return finished;
    }
    result.histogram_blocks_reused=cursor;
    U last_saved=cursor;
    for(;cursor<reader.blocks();){
        auto block=reader.read_verified_block(static_cast<std::size_t>(cursor),budget-count);
        collect_models(block.raw_records(),histogram);
        count+=block.notes();++cursor;++result.histogram_blocks_scanned;
        const bool pause=stop_after&&result.histogram_blocks_scanned>=stop_after;
        if(cursor-last_saved>=interval||cursor==reader.blocks()||pause){
            S row;journal_le(row,cursor,8);journal_le(row,count,8);encode(row,histogram);
            (void)decode(row,16);
            row+=binary_digest(row);partial->append_snapshot(row);last_saved=cursor;
        }
        if(pause){unchanged();result.histogram_paused=true;throw PauseResume{};}
    }
    check(count==reader.declared_notes(),"training record count mismatch");
    unchanged();
    S data=prefix;encode(data,histogram);data+=binary_digest(data);
    Temp temp(histogram_path);auto candidate=temp.dir/"histogram";
    {NativeJournal snapshot(candidate,data);}
    fs::create_hard_link(candidate,histogram_path);
    retire();return histogram;
}
ResumeResult resume_pack_json(const fs::path& source,const fs::path& destination,const fs::path& journal,
                              WriterOptions options,U stop_after,std::size_t verify_index_bytes,std::size_t verify_cache_bytes,bool train_models,bool force_models,const fs::path& stage,bool force_window_mode,U stop_after_histogram_blocks){
    check(options.workers>=1&&options.workers<=4&&!options.models&&!options.checkpoint_encoder&&!options.checkpoint_recover&&!options.checkpoint_commit,
          "invalid native checkpoint options");
    check(!force_models||train_models,"force models requires training");
    check(!stop_after_histogram_blocks||train_models,"histogram pause requires checkpoint training");
    check(!train_models||(options.compact_blocks&&options.page_rows),"checkpoint training requires compact paged baseline");
    const bool window_mode=force_window_mode||options.adaptive_blocks||options.workers>1||!stage.empty();
    check(options.block_size>0&&options.block_size<=max_block&&options.page_rows<=4096&&options.section_rows<=4096&&
          (!options.compact_blocks||options.page_rows)&&(!options.section_rows||(options.compact_blocks&&options.page_rows))&&
          (!options.directory_groups||(options.compact_blocks&&options.page_rows&&(options.directory_groups==16||options.directory_groups==64||options.directory_groups==256))),
          "invalid checkpoint layout");
    different(source,destination);different(source,journal);different(destination,journal);
    check(fs::symlink_status(destination).type()==fs::file_type::not_found,"destination already exists");
    auto lock_path=journal;lock_path+=".lock";
    different(source,lock_path);different(destination,lock_path);
    auto trained_path=journal;trained_path+=".trained";
    auto histogram_path=journal;histogram_path+=".histogram";
    auto partial_path=histogram_path;partial_path+=".partial";
    if(train_models){
        for(const auto& path:{source,destination,journal,lock_path,trained_path,histogram_path})different(path,partial_path);
        different(source,trained_path);different(destination,trained_path);different(journal,trained_path);different(lock_path,trained_path);
        different(source,histogram_path);different(destination,histogram_path);different(journal,histogram_path);
        different(lock_path,histogram_path);different(trained_path,histogram_path);
    }
    if(!stage.empty()){
        different(stage,source);different(stage,destination);different(stage,journal);different(stage,lock_path);
        if(train_models){different(stage,trained_path);different(stage,histogram_path);different(stage,partial_path);}
    }
    ResumeLock lock(lock_path);
    auto fingerprint=source_digest(source);
    std::unique_ptr<StagedInput> staged;
    std::array<unsigned char,32> stage_fingerprint{};
    StageReplay replay;
    if(!stage.empty()){
        stage_fingerprint=source_digest(stage);
        staged=std::make_unique<StagedInput>(stage,fingerprint,options.max_notes);
        replay=[&](const NoteVisitor& n,const SectionVisitor& s){return staged->replay(n,s);};
    }
    // Native lexical parser and encoder are deliberately a separate journal
    // namespace from Python. No ABI or platform-dependent struct dump.
    S header("GXNJ\x01\0\0\0",8);if(window_mode)header[4]=2;if(staged)header[4]=4;
    header.append(reinterpret_cast<const char*>(fingerprint.data()),fingerprint.size());
    for(U value:{U(options.profile),U(options.block_size),U(options.page_rows),U(options.indexed),
                 U(options.compact_blocks),U(options.compressed_manifest),U(options.section_rows),
                 U(options.directory_groups),options.max_notes})journal_le(header,value,8);
    if(window_mode)journal_le(header,U(options.adaptive_blocks),8);
    if(staged)header.append(reinterpret_cast<const char*>(stage_fingerprint.data()),stage_fingerprint.size());
    header+=binary_digest(header);
    NativeJournal saved(journal,header);ResumeResult result;
    options.reuse_identical_blocks=false;
    if(window_mode){
        options.checkpoint_recover=[&](V raw,U rows){return saved.recover_window(raw,rows);};
        options.checkpoint_commit=[&](V raw,U rows,const std::vector<S>& frames){saved.commit_window(raw,rows,frames,stop_after);};
    }else options.checkpoint_encoder=[&](V raw,U rows){return saved.encode(raw,rows,options.profile,stop_after);};
    std::unique_ptr<NativeJournal> trained;
    std::array<unsigned char,32> histogram_baseline_hash{};
    auto load_histogram=[&](const fs::path& baseline,Reader& reader,U budget)->ModelHistogram{
        saved.finish();
        return recover_training_histogram(histogram_path,header,baseline,reader,budget,result,histogram_baseline_hash,stop_after_histogram_blocks);
    };
    U trained_stop=0;
    auto configure=[&](const fs::path& baseline,WriterOptions& opts){
        saved.finish();
        // Distinct journal namespace for trained physical frames. Bind both
        // the complete conventional baseline and the exact immutable bank.
        S trained_header("GXNJ\x03\0\0\0",8);
        trained_header+=header;
        const auto baseline_hash=source_digest(baseline);
        check(baseline_hash==histogram_baseline_hash,"baseline changed after histogram recovery");
        trained_header.append(reinterpret_cast<const char*>(baseline_hash.data()),baseline_hash.size());
        for(const auto& row:*opts.models)for(auto frequency:row)journal_le(trained_header,frequency,4);
        trained_header+=binary_digest(trained_header);
        trained=std::make_unique<NativeJournal>(trained_path,trained_header);
        check(!stop_after||saved.added<stop_after,"invalid trained pause threshold");
        trained_stop=stop_after?stop_after-saved.added:0;
        opts.reuse_identical_blocks=false;
        opts.checkpoint_recover=[&](V raw,U rows){return trained->recover_window(raw,rows);};
        opts.checkpoint_commit=[&](V raw,U rows,const std::vector<S>& frames){trained->commit_window(raw,rows,frames,trained_stop);};
        result.training_started=true;
    };
    auto unchanged=[&](){check(source_digest(source)==fingerprint,"source changed during compression");
        if(staged)check(source_digest(stage)==stage_fingerprint,"stage changed during compression");};
    try{
        result.notes=pack_json_impl(source,destination,options,verify_index_bytes,verify_cache_bytes,train_models,force_models,nullptr,false,nullptr,
            [&](){saved.finish();if(trained)trained->finish();unchanged();},
            train_models?std::function<void(const fs::path&,WriterOptions&)>(configure):std::function<void(const fs::path&,WriterOptions&)>{},
            train_models?HistogramProvider(load_histogram):HistogramProvider{},replay);
    }catch(const PauseResume&){unchanged();result.paused=true;}
    result.reused_blocks=saved.reused;result.new_blocks=saved.added;result.repaired_tail=saved.repaired;
    if(trained){result.trained_reused_blocks=trained->reused;result.trained_new_blocks=trained->added;result.repaired_tail=result.repaired_tail||trained->repaired;}
    return result;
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


OptimizationResult optimize_json(const std::filesystem::path& source,const std::filesystem::path& destination,
                                 WriterOptions options,const OptimizationSearch& search){
    namespace fs=std::filesystem;
    check(!fs::exists(fs::symlink_status(destination)),"destination already exists");
    check(!options.models,"optimization requires an untrained starting bank");
    auto targets=[](auto values,auto fallback){
        if(values.empty())values.push_back(fallback);
        std::sort(values.begin(),values.end());values.erase(std::unique(values.begin(),values.end()),values.end());return values;
    };
    const auto blocks=targets(search.block_sizes,options.block_size);
    const auto pages=targets(search.page_targets,options.page_rows);
    const auto sections=targets(search.section_targets,options.section_rows);
    const auto groups=targets(search.group_targets,options.directory_groups);
    const auto profiles=targets(search.profiles,options.profile);
    for(auto b:blocks)check(b>0&&b<=max_block,"invalid block target");
    for(auto p:pages)check(p<=4096,"invalid page target");
    for(auto s:sections)check(s<=4096,"invalid section target");
    for(auto g:groups)check(g==0||g==16||g==64||g==256,"invalid group target");
    for(auto p:profiles)check(p==CompressionProfile::fast||p==CompressionProfile::balanced||
        p==CompressionProfile::maximum||p==CompressionProfile::absolute,"invalid optimization profile");
    const auto strategies=search.compare_segments?std::vector<bool>{false,true}:std::vector<bool>{options.adaptive_blocks};
    const auto headers=search.compare_headers?std::vector<bool>{false,true}:std::vector<bool>{options.compact_blocks};
    const auto manifests=search.compare_manifests?std::vector<bool>{false,true}:std::vector<bool>{options.compressed_manifest};
    U source_hash_passes=0,source_parse_passes=0;
    auto hash_source=[&](){++source_hash_passes;return source_digest(source);};
    const auto fingerprint=hash_source();
    check((!search.stop_after_candidates&&!search.checkpoint_windows&&!search.stop_after_windows&&!search.stop_after_histogram_blocks&&!search.prune_completed_journals&&!search.share_candidate_objects&&!search.prune_orphan_objects&&!search.restore_object_cache_bytes&&!search.restore_previous_prefix)||!search.checkpoint_workspace.empty(),"optimization checkpoint requires workspace");
    check(!search.stop_after_windows||search.checkpoint_windows,"window pause requires optimizer window checkpoints");
    check(!search.restore_previous_prefix||(!search.prune_completed_journals&&!search.prune_orphan_objects),"previous prefix reuse is incompatible with cleanup");
    check(!search.stop_after_histogram_blocks||(search.checkpoint_windows&&search.train),"histogram pause requires optimizer window checkpoints and model training");
    const bool persistent=!search.checkpoint_workspace.empty();
    std::unique_ptr<ResumeLock> checkpoint_lock;
    S checkpoint_hash;
    const auto workspace=search.checkpoint_workspace;
    if(persistent){
        check(!options.checkpoint_encoder&&!options.checkpoint_recover&&!options.checkpoint_commit&&!options.page_compression_cache,
              "optimization checkpoint does not accept external callbacks");
        different(source,workspace);different(destination,workspace);
        if(fs::symlink_status(workspace).type()==fs::file_type::not_found)check(fs::create_directory(workspace),"cannot create optimization workspace");
        check(fs::is_directory(fs::symlink_status(workspace)),"invalid optimization workspace");
        auto lock=workspace/"lock",state=workspace/"config";
        for(const auto& path:{source,destination}){different(path,lock);different(path,state);}
        checkpoint_lock=std::make_unique<ResumeLock>(lock);
        S config("GXOP\x01\0\0\0",8);config+=digest_text(fingerprint);
        for(U v:{options.max_notes,U(options.indexed),U(options.reuse_identical_blocks),U(search.train),
                 U(search.reuse_compressed_blocks),U(search.cache_source_metadata)})journal_le(config,v,8);
        auto list=[&](const auto& values){journal_le(config,values.size(),8);for(auto v:values)journal_le(config,U(v),8);};
        list(blocks);list(pages);list(sections);list(groups);list(profiles);list(strategies);list(headers);list(manifests);
        config+=binary_digest(config);checkpoint_hash=binary_digest(config);
        if(fs::symlink_status(state).type()==fs::file_type::not_found){
            Temp t(state);auto file=t.dir/"config";{NativeJournal snapshot(file,config);}fs::create_hard_link(file,state);
        }else{
            check(fs::is_regular_file(fs::symlink_status(state))&&fs::file_size(state)==config.size(),"invalid optimizer configuration");
            std::ifstream in(state,std::ios::binary);check(bool(in)&&stream_exact(in,config.size())==config,"optimizer source or search changed");
        }
    }
    Temp temp(destination);auto candidate=temp.dir/"candidate.ghx",grouped=temp.dir/"grouped.ghx",winner=temp.dir/"winner.ghx";
    std::unique_ptr<SourceSnapshot> snapshot;
    if(search.reuse_compressed_blocks&&search.cache_source_metadata){
        snapshot=std::make_unique<SourceSnapshot>(source,temp.dir/"source-sections.bin",options.max_notes,
                    std::find(sections.begin(),sections.end(),0)!=sections.end());
        ++source_parse_passes;
        check(hash_source()==fingerprint,"source changed during snapshot creation");
    }
    std::unique_ptr<SourceSnapshot> independent;
    if(persistent&&!snapshot){
        independent=std::make_unique<SourceSnapshot>(source,temp.dir/"checkpoint-sections.bin",options.max_notes,
                    std::find(sections.begin(),sections.end(),0)!=sections.end());
        ++source_parse_passes;check(hash_source()==fingerprint,"source changed during checkpoint snapshot");
    }
    const auto* expected=snapshot?snapshot.get():independent.get();
    U saved_count=0,recovered_count=0,sequence=0;
    U windows_saved=0,windows_reused=0,histograms_reused=0,histogram_blocks_reused=0,histogram_blocks_scanned=0;bool paused_inside=false,paused_histogram=false;
    auto histogram_limit=[&](){
        check(!search.stop_after_histogram_blocks||histogram_blocks_scanned<search.stop_after_histogram_blocks,"invalid optimizer histogram pause threshold");
        return search.stop_after_histogram_blocks?search.stop_after_histogram_blocks-histogram_blocks_scanned:0;
    };
    U journals_pruned=0,journal_bytes_removed=0;
    U objects_saved=0,objects_reused=0,object_bytes_saved=0,object_bytes_reused=0,object_candidates_restored=0;
    U object_verify_only_passes=0,object_verify_only_bytes=0;
    U object_inline_hash_passes=0,object_inline_hash_bytes=0;
    U restore_cache_hits=0,restore_cache_hit_bytes=0,restore_cache_bytes=0,restore_cache_peak=0;
    U restore_cache_bypasses=0,restore_cache_bypass_bytes=0;
    U restore_prefix_hits=0,restore_prefix_bytes=0,previous_split=0;
    const auto previous_archive=temp.dir/"previous-restored.ghx";
    // Private content-addressed workspace. References are exact byte ranges,
    // never logical note counts. Split at the end of the note-block region
    // so different metadata/layouts can reuse an identical compressed prefix.
    constexpr U object_target=1u<<20;
    const auto object_dir=workspace/"objects";
    U orphan_objects=0,orphan_bytes=0;
    const auto marks=temp.dir/"object-marks";
    if(search.prune_orphan_objects)check(fs::create_directory(marks),"cannot create private object marks");
    auto ensure_objects=[&](bool create){
        different(source,object_dir);different(destination,object_dir);
        if(create&&fs::symlink_status(object_dir).type()==fs::file_type::not_found)
            check(fs::create_directory(object_dir),"cannot create optimizer object store");
        check(fs::is_directory(fs::symlink_status(object_dir)),"invalid optimizer object store");
    };
    auto object_path=[&](V digest){
        check(digest.size()==32,"invalid optimizer object digest");
        S name;constexpr char alphabet[]="0123456789abcdef";
        for(unsigned char c:digest){name.push_back(alphabet[c>>4]);name.push_back(alphabet[c&15]);}
        auto path=object_dir/(name+".bin");
        different(source,path);different(destination,path);return path;
    };
    auto charge=[&](U& count,U& bytes,U n){
        check(count<UINT64_MAX&&n<=UINT64_MAX-bytes,"optimizer object counter overflow");++count;bytes+=n;
    };
    auto get_object=[&](V digest,U length){
        check(length>0&&length<=object_target,"invalid optimizer object size");
        auto path=object_path(digest);
        check(fs::is_regular_file(fs::symlink_status(path))&&fs::file_size(path)==length,"missing or invalid optimizer object");
        std::ifstream in(path,std::ios::binary);check(bool(in),"cannot open optimizer object");
        auto data=stream_exact(in,static_cast<std::size_t>(length));
        check(in.peek()==EOF&&!in.bad()&&binary_digest(data)==digest,"optimizer object checksum mismatch");
        return data;
    };
    // Only sealed-candidate recovery uses this optional invocation-local LRU.
    // Publication checks and cleanup deliberately bypass it. Under the
    // cooperating workspace contract objects are immutable while locked.
    struct CachedObject {S key,data;fs::file_time_type modified;};
    std::list<CachedObject> restore_lru;
    std::map<S,std::list<CachedObject>::iterator> restore_lookup;
    constexpr std::size_t restore_entry_limit=4096;
    auto get_restored_object=[&](V digest,U length,bool admit)->S{
        const U budget=search.restore_object_cache_bytes;
        if(!budget)return get_object(digest,length);
        if(length>budget){auto data=get_object(digest,length);charge(restore_cache_bypasses,restore_cache_bypass_bytes,length);return data;}
        check(length>0&&length<=object_target,"invalid optimizer object size");
        S key(digest);auto path=object_path(digest);
        check(fs::is_regular_file(fs::symlink_status(path))&&fs::file_size(path)==length,"missing or invalid optimizer object");
        const auto modified=fs::last_write_time(path);
        auto hit=restore_lookup.find(key);
        if(hit!=restore_lookup.end()){
            auto entry=hit->second;
            check(entry->data.size()==length&&entry->modified==modified,"cached optimizer object changed");
            restore_lru.splice(restore_lru.begin(),restore_lru,entry);
            charge(restore_cache_hits,restore_cache_hit_bytes,length);
            return entry->data;
        }
        auto data=get_object(digest,length);
        check(fs::last_write_time(path)==modified,"optimizer object changed during cache fill");
        if(!admit){charge(restore_cache_bypasses,restore_cache_bypass_bytes,length);return data;}
        while(!restore_lru.empty()&&(length>budget-restore_cache_bytes||restore_lru.size()>=restore_entry_limit)){
            auto& old=restore_lru.back();restore_cache_bytes-=old.data.size();
            restore_lookup.erase(old.key);restore_lru.pop_back();
        }
        check(length<=budget-restore_cache_bytes,"optimizer restore cache budget exceeded");
        restore_lru.push_front({std::move(key),std::move(data),modified});
        restore_lookup.emplace(restore_lru.front().key,restore_lru.begin());
        restore_cache_bytes+=length;restore_cache_peak=std::max(restore_cache_peak,restore_cache_bytes);
        return restore_lru.front().data;
    };
    auto ranges=[&](U size,U split,const std::function<void(U)>& visit){
        check(size>=8&&split>=8&&split<=size,"invalid optimizer object boundaries");
        for(U extent:{split-8,size-split})while(extent){
            auto n=std::min<U>(extent,object_target);visit(n);extent-=n;
        }
    };
    auto store_objects=[&](const fs::path& input,const fs::path& recipe,U expected_size){
        ensure_objects(true);
        Reader reader(input);
        U size=fs::file_size(input),split=reader.note_region_end();
        check(size==expected_size&&size>=8&&split>=8&&split<=size,"optimizer object source extent mismatch");
        std::ifstream in(input,std::ios::binary);check(bool(in),"cannot read optimizer object source");
        std::ofstream out(recipe,std::ios::binary);check(bool(out),"cannot create optimizer object recipe");
        RecordDigest digest,archive_hash;
        auto write=[&](V data){out.write(data.data(),static_cast<std::streamsize>(data.size()));check(bool(out),"optimizer recipe write failed");digest.bytes(data);};
        // Hash the original ordered archive bytes as they are read for storage.
        // The private admitted candidate is immutable under the workspace lock.
        auto prefix=stream_exact(in,8);archive_hash.bytes(prefix);
        S head("GXOD\x01\0\0\0",8);journal_le(head,size,8);journal_le(head,split,8);head+=prefix;write(head);
        ranges(size,split,[&](U n){
            auto data=stream_exact(in,static_cast<std::size_t>(n));archive_hash.bytes(data);
            auto hash=binary_digest(data);auto path=object_path(hash);
            if(fs::symlink_status(path).type()==fs::file_type::not_found){
                Temp t(path);auto file=t.dir/"object";{NativeJournal snapshot_file(file,data);}
                fs::create_hard_link(file,path);
                check(get_object(hash,n)==data,"new optimizer object differs from source");
                charge(objects_saved,object_bytes_saved,n);
            }else{
                check(get_object(hash,n)==data,"optimizer object collision");
                charge(objects_reused,object_bytes_reused,n);
            }
            write(hash);
        });
        check(in.peek()==EOF&&in.eof()&&!in.bad(),"optimizer object source extent changed");
        auto footer=digest_text(digest.finish());out.write(footer.data(),static_cast<std::streamsize>(footer.size()));
        out.close();check(bool(out),"optimizer recipe close failed");sync_prefix_file(recipe);
        charge(object_inline_hash_passes,object_inline_hash_bytes,size);
        return digest_text(archive_hash.finish());
    };
    auto restore_objects=[&](const fs::path& recipe,const fs::path& output,U expected_size,V expected_hash){
        ensure_objects(false);different(source,recipe);different(destination,recipe);
        check(fs::is_regular_file(fs::symlink_status(recipe))&&fs::file_size(recipe)>=64,"invalid optimizer recipe");
        std::ifstream in(recipe,std::ios::binary);check(bool(in),"cannot read optimizer recipe");
        auto head=stream_exact(in,32);
        check(V(head).substr(0,8)==V("GXOD\x01\0\0\0",8),"invalid optimizer recipe magic");
        U size=journal_int(head,8,8),split=journal_int(head,16,8);
        check(size==expected_size&&size>=8&&split>=8&&split<=size,"optimizer recipe extent mismatch");
        auto chunks=[](U n){return n/object_target+U(n%object_target!=0);};
        U count=chunks(split-8)+chunks(size-split);
        check(count<=(UINT64_MAX-64)/32&&fs::file_size(recipe)==64+32*count,"invalid optimizer recipe length");
        RecordDigest recipe_hash,archive_hash;recipe_hash.bytes(head);
        // An empty output requests verification only: authenticate every
        // object and the complete ordered byte stream without disk materialization.
        const bool materialize=!output.empty();
        std::ofstream out;
        if(materialize){out.open(output,std::ios::binary);check(bool(out),"cannot restore optimizer candidate");}
        std::ifstream previous_input;
        bool try_previous=materialize&&search.restore_previous_prefix&&previous_split>8;
        if(try_previous){
            previous_input.open(previous_archive,std::ios::binary);
            check(bool(previous_input),"cannot open previous private reconstruction");
            previous_input.seekg(8);check(bool(previous_input),"cannot seek previous private reconstruction");
        }
        U streamed=0;
        auto write=[&](V data){
            check(data.size()<=size-streamed,"optimizer restore extent overflow");
            if(materialize){out.write(data.data(),static_cast<std::streamsize>(data.size()));check(bool(out),"optimizer restore write failed");}
            archive_hash.bytes(data);streamed+=data.size();
        };
        write(V(head).substr(24,8));
        ranges(size,split,[&](U n){
            auto hash=stream_exact(in,32);recipe_hash.bytes(hash);
            // A long sequential scan must not evict its useful beginning
            // merely to retain the suffix. Admit only complete note-prefix
            // objects within the budget for oversized archives. Hits remain
            // eligible anywhere, and every uncached object is verified.
            const U budget=search.restore_object_cache_bytes;
            const bool admit=!search.restore_cache_protect_prefix||size-8<=budget||
                (streamed<=split&&n<=split-streamed&&streamed-8<=budget&&n<=budget-(streamed-8));
            bool reused_prefix=false;
            if(try_previous){
                // Require the same complete object boundary in both note
                // regions, not merely an equal archive offset. Rehash the
                // private bytes against the current recipe's exact object ID.
                const bool aligned=streamed<split&&streamed<previous_split&&
                    n==std::min<U>(object_target,split-streamed)&&
                    n==std::min<U>(object_target,previous_split-streamed);
                if(aligned){
                    auto prior=stream_exact(previous_input,static_cast<std::size_t>(n));
                    if(binary_digest(prior)==hash){
                        auto path=object_path(hash);
                        check(fs::is_regular_file(fs::symlink_status(path))&&fs::file_size(path)==n,
                              "missing or invalid optimizer prefix object");
                        write(prior);charge(restore_prefix_hits,restore_prefix_bytes,n);reused_prefix=true;
                    }
                }
                // Stop speculative reads immediately on the first mismatch.
                if(!reused_prefix)try_previous=false;
            }
            if(!reused_prefix)write(materialize?get_restored_object(hash,n,admit):get_object(hash,n));
            if(search.prune_orphan_objects){
                // One empty private marker per distinct live object. No
                // unbounded in-memory set of recipe hashes.
                auto mark=marks/object_path(hash).filename();
                if(fs::symlink_status(mark).type()==fs::file_type::not_found){
                    std::ofstream marker(mark,std::ios::binary);check(bool(marker),"cannot mark live optimizer object");
                    marker.close();check(bool(marker),"cannot close optimizer object mark");
                }
            }
        });
        check(stream_exact(in,32)==digest_text(recipe_hash.finish())&&in.peek()==EOF&&!in.bad(),"optimizer recipe checksum mismatch");
        if(materialize){out.close();check(bool(out)&&fs::file_size(output)==size,"restored optimizer candidate extent mismatch");}
        check(streamed==size&&digest_text(archive_hash.finish())==expected_hash,"restored optimizer candidate checksum mismatch");
        if(previous_input.is_open())previous_input.close();
        if(materialize&&search.restore_previous_prefix){
            if(previous_split)check(fs::remove(previous_archive),"cannot retire previous private reconstruction");
            fs::create_hard_link(output,previous_archive);previous_split=split;
        }
        if(!materialize)charge(object_verify_only_passes,object_verify_only_bytes,size);
    };
    // All candidate recipes are marked during reconstruction. Sweep only
    // after the full deterministic grid and final winner have been verified.
    // Unknown candidate namespaces could contain additional references:
    // reject rather than treating them as garbage.
    auto sweep_objects=[&](){
        if(!search.prune_orphan_objects)return;
        U seen=0;
        for(const auto& entry:fs::directory_iterator(workspace)){
            auto name=entry.path().filename().string();
            if(!V(name).starts_with("candidate-"))continue;
            auto digits=V(name).substr(10);U id=0;
            check(!digits.empty()&&(digits.size()==1||digits.front()!='0'),"unknown optimizer candidate namespace");
            for(char c:digits){
                check(c>='0'&&c<='9'&&id<=(UINT64_MAX-U(c-'0'))/10,"unknown optimizer candidate ordinal");
                id=id*10+U(c-'0');
            }
            check(id<sequence&&fs::is_directory(entry.symlink_status())&&seen<sequence,"unknown optimizer candidate");
            ++seen;
        }
        check(seen==sequence,"incomplete optimizer candidate namespace");
        if(fs::symlink_status(object_dir).type()==fs::file_type::not_found)return;
        ensure_objects(false);
        auto orphan=[&](const fs::directory_entry& entry)->bool{
            auto name=entry.path().filename().string();
            if(name.size()!=68||name.substr(64)!=".bin")return false;
            for(unsigned i=0;i<64;++i)if(!((name[i]>='0'&&name[i]<='9')||(name[i]>='a'&&name[i]<='f')))return false;
            return fs::symlink_status(marks/name).type()==fs::file_type::not_found;
        };
        auto inspect=[&](const fs::directory_entry& entry)->U{
            auto path=entry.path();auto name=path.filename().string();S digest;
            auto hex=[](char c){return unsigned(c<='9'?c-'0':c-'a'+10);};
            for(unsigned i=0;i<64;i+=2)digest.push_back(char((hex(name[i])<<4)|hex(name[i+1])));
            check(fs::is_regular_file(entry.symlink_status())&&fs::hard_link_count(path)==1,"unsafe orphan optimizer object");
            for(const auto& protected_path:{source,destination,workspace/"config",workspace/"lock",winner})
                different(protected_path,path);
            auto size=fs::file_size(path);
            check(get_object(digest,size).size()==size,"invalid orphan optimizer object");
            return size;
        };
        // Preflight every orphan before deleting any. A disk-backed list
        // avoids iterator invalidation and an unbounded vector of paths.
        auto list=temp.dir/"orphan-list";
        {
            std::ofstream out(list,std::ios::binary);check(bool(out),"cannot create orphan list");
            for(const auto& entry:fs::directory_iterator(object_dir))if(orphan(entry)){
                auto size=inspect(entry);auto name=entry.path().filename().string();
                S row=name;journal_le(row,size,8);out.write(row.data(),static_cast<std::streamsize>(row.size()));
                check(bool(out),"cannot write orphan list");
            }
            out.close();check(bool(out),"cannot close orphan list");
        }
        check(hash_source()==fingerprint,"source changed before optimizer object cleanup");
        std::ifstream in(list,std::ios::binary);check(bool(in),"cannot read orphan list");
        while(in.peek()!=EOF){
            auto row=stream_exact(in,76);auto path=object_dir/row.substr(0,68);
            fs::directory_entry entry(path);
            check(orphan(entry)&&inspect(entry)==journal_int(row,68,8),"orphan changed before cleanup");
            auto size=journal_int(row,68,8);
            check(orphan_objects<UINT64_MAX&&size<=UINT64_MAX-orphan_bytes,"optimizer cleanup counter overflow");
            check(fs::remove(path),"cannot remove orphan optimizer object");
            ++orphan_objects;orphan_bytes+=size;
        }
        check(in.eof()&&!in.bad(),"orphan list read failed");
    };
    // Only clean a deterministic candidate's exact native sidecars after
    // its complete sealed replacement has been independently admitted.
    // Never remove an active/stale lock, symlink, directory or alias.
    auto prune_journals=[&](U id,const WriterOptions& o,unsigned base,const fs::path& archive,const fs::path& seal){
        if(!search.prune_completed_journals)return;
        auto journal=workspace/("pending-"+std::to_string(id)+".native-journal");
        auto lock=journal;lock+=".lock";
        check(fs::symlink_status(lock).type()==fs::file_type::not_found,"candidate journal is locked; cannot prune");
        S header("GXNJ\x02\0\0\0",8);header+=digest_text(fingerprint);
        for(U value:{U(o.profile),U(o.block_size),U(o.page_rows),U(o.indexed),
                     U(o.compact_blocks),U(o.compressed_manifest),U(o.section_rows),
                     U(o.directory_groups),o.max_notes,U(o.adaptive_blocks)})journal_le(header,value,8);
        header+=binary_digest(header);
        auto trained=journal;trained+=".trained";auto histogram=journal;histogram+=".histogram";
        auto partial=histogram;partial+=".partial";
        check(fs::symlink_status(partial).type()==fs::file_type::not_found,"unexpected partial histogram for completed optimizer candidate");
        // Preflight every sidecar before unlinking any of them. Base last
        // permits an interrupted cleanup to retry independently.
        std::vector<std::pair<fs::path,U>> removable;
        for(const auto& path:{trained,histogram,journal}){
            const auto status=fs::symlink_status(path);
            if(status.type()==fs::file_type::not_found)continue;
            check(fs::is_regular_file(status),"invalid journal cleanup entry");
            for(const auto& protected_path:{source,destination,archive,seal,workspace/"config",workspace/"lock",lock})
                different(protected_path,path);
            check(fs::hard_link_count(path)==1,"journal cleanup refuses shared file");
            const auto size=fs::file_size(path);
            std::ifstream in(path,std::ios::binary);check(bool(in),"cannot inspect journal for cleanup");
            if(path==journal){
                check(size>=header.size()&&stream_exact(in,header.size())==header,"journal cleanup binding mismatch");
            }else if(path==trained){
                check(base==5||base==7,"unexpected trained journal");
                S prefix("GXNJ\x03\0\0\0",8);prefix+=header;
                check(size>=prefix.size()+32+5*256*4+32&&stream_exact(in,prefix.size())==prefix,"trained journal cleanup binding mismatch");
            }else{
                check(base==5||base==7,"unexpected histogram checkpoint");
                check(size==10360,"invalid histogram cleanup extent");
                auto data=stream_exact(in,10360);
                check(V(data).substr(0,8)==V("GXHT\x01\0\0\0",8)&&V(data).substr(40,32)==binary_digest(header)&&
                      V(data).substr(data.size()-32)==binary_digest(V(data).substr(0,data.size()-32)),"histogram cleanup binding mismatch");
            }
            removable.emplace_back(path,size);
        }
        if(removable.empty())return;
        check(hash_source()==fingerprint,"source changed before journal cleanup");
        for(const auto& item:removable){
            check(item.second<=UINT64_MAX-journal_bytes_removed&&journals_pruned<UINT64_MAX,"journal cleanup counter overflow");
            check(fs::remove(item.first),"cannot remove redundant journal");
            journal_bytes_removed+=item.second;++journals_pruned;
        }
    };
    // Each candidate is stored with its exact search ordinal and layout,
    // immutable file hash and source/configuration binding. Recovery uses
    // a private copy and repeats full record/metadata validation.
    auto cached=[&](const fs::path& output,const WriterOptions& o,std::size_t group,unsigned base,
                    const std::function<U()>& build)->U{
        if(!persistent)return build();
        check(sequence!=UINT64_MAX,"optimizer checkpoint ordinal overflow");
        auto id=sequence++;auto dir=workspace/("candidate-"+std::to_string(id));
        auto archive=dir/"chart.ghx",seal=dir/"seal",recipe=dir/"recipe";
        for(const auto& path:{source,destination}){different(path,dir);different(path,archive);different(path,seal);different(path,recipe);}
        S head("GXOC\x01\0\0\0",8);head+=checkpoint_hash;
        for(U v:{id,U(o.block_size),U(o.page_rows),U(o.section_rows),U(group),U(base),U(o.profile),
                 U(o.adaptive_blocks),U(o.compressed_manifest)})journal_le(head,v,8);
        auto verify=[&](const fs::path& file){
            Reader r(file);check(r.base_revision()==base&&r.revision()==(group?8:base)&&r.directory_group_width()==group&&
                r.directory_page_rows()==o.page_rows&&r.section_page_rows()==o.section_rows&&r.indexed()==o.indexed&&
                r.declared_notes()==expected->notes,"checkpoint candidate layout mismatch");
            const auto& skeleton=o.section_rows?expected->root:expected->flat;
            check(!skeleton.empty()&&r.manifest_json().starts_with("{\"chart\":"+skeleton+(o.page_rows?",\"notes\":":",\"blocks\":[")),
                  "checkpoint candidate root mismatch");
            RecordDigest records,metadata;U sections_seen=0;
            SectionPageVisitor sv;
            if(o.section_rows)sv=[&](U page,V data){
                scan_section_page(data,page*o.section_rows,[&](std::uint32_t sec,V value){
                    check(sec==sections_seen,"checkpoint metadata ordinal mismatch");metadata.add(sec,value);++sections_seen;
                });
            };
            auto visit=[&](const NoteRecord& n){records.add(n.section,n.json);};
            if(o.indexed){
                StreamingOptions verify_options;verify_options.max_notes=o.max_notes;
                verify_options.index_bytes=search.verify_index_bytes;verify_options.cache_bytes=search.verify_cache_bytes;
                verify_options.workers=o.workers;
                TemporalReader tr(file,verify_options,visit,{}, {},sv);
                check(tr.fully_verified()&&tr.notes()==expected->notes,"checkpoint temporal validation failed");
            }else check(r.visit_all_addressed([&](std::size_t,U,std::size_t,const NoteRecord& n){visit(n);},o.max_notes,sv)==expected->notes,"checkpoint record count mismatch");
            check(records.finish()==expected->records,"checkpoint source record digest mismatch");
            if(o.section_rows)check(sections_seen==expected->section_count&&metadata.finish()==expected->sections,"checkpoint source metadata digest mismatch");
        };
        if(fs::symlink_status(dir).type()!=fs::file_type::not_found){
            check(fs::is_directory(fs::symlink_status(dir))&&fs::is_regular_file(fs::symlink_status(seal))&&
                  fs::file_size(seal)==head.size()+72,"invalid optimization checkpoint");
            const auto archive_status=fs::symlink_status(archive).type(),recipe_status=fs::symlink_status(recipe).type();
            const bool shared=recipe_status==fs::file_type::regular;
            check((shared&&archive_status==fs::file_type::not_found)||
                  (!shared&&recipe_status==fs::file_type::not_found&&archive_status==fs::file_type::regular),"ambiguous optimizer checkpoint storage");
            std::ifstream in(seal,std::ios::binary);check(bool(in),"cannot open optimizer seal");
            auto data=stream_exact(in,head.size()+72);
            check(V(data).substr(0,head.size())==head&&
                  V(data).substr(data.size()-32)==binary_digest(V(data).substr(0,data.size()-32)),"optimizer seal mismatch");
            const U size=journal_int(data,head.size(),8);auto digest=V(data).substr(head.size()+8,32);
            if(shared){
                restore_objects(recipe,output,size,digest);
                ++object_candidates_restored;
            }else{
                check(size==fs::file_size(archive)&&fs::copy_file(archive,output),"cannot copy optimizer checkpoint");
                check(digest==digest_text(source_digest(output)),"optimizer candidate checksum mismatch");
            }
            verify(output);if(!group)prune_journals(id,o,base,shared?recipe:archive,seal);++recovered_count;return expected->notes;
        }
        auto count=build();check(count==expected->notes,"optimizer checkpoint count mismatch");
        // build already performed independent admission; seal the exact bytes
        // and commit both files together under the cooperating lock.
        Temp t(dir);auto a=t.dir/"chart.ghx",s=t.dir/"seal";
        const U size=fs::file_size(output);S digest;
        if(search.share_candidate_objects){
            digest=store_objects(output,t.dir/"recipe",size);
            // Verify a complete reconstruction before sealing or pruning.
            restore_objects(t.dir/"recipe",{},size,digest);
        }else{
            digest=digest_text(source_digest(output));
            check(fs::copy_file(output,a),"cannot save optimizer candidate");sync_prefix_file(a);
            check(fs::file_size(a)==size&&digest_text(source_digest(a))==digest,"optimizer copy differs from output");
        }
        S data=head;journal_le(data,size,8);data+=digest;data+=binary_digest(data);
        {NativeJournal snapshot_file(s,data);}
        check(fs::symlink_status(dir).type()==fs::file_type::not_found,"optimizer checkpoint already exists");
        fs::rename(t.dir,dir);++saved_count;
        if(!group&&search.prune_completed_journals){
            // Confirm the retained archive equals the admitted output
            // before removing redundant recovery state.
            if(search.share_candidate_objects){
                restore_objects(recipe,{},size,digest);
            }else check(source_digest(archive)==source_digest(output),"committed optimizer candidate differs from output");
            prune_journals(id,o,base,search.share_candidate_objects?recipe:archive,seal);
        }
        if(search.stop_after_candidates&&saved_count>=search.stop_after_candidates)throw PauseResume{};
        return count;
    };
    OptimizationResult best{};bool first=true;U tested=0,compression_passes=0,reused_layouts=0;
    auto baseline=temp.dir/"compression-baseline.ghx",trained_baseline=temp.dir/"trained-baseline.ghx";
    U training_passes=0,reused_trained_layouts=0;
    auto key=[](const OptimizationResult& r){return std::make_tuple(r.bytes,r.block_size,r.page_rows,r.section_rows,
        r.directory_groups,r.profile,r.adaptive,r.compressed_manifest,r.revision,r.base_revision);};
    auto consider=[&](const fs::path& path,U count,const WriterOptions& o,std::size_t group,unsigned base){
        Reader reader(path);
        check(reader.base_revision()==base&&reader.revision()==(group?8:base)&&reader.directory_group_width()==group&&
              reader.declared_notes()==count&&reader.directory_page_rows()==o.page_rows&&reader.section_page_rows()==o.section_rows,
              "optimized candidate layout mismatch");
        check(first||count==best.notes,"candidate count mismatch");
        if(!snapshot)check(hash_source()==fingerprint,"source changed during optimization");
        check(tested!=UINT64_MAX,"candidate count overflow");++tested;
        OptimizationResult r{};
        r.notes=count;r.bytes=fs::file_size(path);r.block_size=o.block_size;r.page_rows=o.page_rows;
        r.section_rows=o.section_rows;r.directory_groups=group;r.revision=group?8:base;r.base_revision=base;
        r.profile=o.profile;r.adaptive=o.adaptive_blocks;r.compressed_manifest=o.compressed_manifest;
        if(first||key(r)<key(best)){
            if(!first)fs::remove(winner);
            fs::create_hard_link(path,winner);best=r;first=false;
        }
    };
    // Only compatible layouts are enumerated. The ungrouped compact archive
    // is an intermediate if width zero was not requested. Every eligible
    // grouped candidate is verified by reframe_groups, without re-encoding.
    try{
    for(auto b:blocks)for(auto profile:profiles)for(bool adaptive:strategies){
        // Compression/segmentation are independent of page widths,
        // headers, section paging and manifest representation.
        bool have_baseline=false,have_trained=false;
        for(auto p:pages)for(auto s:sections){
        const auto layouts=p?headers:std::vector<bool>{false};
        for(bool compact:layouts){
            if(s&&(!p||!compact))continue;
            const auto group_widths=compact?groups:std::vector<std::size_t>{0};
            if(!compact&&std::find(groups.begin(),groups.end(),0)==groups.end())continue;
            const auto compressed=p?std::vector<bool>{false}:manifests;
            for(bool cm:compressed){
                WriterOptions o=options;o.block_size=b;o.page_rows=p;o.section_rows=s;o.directory_groups=0;
                o.profile=profile;o.adaptive_blocks=adaptive;o.compact_blocks=compact;o.compressed_manifest=cm;
                const auto training=search.train&&compact?std::vector<bool>{false,true}:std::vector<bool>{false};
                for(bool trained:training){
                    const bool use_baseline=search.reuse_compressed_blocks&&have_baseline;
                    const bool reuse_trained=search.reuse_compressed_blocks&&trained&&have_trained;
                    const bool do_train=trained&&!reuse_trained;
                    const unsigned base=s?(trained?7:6):p?(compact?(trained?5:4):3):o.indexed?2:1;
                    const auto count=cached(candidate,o,0,base,[&](){
                        U n=0;
                        if(search.checkpoint_windows&&!use_baseline&&!reuse_trained){
                            // Only independently encoded candidates use a native
                            // window journal. Layout-only reframe/reuse retains
                            // the original optimizer path and exact partitions.
                            check(sequence>0,"missing optimizer candidate ordinal");
                            auto journal=workspace/("pending-"+std::to_string(sequence-1)+".native-journal");
                            auto sidecars=std::vector<fs::path>{journal};
                            for(const char* suffix:{".lock",".histogram",".histogram.partial",".trained"}){auto path=journal;path+=suffix;sidecars.push_back(path);}
                            for(const auto& path:sidecars){
                                different(source,path);different(destination,path);
                                different(workspace/"config",path);different(workspace/"lock",path);
                            }
                            check(!search.stop_after_windows||windows_saved<search.stop_after_windows,"invalid optimizer window pause threshold");
                            const U limit=search.stop_after_windows?search.stop_after_windows-windows_saved:0;
                            // Force GXNJ v2 even with a single worker, so
                            // resuming at another worker count is unambiguous.
                            auto r=resume_pack_json(source,candidate,journal,o,limit,search.verify_index_bytes,search.verify_cache_bytes,
                                                   do_train,do_train,{},true,do_train?histogram_limit():0);
                            auto add=[](U& counter,U value){check(value<=UINT64_MAX-counter,"optimizer window counter overflow");counter+=value;};
                            add(windows_saved,r.new_blocks);add(windows_saved,r.trained_new_blocks);
                            add(windows_reused,r.reused_blocks);add(windows_reused,r.trained_reused_blocks);
                            if(r.histogram_reused)add(histograms_reused,1);
                            add(histogram_blocks_reused,r.histogram_blocks_reused);add(histogram_blocks_scanned,r.histogram_blocks_scanned);
                            if(r.paused){paused_inside=true;paused_histogram=r.histogram_paused;throw PauseResume{};}
                            n=r.notes;
                        }else if(search.checkpoint_windows&&use_baseline&&do_train){
                            // The ordinary compression baseline is already
                            // verified and retained. Reframe it exactly as
                            // the original optimizer, then checkpoint only
                            // histogram accumulation and trained blocks.
                            check(sequence>0,"missing trained optimizer ordinal");
                            auto journal=workspace/("pending-"+std::to_string(sequence-1)+".native-journal");
                            auto lock=journal;lock+=".lock";
                            auto histogram=journal;histogram+=".histogram";
                            auto partial=histogram;partial+=".partial";
                            auto trained_path=journal;trained_path+=".trained";
                            for(const auto& path:{journal,lock,histogram,partial,trained_path}){
                                for(const auto& protected_path:{source,destination,candidate,baseline,workspace/"config",workspace/"lock"})
                                    different(protected_path,path);
                            }
                            different(journal,histogram);different(journal,trained_path);different(histogram,trained_path);
                            for(const auto& path:{journal,lock,histogram,trained_path})different(path,partial);
                            check(fs::symlink_status(journal).type()==fs::file_type::not_found,"unexpected conventional journal for reused training base");
                            ResumeLock training_lock(lock);
                            S header("GXNJ\x02\0\0\0",8);header+=digest_text(fingerprint);
                            for(U v:{U(o.profile),U(o.block_size),U(o.page_rows),U(o.indexed),
                                     U(o.compact_blocks),U(o.compressed_manifest),U(o.section_rows),
                                     U(o.directory_groups),o.max_notes,U(o.adaptive_blocks)})journal_le(header,v,8);
                            header+=binary_digest(header);
                            std::array<unsigned char,32> baseline_hash{};
                            ResumeResult r;
                            std::unique_ptr<NativeJournal> trained_journal;
                            auto load=[&](const fs::path& path,Reader& reader,U budget){
                                return recover_training_histogram(histogram,header,path,reader,budget,r,baseline_hash,histogram_limit());
                            };
                            check(!search.stop_after_windows||windows_saved<search.stop_after_windows,"invalid reused training pause threshold");
                            U limit=search.stop_after_windows?search.stop_after_windows-windows_saved:0;
                            auto configure=[&](const fs::path& path,WriterOptions& opts){
                                check(source_digest(path)==baseline_hash,"reused training baseline changed");
                                S trained_header("GXNJ\x03\0\0\0",8);trained_header+=header;
                                trained_header+=digest_text(baseline_hash);
                                for(const auto& row:*opts.models)for(auto frequency:row)journal_le(trained_header,frequency,4);
                                trained_header+=binary_digest(trained_header);
                                trained_journal=std::make_unique<NativeJournal>(trained_path,trained_header);
                                opts.reuse_identical_blocks=false;
                                opts.checkpoint_recover=[&](V raw,U rows){return trained_journal->recover_window(raw,rows);};
                                opts.checkpoint_commit=[&](V raw,U rows,const std::vector<S>& frames){trained_journal->commit_window(raw,rows,frames,limit);};
                            };
                            auto account=[&](){
                                if(trained_journal){
                                    check(trained_journal->reused<=UINT64_MAX-windows_reused&&trained_journal->added<=UINT64_MAX-windows_saved,
                                          "optimizer trained window count overflow");
                                    windows_reused+=trained_journal->reused;windows_saved+=trained_journal->added;
                                }
                                if(r.histogram_reused){check(histograms_reused<UINT64_MAX,"histogram count overflow");++histograms_reused;}
                                check(r.histogram_blocks_reused<=UINT64_MAX-histogram_blocks_reused&&r.histogram_blocks_scanned<=UINT64_MAX-histogram_blocks_scanned,"histogram block count overflow");
                                histogram_blocks_reused+=r.histogram_blocks_reused;histogram_blocks_scanned+=r.histogram_blocks_scanned;
                            };
                            try{
                                n=pack_json_impl(source,candidate,o,search.verify_index_bytes,search.verify_cache_bytes,true,true,
                                    &baseline,false,snapshot.get(),[&](){
                                        check(bool(trained_journal),"missing reused training journal");
                                        trained_journal->finish();check(hash_source()==fingerprint,"source changed during reused training");
                                    },configure,load);
                            }catch(const PauseResume&){account();paused_inside=true;paused_histogram=r.histogram_paused;throw;}
                            account();
                        }else n=pack_json_impl(source,candidate,o,search.verify_index_bytes,search.verify_cache_bytes,do_train,do_train,
                                                    reuse_trained?&trained_baseline:use_baseline?&baseline:nullptr,reuse_trained,snapshot.get());
                        if(!snapshot||!use_baseline)++source_parse_passes;
                        if(use_baseline)++reused_layouts;else ++compression_passes;
                        if(do_train)++training_passes;
                        if(reuse_trained)++reused_trained_layouts;
                        return n;
                    });
                    if(search.reuse_compressed_blocks&&trained&&!have_trained){
                        fs::create_hard_link(candidate,trained_baseline);have_trained=true;
                    }
                    if(search.reuse_compressed_blocks&&!have_baseline){
                        check(!trained,"first compression baseline must be untrained");
                        fs::create_hard_link(candidate,baseline);have_baseline=true;
                    }
                    if(!snapshot)check(hash_source()==fingerprint,"source changed during candidate creation");
                    for(auto g:group_widths){
                        if(!g){consider(candidate,count,o,0,base);continue;}
                        auto grouped_count=cached(grouped,o,g,base,[&](){
                            auto result=reframe_groups(candidate,grouped,{g},o.max_notes,true);
                            check(result.notes==count&&result.width==static_cast<int>(g),"grouped candidate mismatch");
                            return result.notes;
                        });
                        check(grouped_count==count,"grouped checkpoint count mismatch");
                        consider(grouped,count,o,g,base);fs::remove(grouped);
                    }
                    fs::remove(candidate);
                }
            }
        }
        }
        if(have_baseline)fs::remove(baseline);
        if(have_trained)fs::remove(trained_baseline);
    }
    }catch(const PauseResume&){
        check(persistent&&hash_source()==fingerprint,"source changed during optimization pause");
        best.paused=true;best.candidates=tested;best.checkpoint_saved=saved_count;best.checkpoint_reused=recovered_count;
        best.checkpoint_windows_saved=windows_saved;best.checkpoint_windows_reused=windows_reused;
        best.checkpoint_histograms_reused=histograms_reused;best.paused_inside_candidate=paused_inside;best.paused_inside_histogram=paused_histogram;
        best.checkpoint_histogram_blocks_reused=histogram_blocks_reused;best.checkpoint_histogram_blocks_scanned=histogram_blocks_scanned;
        best.checkpoint_journals_pruned=journals_pruned;best.checkpoint_journal_bytes_removed=journal_bytes_removed;
        best.checkpoint_objects_saved=objects_saved;best.checkpoint_objects_reused=objects_reused;
        best.checkpoint_object_bytes_saved=object_bytes_saved;best.checkpoint_object_bytes_reused=object_bytes_reused;
        best.checkpoint_object_candidates_restored=object_candidates_restored;
        best.checkpoint_object_verify_only_passes=object_verify_only_passes;best.checkpoint_object_verify_only_bytes=object_verify_only_bytes;
        best.checkpoint_object_inline_hash_passes=object_inline_hash_passes;best.checkpoint_object_inline_hash_bytes=object_inline_hash_bytes;
        best.checkpoint_restore_cache_hits=restore_cache_hits;best.checkpoint_restore_cache_hit_bytes=restore_cache_hit_bytes;best.checkpoint_restore_cache_peak_bytes=restore_cache_peak;
        best.checkpoint_restore_cache_bypasses=restore_cache_bypasses;best.checkpoint_restore_cache_bypass_bytes=restore_cache_bypass_bytes;
        best.checkpoint_restore_prefix_hits=restore_prefix_hits;best.checkpoint_restore_prefix_bytes=restore_prefix_bytes;
        best.compression_passes=compression_passes;best.reused_layouts=reused_layouts;
        best.training_passes=training_passes;best.reused_trained_layouts=reused_trained_layouts;
        best.source_parse_passes=source_parse_passes;best.source_hash_passes=source_hash_passes;return best;
    }
    check(!first,"no compatible optimization candidates");
    if(!snapshot)check(hash_source()==fingerprint,"source changed during optimization");
    {
        Reader r(winner);
        check(r.revision()==best.revision&&r.base_revision()==best.base_revision&&r.directory_group_width()==best.directory_groups&&
              r.visit_all({},options.max_notes)==best.notes&&fs::file_size(winner)==best.bytes,"final winner verification failed");
        if(r.indexed()){
            StreamingOptions o;o.max_notes=options.max_notes;o.index_bytes=search.verify_index_bytes;o.cache_bytes=search.verify_cache_bytes;
            TemporalReader verified(winner,o);check(verified.fully_verified()&&verified.notes()==best.notes,"final temporal verification failed");
        }
    }
    check(hash_source()==fingerprint,"source changed before publication");
    sweep_objects();
    fs::create_hard_link(winner,destination);best.candidates=tested;
    best.compression_passes=compression_passes;best.reused_layouts=reused_layouts;
    best.training_passes=training_passes;best.reused_trained_layouts=reused_trained_layouts;
    best.source_parse_passes=source_parse_passes;best.source_hash_passes=source_hash_passes;
    best.checkpoint_saved=saved_count;best.checkpoint_reused=recovered_count;
    best.checkpoint_windows_saved=windows_saved;best.checkpoint_windows_reused=windows_reused;
    best.checkpoint_histograms_reused=histograms_reused;
    best.checkpoint_histogram_blocks_reused=histogram_blocks_reused;best.checkpoint_histogram_blocks_scanned=histogram_blocks_scanned;
    best.checkpoint_journals_pruned=journals_pruned;best.checkpoint_journal_bytes_removed=journal_bytes_removed;
    best.checkpoint_objects_saved=objects_saved;best.checkpoint_objects_reused=objects_reused;
    best.checkpoint_object_bytes_saved=object_bytes_saved;best.checkpoint_object_bytes_reused=object_bytes_reused;
    best.checkpoint_object_candidates_restored=object_candidates_restored;
        best.checkpoint_object_verify_only_passes=object_verify_only_passes;best.checkpoint_object_verify_only_bytes=object_verify_only_bytes;
        best.checkpoint_object_inline_hash_passes=object_inline_hash_passes;best.checkpoint_object_inline_hash_bytes=object_inline_hash_bytes;
        best.checkpoint_restore_cache_hits=restore_cache_hits;best.checkpoint_restore_cache_hit_bytes=restore_cache_hit_bytes;best.checkpoint_restore_cache_peak_bytes=restore_cache_peak;
        best.checkpoint_restore_cache_bypasses=restore_cache_bypasses;best.checkpoint_restore_cache_bypass_bytes=restore_cache_bypass_bytes;
        best.checkpoint_restore_prefix_hits=restore_prefix_hits;best.checkpoint_restore_prefix_bytes=restore_prefix_bytes;
    best.checkpoint_objects_pruned=orphan_objects;best.checkpoint_object_bytes_removed=orphan_bytes;return best;
}
OptimizationResult optimize_json(const std::filesystem::path& source,const std::filesystem::path& destination,
                                 WriterOptions options,std::vector<std::size_t> sizes){
    check(!sizes.empty(),"supply block targets");OptimizationSearch s;s.block_sizes=std::move(sizes);
    return optimize_json(source,destination,options,s);
}

}

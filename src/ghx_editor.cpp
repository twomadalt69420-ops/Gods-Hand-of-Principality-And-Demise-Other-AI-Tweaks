#include "ghx_editor.hpp"
#include "ghx/reader.hpp"
#include "ghx/temporal.hpp"
#include "sha256.hpp"
#include "json.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <random>
#include <stdexcept>
#include <utility>
namespace gh {
namespace fs=std::filesystem;
namespace {
void require(bool b,const char* why){if(!b)throw std::runtime_error(why);}
std::string utf8(const fs::path& p){auto s=p.u8string();return std::string(s.begin(),s.end());}
std::array<uint8_t,32> fileHash(const fs::path& p) {
    std::ifstream in(p,std::ios::binary);require(bool(in),"cannot hash GHX source");
    Sha256 h;std::vector<char> buf(1u<<20);
    while(in){in.read(buf.data(),std::streamsize(buf.size()));h.update(buf.data(),size_t(in.gcount()));}
    require(in.eof()&&!in.bad(),"GHX source read failed");return h.finish();
}
void recordHash(Sha256& h,const ghx::NoteRecord& r) {
    unsigned char b[8];auto n=uint32_t(r.json.size());
    for(unsigned i=0;i<4;++i){b[i]=uint8_t(r.section>>(8*i));b[i+4]=uint8_t(n>>(8*i));}
    h.update(b,8);h.update(r.json.data(),r.json.size());
}
void ws(std::string_view s,size_t& p){while(p<s.size()&&(s[p]==' '||s[p]=='\r'||s[p]=='\n'||s[p]=='\t'))++p;}
void stringEnd(std::string_view s,size_t& p) {
    require(p<s.size()&&s[p++]=='"',"expected JSON string");
    while(p<s.size()){
        char c=s[p++];if(c=='"')return;
        if(c=='\\'){require(p<s.size(),"truncated escape");++p;}
    }
    throw std::runtime_error("truncated string");
}
// Reader has already validated the JSON. Locate the exact byte span of chart,
// never reserialize numbers or unknown metadata through the game's double DOM.
size_t valueEnd(std::string_view s,size_t p) {
    ws(s,p);require(p<s.size(),"missing JSON value");
    if(s[p]=='"'){stringEnd(s,p);return p;}
    if(s[p]=='{'||s[p]=='['){
        size_t depth=0;
        do{
            require(p<s.size(),"truncated JSON value");
            char c=s[p];if(c=='"'){stringEnd(s,p);continue;}
            if(c=='{'||c=='[')++depth;
            else if(c=='}'||c==']')--depth;
            ++p;
        }while(depth);
        return p;
    }
    while(p<s.size()&&s[p]!=','&&s[p]!='}'&&s[p]!=']'&&s[p]!=' '&&s[p]!='\r'&&s[p]!='\n'&&s[p]!='\t')++p;
    return p;
}
std::string skeleton(std::string_view s) {
    size_t p=0;ws(s,p);require(p<s.size()&&s[p++]=='{',"invalid manifest");
    for(;;){
        ws(s,p);size_t start=p;stringEnd(s,p);
        json::Document key;require(key.parse(s.substr(start,p-start)),"invalid manifest key");
        ws(s,p);require(p<s.size()&&s[p++]==':',"invalid manifest member");ws(s,p);
        size_t end=valueEnd(s,p);
        if(key.str(key.root())=="chart")return std::string(s.substr(p,end-p));
        p=end;ws(s,p);require(p<s.size()&&s[p++]==',',"manifest chart missing");
    }
}
struct Temp {
    fs::path dir;
    explicit Temp(const fs::path& parent) {
        std::random_device random;
        for(int i=0;i<64;++i){
            auto candidate=parent/(".ghx-edit-"+std::to_string(random())+"-"+std::to_string(random()));
            if(fs::create_directory(candidate)){dir=std::move(candidate);return;}
        }
        throw std::runtime_error("cannot create GHX temporary directory");
    }
    ~Temp(){std::error_code ec;if(!dir.empty())fs::remove_all(dir,ec);}
};
void validateNote(const std::string& note) {
    require(!note.empty()&&note.size()<=ghx::max_note,"invalid edit note length");
    ghx::validate_note_json(note);
}
}
struct GhxEditor::Impl {
    fs::path path;
    GhxEditOptions opts;
    std::array<uint8_t,32> sourceHash;
    ghx::Reader reader;
    GhxPageSource pages;
    std::string chart;
    std::vector<bool> sections;
    std::map<GhxEditAddress,std::optional<std::string>> changes;
    std::multimap<uint32_t,std::string> additions;
    size_t bytes=0;
    Impl(const fs::path& p,GhxEditOptions o)
      :path(p),opts(o),sourceHash(fileHash(p)),reader(p),pages(utf8(p),o.reader),chart(skeleton(reader.manifest_json())) {
        require(o.maxEdits>0&&o.editBytes>0,"invalid edit budget");
        require(reader.declared_notes()==pages.notes()&&sourceHash==fileHash(path),"source changed during admission");
        json::Document doc;require(doc.parse(chart),"unsupported chart metadata");
        auto song=doc.get(doc.root(),"song");require(song&&song->type==json::Type::Object,"missing song");
        auto notes=doc.get(*song,"notes");require(notes&&notes->type==json::Type::Array,"missing sections");
        for(size_t i=0;i<doc.size(*notes);++i){
            auto n=doc.get(doc.at(*notes,i),"sectionNotes");sections.push_back(n&&n->type==json::Type::Array);
        }
    }
    size_t countEdits()const{return changes.size()+additions.size();}
    static size_t charge(const std::optional<std::string>& v){return 128+(v?v->size():0);}
    void change(GhxEditAddress a,std::optional<std::string> v) {
        auto i=changes.find(a);size_t old=i==changes.end()?0:charge(i->second);
        size_t n=charge(v);
        require((old||countEdits()<opts.maxEdits)&&n<=opts.editBytes-(bytes-old),"GHX edit budget exceeded");
        changes.insert_or_assign(a,std::move(v));bytes=bytes-old+n;
    }
};
GhxEditor::GhxEditor(const fs::path& p,GhxEditOptions o):impl_(std::make_unique<Impl>(p,o)){}
GhxEditor::~GhxEditor()=default;
uint64_t GhxEditor::count()const{return impl_->reader.declared_notes();}
size_t GhxEditor::edits()const{return impl_->countEdits();}
size_t GhxEditor::editBytes()const{return impl_->bytes;}
void GhxEditor::reset(std::string a,std::string b,bool overlap){impl_->pages.reset(std::move(a),std::move(b),overlap);}
GhxPage GhxEditor::next(size_t rows){return impl_->pages.next(rows);}
GhxPageRecord GhxEditor::original(GhxEditAddress a) {
    require(a.block<impl_->reader.blocks(),"invalid edit block");
    uint64_t row=0;std::optional<GhxPageRecord> result;
    impl_->reader.visit_block(a.block,[&](const ghx::NoteRecord& n){
        if(row==a.row)result=GhxPageRecord{a.block,row,n.section,std::string(n.json)};
        ++row;
    },impl_->opts.reader.maxNotes);
    require(bool(result),"invalid edit row");return std::move(*result);
}
std::optional<std::string> GhxEditor::effective(GhxEditAddress a) {
    auto i=impl_->changes.find(a);
    return i==impl_->changes.end()?std::optional<std::string>(original(a).json):i->second;
}
std::optional<std::string> GhxEditor::preview(const GhxPageRecord& r) const {
    auto i=impl_->changes.find({r.block,r.row});
    return i==impl_->changes.end()?std::optional<std::string>(r.json):i->second;
}
void GhxEditor::replace(GhxEditAddress a,std::string note){validateNote(note);original(a);impl_->change(a,std::move(note));}
void GhxEditor::erase(GhxEditAddress a){original(a);impl_->change(a,std::nullopt);}
void GhxEditor::revert(GhxEditAddress a){
    auto i=impl_->changes.find(a);if(i!=impl_->changes.end()){impl_->bytes-=Impl::charge(i->second);impl_->changes.erase(i);}
}
void GhxEditor::append(uint32_t section,std::string note){
    validateNote(note);auto& p=*impl_;
    require(section<p.sections.size()&&p.sections[section],"section has no sectionNotes array");
    size_t n=128+note.size();require(p.countEdits()<p.opts.maxEdits&&n<=p.opts.editBytes-p.bytes,"GHX edit budget exceeded");
    p.additions.emplace(section,std::move(note));p.bytes+=n;
}
void GhxEditor::clear(){impl_->changes.clear();impl_->additions.clear();impl_->bytes=0;}
GhxEditReport GhxEditor::save(const fs::path& dest,ghx::WriterOptions options) {
    auto& p=*impl_;
    require(!fs::exists(fs::symlink_status(dest)),"destination already exists");
    require(fileHash(p.path)==p.sourceHash,"source changed before save");
    GhxEditReport report;report.original=count();
    options.max_notes=std::min(options.max_notes,p.opts.reader.maxNotes);
    options.indexed=true;
    Temp tmp(dest.has_parent_path()?dest.parent_path():fs::path("."));
    auto candidate=tmp.dir/"candidate.ghx";
    Sha256 expected;
    {
        std::ofstream out(candidate,std::ios::binary);require(bool(out),"cannot write GHX candidate");
        ghx::Writer writer(out,options);
        auto emit=[&](uint32_t section,std::string_view json) {
            writer.append(section,json);recordHash(expected,{section,json});++report.written;
        };
        auto add=p.additions.begin();
        auto flush=[&](uint32_t before) {
            while(add!=p.additions.end()&&add->first<before){emit(add->first,add->second);++report.added;++add;}
        };
        uint64_t total=0;uint32_t prior=0;size_t applied=0;
        for(size_t block=0;block<p.reader.blocks();++block){
            uint64_t row=0;
            p.reader.visit_block(block,[&](const ghx::NoteRecord& n){
                require(total<report.original&&(!total||n.section>=prior),"source section or count changed");
                prior=n.section;++total;flush(n.section);
                auto i=p.changes.find({block,row++});
                if(i==p.changes.end())emit(n.section,n.json);
                else {++applied;if(i->second){emit(n.section,*i->second);++report.replaced;}else ++report.removed;}
            },p.opts.reader.maxNotes);
        }
        while(add!=p.additions.end()){emit(add->first,add->second);++report.added;++add;}
        require(total==report.original&&applied==p.changes.size(),"source records changed");
        require(writer.finish(p.chart)==report.written,"writer count mismatch");
        out.close();require(bool(out),"candidate close failed");
    }
    require(report.written==report.original-report.removed+report.added,"edit count mismatch");
    {
        ghx::Reader verify(candidate);Sha256 actual;
        require(skeleton(verify.manifest_json())==p.chart,"candidate metadata mismatch");
        require(verify.visit_all([&](const ghx::NoteRecord& n){recordHash(actual,n);},options.max_notes)==report.written,
                "candidate count mismatch");
        require(actual.finish()==expected.finish(),"candidate record digest mismatch");
        ghx::TemporalReader temporal(candidate,{options.max_notes,p.opts.reader.cacheBytes,p.opts.reader.indexBytes,false,p.opts.reader.workers});
        require(temporal.fully_verified()&&temporal.notes()==report.written,"candidate index mismatch");
    }
    require(fileHash(p.path)==p.sourceHash,"source changed during save");
    fs::create_hard_link(candidate,dest); // atomic no-overwrite publication, same filesystem
    return report;
}
}

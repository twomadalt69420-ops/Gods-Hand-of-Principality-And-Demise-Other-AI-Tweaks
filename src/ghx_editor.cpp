#include "ghx_editor.hpp"
#include "ghx/reader.hpp"
#include "ghx/temporal.hpp"
#include "sha256.hpp"
#include "json.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <list>
#include <iterator>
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
    ghx::note_matches_interval(note,"0","0"); // validate exact temporal arithmetic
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
    struct OverlayRef {
        GhxEditAddress address;
        uint32_t section;
        const std::string* json;
        bool appended;
    };
    std::vector<OverlayRef> overlay;
    uint64_t generation=0;
    size_t overlayPosition=0;
    bool effectiveReady=false,originalDone=false;
    void invalidateView() noexcept {
        effectiveReady=false;overlay.clear();overlayPosition=0;originalDone=false;
        ++generation;
    }
    // Outer optional: journal entry exists. Inner optional: replacement or deletion.
    using Entry=std::optional<std::optional<std::string>>;
    struct Action {
        GhxEditAddress address{};
        Entry before,after;
        bool append=false;
        uint32_t section=0;
        std::string note;
        size_t charge() const {
            return 256+note.size()+(before&&*before?(**before).size():0)+(after&&*after?(**after).size():0);
        }
    };
    std::list<Action> undos,redos;
    size_t historyUsed=0;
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
    Entry entry(GhxEditAddress a) const {
        auto i=changes.find(a);
        if(i==changes.end())return std::nullopt;
        return Entry(std::in_place,i->second);
    }
    void setEntry(GhxEditAddress a,const Entry& v) {
        if(v){change(a,*v);return;}
        auto i=changes.find(a);
        if(i!=changes.end()){bytes-=charge(i->second);changes.erase(i);}
    }
    void apply(const Action& a,bool forward) {
        if(!a.append){setEntry(a.address,forward?a.after:a.before);return;}
        size_t n=128+a.note.size();
        if(forward){
            require(countEdits()<opts.maxEdits&&n<=opts.editBytes-bytes,"GHX edit budget exceeded");
            additions.emplace(a.section,a.note);bytes+=n;
        }else{
            auto range=additions.equal_range(a.section);
            require(range.first!=range.second,"GHX append history mismatch");
            auto i=std::prev(range.second);
            require(i->second==a.note,"GHX append history mismatch");
            additions.erase(i);bytes-=n;
        }
    }
    void forgetRedo(){
        for(const auto& a:redos)historyUsed-=a.charge();
        redos.clear();
    }
    void record(Action a) {
        if(!a.append&&a.before==a.after)return;
        size_t n=a.charge();
        // Allocate before modifying the journal. Failed actions leave redo intact.
        undos.push_back(std::move(a));
        try{apply(undos.back(),true);}catch(...){undos.pop_back();throw;}
        invalidateView();
        forgetRedo();
        if(n>opts.historyBytes||!opts.historySteps){
            undos.clear();historyUsed=0;return;
        }
        // Avoid size_t overflow even when a caller supplies a very large budget.
        while(undos.size()>opts.historySteps||historyUsed>opts.historyBytes-n){
            historyUsed-=undos.front().charge();undos.pop_front();
        }
        historyUsed+=n;
    }
    void recordEntry(GhxEditAddress a,Entry next){
        Action op;op.address=a;op.before=entry(a);op.after=std::move(next);record(std::move(op));
    }
    bool step(bool forward) {
        auto& from=forward?redos:undos;
        auto& to=forward?undos:redos;
        if(from.empty())return false;
        apply(from.back(),forward);
        to.splice(to.end(),from,std::prev(from.end()));
        invalidateView();
        return true;
    }
};
GhxEditor::GhxEditor(const fs::path& p,GhxEditOptions o):impl_(std::make_unique<Impl>(p,o)){}
GhxEditor::~GhxEditor()=default;
uint64_t GhxEditor::count()const{return impl_->reader.declared_notes();}
size_t GhxEditor::edits()const{return impl_->countEdits();}
size_t GhxEditor::editBytes()const{return impl_->bytes;}
void GhxEditor::reset(std::string a,std::string b,bool overlap){
    impl_->pages.reset(std::move(a),std::move(b),overlap);impl_->invalidateView();
}
GhxPage GhxEditor::next(size_t rows){
    require(!impl_->effectiveReady,"use nextEffective for effective query");return impl_->pages.next(rows);
}
GhxPageCursor GhxEditor::cursor()const{
    require(!impl_->effectiveReady,"use effectiveCursor for effective query");return impl_->pages.cursor();
}
void GhxEditor::resume(GhxPageCursor cursor){
    require(!impl_->effectiveReady,"use resumeEffective for effective query");impl_->pages.resume(cursor);
}
void GhxEditor::resetEffective(std::string a,std::string b,bool overlap){
    auto& p=*impl_;
    std::vector<Impl::OverlayRef> matches;
    auto mode=overlap?ghx::QueryMode::overlaps:ghx::QueryMode::starts;
    ghx::note_matches_interval("[0,0,0]",a,b,mode);
    for(const auto& [address,note]:p.changes)
        if(note&&ghx::note_matches_interval(*note,a,b,mode))
            matches.push_back({address,0,&*note,false});
    uint64_t id=0;
    for(const auto& [section,note]:p.additions){
        if(ghx::note_matches_interval(note,a,b,mode))
            matches.push_back({{SIZE_MAX,id},section,&note,true});
        ++id;
    }
    p.pages.reset(std::move(a),std::move(b),overlap);
    p.invalidateView();p.overlay=std::move(matches);p.effectiveReady=true;
}
GhxEditViewCursor GhxEditor::effectiveCursor()const{
    const auto& p=*impl_;require(p.effectiveReady,"reset effective query after journal change");
    return {p.pages.cursor(),p.overlayPosition,p.generation,p.originalDone};
}
void GhxEditor::resumeEffective(GhxEditViewCursor cursor){
    auto& p=*impl_;
    require(p.effectiveReady&&cursor.generation==p.generation&&cursor.overlay<=p.overlay.size()&&
            cursor.originalDone==cursor.original.done&&(!cursor.overlay||cursor.originalDone),
            "stale or invalid effective query cursor");
    p.pages.resume(cursor.original);p.overlayPosition=cursor.overlay;p.originalDone=cursor.originalDone;
}
GhxPage GhxEditor::nextEffective(size_t rows){
    auto& p=*impl_;
    require(p.effectiveReady,"reset effective query after journal change");
    require(rows>0&&rows<=65536,"invalid effective page row budget");
    auto start=effectiveCursor();
    try{
        // Separate original and journal phases to avoid losing unreturned rows.
        while(!p.originalDone){
            auto page=p.pages.next(rows);
            p.originalDone=page.done;
            auto& records=page.records;
            records.erase(std::remove_if(records.begin(),records.end(),[&](const GhxPageRecord& r){
                return p.changes.find({r.block,r.row})!=p.changes.end();
            }),records.end());
            page.rawBytes=0;for(const auto& r:records)page.rawBytes+=8+r.json.size();
            page.done=p.originalDone&&p.overlayPosition==p.overlay.size();
            if(!records.empty()||page.done)return page;
        }
        GhxPage page;
        while(p.overlayPosition<p.overlay.size()&&page.records.size()<rows){
            const auto& ref=p.overlay[p.overlayPosition];
            auto charge=8+ref.json->size();
            require(charge<=(8u<<20),"effective record exceeds page budget");
            if(charge>(8u<<20)-page.rawBytes)break;
            uint32_t section=ref.appended?ref.section:original(ref.address).section;
            page.records.push_back({ref.address.block,ref.address.row,section,*ref.json,!ref.appended,ref.appended});
            page.rawBytes+=charge;++p.overlayPosition;
        }
        page.done=p.overlayPosition==p.overlay.size();return page;
    }catch(...){resumeEffective(start);throw;}
}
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
void GhxEditor::replace(GhxEditAddress a,std::string note){
    validateNote(note);original(a);impl_->recordEntry(a,Impl::Entry(std::in_place,std::move(note)));
}
void GhxEditor::erase(GhxEditAddress a){
    original(a);impl_->recordEntry(a,Impl::Entry(std::in_place,std::nullopt));
}
void GhxEditor::revert(GhxEditAddress a){impl_->recordEntry(a,std::nullopt);}
void GhxEditor::append(uint32_t section,std::string note){
    validateNote(note);auto& p=*impl_;
    require(section<p.sections.size()&&p.sections[section],"section has no sectionNotes array");
    Impl::Action op;op.append=true;op.section=section;op.note=std::move(note);p.record(std::move(op));
}
bool GhxEditor::undo(){return impl_->step(false);}
bool GhxEditor::redo(){return impl_->step(true);}
size_t GhxEditor::undoSteps()const{return impl_->undos.size();}
size_t GhxEditor::redoSteps()const{return impl_->redos.size();}
void GhxEditor::clear(){
    auto& p=*impl_;p.invalidateView();p.changes.clear();p.additions.clear();p.bytes=0;
    p.undos.clear();p.redos.clear();p.historyUsed=0;
}
GhxEditReport GhxEditor::save(const fs::path& dest,ghx::WriterOptions options,bool reuseUnchanged) {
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
            auto changed=p.changes.lower_bound({block,0});
            const bool clean=changed==p.changes.end()||changed->first.block!=block;
            auto account=[&](const ghx::NoteRecord& n){
                require(total<report.original&&(!total||n.section>=prior),"source section or count changed");
                prior=n.section;++total;
            };
            auto rewrite=[&](const ghx::NoteRecord& n){
                account(n);flush(n.section);
                auto i=p.changes.find({block,row++});
                if(i==p.changes.end())emit(n.section,n.json);
                else {++applied;if(i->second){emit(n.section,*i->second);++report.replaced;}else ++report.removed;}
            };
            if(reuseUnchanged&&clean){
                auto original=p.reader.read_verified_block(block,p.opts.reader.maxNotes);
                flush(original.first_section());
                // An insertion before the final section must appear between
                // original rows, so this block cannot be reused intact.
                if(add==p.additions.end()||add->first>=original.last_section()){
                    writer.append_verified_block(original);
                    original.visit([&](const ghx::NoteRecord& n){
                        account(n);recordHash(expected,n);++report.written;
                    });
                    ++report.reusedBlocks;report.reusedRecords+=original.notes();
                }else original.visit(rewrite);
            }else p.reader.visit_block(block,rewrite,p.opts.reader.maxNotes);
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

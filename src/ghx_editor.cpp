#include "ghxs_source.hpp"
#include "ghx_editor.hpp"
#include "ghx_chart.hpp"
#include "ghx_physical.hpp"
#include "ghx/reader.hpp"
#include "ghx/temporal.hpp"
#include "sha256.hpp"
#include "json.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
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
void savePoll(GhxSaveControl* control) {
    require(!control||!control->cancel.load(std::memory_order_relaxed),"Save cancelled before publication");
}
void savePhase(GhxSaveControl* control,GhxSavePhase phase,uint64_t total=0) {
    savePoll(control);
    if(control){control->done=0;control->total=total;control->phase=phase;}
}
void saveTick(GhxSaveControl* control,uint64_t done) {
    savePoll(control);
    if(control && !(done&1023))control->done.store(done,std::memory_order_relaxed);
}
void checkSpace(const fs::path& dest,uintmax_t reserve) {
    std::error_code ec;
    auto space=fs::space(dest.has_parent_path()?dest.parent_path():fs::path("."),ec);
    require(!ec&&space.available!=uintmax_t(-1),"Cannot determine GHX destination free space");
    require(space.available>=reserve,"Insufficient GHX destination free space");
}
void saveSpace(const fs::path& dest,GhxSaveControl* control) {
    savePoll(control);
    checkSpace(dest,control?control->minFreeBytes:1u<<20);
}
void exportPoll(GhxProgress* p){
    require(!p||!p->cancel.load(),kGhxStopped);
}
void exportStep(const fs::path& dest,GhxProgress* p,GhxExportPhase phase,uint64_t done,uint64_t total){
    exportPoll(p);
    if(p){p->written=done;p->total=total;p->phase=phase;}
    if(!done||done==total||!(done&65535))checkSpace(dest,p?p->minFreeBytes:1u<<20);
}
std::array<uint8_t,32> fileHash(const fs::path& p,GhxSaveControl* control=nullptr,GhxProgress* progress=nullptr) {
    std::ifstream in(p,std::ios::binary);require(bool(in),"cannot hash GHX source");
    Sha256 h;std::vector<char> buf(1u<<20);
    while(in){
        savePoll(control);exportPoll(progress);
        in.read(buf.data(),std::streamsize(buf.size()));h.update(buf.data(),size_t(in.gcount()));
    }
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
struct Span {size_t start,end;};
struct Member {std::optional<Span> value;size_t close=0;bool empty=true;};
Member member(std::string_view s,size_t p,std::string_view key){
    ws(s,p);require(p<s.size()&&s[p++]=='{',"expected JSON object");
    Member result;
    for(;;){
        ws(s,p);require(p<s.size(),"truncated object");
        if(s[p]=='}'){result.close=p;return result;}
        result.empty=false;auto start=p;stringEnd(s,p);
        json::Document name;require(name.parse(s.substr(start,p-start)),"invalid field name");
        ws(s,p);require(p<s.size()&&s[p++]==':',"invalid member");ws(s,p);
        auto end=valueEnd(s,p);
        if(name.str(name.root())==key)result.value=Span{p,end};
        p=end;ws(s,p);require(p<s.size(),"truncated object");
        if(s[p]=='}'){result.close=p;return result;}
        require(s[p++]==',',"invalid member separator");
    }
}
Member songMember(std::string_view chart,std::string_view key){
    auto song=member(chart,0,"song");
    require(song.value.has_value(),"missing song");
    return member(chart,song.value->start,key);
}
std::vector<Span> arraySpans(std::string_view s){
    size_t p=0;ws(s,p);require(p<s.size()&&s[p++]=='[',"expected array");
    std::vector<Span> spans;
    for(;;){
        ws(s,p);require(p<s.size(),"truncated array");
        if(s[p]==']')return spans;
        auto end=valueEnd(s,p);spans.push_back({p,end});
        require(spans.size()<=100000,"event group count exceeds editor budget");
        p=end;ws(s,p);require(p<s.size(),"truncated array");
        if(s[p]==']')return spans;
        require(s[p++]==',',"invalid array separator");
    }
}
// Remove whitespace only outside JSON strings for independent metadata
// comparison against the streaming scanner's compact skeleton.
std::string compactJson(std::string_view s){
    std::string out;out.reserve(s.size());
    bool quoted=false,escaped=false;
    for(char ch:s){
        if(quoted){out+=ch;if(escaped)escaped=false;else if(ch=='\\')escaped=true;else if(ch=='"')quoted=false;}
        else if(ch=='"'){out+=ch;quoted=true;}
        else if(ch!=' '&&ch!='\t'&&ch!='\r'&&ch!='\n')out+=ch;
    }
    return out;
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

uint64_t exportExplicitGhx(const fs::path& source,const fs::path& destination,std::optional<uint64_t> expected,
                           GhxProgress* progress,GhxWriteStats* stats){
    exportPoll(progress);
    require(!fs::exists(fs::symlink_status(destination)),"GHX destination already exists");
    require(fs::is_regular_file(source),"GHX source must be a regular JSON file");
    require(!expected||*expected>0,"GHX export requires at least one note");
    exportStep(destination,progress,GhxExportPhase::hashing,0,expected.value_or(0));
    const auto before=fileHash(source,nullptr,progress);
    const auto admission=ghxDesktopAdmission();
    ghx::WriterOptions options;
    options.indexed=true;options.page_rows=32;options.compact_blocks=true;
    options.max_notes=admission.maxNotes;options.workers=admission.workers;
    options.pack_progress=[&](ghx::PackPhase phase,uint64_t done,uint64_t total){
        const auto step=phase==ghx::PackPhase::writing?GhxExportPhase::writing:
                        phase==ghx::PackPhase::verifying?GhxExportPhase::verifying:GhxExportPhase::hashing;
        exportStep(destination,progress,step,done,total?total:expected.value_or(0));
    };
    Temp staging(destination.has_parent_path()?destination.parent_path():fs::path("."));
    const auto candidate=staging.dir/"verified.ghx";
    const auto count=ghx::pack_json(source,candidate,options,admission.indexBytes,admission.cacheBytes);
    require(count>0&&(!expected||count==*expected),"GHX source occurrence count mismatch");
    require(fileHash(source,nullptr,progress)==before,"GHX source changed during export");
    GhxWriteStats result;
    if(stats){
        ghx::Reader reader(candidate);
        result.notes=count;result.total=Count(count);
        result.blocks=reader.blocks();result.bytes=fs::file_size(candidate);
    }
    exportStep(destination,progress,GhxExportPhase::publishing,count,count);
    exportPoll(progress);
    fs::create_hard_link(candidate,destination);
    if(progress)progress->phase=GhxExportPhase::complete;
    if(stats)*stats=std::move(result);
    return count;
}
uint64_t exportGeneratedGhx(const fs::path& destination,uint64_t expected,const GhxJsonGenerator& generate,
                            GhxProgress* progress,GhxWriteStats* stats){
    exportPoll(progress);
    require(expected>0&&expected<=ghxDesktopAdmission().maxNotes,"GHX occurrence count outside admission budget");
    require(!fs::exists(fs::symlink_status(destination)),"GHX destination already exists");
    exportStep(destination,progress,GhxExportPhase::preparing,0,expected);
    Temp staging(destination.has_parent_path()?destination.parent_path():fs::path("."));
    const auto source=staging.dir/"explicit.json";
    generate(source);
    return exportExplicitGhx(source,destination,expected,progress,stats);
}
void exportPhysicalGhx(const fs::path& input,const fs::path& destination,
                       const std::function<void(PhysicalGhx&)>& generate,GhxProgress* progress,GhxWriteStats* stats) {
    exportPoll(progress);
    require(!fs::exists(fs::symlink_status(destination)),"GHX destination already exists");
    exportStep(destination,progress,GhxExportPhase::hashing,0,0);
    const auto before=fileHash(input,nullptr,progress);
    Temp staging(destination.has_parent_path()?destination.parent_path():fs::path("."));
    const auto source=staging.dir/"physical.json";
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(source,std::ios::binary);
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    PhysicalGhx stream{out,ghxDesktopAdmission().maxNotes,[&](uint64_t done,uint64_t total) {
        exportStep(destination,progress,GhxExportPhase::preparing,done,total);
    }};
    generate(stream);
    out.close();
    require(stream.expected && stream.seen==stream.expected,"physical note count mismatch");
    require(fileHash(input,nullptr,progress)==before,"binary source changed during GHX import");
    exportExplicitGhx(source,destination,stream.seen,progress,stats);
}
struct GhxEditor::Impl {
    fs::path path;
    GhxEditOptions opts;
    std::array<uint8_t,32> sourceHash;
    PreparedGhxSource prepared;
    ghx::Reader reader;
    GhxPageSource pages;
    std::string chart;
    std::optional<std::string> editedChart;
    const std::string& currentChart()const{return editedChart?*editedChart:chart;}
    std::vector<bool> sections;
    std::map<GhxEditAddress,std::optional<std::string>> changes;
    struct Addition {uint32_t section;std::string json;};
    std::map<uint64_t,Addition> additions;
    uint64_t nextAddition=0;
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
        uint32_t section=0; // used by inserted addresses
        size_t charge() const {
            return 256+(before&&*before?(**before).size():0)+(after&&*after?(**after).size():0);
        }
    };
    struct Transaction {
        std::vector<Action> actions;
        bool metadata=false;
        std::optional<std::string> metaBefore,metaAfter;
        size_t charge() const {
            size_t n=64+(metaBefore?metaBefore->size():0)+(metaAfter?metaAfter->size():0);
            for(const auto& a:actions)n+=a.charge();
            return n;
        }
    };
    std::list<Transaction> undos,redos;
    size_t historyUsed=0;
    Impl(const fs::path& p,GhxEditOptions o)
      :path(p),opts(o),sourceHash(fileHash(p)),prepared(p,o.reader.maxNotes),reader(prepared.path()),pages(utf8(prepared.path()),o.reader),chart(skeleton(reader.manifest_json())) {
        require(o.maxEdits>0&&o.editBytes>0,"invalid edit budget");
        require(reader.declared_notes()==pages.notes()&&sourceHash==fileHash(path),"source changed during admission");
        json::Document doc;require(doc.parse(chart),"unsupported chart metadata");
        auto song=doc.get(doc.root(),"song");require(song&&song->type==json::Type::Object,"missing song");
        auto notes=doc.get(*song,"notes");require(notes&&notes->type==json::Type::Array,"missing sections");
        if(reader.base_revision()>=6)require(doc.size(*notes)==0&&reader.sections()==pages.sections(),"section-paged metadata mismatch");
        else for(size_t i=0;i<doc.size(*notes);++i){
            auto n=doc.get(doc.at(*notes,i),"sectionNotes");sections.push_back(n&&n->type==json::Type::Array);
        }
    }
    bool sectionHasNotes(uint32_t section){return reader.base_revision()>=6?uint64_t(section)<reader.sections()&&reader.section_has_notes(section):section<sections.size()&&sections[section];}
    size_t countEdits()const{return changes.size()+additions.size()+size_t(editedChart.has_value());}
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
    const Addition& addition(uint64_t id) const {
        auto i=additions.find(id);
        require(i!=additions.end(),"unknown inserted record");
        return i->second;
    }
    void apply(const Action& a,bool forward) {
        const auto& value=forward?a.after:a.before;
        if(!a.address.appended()){setEntry(a.address,value);return;}
        auto i=additions.find(a.address.row);
        size_t old=i==additions.end()?0:128+i->second.json.size();
        if(!value){
            require(i!=additions.end(),"GHX insertion history mismatch");
            additions.erase(i);bytes-=old;return;
        }
        require(bool(*value),"invalid insertion history");
        size_t n=128+(**value).size();
        require((old||countEdits()<opts.maxEdits)&&n<=opts.editBytes-(bytes-old),"GHX edit budget exceeded");
        // Construct the copy before touching the live journal.
        Addition record{a.section,**value};
        additions.insert_or_assign(a.address.row,std::move(record));
        bytes=bytes-old+n;
    }
    void applyTransaction(const Transaction& tx,bool forward){
        if(tx.metadata){
            const auto& value=forward?tx.metaAfter:tx.metaBefore;
            auto old=editedChart?128+editedChart->size():0;
            auto next=value?128+value->size():0;
            require(!value||old||countEdits()<opts.maxEdits,"GHX edit budget exceeded");
            require(next<=opts.editBytes-(bytes-old),"GHX metadata edit budget exceeded");
            auto copy=value;editedChart.swap(copy);bytes=bytes-old+next;return;
        }
        if(tx.actions.size()==1){apply(tx.actions.front(),forward);return;}
        // Stage only the bounded edit journal, not the original chart.
        // On failure restore the original maps by noexcept swap; references
        // in an existing effective view remain valid in that case.
        auto stagedChanges=changes;
        auto stagedAdditions=additions;
        auto oldBytes=bytes;
        changes.swap(stagedChanges);additions.swap(stagedAdditions);
        try{
            // Release/decrease entries before growing others, so a valid
            // final journal is not rejected merely due to operation order.
            auto cost=[](const Action& a,const Entry& value){
                return value?(a.address.appended()?128+(**value).size():charge(*value)):size_t(0);
            };
            for(int phase=0;phase<3;++phase){
                for(const auto& a:tx.actions){
                    auto old=cost(a,forward?a.before:a.after);
                    auto next=cost(a,forward?a.after:a.before);
                    int group=next<=old?0:old?1:2;
                    if(group==phase)apply(a,forward);
                }
            }
        }catch(...){changes.swap(stagedChanges);additions.swap(stagedAdditions);bytes=oldBytes;throw;}
        invalidateView();
    }
    void forgetRedo(){
        for(const auto& a:redos)historyUsed-=a.charge();
        redos.clear();
    }
    void recordTransaction(Transaction tx) {
        auto& actions=tx.actions;
        actions.erase(std::remove_if(actions.begin(),actions.end(),[](const Action& a){return a.before==a.after;}),actions.end());
        if(tx.metadata){if(tx.metaBefore==tx.metaAfter)return;}
        else if(actions.empty())return;
        size_t n=tx.charge();
        // Multi-record operations are explicitly rejected if they cannot
        // fit one history entry: never silently lose batch undo.
        if(tx.metadata||actions.size()>1)require(opts.historySteps&&n<=opts.historyBytes,"transaction exceeds undo budget");
        undos.push_back(std::move(tx));
        try{applyTransaction(undos.back(),true);}catch(...){undos.pop_back();throw;}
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
    void recordMetadata(std::string next){
        Transaction tx;tx.metadata=true;tx.metaBefore=editedChart;
        if(next!=chart)tx.metaAfter=std::move(next);
        recordTransaction(std::move(tx));
    }
    void record(Action a){Transaction tx;tx.actions.push_back(std::move(a));recordTransaction(std::move(tx));}
    void recordEntry(GhxEditAddress a,Entry next){
        Action op;op.address=a;op.before=entry(a);op.after=std::move(next);record(std::move(op));
    }
    bool step(bool forward) {
        auto& from=forward?redos:undos;
        auto& to=forward?undos:redos;
        if(from.empty())return false;
        applyTransaction(from.back(),forward);
        to.splice(to.end(),from,std::prev(from.end()));
        invalidateView();
        return true;
    }
};
GhxEditor::GhxEditor(const fs::path& p,GhxEditOptions o):impl_(std::make_unique<Impl>(p,o)){}
GhxEditor::~GhxEditor()=default;
uint64_t GhxEditor::count()const{return impl_->reader.declared_notes();}
uint64_t GhxEditor::admissionLimit()const{return impl_->opts.reader.maxNotes;}
unsigned GhxEditor::sourceRevision()const{return impl_->reader.revision();}
size_t GhxEditor::sourceDirectoryGroups()const{return impl_->reader.directory_group_width();}
size_t GhxEditor::sourcePageRows()const{return impl_->reader.directory_page_rows();}
uint64_t GhxEditor::sourceSections()const{return impl_->reader.sections();}
size_t GhxEditor::sourceSectionPageRows()const{return impl_->reader.section_page_rows();}
std::string GhxEditor::sourceSectionPage(uint64_t page){return impl_->reader.section_page_json(page);}
double GhxEditor::audioOffsetMs()const{
    json::Document doc;require(doc.parse(impl_->currentChart()),"invalid chart metadata");
    const auto* song=doc.get(doc.root(),"song");require(song!=nullptr,"missing song");
    return json::Document::num(doc.get(*song,"offset"),0);
}
std::optional<std::string> GhxEditor::songField(std::string_view key)const{
    const auto& chart=impl_->currentChart();auto field=songMember(chart,key);
    if(!field.value)return std::nullopt;
    return chart.substr(field.value->start,field.value->end-field.value->start);
}
void GhxEditor::setSongField(std::string_view key,std::string value){
    auto& p=*impl_;
    require(!key.empty()&&key.size()<=256&&key!="notes","reserved or invalid song field");
    constexpr size_t limit=8u<<20;
    require(value.size()<=limit&&p.currentChart().size()<=limit,"metadata edit exceeds snapshot budget");
    ghx::validate_json_value(value);
    if(key=="events")ghx::validate_events_json(value);
    auto next=p.currentChart();auto field=songMember(next,key);
    if(field.value)next.replace(field.value->start,field.value->end-field.value->start,value);
    else{
        std::string fragment=field.empty?"":",";
        json::Document::dumpString(key,fragment);fragment+=":";fragment+=value;
        next.insert(field.close,fragment);
    }
    require(next.size()<=limit,"metadata edit exceeds snapshot budget");
    ghx::validate_json_value(next);
    p.recordMetadata(std::move(next));
}
std::vector<std::string> GhxEditor::events()const{
    auto value=songField("events");if(!value)return {};
    require(value->size()<=(8u<<20),"events exceed snapshot budget");
    ghx::validate_events_json(*value);
    std::vector<std::string> result;
    for(auto s:arraySpans(*value))result.push_back(value->substr(s.start,s.end-s.start));
    return result;
}
void GhxEditor::replaceEvent(size_t index,std::string value){
    require(value.size()<=(8u<<20),"event exceeds snapshot budget");
    ghx::validate_event_json(value);
    auto old=songField("events");require(bool(old),"no events array");
    require(old->size()<=(8u<<20),"events exceed snapshot budget");
    ghx::validate_events_json(*old);auto spans=arraySpans(*old);
    require(index<spans.size(),"event index out of range");
    auto s=spans[index];old->replace(s.start,s.end-s.start,value);setSongField("events",std::move(*old));
}
void GhxEditor::eraseEvent(size_t index){
    auto old=songField("events");require(bool(old),"no events array");
    require(old->size()<=(8u<<20),"events exceed snapshot budget");
    ghx::validate_events_json(*old);auto spans=arraySpans(*old);
    require(index<spans.size(),"event index out of range");
    auto start=spans[index].start,end=spans[index].end;
    if(index+1<spans.size())end=spans[index+1].start;
    else if(index)start=spans[index-1].end;
    old->erase(start,end-start);setSongField("events",std::move(*old));
}
void GhxEditor::appendEvent(std::string value){
    require(value.size()<=(8u<<20),"event exceeds snapshot budget");
    ghx::validate_event_json(value);
    auto old=songField("events").value_or("[]");
    require(old.size()<=(8u<<20),"events exceed snapshot budget");ghx::validate_events_json(old);
    auto spans=arraySpans(old);require(spans.size()<100000,"event group count exceeds editor budget");
    auto close=old.find_last_of(']');require(close!=std::string::npos,"missing events array end");
    old.insert(close,(spans.empty()?"":",")+value);setSongField("events",std::move(old));
}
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
    for(const auto& [id,note]:p.additions){
        if(ghx::note_matches_interval(note.json,a,b,mode))
            matches.push_back({{SIZE_MAX,id},note.section,&note.json,true});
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
    if(a.appended()){
        auto i=impl_->additions.find(a.row);
        return i==impl_->additions.end()?std::nullopt:std::optional<std::string>(i->second.json);
    }
    auto i=impl_->changes.find(a);
    return i==impl_->changes.end()?std::optional<std::string>(original(a).json):i->second;
}
std::optional<std::string> GhxEditor::preview(const GhxPageRecord& r) const {
    if(r.appended){
        auto i=impl_->additions.find(r.row);
        return i==impl_->additions.end()?std::nullopt:std::optional<std::string>(i->second.json);
    }
    auto i=impl_->changes.find({r.block,r.row});
    return i==impl_->changes.end()?std::optional<std::string>(r.json):i->second;
}
void GhxEditor::replace(GhxEditAddress a,std::string note){
    validateNote(note);auto& p=*impl_;
    if(a.appended()){
        const auto& old=p.addition(a.row);
        Impl::Action op;op.address=a;op.section=old.section;
        op.before=Impl::Entry(std::in_place,old.json);
        op.after=Impl::Entry(std::in_place,std::move(note));p.record(std::move(op));return;
    }
    original(a);p.recordEntry(a,Impl::Entry(std::in_place,std::move(note)));
}
void GhxEditor::erase(GhxEditAddress a){
    auto& p=*impl_;
    if(a.appended()){
        const auto& old=p.addition(a.row);
        Impl::Action op;op.address=a;op.section=old.section;
        op.before=Impl::Entry(std::in_place,old.json);p.record(std::move(op));return;
    }
    original(a);p.recordEntry(a,Impl::Entry(std::in_place,std::nullopt));
}
void GhxEditor::eraseMany(const std::vector<GhxEditAddress>& addresses){
    auto& p=*impl_;
    require(addresses.size()<=p.opts.maxEdits,"batch exceeds edit count budget");
    std::map<GhxEditAddress,bool> seen;
    Impl::Transaction tx;size_t historyCharge=64;
    for(auto a:addresses){
        if(!seen.emplace(a,true).second)continue;
        Impl::Action op;op.address=a;
        if(a.appended()){
            const auto& old=p.addition(a.row);op.section=old.section;
            op.before=Impl::Entry(std::in_place,old.json);
        }else{
            original(a);op.before=p.entry(a);op.after=Impl::Entry(std::in_place,std::nullopt);
        }
        tx.actions.push_back(std::move(op));
        auto cost=tx.actions.back().charge();
        require(historyCharge<=p.opts.historyBytes&&cost<=p.opts.historyBytes-historyCharge,"batch exceeds undo budget");historyCharge+=cost;
    }
    p.recordTransaction(std::move(tx));
}
void GhxEditor::shiftMany(const std::vector<GhxEditAddress>& addresses,int64_t deltaMs){
    transformMany(addresses,deltaMs,0,0);
}
void GhxEditor::transformMany(const std::vector<GhxEditAddress>& addresses,int64_t timeDelta,int64_t laneDelta,int64_t sustainDelta){
    auto& p=*impl_;
    require(addresses.size()<=p.opts.maxEdits,"batch exceeds edit count budget");
    if(!timeDelta&&!laneDelta&&!sustainDelta)return;
    std::map<GhxEditAddress,bool> seen;
    Impl::Transaction tx;size_t historyCharge=64;
    for(auto a:addresses){
        if(!seen.emplace(a,true).second)continue;
        auto value=effective(a);require(bool(value),"cannot shift absent record");
        Impl::Action op;op.address=a;
        if(a.appended()){
            op.section=p.addition(a.row).section;op.before=Impl::Entry(std::in_place,*value);
        }else op.before=p.entry(a);
        auto shifted=ghx::transform_note(*value,timeDelta,laneDelta,sustainDelta);validateNote(shifted);
        op.after=Impl::Entry(std::in_place,std::move(shifted));tx.actions.push_back(std::move(op));
        auto cost=tx.actions.back().charge();
        require(historyCharge<=p.opts.historyBytes&&cost<=p.opts.historyBytes-historyCharge,"batch exceeds undo budget");historyCharge+=cost;
    }
    p.recordTransaction(std::move(tx));
}
void GhxEditor::revert(GhxEditAddress a){
    require(!a.appended(),"inserted record has no original; use undo or delete");
    original(a);impl_->recordEntry(a,std::nullopt);
}
GhxEditAddress GhxEditor::append(uint32_t section,std::string note){
    validateNote(note);auto& p=*impl_;
    require(p.sectionHasNotes(section),"section has no sectionNotes array");
    require(p.nextAddition<UINT64_MAX,"inserted record identity exhausted");
    GhxEditAddress a{SIZE_MAX,p.nextAddition};
    Impl::Action op;op.address=a;op.section=section;op.after=Impl::Entry(std::in_place,std::move(note));
    p.record(std::move(op));++p.nextAddition;return a;
}
bool GhxEditor::undo(){return impl_->step(false);}
bool GhxEditor::redo(){return impl_->step(true);}
size_t GhxEditor::undoSteps()const{return impl_->undos.size();}
size_t GhxEditor::redoSteps()const{return impl_->redos.size();}
void GhxEditor::clear(){
    auto& p=*impl_;p.invalidateView();p.changes.clear();p.additions.clear();p.editedChart.reset();p.bytes=0;
    p.undos.clear();p.redos.clear();p.historyUsed=0;
}
GhxEditReport GhxEditor::save(const fs::path& dest,ghx::WriterOptions options,bool reuseUnchanged,bool trainModels,bool forceModels,GhxSaveControl* control) {
    auto& p=*impl_;
    require(!fs::exists(fs::symlink_status(dest)),"destination already exists");
    savePhase(control,GhxSavePhase::preparing);saveSpace(dest,control);
    require(!isGhxsExtension(utf8(dest)), "GHXS is read-only. Save a separate .ghx file");
    require(fileHash(p.path,control)==p.sourceHash,"source changed before save");
    GhxEditReport report;report.original=count();
    uint64_t expectedCount=report.original;
    for(const auto& item:p.changes)if(!item.second){require(expectedCount>0,"invalid edit count");--expectedCount;}
    require(p.additions.size()<=UINT64_MAX-expectedCount,"edit count overflow");
    expectedCount+=p.additions.size();
    savePhase(control,GhxSavePhase::writing,expectedCount);
    options.max_notes=std::min(options.max_notes,p.opts.reader.maxNotes);
    options.indexed=true;
    const bool sourcePaged=p.reader.base_revision()>=6;
    if(sourcePaged&&!options.section_rows)options.section_rows=p.reader.section_page_rows();
    const bool sectionPaged=options.section_rows!=0;
    if(options.directory_groups){
        options.compact_blocks=true;
        if(!options.page_rows)options.page_rows=p.reader.directory_page_rows()?p.reader.directory_page_rows():32;
    }
    std::string outputChart=p.currentChart();
    if(sectionPaged){
        options.compact_blocks=true;
        if(!options.page_rows)options.page_rows=p.reader.directory_page_rows()?p.reader.directory_page_rows():32;
        auto field=songMember(outputChart,"notes");require(bool(field.value),"missing section skeleton");
        outputChart.replace(field.value->start,field.value->end-field.value->start,"[]");
    }
    require(!forceModels||trainModels,"force models requires training");
    if(trainModels){
        require(!options.models,"training requires standalone baseline");
        options.compact_blocks=true;
        if(!options.page_rows)options.page_rows=p.reader.directory_page_rows()?p.reader.directory_page_rows():32;
    }
    Temp tmp(dest.has_parent_path()?dest.parent_path():fs::path("."));
    auto candidate=tmp.dir/"candidate.ghx";
    Sha256 expected,expectedSections;
    uint64_t sectionCount=0;
    {
        std::ofstream out(candidate,std::ios::binary);require(bool(out),"cannot write GHX candidate");
        ghx::Writer writer(out,options);
        auto emit=[&](uint32_t section,std::string_view json) {
            writer.append(section,json);recordHash(expected,{section,json});++report.written;saveTick(control,report.written);
        };
        // Sort bounded references by section, then monotonic insertion ID.
        // This preserves the original section order even after undo/redo.
        std::vector<std::pair<uint64_t,const Impl::Addition*>> ordered;
        ordered.reserve(p.additions.size());
        for(const auto& [id,note]:p.additions)ordered.emplace_back(id,&note);
        std::sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){
            return a.second->section<b.second->section ||
                (a.second->section==b.second->section&&a.first<b.first);
        });
        auto add=ordered.begin();
        auto flush=[&](uint32_t before) {
            while(add!=ordered.end()&&add->second->section<before){
                emit(add->second->section,add->second->json);++report.added;++add;
            }
        };
        uint64_t total=0;uint32_t prior=0;size_t applied=0;
        for(size_t block=0;block<p.reader.blocks();++block){
            saveSpace(dest,control);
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
                if(original.reusable()&&(add==ordered.end()||add->second->section>=original.last_section())){
                    writer.append_verified_block(original);
                    original.visit([&](const ghx::NoteRecord& n){
                        account(n);recordHash(expected,n);++report.written;saveTick(control,report.written);
                    });
                    ++report.reusedBlocks;report.reusedRecords+=original.notes();
                }else original.visit(rewrite);
            }else p.reader.visit_block(block,rewrite,p.opts.reader.maxNotes);
        }
        while(add!=ordered.end()){emit(add->second->section,add->second->json);++report.added;++add;}
        require(total==report.original&&applied==p.changes.size(),"source records changed");
        auto appendSection=[&](std::string_view item){
            require(sectionCount<=UINT32_MAX,"section ordinal overflow");
            writer.append_section(uint32_t(sectionCount),item);
            const auto canonical=compactJson(item);
            recordHash(expectedSections,{uint32_t(sectionCount),canonical});
            ++sectionCount;
        };
        if(sourcePaged)p.reader.validate_sections([&](uint64_t page,std::string_view bytes){
            require(page*p.reader.section_page_rows()==sectionCount,"source section order mismatch");
            for(auto span:arraySpans(bytes))appendSection(bytes.substr(span.start,span.end-span.start));
        });
        else if(sectionPaged){
            const auto& chart=p.currentChart();auto field=songMember(chart,"notes");
            require(bool(field.value),"missing section skeleton");
            auto array=std::string_view(chart).substr(field.value->start,field.value->end-field.value->start);
            size_t pos=0;ws(array,pos);require(pos<array.size()&&array[pos++]=='[',"invalid section array");
            for(;;){
                ws(array,pos);require(pos<array.size(),"truncated section array");
                if(array[pos]==']')break;
                auto end=valueEnd(array,pos);appendSection(array.substr(pos,end-pos));
                pos=end;ws(array,pos);require(pos<array.size(),"truncated section array");
                if(array[pos]==']')break;
                require(array[pos++]==',',"invalid section separator");
            }
        }
        require(!sectionPaged||sectionCount==p.reader.sections(),"source section count mismatch");
        saveSpace(dest,control);
        require(writer.finish(outputChart)==report.written,"writer count mismatch");
        out.close();require(bool(out),"candidate close failed");
    }
    require(report.written==report.original-report.removed+report.added,"edit count mismatch");
    const auto intended=expected.finish(),intendedSections=expectedSections.finish();
    auto verify=[&](const fs::path& file){
        savePhase(control,GhxSavePhase::verifying,report.written);
        Sha256 actual,actualSections;uint64_t seenSections=0,seenNotes=0;
        ghx::SectionPageVisitor sections;
        if(sectionPaged)sections=[&](uint64_t page,std::string_view bytes){
            require(page*options.section_rows==seenSections,"candidate section order mismatch");
            for(auto span:arraySpans(bytes)){
                require(seenSections<=UINT32_MAX,"candidate section ordinal overflow");
                const auto canonical=compactJson(bytes.substr(span.start,span.end-span.start));
                recordHash(actualSections,{uint32_t(seenSections),canonical});++seenSections;
            }
        };
        ghx::TemporalReader temporal(file,{options.max_notes,p.opts.reader.cacheBytes,p.opts.reader.indexBytes,false,p.opts.reader.workers},
            [&](const ghx::NoteRecord& n){recordHash(actual,n);saveTick(control,++seenNotes);},{},{},sections);
        require(temporal.fully_verified()&&temporal.notes()==report.written,"candidate index or count mismatch");
        require(skeleton(temporal.manifest_json())==outputChart,"candidate metadata mismatch");
        require(actual.finish()==intended,"candidate record digest mismatch");
        require(seenSections==sectionCount&&actualSections.finish()==intendedSections,"candidate section metadata digest mismatch");
    };
    verify(candidate);
    report.revision=options.directory_groups?8:sectionPaged?(options.models?7:6):options.models?5:options.compact_blocks?4:options.page_rows?3:2;
    if(trainModels){
        savePhase(control,GhxSavePhase::training);saveSpace(dest,control);
        auto trained=tmp.dir/"trained.ghx";
        {
            std::ofstream out(trained,std::ios::binary);require(bool(out),"cannot write trained candidate");
            require(ghx::write_trained_candidate(candidate,out,outputChart,options)==report.written,"trained count mismatch");
            out.close();require(bool(out),"trained close failed");
        }
        verify(trained);
        if(forceModels||fs::file_size(trained)<fs::file_size(candidate)){
            candidate=std::move(trained);report.revision=options.directory_groups?8:sectionPaged?7:5;
        }
    }
    savePhase(control,GhxSavePhase::publishing);
    require(fileHash(p.path,control)==p.sourceHash,"source changed during save");
    savePoll(control);
    fs::create_hard_link(candidate,dest); // atomic no-overwrite publication, same filesystem
    if(control){control->done=report.written;control->total=report.written;control->phase=GhxSavePhase::complete;}
    return report;
}
GhxEditReport GhxEditor::exportPagedJson(const fs::path& dest,GhxSaveControl* control){
    auto& p=*impl_;
    require(!fs::exists(fs::symlink_status(dest)),"destination already exists");
    savePhase(control,GhxSavePhase::preparing);saveSpace(dest,control);
    require(fileHash(p.path,control)==p.sourceHash,"source changed before JSON export");
    const auto& chart=p.currentChart();auto field=songMember(chart,"notes");
    require(bool(field.value)&&compactJson(std::string_view(chart).substr(field.value->start,field.value->end-field.value->start))=="[]","invalid paged root sections");
    const auto countSections=p.reader.sections();
    const auto width=p.reader.section_page_rows();require(width>0,"invalid section width");
    Temp temp(dest.has_parent_path()?dest.parent_path():fs::path("."));
    auto candidate=temp.dir/"chart.json";GhxEditReport report;report.original=count();
    uint64_t expectedCount=report.original;
    for(const auto& item:p.changes)if(!item.second){require(expectedCount>0,"invalid edit count");--expectedCount;}
    require(p.additions.size()<=UINT64_MAX-expectedCount,"edit count overflow");
    expectedCount+=p.additions.size();
    savePhase(control,GhxSavePhase::writing,expectedCount);
    Sha256 intended,intendedSections;
    {
        std::ofstream out(candidate,std::ios::binary);require(bool(out),"cannot create JSON candidate");
        auto write=[&](std::string_view bytes){out.write(bytes.data(),std::streamsize(bytes.size()));require(bool(out),"JSON write failed");};
        write(std::string_view(chart).substr(0,field.value->start));write("[");
        std::string page;std::vector<Span> spans;
        std::string_view current;size_t tail=0;uint64_t section=0;
        bool opened=false,hasNotes=false,comma=false;
        auto open=[&]{
            require(!opened&&section<countSections&&section<=UINT32_MAX,"invalid JSON output section");
            if(section%width==0){
                page=p.reader.section_page_json(section/width);spans=arraySpans(page);
            }
            auto span=spans.at(size_t(section%width));
            current=std::string_view(page).substr(span.start,span.end-span.start);
            auto canonical=compactJson(current);recordHash(intendedSections,{uint32_t(section),canonical});
            if(section)write(",");
            auto info=member(current,0,"sectionNotes");hasNotes=bool(info.value);
            if(hasNotes){
                auto at=info.value->start;ws(current,at);
                require(at<current.size()&&current[at]=='[',"invalid note slot");
                write(current.substr(0,at+1));tail=at+1;
            }else write(current);
            opened=true;comma=false;
        };
        auto close=[&]{
            if(!opened)open();
            if(hasNotes)write(current.substr(tail));
            opened=false;current={};++section;
        };
        auto emit=[&](uint32_t sec,std::string_view note){
            require(uint64_t(sec)>=section&&uint64_t(sec)<countSections,"invalid JSON output section");
            while(section<sec)close();
            if(!opened)open();
            require(hasNotes,"section has no sectionNotes array");
            while(!note.empty()&&(note.front()==' '||note.front()=='\t'||note.front()=='\r'||note.front()=='\n'))note.remove_prefix(1);
            while(!note.empty()&&(note.back()==' '||note.back()=='\t'||note.back()=='\r'||note.back()=='\n'))note.remove_suffix(1);
            if(comma)write(",");write(note);comma=true;recordHash(intended,{sec,note});++report.written;saveTick(control,report.written);
        };
        std::vector<std::pair<uint64_t,const Impl::Addition*>> ordered;
        for(const auto& [id,note]:p.additions)ordered.emplace_back(id,&note);
        std::sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){
            return a.second->section<b.second->section||(a.second->section==b.second->section&&a.first<b.first);
        });
        auto add=ordered.begin();
        auto flush=[&](uint32_t before){
            while(add!=ordered.end()&&add->second->section<before){emit(add->second->section,add->second->json);++report.added;++add;}
        };
        uint64_t total=0;size_t applied=0;
        for(size_t block=0;block<p.reader.blocks();++block){
            saveSpace(dest,control);
            uint64_t row=0;
            p.reader.visit_block(block,[&](const ghx::NoteRecord& n){
                require(total<report.original,"source record count changed");
                ++total;flush(n.section);
                auto it=p.changes.find({block,row++});
                if(it==p.changes.end())emit(n.section,n.json);
                else{++applied;if(it->second){emit(n.section,*it->second);++report.replaced;}else ++report.removed;}
            },p.opts.reader.maxNotes);
        }
        while(add!=ordered.end()){emit(add->second->section,add->second->json);++report.added;++add;}
        require(total==report.original&&applied==p.changes.size(),"source records changed");
        while(section<countSections)close();
        write("]");write(std::string_view(chart).substr(field.value->end));
        out.close();require(bool(out),"JSON close failed");
    }
    require(report.written==report.original-report.removed+report.added,"JSON count mismatch");
    savePhase(control,GhxSavePhase::verifying,report.written);uint64_t seenNotes=0;
    Sha256 actual,actualSections;uint64_t seenSections=0;
    auto verified=ghx::scan_json(candidate,[&](const ghx::NoteRecord& n){recordHash(actual,n);saveTick(control,++seenNotes);},p.opts.reader.maxNotes,
        [&](uint32_t id,std::string_view item){
            require(id==seenSections,"JSON section order mismatch");
            ghx::validate_json_value(item);
            recordHash(actualSections,{id,item});++seenSections;
        });
    require(verified.notes==report.written&&actual.finish()==intended.finish(),"JSON record verification failed");
    require(seenSections==countSections&&actualSections.finish()==intendedSections.finish(),"JSON section metadata verification failed");
    auto root=chart;root.replace(field.value->start,field.value->end-field.value->start,"[]");
    require(verified.skeleton==compactJson(root),"JSON root metadata verification failed");
    savePhase(control,GhxSavePhase::publishing);
    require(fileHash(p.path,control)==p.sourceHash,"source changed during JSON export");
    savePoll(control);fs::create_hard_link(candidate,dest);
    if(control){control->done=report.written;control->total=report.written;control->phase=GhxSavePhase::complete;}
    return report;
}
GhxEditReport GhxEditor::exportJson(const fs::path& dest,GhxSaveControl* control){
    auto& p=*impl_;
    if(p.reader.base_revision()>=6)return exportPagedJson(dest,control);
    require(!fs::exists(fs::symlink_status(dest)),"destination already exists");
    savePhase(control,GhxSavePhase::preparing);saveSpace(dest,control);
    require(fileHash(p.path,control)==p.sourceHash,"source changed before JSON export");
    const auto& chart=p.currentChart();
    auto field=songMember(chart,"notes");require(bool(field.value),"missing section skeleton");
    auto sectionArray=std::string_view(chart).substr(field.value->start,field.value->end-field.value->start);
    // Section count is bounded by the admitted skeleton; no note arrays are loaded.
    std::vector<std::pair<uint32_t,size_t>> slots;
    size_t pos=0;ws(sectionArray,pos);require(pos<sectionArray.size()&&sectionArray[pos++]=='[',"invalid sections");
    uint64_t section=0;
    for(;;){
        ws(sectionArray,pos);require(pos<sectionArray.size(),"truncated sections");
        if(sectionArray[pos]==']')break;
        require(section<=UINT32_MAX,"section index overflow");
        auto info=member(sectionArray,pos,"sectionNotes");
        if(info.value){
            size_t open=info.value->start;ws(sectionArray,open);
            require(sectionArray[open]=='[',"invalid note slot");
            slots.emplace_back(uint32_t(section),field.value->start+open+1);
        }
        ++section;pos=valueEnd(sectionArray,pos);ws(sectionArray,pos);
        require(pos<sectionArray.size(),"truncated sections");
        if(sectionArray[pos]==']')break;
        require(sectionArray[pos++]==',',"invalid section separator");
    }
    Temp temp(dest.has_parent_path()?dest.parent_path():fs::path("."));
    auto candidate=temp.dir/"chart.json";GhxEditReport report;report.original=count();
    uint64_t expectedCount=report.original;
    for(const auto& item:p.changes)if(!item.second){require(expectedCount>0,"invalid edit count");--expectedCount;}
    require(p.additions.size()<=UINT64_MAX-expectedCount,"edit count overflow");
    expectedCount+=p.additions.size();
    savePhase(control,GhxSavePhase::writing,expectedCount);
    Sha256 intended;
    {
        std::ofstream out(candidate,std::ios::binary);require(bool(out),"cannot create JSON candidate");
        size_t slot=0,cursor=0;bool comma=false,opened=false;
        auto write=[&](std::string_view s){out.write(s.data(),std::streamsize(s.size()));require(bool(out),"JSON write failed");};
        auto emit=[&](uint32_t sec,std::string_view note){
            while(slot<slots.size()&&slots[slot].first<sec){++slot;opened=false;}
            require(slot<slots.size()&&slots[slot].first==sec,"invalid JSON output section");
            if(!opened){
                auto at=slots[slot].second;require(at>=cursor,"section order changed");
                write(std::string_view(chart).substr(cursor,at-cursor));cursor=at;comma=false;opened=true;
            }
            // Surrounding whitespace is an array separator, not part of the
            // exported unit record; internal whitespace is kept exactly.
            while(!note.empty()&&(note.front()==' '||note.front()=='\t'||note.front()=='\r'||note.front()=='\n'))note.remove_prefix(1);
            while(!note.empty()&&(note.back()==' '||note.back()=='\t'||note.back()=='\r'||note.back()=='\n'))note.remove_suffix(1);
            if(comma)write(",");write(note);comma=true;recordHash(intended,{sec,note});++report.written;saveTick(control,report.written);
        };
        std::vector<std::pair<uint64_t,const Impl::Addition*>> ordered;
        for(const auto& [id,note]:p.additions)ordered.emplace_back(id,&note);
        std::sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){
            return a.second->section<b.second->section||(a.second->section==b.second->section&&a.first<b.first);
        });
        auto add=ordered.begin();
        auto flush=[&](uint32_t before){
            while(add!=ordered.end()&&add->second->section<before){emit(add->second->section,add->second->json);++report.added;++add;}
        };
        uint64_t total=0;size_t applied=0;
        for(size_t block=0;block<p.reader.blocks();++block){
            saveSpace(dest,control);
            uint64_t row=0;
            p.reader.visit_block(block,[&](const ghx::NoteRecord& n){
                ++total;flush(n.section);
                auto i=p.changes.find({block,row++});
                if(i==p.changes.end())emit(n.section,n.json);
                else{++applied;if(i->second){emit(n.section,*i->second);++report.replaced;}else ++report.removed;}
            },p.opts.reader.maxNotes);
        }
        while(add!=ordered.end()){emit(add->second->section,add->second->json);++report.added;++add;}
        require(total==report.original&&applied==p.changes.size(),"source records changed");
        write(std::string_view(chart).substr(cursor));out.close();require(bool(out),"JSON close failed");
    }
    require(report.written==report.original-report.removed+report.added,"JSON count mismatch");
    savePhase(control,GhxSavePhase::verifying,report.written);uint64_t seenNotes=0;
    Sha256 actual;auto verified=ghx::scan_json(candidate,[&](const ghx::NoteRecord& n){recordHash(actual,n);saveTick(control,++seenNotes);},p.opts.reader.maxNotes);
    require(verified.notes==report.written&&actual.finish()==intended.finish(),"JSON record verification failed");
    require(verified.skeleton==compactJson(chart),"JSON metadata verification failed");
    savePhase(control,GhxSavePhase::publishing);
    require(fileHash(p.path,control)==p.sourceHash,"source changed during JSON export");
    savePoll(control);fs::create_hard_link(candidate,dest);
    if(control){control->done=report.written;control->total=report.written;control->phase=GhxSavePhase::complete;}
    return report;
}

}

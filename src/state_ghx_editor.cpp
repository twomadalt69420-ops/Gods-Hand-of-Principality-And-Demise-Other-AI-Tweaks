#include "state_ghx_editor.hpp"
#ifdef GH_ENABLE_GHX
#include "ghx_editor.hpp"
#include "ghx_editor_timeline.hpp"
#include "gfx.hpp"
#include <algorithm>
#include <chrono>
#include <deque>
#include <set>
#include <cstdio>
#include <cmath>
#include <future>
#include <limits>
#include <stdexcept>
namespace gh {
namespace {
namespace fs=std::filesystem;
using gfx::FontId;
fs::path nativePath(const std::string& p){return fs::path(std::u8string(p.begin(),p.end()));}
std::string display(const fs::path& p){auto s=p.u8string();return std::string(s.begin(),s.end());}
std::string clipped(std::string s,size_t limit) {
    for(char& c:s)if(static_cast<unsigned char>(c)<32)c=' ';
    if(s.size()>limit){size_t n=limit;while(n&&((unsigned char)s[n]&0xc0)==0x80)--n;s.resize(n);s+="...";}
    return s;
}
void appendChar(std::string& s,char32_t c){
    if(c<32||c>0x10ffff||(c>=0xd800&&c<=0xdfff))return;
    if(c<128)s+=char(c);
    else if(c<2048){s+=char(0xc0|(c>>6));s+=char(0x80|(c&63));}
    else if(c<65536){s+=char(0xe0|(c>>12));s+=char(0x80|((c>>6)&63));s+=char(0x80|(c&63));}
    else{s+=char(0xf0|(c>>18));s+=char(0x80|((c>>12)&63));s+=char(0x80|((c>>6)&63));s+=char(0x80|(c&63));}
}
class GhxEditorState final:public State {
    fs::path source_;
    SongEntry song_;
    std::future<Prepared> audioJob_;
    bool audioReady_=false,playing_=false,audioOwned_=false;
    double playhead_=0,offset_=0;
    std::future<std::unique_ptr<GhxEditor>> loading_;
    struct Saved{std::unique_ptr<GhxEditor> editor;std::string message;};
    std::future<Saved> saving_;
    std::unique_ptr<GhxEditor> editor_;
    GhxPage page_;
    size_t selected_=0,pageNumber_=0;
    std::set<size_t> multi_;
    bool dragging_=false;
    float dragStart_=0,dragStartY_=0;
    int64_t dragDelta_=0,dragLane_=0;
    bool dragTail_=false;
    std::vector<GhxEditAddress> dragIds_;
    GhxEditViewCursor pageStart_{};
    std::deque<GhxEditViewCursor> previous_;
    static constexpr size_t maxPrevious_=512;
    int64_t begin_=0,span_=1000;
    enum class Mode{none,replace,appendSection,appendNote,seek,shift,lane,sustain,eventReplace,eventAppend,metadataKey,metadataValue};
    Mode mode_=Mode::none;
    std::string field_,status_="Verifying GHX archive...",error_;
    uint32_t section_=0;
    bool confirmExit_=false,confirmClear_=false,absolute_=false,train_=false,effective_=true,timeline_=false;
    std::vector<GhxTimelineRow> timelineRows_;
    bool piano_=false,marquee_=false;
    bool eventView_=false;
    std::vector<std::string> events_;
    size_t eventSelected_=0,eventTop_=0;
    std::string metadataKey_;
    int64_t firstLane_=0;
    static constexpr int tracks_=8;
    static constexpr float trackHeight_=44;
    Vector2 marqueeStart_{},marqueeEnd_{};
    std::vector<GhxPianoMark> pianoMarks_;
    static constexpr float timeLeft_=270,timeRight_=1226,rowTop_=190,rowHeight_=30;
    void rebuildMarks(){
        pianoMarks_=ghxPianoMarks(timelineRows_,firstLane_,tracks_,timeLeft_,timeRight_-timeLeft_,rowTop_,trackHeight_);
    }
    void rebuildTimeline(){
        multi_.clear();if(!page_.records.empty())multi_.insert(selected_);
        timelineRows_=ghxTimelineRows(page_,double(begin_),double(begin_+span_));
        rebuildMarks();
    }
    GhxEditViewCursor position()const{
        return effective_?editor_->effectiveCursor():GhxEditViewCursor{editor_->cursor()};
    }
    void restore(GhxEditViewCursor p){
        if(effective_)editor_->resumeEffective(p);else editor_->resume(p.original);
    }
    GhxPage readPage(){const size_t limit=piano_?2048:12;return effective_?editor_->nextEffective(limit):editor_->next(limit);}
    void reload(){
        if(effective_)editor_->resetEffective(std::to_string(begin_),std::to_string(begin_+span_));
        else editor_->reset(std::to_string(begin_),std::to_string(begin_+span_));
        pageNumber_=0;previous_.clear();page_={};selected_=0;next();
    }
    void refreshEvents(){
        auto rows=editor_->events();events_=std::move(rows);
        eventSelected_=events_.empty()?0:std::min(eventSelected_,events_.size()-1);
        eventTop_=(eventSelected_/12)*12;
    }
    void refreshEdits(){
        offset_=editor_->audioOffsetMs();
        if(effective_)reload();
        if(eventView_)refreshEvents();
    }
    void toggleEvents(){
        if(eventView_){eventView_=false;events_.clear();return;}
        refreshEvents();eventView_=true;
        status_="Event groups: F4 replace, F5 delete, F7 append";
        if(app().autoRun.enabled)std::printf("[ghx-editor] events=%zu\n",events_.size());
    }
    void next(){
        auto start=position();
        if(pageNumber_)previous_.push_back(pageStart_);
        try{page_=readPage();}catch(...){if(pageNumber_)previous_.pop_back();throw;}
        if(previous_.size()>maxPrevious_)previous_.pop_front();
        pageStart_=start;selected_=0;++pageNumber_;rebuildTimeline();
    }
    void previous(){
        if(previous_.empty()){status_="No previous page in navigation history";return;}
        auto end=position(),start=previous_.back();
        restore(start);
        try{page_=readPage();}catch(...){restore(end);throw;}
        previous_.pop_back();pageStart_=start;selected_=0;--pageNumber_;rebuildTimeline();
    }
    GhxEditAddress selected()const{
        if(selected_>=page_.records.size()||!multi_.count(selected_))throw std::runtime_error("select a record");
        const auto& r=page_.records[selected_];
        return {r.block,r.row};
    }
    std::vector<GhxEditAddress> selection()const{
        if(multi_.empty())throw std::runtime_error("select at least one record");
        std::vector<GhxEditAddress> ids;
        for(auto i:multi_){const auto& r=page_.records.at(i);ids.push_back({r.block,r.row});}
        return ids;
    }
    bool highlighted(size_t i)const{return multi_.count(i)!=0;}
    void clickRow(size_t i,bool ctrl){
        if(!ctrl){multi_.clear();multi_.insert(i);selected_=i;return;}
        if(!multi_.erase(i)){multi_.insert(i);selected_=i;}
        else if(!multi_.empty())selected_=*multi_.begin();
    }
    void cancelDrag(){dragging_=false;dragDelta_=0;dragLane_=0;dragTail_=false;dragIds_.clear();}
    void updateDrag(){
        auto& in=app().input;
        if(in.pressed(KEY_ESCAPE)||!IsWindowFocused()){cancelDrag();status_="Drag cancelled";return;}
        auto mouse=gfx::toCanvas(GetMousePosition());
        dragDelta_=ghxTimelineDelta(double(mouse.x-dragStart_),timeRight_-timeLeft_,span_);
        dragLane_=dragTail_?0:ghxTimelineLaneDelta(double(mouse.y-dragStartY_),piano_?trackHeight_:rowHeight_);
        if(in.mouseReleased(MOUSE_BUTTON_LEFT)){
            auto ids=std::move(dragIds_);auto delta=dragDelta_,lane=dragLane_;bool tail=dragTail_;
            cancelDrag();
            if(delta||lane){
                editor_->transformMany(ids,tail?0:delta,lane,tail?delta:0);
                refreshEdits();status_="Transformed "+std::to_string(ids.size())+" record(s)";
            }
        }else if(!IsMouseButtonDown(MOUSE_BUTTON_LEFT)){
            cancelDrag();status_="Drag cancelled";
        }
    }
    bool inPiano(Vector2 p)const{
        return p.x>=timeLeft_&&p.x<=timeRight_&&p.y>=rowTop_&&p.y<=rowTop_+tracks_*trackHeight_;
    }
    void updateMarquee(){
        auto& in=app().input;
        if(in.pressed(KEY_ESCAPE)||!IsWindowFocused()){marquee_=false;status_="Selection cancelled";return;}
        marqueeEnd_=gfx::toCanvas(GetMousePosition());
        if(in.mouseReleased(MOUSE_BUTTON_RIGHT)){
            auto ids=ghxPianoRectangle(pianoMarks_,marqueeStart_.x,marqueeStart_.y,marqueeEnd_.x,marqueeEnd_.y);
            multi_.clear();multi_.insert(ids.begin(),ids.end());
            if(!multi_.empty())selected_=*multi_.begin();
            marquee_=false;status_="Selected "+std::to_string(multi_.size())+" record(s) on this page";
        }else if(!IsMouseButtonDown(MOUSE_BUTTON_RIGHT))marquee_=false;
    }
    void pianoClick(Vector2 m,bool ctrl){
        if(!inPiano(m))return;
        auto& in=app().input;
        auto hits=ghxPianoHits(pianoMarks_,m.x,m.y);
        size_t index=SIZE_MAX;bool tail=false;
        if(!hits.empty()){
            // Repeated clicks cycle coincident physical identities. A held
            // drag of an already selected head moves the current selection.
            auto it=std::find(hits.begin(),hits.end(),selected_);
            if(ctrl){index=hits.front();for(auto i:hits)if(!highlighted(i)){index=i;break;}}
            else if(it==hits.end())index=hits.front();
            else index=hits.size()>1?hits[(size_t(it-hits.begin())+1)%hits.size()]:*it;
        }else{
            for(const auto& mark:pianoMarks_)
                if(mark.tailVisible&&mark.tail-mark.x>18&&std::abs(mark.tail-m.x)<=9&&std::abs(mark.y-m.y)<=9){
                    index=mark.index;tail=true;break;
                }
        }
        if(index==SIZE_MAX){if(!ctrl)multi_.clear();return;}
        // Start a gesture on a real press; a release with zero delta remains
        // a normal selection (including duplicate cycling).
        bool grab=!ctrl&&!in.mouseReleased(MOUSE_BUTTON_LEFT)&&IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        if(grab&&multi_.size()>1&&highlighted(index))selected_=index;
        else clickRow(index,ctrl);
        if(grab){
            dragIds_=selection();dragStart_=m.x;dragStartY_=m.y;
            dragDelta_=0;dragLane_=0;dragTail_=tail;dragging_=true;
        }
    }
    void stopPlayback(){
        if(playing_){app().mixer.stop();playing_=false;}
    }
    void togglePlayback(){
        if(playing_){stopPlayback();status_="Playback stopped";return;}
        if(!audioReady_){status_="Audio unavailable or still loading";return;}
        double from=(playhead_-offset_)/1000.0;
        if(!std::isfinite(from)||from>app().mixer.lengthSec()){
            status_="Playback position outside audio";return;
        }
        app().mixer.setRate(1);app().mixer.setLoop(false);
        app().mixer.play(from);playing_=true;status_="Playing audio";
        if(app().autoRun.enabled)std::printf("[ghx-editor] audio playback started\n");
    }
    void updatePlayback(){
        if(!playing_)return;
        playhead_=app().mixer.time(app().now)*1000.0+offset_;
        if(!std::isfinite(playhead_)||app().mixer.ended()){
            stopPlayback();status_="Playback ended";return;
        }
        // Keep the current view bounded; do not expand dense chart windows.
        if(playhead_<double(begin_)||playhead_>=double(begin_+span_)){
            begin_=static_cast<int64_t>(std::clamp(std::floor(playhead_),-1e12,1e12));
            reload();
        }
    }
    void zoom(bool in){
        auto next=ghxTimelineZoom(span_,in);
        if(next==span_)return;
        span_=next;reload();status_="Window width: "+std::to_string(span_)+" ms";
        if(app().autoRun.enabled)std::printf("[ghx-editor] zoom=%lld\n",static_cast<long long>(span_));
    }
    void field(Mode mode,std::string initial){stopPlayback();mode_=mode;field_=std::move(initial);}
    void submit(){
        switch(mode_){
            case Mode::replace:editor_->replace(selected(),field_);mode_=Mode::none;refreshEdits();status_="Replacement queued";break;
            case Mode::appendSection:{
                size_t used=0;auto n=std::stoull(field_,&used);
                if(used!=field_.size()||n>UINT32_MAX)throw std::runtime_error("invalid section");
                section_=uint32_t(n);field(Mode::appendNote,"["+std::to_string(begin_)+",0,0]");return;
            }
            case Mode::appendNote:{
                auto address=editor_->append(section_,field_);mode_=Mode::none;refreshEdits();
                status_="Inserted new #"+std::to_string(address.row);break;
            }
            case Mode::seek:{
                size_t used=0;auto n=std::stoll(field_,&used);
                if(used!=field_.size()||n<-1000000000000LL||n>1000000000000LL)throw std::runtime_error("invalid window start");
                begin_=n;playhead_=double(n);reload();status_="Window changed";break;
            }
            case Mode::shift:case Mode::lane:case Mode::sustain:{
                size_t used=0;auto delta=std::stoll(field_,&used);
                if(used!=field_.size())throw std::runtime_error("invalid signed integer delta");
                auto ids=selection();
                editor_->transformMany(ids,mode_==Mode::shift?delta:0,mode_==Mode::lane?delta:0,mode_==Mode::sustain?delta:0);
                mode_=Mode::none;refreshEdits();
                status_="Transformed "+std::to_string(ids.size())+" record(s)";break;
            }
            case Mode::eventReplace:editor_->replaceEvent(eventSelected_,field_);mode_=Mode::none;refreshEdits();status_="Event replaced";break;
            case Mode::eventAppend:editor_->appendEvent(field_);mode_=Mode::none;refreshEdits();
                eventSelected_=events_.empty()?0:events_.size()-1;eventTop_=(eventSelected_/12)*12;status_="Event appended";break;
            case Mode::metadataKey:{
                if(field_.empty()||field_.size()>256||field_=="notes")throw std::runtime_error("invalid or reserved metadata key");
                auto value=editor_->songField(field_).value_or("null");
                if(value.size()>((1u<<20)-4))throw std::runtime_error("field too large for GUI; use CLI");
                metadataKey_=field_;field(Mode::metadataValue,std::move(value));return;
            }
            case Mode::metadataValue:
                editor_->setSongField(metadataKey_,field_);mode_=Mode::none;refreshEdits();status_="Song metadata updated: "+metadataKey_;break;
            case Mode::none:break;
        }
        mode_=Mode::none;
    }
    void save(fs::path dest={},bool json=false){
        stopPlayback();
        if(dest.empty()){
            auto base=source_.parent_path()/source_.stem();
            const std::string extension=json?".json":".ghx";
            dest=base;dest+="-edited"+extension;
            for(unsigned n=2;fs::exists(fs::symlink_status(dest));++n){
                if(n>10000)throw std::runtime_error("too many edited copies");
                dest=base;dest+="-edited-"+std::to_string(n)+extension;
            }
        }
        // Move exclusive ownership to worker; no concurrent edits.
        saving_=std::async(std::launch::async,[e=std::move(editor_),dest,absolute=absolute_,train=train_]() mutable {
            std::string msg;
            try {
                ghx::WriterOptions options;options.max_notes=e->admissionLimit();options.workers=2;
                options.page_rows=e->sourcePageRows();
                options.directory_groups=e->sourceDirectoryGroups();
                options.compact_blocks=e->sourceRevision()>=4;
                if(absolute)options.profile=ghx::CompressionProfile::absolute;
                auto r=dest.extension()==".json"?e->exportJson(dest):e->save(dest,options,!absolute,train);
                msg="Saved "+std::to_string(r.written)+" records: "+display(dest)+" (reused "+std::to_string(r.reusedBlocks)+" blocks)";
            }catch(const std::exception& ex){msg=std::string("Save failed: ")+ex.what();}
            return Saved{std::move(e),std::move(msg)};
        });
        status_="Saving and independently verifying new archive...";
    }
public:
    GhxEditorState(std::string path,const SongEntry& song):source_(nativePath(path)),song_(song){}
    ~GhxEditorState()override{if(audioOwned_)app().mixer.stop();}
    void enter()override{
        app().stopMenuMusic();app().mixer.stop();audioOwned_=true;
        loading_=std::async(std::launch::async,[p=source_]{GhxEditOptions o;o.reader=ghxDesktopAdmission();return std::make_unique<GhxEditor>(p,o);});
        audioJob_=std::async(std::launch::async,[song=song_]{return app().library.reloadAudio(song);});
    }
    bool wantsMenuMusic()const override{return false;}
    bool keyReserved(int)const override{return true;}
    void update(double)override{
        auto& a=app();auto& in=a.input;
        if(audioJob_.valid()&&audioJob_.wait_for(std::chrono::seconds(0))==std::future_status::ready){
            try{
                auto p=audioJob_.get();
                if(p.ok){a.mixer.setTracks(p.inst,p.voiceP,p.voiceO);audioReady_=true;
                    if(a.autoRun.enabled)std::printf("[ghx-editor] audio ready\n");
                }
            }catch(const std::exception&){audioReady_=false;}
        }
        if(loading_.valid()){
            if(loading_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
            try{
                editor_=loading_.get();offset_=editor_->audioOffsetMs();reload();status_="Ready - original addresses remain stable";
                if(a.autoRun.enabled)std::printf("[ghx-editor] ready original=%llu first_page=%zu\n",
                    static_cast<unsigned long long>(editor_->count()),page_.records.size());
                if(!a.autoRun.editorExport.empty()){
                    auto dest=nativePath(a.autoRun.editorExport);
                    if(dest.extension()!=".ghx"&&dest.extension()!=".json")throw std::runtime_error("GHX editor export requires a .ghx or .json destination");
                    save(dest);return;
                }
            }catch(const std::exception& e){error_=e.what();if(!a.autoRun.editorExport.empty())a.quit=true;}
        }
        if(saving_.valid()){
            if(saving_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
            auto result=saving_.get();editor_=std::move(result.editor);status_=std::move(result.message);
            if(!a.autoRun.editorExport.empty()){std::printf("[ghx-editor] %s\n",status_.c_str());a.quit=true;}
            return;
        }
        if(!editor_){if(in.back())a.change(makeFreeplay());return;}
        try{
            if(dragging_){updateDrag();return;}
            if(playing_){if(in.pressed(KEY_SPACE)||in.back()){stopPlayback();status_="Playback stopped";}else updatePlayback();return;}
            if(!eventView_&&mode_==Mode::none&&!confirmExit_&&!confirmClear_&&!marquee_&&in.pressed(KEY_SPACE)){togglePlayback();return;}
            if(marquee_){updateMarquee();return;}
            if(mode_!=Mode::none){
                // Input::back also matches Backspace; text editing owns that key.
                if(in.back()&&!in.pressed(KEY_BACKSPACE)){mode_=Mode::none;return;}
                if(in.enter()){submit();return;}
                if(in.pressed(KEY_BACKSPACE)&&!field_.empty()){
                    size_t n=field_.size()-1;while(n&&((unsigned char)field_[n]&0xc0)==0x80)--n;field_.resize(n);
                }
                if((in.isDown(KEY_LEFT_CONTROL)||in.isDown(KEY_RIGHT_CONTROL))&&in.pressed(KEY_A))field_.clear();
                else for(auto c:in.typed())if(field_.size()<((1u<<20)-4))appendChar(field_,c);
                return;
            }
            // Modal confirmations survive idle frames and cannot be triggered
            // accidentally by an unrelated editing action.
            if(confirmExit_){
                if(in.back()){a.change(makeFreeplay());return;}
                if(in.enter()){confirmExit_=false;status_="Exit cancelled";}
                return;
            }
            if(confirmClear_){
                if(in.pressed(KEY_F8)){editor_->clear();confirmClear_=false;refreshEdits();status_="All pending edits discarded";}
                else if(in.back()){confirmClear_=false;status_="Clear cancelled";}
                return;
            }
            if(eventView_&&in.back()){toggleEvents();return;}
            if(in.back()){
                if(editor_->edits()){confirmExit_=true;status_="ESC again: discard edits and exit | Enter: cancel";return;}
                a.change(makeFreeplay());return;
            }
            if(in.pressed(KEY_G)){toggleEvents();return;}
            if(in.pressed(KEY_B)){field(Mode::metadataKey,"bpm");return;}
            if(eventView_){
                const bool ctrl=in.isDown(KEY_LEFT_CONTROL)||in.isDown(KEY_RIGHT_CONTROL);
                if(ctrl&&in.pressed(KEY_Z)){if(editor_->undo()){refreshEdits();status_="Edit undone";}}
                else if(ctrl&&in.pressed(KEY_Y)){if(editor_->redo()){refreshEdits();status_="Edit redone";}}
                else if(in.pressed(KEY_F2))save();
                else if(in.pressed(KEY_F12))save({},true);
                else if(in.pressed(KEY_F4)){
                    if(events_.empty())throw std::runtime_error("select an event group");
                    if(events_[eventSelected_].size()>((1u<<20)-4))throw std::runtime_error("event too large for GUI; use CLI");
                    field(Mode::eventReplace,events_[eventSelected_]);
                }else if(in.pressed(KEY_F5)){
                    if(events_.empty())throw std::runtime_error("select an event group");
                    editor_->eraseEvent(eventSelected_);refreshEdits();status_="Event deleted";
                }else if(in.pressed(KEY_F7))field(Mode::eventAppend,"["+std::to_string(begin_)+",[[\"Change Scroll Speed\",\"1\",\"0\"]]]");
                else if(in.arrowUp()&&eventSelected_)--eventSelected_;
                else if(in.arrowDown()&&eventSelected_+1<events_.size())++eventSelected_;
                else if(in.pressed(KEY_PAGE_UP))eventSelected_=eventSelected_>=12?eventSelected_-12:0;
                else if(in.pressed(KEY_PAGE_DOWN)&&!events_.empty())eventSelected_=std::min(eventSelected_+12,events_.size()-1);
                else if(in.mousePressed(MOUSE_BUTTON_LEFT)){
                    auto m=gfx::toCanvas(GetMousePosition());int i=int((m.y-174)/34);
                    if(m.y>=174&&m.x>=32&&m.x<1248&&i>=0&&i<12&&eventTop_+size_t(i)<events_.size())eventSelected_=eventTop_+size_t(i);
                }
                eventTop_=(eventSelected_/12)*12;return;
            }
            if(in.arrowUp()&&selected_)clickRow(selected_-1,false);
            if(in.arrowDown()&&selected_+1<page_.records.size())clickRow(selected_+1,false);
            if(in.arrowLeft()){begin_=std::max<int64_t>(-1000000000000LL,begin_-span_);playhead_=double(begin_);reload();}
            if(in.arrowRight()){begin_=std::min<int64_t>(1000000000000LL,begin_+span_);playhead_=double(begin_);reload();}
            const bool ctrl=in.isDown(KEY_LEFT_CONTROL)||in.isDown(KEY_RIGHT_CONTROL);
            if(piano_&&in.mousePressed(MOUSE_BUTTON_RIGHT)){
                auto m=gfx::toCanvas(GetMousePosition());
                if(inPiano(m)&&!in.mouseReleased(MOUSE_BUTTON_RIGHT)){
                    marquee_=true;marqueeStart_=marqueeEnd_=m;return;
                }
            }
            if(in.mousePressed(MOUSE_BUTTON_LEFT)){
                auto m=gfx::toCanvas(GetMousePosition());
                if(timeline_&&m.y>=155&&m.y<185&&m.x>=timeLeft_&&m.x<=timeRight_){playhead_=double(begin_)+ghxTimelineDelta(m.x-timeLeft_,timeRight_-timeLeft_,span_);status_="Playhead: "+std::to_string(int64_t(playhead_))+" ms";}
                else if(piano_){pianoClick(m,ctrl);if(dragging_)return;}
                else if(timeline_){
                    int i=int((m.y-rowTop_)/rowHeight_);
                    if(m.y>=rowTop_&&m.x>=32&&m.x<1248&&i>=0&&size_t(i)<timelineRows_.size()){
                        const auto& row=timelineRows_[size_t(i)];
                        float head=timeLeft_+float(row.left)*(timeRight_-timeLeft_);
                        float tail=timeLeft_+float(row.right)*(timeRight_-timeLeft_);
                        bool tailHit=row.tailVisible&&tail-head>18&&std::fabs(m.x-tail)<=10;
                        bool grab=!ctrl&&!in.mouseReleased(MOUSE_BUTTON_LEFT)&&
                            IsMouseButtonDown(MOUSE_BUTTON_LEFT)&&(tailHit||std::fabs(m.x-head)<=10);
                        if(grab&&highlighted(row.index))selected_=row.index;
                        else clickRow(row.index,ctrl);
                        if(grab){
                            dragIds_=selection();dragStart_=m.x;dragStartY_=m.y;
                            dragDelta_=0;dragLane_=0;dragTail_=tailHit;dragging_=true;return;
                        }
                    }
                }else{
                    int i=int((m.y-174)/34);
                    if(m.y>=174&&m.x>=32&&m.x<1248&&i>=0&&size_t(i)<page_.records.size())clickRow(size_t(i),ctrl);
                }
            }
            if(piano_&&in.pressed(KEY_LEFT_BRACKET)){firstLane_=std::max<int64_t>(-1000000000,firstLane_-8);rebuildMarks();}
            else if(piano_&&in.pressed(KEY_RIGHT_BRACKET)){firstLane_=std::min<int64_t>(1000000000,firstLane_+8);rebuildMarks();}
            else if(timeline_&&(in.wheel()>0||in.pressed(KEY_Q)))zoom(true);
            else if(timeline_&&(in.wheel()<0||in.pressed(KEY_E)))zoom(false);
            else if(ctrl&&in.pressed(KEY_A)){multi_.clear();for(size_t i=0;i<page_.records.size();++i)multi_.insert(i);if(!multi_.empty())selected_=*multi_.begin();}
            else if(ctrl&&in.pressed(KEY_Z)){bool ok=editor_->undo();if(ok)refreshEdits();status_=ok?"Edit undone":"Nothing to undo";}
            else if(ctrl&&in.pressed(KEY_Y)){bool ok=editor_->redo();if(ok)refreshEdits();status_=ok?"Edit redone":"Nothing to redo";}
            else if(in.pressed(KEY_F2))save();
                else if(in.pressed(KEY_F12))save({},true);
            else if((in.pressed(KEY_F3)||in.pressed(KEY_PAGE_DOWN))&&!page_.done)next();
            else if(in.pressed(KEY_PAGE_UP))previous();
            else if(in.pressed(KEY_F4)){if(multi_.size()!=1)throw std::runtime_error("select one record for exact JSON edit");auto n=editor_->effective(selected());field(Mode::replace,n?*n:page_.records[selected_].json);}
            else if(in.pressed(KEY_F5)){auto ids=selection();if(ids.size()==1)editor_->erase(ids.front());else editor_->eraseMany(ids);refreshEdits();status_="Deleted "+std::to_string(ids.size())+" record(s)";}
            else if(in.pressed(KEY_M))field(Mode::shift,"0");
            else if(in.pressed(KEY_L))field(Mode::lane,"0");
            else if(in.pressed(KEY_S))field(Mode::sustain,"0");
            else if(in.pressed(KEY_F6)){if(multi_.size()!=1)throw std::runtime_error("select one original record to revert");editor_->revert(selected());refreshEdits();status_="Original record restored";}
            else if(in.pressed(KEY_F7))field(Mode::appendSection,page_.records.empty()?"0":std::to_string(page_.records[selected_].section));
            else if(in.pressed(KEY_F8)){
                confirmClear_=true;status_="F8 again: discard all pending edits | Esc: cancel";
            }else if(in.pressed(KEY_F9))field(Mode::seek,std::to_string(begin_));
            else if(in.pressed(KEY_F10)){
                if(train_){train_=false;absolute_=false;}else if(absolute_)train_=true;else absolute_=true;
                status_=train_?"Compression: absolute + trained selection":absolute_?"Compression: absolute":"Compression: balanced";
            }
            else if(in.pressed(KEY_F11)){effective_=!effective_;if(!effective_){timeline_=false;piano_=false;}reload();status_=effective_?"Effective notes":"Original notes with edit overlays";}
            else if(in.pressed(KEY_P)){
                piano_=!piano_;timeline_=piano_;if(piano_)effective_=true;
                reload();status_=piano_?"Fixed raw-lane piano roll":"Record table";
                if(a.autoRun.enabled)std::printf("[ghx-editor] piano=%d marks=%zu page=%zu\n",int(piano_),pianoMarks_.size(),page_.records.size());
            }
            else if(in.pressed(KEY_TAB)){
                if(piano_){piano_=false;timeline_=false;reload();}
                else {timeline_=!timeline_;if(timeline_&&!effective_){effective_=true;reload();}}
                status_=timeline_?"Timeline: click a row, F4 exact edit, F5 delete":"Record table";
                if(a.autoRun.enabled)std::printf("[ghx-editor] timeline=%d rows=%zu page=%zu\n",int(timeline_),timelineRows_.size(),page_.records.size());
            }
        }catch(const std::exception& e){status_=e.what();}
    }
    void draw()override{
        gfx::beginCanvas();
        DrawRectangle(0,0,int(gfx::W),int(gfx::H),gfx::rgb(0x141923));
        auto text=[](std::string_view s,float x,float y,float size=20,Color c=RAYWHITE){gfx::text(FontId::Ui,s,x,y,size,c);};
        text(eventView_?"GHX - event groups":piano_?"GHX - fixed lane piano roll":timeline_?"GHX - paged timeline":"GHX - paged record editor",32,22,32);
        text(clipped(display(source_),112),32,66,18,LIGHTGRAY);
        if(!error_.empty())text(clipped(error_,120),32,124,20,ORANGE);
        if(editor_){
            text("Original records: "+std::to_string(editor_->count())+"   Pending edits: "+std::to_string(editor_->edits())+"   Undo/redo: "+std::to_string(editor_->undoSteps())+"/"+std::to_string(editor_->redoSteps()),32,99);
            text(std::string(effective_?"Effective window [":"Original window [")+std::to_string(begin_)+", "+std::to_string(begin_+span_)+") ms   Page "+std::to_string(pageNumber_)+(page_.done?" / last":""),32,132);
            if(eventView_){
                text("Embedded Psych event groups: "+std::to_string(events_.size()),32,154,16,LIGHTGRAY);
                for(size_t i=eventTop_;i<events_.size()&&i<eventTop_+12;++i){
                    float y=174+34*float(i-eventTop_);
                    DrawRectangle(32,int(y),1216,32,gfx::rgb(i==eventSelected_?0x395b83:0x242d3b));
                    text("#"+std::to_string(i),42,y+5,17);
                    text(clipped(events_[i],115),160,y+5,17);
                }
                if(events_.empty())text("No embedded events. F7 inserts a group.",42,220,20,LIGHTGRAY);
            }else if(piano_){
                text("Raw lanes "+std::to_string(firstLane_)+".."+std::to_string(firstLane_+tracks_-1),42,161,16,LIGHTGRAY);
                for(int track=0;track<tracks_;++track){
                    float y=rowTop_+trackHeight_*track;
                    DrawRectangle(32,int(y),1216,int(trackHeight_-2),gfx::rgb(track%2?0x242d3b:0x202838));
                    text("L"+std::to_string(firstLane_+track),42,y+12,18);
                }
                for(int tick=0;tick<=4;++tick){
                    float x=timeLeft_+(timeRight_-timeLeft_)*float(tick)/4;
                    DrawLine(int(x),185,int(x),int(rowTop_+tracks_*trackHeight_),gfx::rgb(0x465269));
                    text(std::to_string(begin_+span_*tick/4),x-24,161,14,LIGHTGRAY);
                }
                for(const auto& m:pianoMarks_){
                    const auto& r=page_.records[m.index];
                    Color color=r.appended?GREEN:r.replacement?SKYBLUE:RAYWHITE;
                    if(m.sustain){
                        DrawRectangle(int(m.x),int(m.y)-2,std::max(1,int(m.tail-m.x)),5,Fade(color,0.65f));
                        if(m.tailVisible&&m.tail-m.x>18)DrawRectangle(int(m.tail)-3,int(m.y)-5,6,11,color);
                    }
                    DrawCircle(int(m.x),int(m.y),5,color);
                }
                // Draw selection on top of coincident unselected notes.
                for(const auto& m:pianoMarks_)if(highlighted(m.index)){
                    DrawCircleLines(int(m.x),int(m.y),8,YELLOW);
                    if(dragging_){
                        auto x=std::clamp((dragTail_?m.tail:m.x)+double(dragDelta_)*(timeRight_-timeLeft_)/double(span_),double(timeLeft_),double(timeRight_));
                        auto y=m.y+double(dragLane_)*trackHeight_;
                        if(y>=rowTop_&&y<=rowTop_+tracks_*trackHeight_)DrawCircleLines(int(x),int(y),7,SKYBLUE);
                    }
                }
                if(marquee_){
                    int x=int(std::min(marqueeStart_.x,marqueeEnd_.x)),y=int(std::min(marqueeStart_.y,marqueeEnd_.y));
                    int width=int(std::abs(marqueeStart_.x-marqueeEnd_.x)),height=int(std::abs(marqueeStart_.y-marqueeEnd_.y));
                    DrawRectangle(x,y,width,height,Fade(SKYBLUE,0.18f));DrawRectangleLines(x,y,width,height,SKYBLUE);
                }
                text("Page "+std::to_string(page_.records.size())+" records | "+std::to_string(pianoMarks_.size())+" visible | "+std::to_string(multi_.size())+" selected"+(page_.done?" | last":" | PgDn for more"),42,548,16,LIGHTGRAY);
                if(!multi_.empty()&&selected_<page_.records.size()){
                    const auto& r=page_.records[selected_];
                    text(clipped((r.appended?"new #"+std::to_string(r.row):std::to_string(r.block)+":"+std::to_string(r.row))+" "+r.json,115),42,569,16,SKYBLUE);
                }
            }else if(timeline_){
                text("Raw lane / identity",42,161,16,LIGHTGRAY);
                for(int tick=0;tick<=4;++tick){
                    float x=timeLeft_+(timeRight_-timeLeft_)*float(tick)/4;
                    DrawLine(int(x),185,int(x),550,gfx::rgb(0x465269));
                    text(std::to_string(begin_+span_*tick/4),x-24,161,14,LIGHTGRAY);
                }
                for(size_t j=0;j<timelineRows_.size();++j){
                    const auto& v=timelineRows_[j];const auto& r=page_.records[v.index];
                    float y=rowTop_+rowHeight_*float(j);
                    DrawRectangle(32,int(y),1216,28,Fade(gfx::rgb(highlighted(v.index)?0x395b83:0x242d3b),0.7f));
                    auto id=r.appended?"new #"+std::to_string(r.row):std::to_string(r.block)+":"+std::to_string(r.row);
                    text("L"+std::to_string(v.lane)+"  "+id,42,y+5,16);
                    float x=timeLeft_+float(v.left)*(timeRight_-timeLeft_);
                    float xEnd=timeLeft_+float(v.right)*(timeRight_-timeLeft_);
                    Color color=r.appended?GREEN:r.replacement?SKYBLUE:RAYWHITE;
                    if(v.sustain){
                        DrawRectangle(int(x),int(y+12),std::max(1,int(xEnd-x)),5,Fade(color,0.65f));
                        if(v.tailVisible&&xEnd-x>18)DrawRectangle(int(xEnd)-3,int(y+9),6,11,color);
                    }
                    DrawCircle(int(x),int(y+14),6,color);
                    if(highlighted(v.index)){
                        DrawCircleLines(int(x),int(y+14),9,YELLOW);
                        if(dragging_){
                            float ghost=std::clamp((dragTail_?xEnd:x)+float(dragDelta_)*(timeRight_-timeLeft_)/float(span_),timeLeft_,timeRight_);
                            if(dragTail_)DrawRectangleLines(int(ghost)-4,int(y+8),8,12,SKYBLUE);
                            else{
                                DrawCircleLines(int(ghost),int(y+14),7,SKYBLUE);
                                if(dragLane_)text("lane "+std::string(dragLane_>0?"+":"")+std::to_string(dragLane_),170,y+5,13,SKYBLUE);
                            }
                        }
                    }
                }
                if(timelineRows_.empty())text("No drawable records on this page",42,220,20,LIGHTGRAY);
                if(timelineRows_.size()!=page_.records.size())text("Some records exceed display precision; Tab for exact table",42,555,16,ORANGE);
                else text(dragging_?std::string(dragTail_?"Sustain":"Time")+" delta: "+std::to_string(dragDelta_)+" ms | Lane delta: "+std::to_string(dragLane_)+" | Esc cancel":"Wheel/Q/E zoom | Drag head: time/lane | Drag tail: duration | M/L/S exact deltas",42,555,16,LIGHTGRAY);
            }else for(size_t i=0;i<page_.records.size();++i){
                const auto& r=page_.records[i];float y=174+34*float(i);
                DrawRectangle(32,int(y),1216,32,gfx::rgb(highlighted(i)?0x395b83:0x242d3b));
                auto id=r.appended?"new #"+std::to_string(r.row):std::to_string(r.block)+":"+std::to_string(r.row);
                text(id+"  sec "+std::to_string(r.section),42,y+5,17);
                if(r.appended)text("[new] "+clipped(r.json,85),300,y+5,17,GREEN);
                else if(r.replacement)text("[edited] "+clipped(r.json,85),300,y+5,17,SKYBLUE);
                else{
                    auto current=editor_->preview(r);
                    if(!current)text("[deleted] "+clipped(r.json,85),300,y+5,17,ORANGE);
                    else if(*current!=r.json)text("[edited] "+clipped(*current,85),300,y+5,17,SKYBLUE);
                    else text(clipped(r.json,100),300,y+5,17);
                }
            }
        }
        if(editor_&&!eventView_&&timeline_&&playhead_>=double(begin_)&&playhead_<double(begin_+span_)){
            float x=timeLeft_+float((playhead_-double(begin_))/double(span_))*(timeRight_-timeLeft_);
            DrawLine(int(x),185,int(x),542,ORANGE);
        }
        text(clipped(status_,125),32,590,19,SKYBLUE);
        text(audioReady_?(playing_?"Audio: playing | Space stop":"Audio ready | Space play | click ruler seek"):"Audio unavailable/loading",800,66,15,LIGHTGRAY);
        if(eventView_)text("G/Esc: return to notes | F4 edit group | F5 delete | F7 insert | B metadata",32,690,15,LIGHTGRAY);
        else if(piano_)text("P/Tab: exit piano | [ ] lanes | right drag: rectangle | G events | B metadata",32,690,15,LIGHTGRAY);
        else text("G: events | B: song metadata | P: piano roll",32,690,15,LIGHTGRAY);
        text("Ctrl+Z Undo   Ctrl+Y Redo   PgUp/PgDn Pages   F11 View   Tab Timeline   M Shift   Ctrl+A Select page",32,611,16,LIGHTGRAY);
        text("Arrows: window / select    F2 Save GHX    F12 JSON    F3 Next    F4 Replace    F5 Delete    F6 Revert",32,633,18);
        text(std::string("F7 Append    F8 Clear    F9 Go to time    F10 Profile: ")+(train_?"trained":absolute_?"absolute":"balanced")+"    Esc Exit",32,662,18);
        if(mode_!=Mode::none){
            DrawRectangle(80,220,1120,220,gfx::rgb(0x293449));DrawRectangleLines(80,220,1120,220,SKYBLUE);
            const char* label=mode_==Mode::replace?"Replace exact JSON":mode_==Mode::appendNote?"Append exact JSON":mode_==Mode::appendSection?"Section number (zero based)":mode_==Mode::shift?"Shift selected records (integer ms)":mode_==Mode::lane?"Raw lane delta (integer)":mode_==Mode::sustain?"Sustain delta (integer ms)":mode_==Mode::eventReplace?"Replace exact event group JSON":mode_==Mode::eventAppend?"Append exact event group JSON":mode_==Mode::metadataKey?"Song field name (notes reserved)":mode_==Mode::metadataValue?"Exact JSON value":"Window start (ms)";
            text(label,106,245,26);
            text(clipped(field_,112),106,310,20);
            text("Enter apply | Esc cancel | Ctrl+A clear | Backspace | raw UTF-8 JSON (long records: CLI)",106,388,18,LIGHTGRAY);
        }
        gfx::endCanvas();
    }
};
}
std::unique_ptr<State> makeGhxEditor(const std::string& path,const SongEntry& song){return std::make_unique<GhxEditorState>(path,song);}
}
#endif

#include "ghx_editor.hpp"
#include "ghx_editor_timeline.hpp"
#include "ghx/reader.hpp"
#include "../third_party/ghx/src/worker_pool.hpp"
#include <atomic>
#include <set>
#include <sstream>
#include <tuple>
#include "ghx/temporal.hpp"
#include "sha256.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace gh;
namespace fs=std::filesystem;
static void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
template<class F> void rejects(F f){bool rejected=false;try{f();}catch(const std::exception&){rejected=true;}check(rejected,"expected rejection");}
// Independent raw block framing comparison (tiny test fixtures only).
static std::vector<std::string> blocks(const fs::path& p){
    std::ifstream f(p,std::ios::binary);f.seekg(8);
    std::vector<std::string> result;
    for(;;){
        std::string h(52,'\0');f.read(h.data(),52);
        if(f.gcount()!=52||h.substr(0,4)!="BLK1")break;
        uint32_t stored=0;for(unsigned i=0;i<4;++i)stored|=uint32_t(static_cast<unsigned char>(h[16+i]))<<(8*i);
        check(stored>0&&stored<=(1u<<20),"test block size");
        std::string data(stored,'\0');f.read(data.data(),stored);check(bool(f),"read test block");
        result.push_back(h+data);
    }
    return result;
}
int main(int argc,char** argv){
    try{
        // Direct pool regression: bounded identities, future exceptions,
        // sequential reuse after failure, and drain-on-destruction.
        rejects([](){ghx::detail::WorkerPool invalid(0);});
        rejects([](){ghx::detail::WorkerPool invalid(5);});
        for(unsigned workers:{1u,2u,4u}){
            std::atomic<unsigned> finished{0};
            std::vector<std::future<unsigned>> tail;
            {
                ghx::detail::WorkerPool pool(workers);
                std::set<std::thread::id> identities;
                for(unsigned batch=0;batch<32;++batch){
                    std::vector<std::future<std::thread::id>> tasks;
                    for(unsigned i=0;i<workers;++i)tasks.push_back(pool.submit([](){return std::this_thread::get_id();}));
                    for(auto& task:tasks)identities.insert(task.get());
                }
                check(!identities.empty()&&identities.size()<=workers,"pool created new worker identities");
                auto bad=pool.submit([]()->unsigned{throw std::runtime_error("expected worker error");});
                rejects([&](){(void)bad.get();});
                check(pool.submit([](){return 7u;}).get()==7,"pool failed after worker exception");
                for(unsigned i=0;i<workers;++i)tail.push_back(pool.submit([&,i](){++finished;return i;}));
            }
            check(finished==workers,"pool did not join outstanding work");
            for(unsigned i=0;i<workers;++i)check(tail[i].get()==i,"pool result lost during destruction");
        }
        check(argc==2,"expected fixture directory");fs::path dir=argv[1],src=dir/"indexed.ghx",dest=dir/"edited.ghx";
        fs::remove(dest);std::string before,after;
        check(sha256File(src.string(),before),"source hash");
        // Cache keys include every raw byte, including section ordinals.
        // Equal compressed windows must still emit separate physical blocks.
        for(bool indexed:{false,true})for(bool adaptive:{false,true})for(unsigned layout:{0u,1u,2u,3u,4u}){
            std::string reference;
            for(unsigned workers:{1u,4u})for(bool enabled:{false,true}){
                ghx::WriterOptions o;o.profile=ghx::CompressionProfile::balanced;o.block_size=240;
                o.indexed=indexed;o.workers=workers;o.adaptive_blocks=adaptive;o.reuse_identical_blocks=enabled;
                if(layout){o.page_rows=2;o.compact_blocks=true;}
                if(layout>=2)o.section_rows=1;
                if(layout>=3)o.directory_groups=16;
                if(layout==4){
                    ghx::ModelBank bank{};for(auto& row:bank)row.fill(16);
                    o.models=std::make_shared<const ghx::ModelBank>(bank);
                }
                std::ostringstream stream(std::ios::binary|std::ios::out);
                ghx::Writer writer(stream,o);
                const std::string sec="{\"sectionNotes\":[]}";
                if(o.section_rows){writer.append_section(0,sec);writer.append_section(1,sec);}
                for(unsigned i=0;i<112;++i)writer.append(i<64?0:1,i<80?"[0,1,0]":"[0,2,0]");
                check(writer.finish(o.section_rows?"{\"song\":{\"notes\":[]}}":"{\"song\":{\"notes\":[{\"sectionNotes\":[]},{\"sectionNotes\":[]}]}}")==112,
                      "window cache count");
                const auto stats=writer.window_cache_stats();
                check(stats.hits==(enabled?4:0)&&stats.misses==(enabled?3:7),"exact window cache statistics");
                const auto bytes=stream.str();
                if(reference.empty())reference=bytes;
                check(bytes==reference,"window cache changed archive bytes or worker order");
                auto path=dir/"window-cache.ghx";
                {std::ofstream out(path,std::ios::binary);out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));}
                ghx::Reader rd(path);uint64_t seen=0;
                check(rd.visit_all([&](const ghx::NoteRecord& r){
                    check(r.section==(seen<64?0:1)&&r.json==(seen<80?"[0,1,0]":"[0,2,0]"),"window cache changed record");
                    ++seen;
                })==112&&seen==112,"window cache independent decode");
                if(indexed){ghx::TemporalReader temporal(path);check(temporal.fully_verified()&&temporal.query("-1","1")==112,"window cache indexed count");}
            }
        }
        // Exact decoded window cache: every physical checksum remains mandatory.
        for(unsigned layout:{0u,1u,2u,3u}){
            ghx::WriterOptions o;o.indexed=true;o.block_size=240;o.profile=ghx::CompressionProfile::balanced;
            if(layout){o.page_rows=2;o.compact_blocks=true;}
            if(layout>=2){o.section_rows=1;o.directory_groups=16;}
            if(layout==3){ghx::ModelBank bank{};for(auto& row:bank)row.fill(16);o.models=std::make_shared<const ghx::ModelBank>(bank);}
            auto path=dir/"decoded-window.ghx";
            {
                std::ofstream out(path,std::ios::binary);ghx::Writer writer(out,o);
                if(o.section_rows){writer.append_section(0,"{\"sectionNotes\":[]}");writer.append_section(1,"{\"sectionNotes\":[]}");}
                for(unsigned i=0;i<112;++i)writer.append(i<64?0:1,i<80?"[0,1,0]":"[0,2,0]");
                writer.finish(o.section_rows?"{\"song\":{\"notes\":[]}}":"{\"song\":{\"notes\":[{\"sectionNotes\":[]},{\"sectionNotes\":[]}]}}");
            }
            for(bool enabled:{false,true}){
                ghx::Reader rd(path,enabled);uint64_t seen=0;
                check(rd.visit_all([&](const ghx::NoteRecord& r){
                    check(r.section==(seen<64?0:1)&&r.json==(seen<80?"[0,1,0]":"[0,2,0]"),"decoded cache record mismatch");++seen;
                })==112&&seen==112,"decoded cache count");
                auto stats=rd.decoded_window_stats();
                check(stats.hits==(enabled?4:0)&&stats.misses==(enabled?3:7),"decoded cache exact key");
                check(rd.read_verified_block(0).raw_records()==rd.read_verified_raw_block(1),"decoded snapshot equivalence");
                ghx::StreamingOptions opts;opts.reuse_decoded_blocks=enabled;
                ghx::TemporalReader temporal(path,opts);
                check(temporal.fully_verified()&&temporal.notes()==112&&temporal.query("-1","1")==112,"decoded temporal cache");
            }
            ghx::Reader reentrant(path);
            uint64_t seen=0;
            check(reentrant.visit_block(0,[&](const ghx::NoteRecord& n){
                if(!seen)check(reentrant.visit_block(6)==16,"nested decode count");
                check(n.section==0&&n.json=="[0,1,0]","callback lifetime");++seen;
            })==16&&seen==16,"outer decode count");
            // Corrupt only the checksum in the second identical frame.
            // In compact layouts: codec, row varint, 240-byte raw varint.
            auto bad=dir/"decoded-window-corrupt.ghx";fs::copy_file(path,bad,fs::copy_options::overwrite_existing);
            uint64_t second=0;
            if(!layout){
                std::ifstream in(path,std::ios::binary);in.seekg(24);
                unsigned size=0;for(unsigned i=0;i<4;++i)size|=unsigned(static_cast<unsigned char>(in.get()))<<(8*i);
                second=8+52+size;
            }else{
                // Read the first page's canonical offset list via the
                // verified first block's exact compressed extent.
                auto first=reentrant.read_verified_block(0);
                // Compact block header is 4 bytes + checksum, then payload.
                // Find the second physical frame using the first two identical
                // framed bytes; the unique matching prefix begins at byte 8.
                std::ifstream in(path,std::ios::binary);
                std::string bytes((std::istreambuf_iterator<char>(in)),{});
                second=bytes.find(bytes.substr(8,36),44);
                check(second!=std::string::npos,"second repeated frame offset");
            }
            {
                std::fstream f(bad,std::ios::in|std::ios::out|std::ios::binary);
                auto offset=second+(layout?4:20);f.seekg(static_cast<std::streamoff>(offset));int ch=f.get();
                check(ch!=EOF,"bad frame checksum position");f.seekp(static_cast<std::streamoff>(offset));f.put(char(ch^1));
            }
            ghx::Reader corrupted(bad);check(corrupted.visit_block(0)==16,"valid first repeated frame");
            rejects([&]{corrupted.visit_block(1);});rejects([&]{corrupted.visit_all();});
        }
        // Ordered parallel validation must preserve physical identity and callbacks.
        for(auto name:{"plain.ghx","indexed.ghx","rev3.ghx","rev4.ghx","rev5-entropy.ghx","rev6.ghx","rev7.ghx","rev8-base6-g16.ghx"}){
            auto path=dir/name;ghx::Reader serial(path);
            using Record=std::tuple<size_t,uint64_t,size_t,uint32_t,std::string>;
            std::vector<Record> expected,actual;
            auto gather=[&](auto& rows){return [&rows](size_t block,uint64_t row,size_t offset,const ghx::NoteRecord& note){
                rows.emplace_back(block,row,offset,note.section,std::string(note.json));
            };};
            auto n=serial.visit_all_addressed(gather(expected));
            for(unsigned workers:{1u,2u,4u}){
                actual.clear();ghx::Reader parallel(path);
                check(parallel.visit_all_addressed_parallel(gather(actual),n,workers,workers==2?16u<<20:64u<<20)==n&&actual==expected,"parallel ordered records");
                if(serial.revision()>=3){
                    ghx::StreamingOptions opts;opts.validation_workers=workers;
                    actual.clear();ghx::TemporalReader temporal(path,opts,{},gather(actual));
                    check(temporal.fully_verified()&&actual==expected,"parallel temporal admission");
                }
            }
            rejects([&]{serial.visit_all_addressed_parallel({},n,0,64u<<20);});
            rejects([&]{serial.visit_all_addressed_parallel({},n,4,15u<<20);});
            if(n)rejects([&]{serial.visit_all_addressed_parallel({},n-1,4,64u<<20);});
        }
        for(auto name:{"rev3-wrong-bounds.ghx","rev7-corrupt-unused.ghx","rev8-many-corrupt.ghx"})
            rejects([&]{ghx::Reader rd(dir/name);rd.visit_all_addressed_parallel({},10000000,4,64u<<20);});
        // Cache materialization uses the original verified byte buffer,
        // not reconstructed record strings. Compare every supported layout.
        for(auto name:{"plain.ghx","indexed.ghx","rev3.ghx","rev4.ghx","rev5-entropy.ghx"}){
            ghx::Reader rd(dir/name);
            for(size_t i=0;i<rd.blocks();++i){
                auto snapshot=rd.read_verified_block(i);
                auto raw=rd.read_verified_raw_block(i);
                check(raw==snapshot.raw_records(),"raw block cache bytes");
                rejects([&]{rd.read_verified_raw_block(i,0);});
            }
            rejects([&]{rd.read_verified_raw_block(rd.blocks());});
        }
        {ghx::Reader wrong(dir/"rev3-wrong-bounds.ghx");rejects([&]{wrong.read_verified_raw_block(0);});}
        // Section metadata pages, including unused sections, are checked
        // independently of note blocks. Root song.notes stays empty.
        for(auto name:{"rev6.ghx","rev7.ghx"}){
            auto file=dir/name;ghx::Reader rd(file);
            check(rd.revision()>=6&&rd.sections()==3&&rd.section_pages()==3&&rd.section_page_rows()==1,"section directory");
            check(rd.section_has_notes(2)&&rd.section_page_json(1)=="[{\"sectionNotes\":[],\"mustHitSection\":false}]","section page contents");
            check(rd.visit_all()==384,"section-paged note count");
            ghx::TemporalReader temporal(file);check(temporal.fully_verified()&&temporal.query("-1","1")==384,"section-paged temporal query");
            rejects([&]{rd.section_page_json(3);});rejects([&]{rd.section_has_notes(3);});
            GhxEditor editor(file);check(editor.sourceSections()==3&&editor.sourceSectionPageRows()==1,"editor section pages");
            editor.reset("-1","1");check(editor.next(1).records.size()==1,"editor section paged query");
            check(editor.sourceSectionPage(1)==rd.section_page_json(1),"editor section page");
        }
        {ghx::Reader corrupt(dir/"rev7-corrupt-unused.ghx");
         check(corrupt.visit_block(0)==128,"unused section should not block local access");
         rejects([&]{corrupt.visit_all();});
         rejects([&]{ghx::TemporalReader invalid(dir/"rev7-corrupt-unused.ghx");});}
        GhxEditor e(src);check(e.count()==5,"original count");
        e.reset("99","101");auto firstCursor=e.cursor();
        auto page=e.next(1);check(page.records.size()==1&&!page.done,"page one");
        auto a=page.records[0];auto secondCursor=e.cursor();page=e.next(1);auto b=page.records.at(0);
        e.resume(firstCursor);auto again=e.next(1);
        check(again.records.size()==1&&again.records[0].block==a.block&&again.records[0].row==a.row&&again.records[0].json==a.json,"resume first exact address");
        e.resume(secondCursor);again=e.next(1);
        check(again.records.size()==1&&again.records[0].block==b.block&&again.records[0].row==b.row&&again.records[0].json==b.json,"resume duplicate exact address");
        check(a.json==b.json&&(a.block!=b.block||a.row!=b.row),"duplicate identity");
        GhxEditAddress x{a.block,a.row},y{b.block,b.row};
        e.erase(x);check(!e.effective(x)&&e.effective(y)==b.json&&!e.preview(a)&&e.preview(b)==b.json,"independent duplicates");
        e.replace(y,"[100.000000000000000000001,0,0,\"type\",{\"extra\":1e-40}]");
        e.revert(y);check(e.effective(y)==b.json,"revert");
        e.replace(y,"[100.000000000000000000001,0,0,\"type\",{\"extra\":1e-40}]");
        e.append(0,"[250,1,0]");e.append(1,"[300,2,0]");e.append(1,"[300,2,0]");
        rejects([&]{e.append(99,"[1,0,0]");});rejects([&]{e.replace(y,"[1,0]");});
        rejects([&]{e.erase({SIZE_MAX,UINT64_MAX});});check(e.edits()==5,"edit count");
        // Undo/redo restores exact addresses, including duplicate appended records.
        check(e.undo()&&e.edits()==4&&e.redo()&&e.edits()==5,"append history");
        GhxEditor history(src);
        check(!history.undo()&&!history.redo(),"empty history");
        history.erase(x);history.replace(x,"[101,0,0]");
        check(history.undo()&&!history.effective(x),"undo replacement to deletion");
        check(history.undo()&&history.effective(x)==a.json&&history.effective(y)==b.json,"undo deletion");
        check(history.redo()&&!history.effective(x),"redo deletion");
        rejects([&]{history.replace(y,"[1,0]");});
        check(history.redoSteps()==1&&history.redo()&&history.effective(x)=="[101,0,0]","failed edit keeps redo");
        history.revert(x);check(history.effective(x)==a.json&&history.undo(),"undo revert");
        check(history.effective(x)=="[101,0,0]"&&history.redoSteps()==1,"revert history");
        history.append(0,"[250,1,0]");check(!history.redo()&&history.redoSteps()==0,"divergent edit discards redo");
        history.append(0,"[250,1,0]");
        check(history.undo()&&history.redo(),"identical appended record history");
        auto historyOut=dir/"edit-history.ghx";fs::remove(historyOut);
        check(history.save(historyOut).written==7,"history save count");
        history.clear();check(!history.undo()&&!history.redo()&&history.edits()==0&&history.editBytes()==0,"clear history barrier");
        GhxEditOptions tiny;tiny.historySteps=1;GhxEditor boundedHistory(src,tiny);
        boundedHistory.erase(x);boundedHistory.erase(y);
        check(boundedHistory.undoSteps()==1&&boundedHistory.undo()&&!boundedHistory.undo()&&!boundedHistory.effective(x)&&boundedHistory.effective(y)==b.json,"history step eviction");
        GhxEditOptions noHistory;noHistory.historyBytes=1;GhxEditor untracked(src,noHistory);
        untracked.erase(x);check(untracked.edits()==1&&!untracked.undo(),"history byte budget");
        GhxEditor view(src);
        view.resetEffective("99","101");auto stale=view.effectiveCursor();
        view.replace(x,"[500,0,0]");rejects([&]{view.resumeEffective(stale);});
        rejects([&]{view.nextEffective(1);});
        view.replace({1,0},"[100.000000000000000000001,2,0]");
        view.append(1,"[90,1,11]");view.append(1,"[90,1,11]");
        view.append(1,"[90,1,9]"); // endpoint equals lower bound: excluded
        view.resetEffective("99","101");auto initial=view.effectiveCursor();
        std::vector<GhxPageRecord> visible;
        for(;;){auto pg=view.nextEffective(1);check(pg.records.size()<=1,"effective row budget");
            for(auto& n:pg.records)visible.push_back(n);if(pg.done)break;}
        check(visible.size()==4&&visible[0].row==b.row&&!visible[0].replacement,"unchanged duplicate");
        check(visible[1].replacement&&visible[1].block==1&&visible[1].section==2,"moved-in original address");
        check(visible[2].appended&&visible[3].appended&&visible[2].row!=visible[3].row,"duplicate appends");
        view.resumeEffective(initial);check(view.nextEffective(1).records.at(0).json==b.json,"effective cursor rewind");
        view.resetEffective("100.000000000000000000001","100.000000000000000000002",false);
        auto exact=view.nextEffective(8);check(exact.records.size()==1&&exact.records[0].replacement&&exact.done,"exact decimal start query");
        view.resetEffective("100","100");check(view.nextEffective().records.empty(),"empty interval");
        view.erase(y);view.resetEffective("99","101",false);
        auto only=view.nextEffective();check(only.records.size()==1&&only.records[0].replacement,"deleted duplicate hidden");
        auto beforeUndo=view.effectiveCursor();check(view.undo(),"undo deletion");
        rejects([&]{view.resumeEffective(beforeUndo);});
        view.resetEffective("99","101",false);check(view.nextEffective().records.size()==1,"undo restores original phase");
        check(view.nextEffective().records.size()==1,"overlay phase after undo");
        GhxPage visual;
        visual.records={{0,0,0,"[100,2,0]"},{0,1,0,"[100,2,0]"},
                        {0,2,0,"[90,1,30]"},{0,3,0,"[150,0,100]"},
                        {0,4,0,"[125,999999999999999999999999,0]"}};
        auto layout=ghxTimelineRows(visual,100,200);
        check(layout.size()==4&&layout[0].index==3&&layout[0].left==0.5&&layout[0].right==1,"timeline clipped sustain");
        check(layout[1].index==2&&layout[1].left==0&&layout[1].right==0.2,"timeline crossing sustain");
        check(layout[2].index==0&&layout[3].index==1&&layout[2].left==layout[3].left,"timeline duplicate rows");
        check(ghxTimelineRows(visual,100,100).empty(),"invalid visual window");
        check(ghxTimelineDelta(239,956,1000)==250&&ghxTimelineDelta(-239,956,1000)==-250,"signed drag delta");
        check(ghxTimelineDelta(10000,956,1000)==1000&&ghxTimelineDelta(1,0,1000)==0,"bounded drag delta");
        check(ghxTimelineLaneDelta(30,30)==1&&ghxTimelineLaneDelta(-61,30)==-2&&ghxTimelineLaneDelta(999,30)==12,"lane drag delta");
        check(ghxTimelineZoom(1000,true)==500&&ghxTimelineZoom(1000,false)==2000&&ghxTimelineZoom(125,true)==125&&ghxTimelineZoom(64000,false)==64000,"zoom bounds");
        check(!layout[0].tailVisible&&layout[1].tailVisible,"clipped sustain tail handle");
        auto marks=ghxPianoMarks(layout,0,8,270,956,190,44);
        check(marks.size()==4&&marks[2].index==0&&marks[3].index==1&&marks[2].y==marks[3].y&&marks[2].x==marks[3].x,"fixed lane duplicates");
        auto hits=ghxPianoHits(marks,marks[2].x,marks[2].y);
        check(hits==std::vector<size_t>({0,1}),"every coincident identity hittable");
        auto rect=ghxPianoRectangle(marks,280,303,260,290);
        check(rect==std::vector<size_t>({0,1}),"reversed rectangle includes duplicates");
        check(ghxPianoMarks(layout,2,1,270,956,190,44).size()==2,"lane viewport");
        check(ghxPianoMarks(layout,INT64_MIN,8,270,956,190,44).empty(),"lane range overflow safe");
        GhxPage denseVisual;
        for(size_t i=0;i<2048;++i)denseVisual.records.push_back({0,i,0,"[100,0,0]"});
        auto denseMarks=ghxPianoMarks(ghxTimelineRows(denseVisual,0,1000),0,8,270,956,190,44);
        check(denseMarks.size()==2048&&ghxPianoHits(denseMarks,denseMarks[0].x,denseMarks[0].y).size()==2048,"dense exact identities");
        GhxEditor inserted(src);
        auto ia=inserted.append(2,"[600,1,0]");
        auto ib=inserted.append(0,"[600,1,0]");
        auto ic=inserted.append(2,"[600,1,0]");
        check(ia.appended()&&ib.appended()&&ic.appended()&&ia.row<ib.row&&ib.row<ic.row,"monotonic inserted identities");
        inserted.replace(ic,"[610.000000000000000001,1,0]");
        inserted.erase(ia);
        check(!inserted.effective(ia)&&inserted.effective(ib)=="[600,1,0]"&&inserted.effective(ic)=="[610.000000000000000001,1,0]","independent inserted records");
        check(inserted.undo()&&inserted.effective(ia)=="[600,1,0]","undo insertion deletion");
        check(inserted.undo()&&inserted.effective(ic)=="[600,1,0]","undo insertion replacement");
        check(inserted.redo()&&inserted.redo()&&!inserted.effective(ia),"redo insertion edits");
        rejects([&]{inserted.replace(ia,"[1,0,0]");});rejects([&]{inserted.revert(ib);});
        inserted.resetEffective("609","611");auto moved=inserted.nextEffective();
        check(moved.records.size()==1&&moved.records[0].appended&&moved.records[0].row==ic.row,"stable moved insertion identity");
        inserted.resetEffective("599","601");auto unchangedInsert=inserted.nextEffective();
        check(unchangedInsert.records.size()==1&&unchangedInsert.records[0].row==ib.row,"stable duplicate identity");
        check(inserted.undo(),"restore deleted insertion");
        auto id=inserted.append(2,"[620,1,0]");check(id.row>ic.row&&!inserted.redo(),"divergent insertion history");
        check(inserted.undo()&&!inserted.effective(id)&&inserted.redo()&&inserted.effective(id)=="[620,1,0]","redo same insertion identity");
        auto insertOut=dir/"edit-inserted.ghx";fs::remove(insertOut);
        auto ir=inserted.save(insertOut,{},true);check(ir.added==4&&ir.written==9,"inserted edit save count");
        ghx::Reader insertReader(insertOut);std::vector<std::pair<uint32_t,std::string>> insertNotes;
        insertReader.visit_all([&](auto n){insertNotes.emplace_back(n.section,n.json);});
        check(insertNotes[3]==std::make_pair(uint32_t(0),std::string("[600,1,0]"))&&
              insertNotes[6].second=="[600,1,0]"&&insertNotes[7].second=="[610.000000000000000001,1,0]"&&
              insertNotes[8].second=="[620,1,0]","insertions saved in section and creation order");
        inserted.clear();auto fresh=inserted.append(0,"[1,0,0]");check(fresh.row>id.row&&!inserted.effective(ib),"clear cannot recycle identities");
        GhxEditOptions insertLimit;insertLimit.maxEdits=1;insertLimit.editBytes=150;
        GhxEditor smallInsert(src,insertLimit);auto si=smallInsert.append(0,"[1,0,0]");
        check(smallInsert.undo(),"undo tiny insert");
        rejects([&]{smallInsert.append(0,"[1,0,0,\"abcdefghijklmnopqrstuvwxyz\"]");});
        check(smallInsert.redo()&&smallInsert.effective(si)=="[1,0,0]","failed insert preserves redo and ID");
        rejects([&]{smallInsert.replace(si,"[1,0,0,\"abcdefghijklmnopqrstuvwxyz\"]");});
        check(smallInsert.effective(si)=="[1,0,0]","failed replacement leaves inserted record intact");
        GhxEditor batch(src);
        auto bi=batch.append(1,"[100.000000000000000000001,3,7,\"X\",{\"keep\":1e-40}]");
        auto beforeBatch=batch.undoSteps();
        batch.shiftMany({x,y,bi,x},25);
        check(batch.undoSteps()==beforeBatch+1,"batch single undo");
        check(batch.effective(x)=="[125e0,0,0]"&&batch.effective(y)==batch.effective(x),"shift duplicate identity");
        check(batch.effective(bi)=="[125000000000000000000001e-21,3,7,\"X\",{\"keep\":1e-40}]","exact decimal shift preserves suffix");
        check(batch.undo()&&batch.effective(x)==a.json&&batch.effective(bi)=="[100.000000000000000000001,3,7,\"X\",{\"keep\":1e-40}]","atomic batch undo");
        check(batch.redo(),"batch redo");
        batch.shiftMany({x,y,bi},-125);
        check(batch.effective(x)=="[0,0,0]"&&batch.effective(bi)=="[1e-21,3,7,\"X\",{\"keep\":1e-40}]","exact signed shift");
        batch.eraseMany({x,bi,x});check(!batch.effective(x)&&!batch.effective(bi)&&batch.effective(y)=="[0,0,0]","mixed batch erase");
        check(batch.undo()&&batch.effective(x)=="[0,0,0]"&&batch.effective(bi).has_value(),"mixed batch undo");
        auto pendingRedo=batch.redoSteps();
        rejects([&]{batch.eraseMany({y,{SIZE_MAX,UINT64_MAX}});});
        check(batch.effective(y)=="[0,0,0]"&&batch.redoSteps()==pendingRedo,"invalid batch atomic");
        GhxEditOptions batchLimit;batchLimit.maxEdits=1;
        GhxEditor smallBatch(src,batchLimit);
        smallBatch.resetEffective("99","101");auto batchCursor=smallBatch.effectiveCursor();
        rejects([&]{smallBatch.shiftMany({x,y},1);});
        check(smallBatch.edits()==0&&smallBatch.undoSteps()==0,"budget failure atomic");
        smallBatch.resumeEffective(batchCursor);check(smallBatch.nextEffective().records.size()==2,"failed batch retains cursor");
        GhxEditor transform(src);
        auto ti=transform.append(1,"[ 100.000000000000000000001 , 2 , 7.000000000000000000001 , \"X\",{\"keep\":1e-40}]");
        auto ts=transform.undoSteps();
        transform.transformMany({x,ti},25,1,3);
        check(transform.undoSteps()==ts+1,"combined transform is one action");
        check(transform.effective(x)=="[125e0,1,3e0]","combined original transform");
        check(transform.effective(ti)=="[ 125000000000000000000001e-21 , 3 , 10000000000000000000001e-21 , \"X\",{\"keep\":1e-40}]","combined exact fields and spacing");
        auto keep=transform.effective(ti);
        rejects([&]{transform.transformMany({ti,x},0,-2,0);});
        check(transform.effective(ti)==keep&&transform.effective(x)=="[125e0,1,3e0]","negative lane atomic rejection");
        rejects([&]{transform.transformMany({ti,x},0,0,-4);});
        check(transform.effective(ti)==keep,"negative sustain atomic rejection");
        check(transform.undo()&&transform.effective(x)==a.json,"combined undo");
        check(transform.redo()&&transform.effective(ti)==keep,"combined redo");
        transform.transformMany({x},0,0,-3);
        check(transform.effective(x)=="[125e0,1,0]","exact sustain zero");
        auto hugeLane=transform.append(1,"[0,9223372036854775807,0]");
        rejects([&]{transform.transformMany({hugeLane},0,1,0);});
        check(transform.effective(hugeLane)=="[0,9223372036854775807,0]","lane overflow unchanged");
        GhxEditor meta(src);
        auto oldNotes=meta.songField("notes");
        meta.setSongField("customPrecision","{\"x\":0.000000000000000000001}");
        meta.setSongField("offset","12.5");
        check(meta.audioOffsetMs()==12.5,"edited audio offset");
        const std::string event="[100.000000000000000000001,[[\"Unknown event\",\"a\",\"b\",{\"x\":1e-40}]]]";
        meta.appendEvent(event);meta.appendEvent(event);
        check(meta.events()==std::vector<std::string>({event,event}),"duplicate events preserved");
        meta.replaceEvent(1,"[200,[[\"Change Scroll Speed\",\"1\",\"0\"]]]");
        meta.eraseEvent(0);
        check(meta.events().size()==1&&meta.events()[0].find("200")==1,"exact event delete");
        check(meta.undo()&&meta.events()[0]==event,"event undo");
        check(meta.redo()&&meta.events().size()==1,"event redo");
        auto oldMeta=meta.songField("events");auto undoCount=meta.undoSteps();
        rejects([&]{meta.setSongField("notes","[]");});
        rejects([&]{meta.setSongField("events","[1]");});
        rejects([&]{meta.setSongField("customPrecision","{\"x\":1,\"x\":2}");});
        rejects([&]{meta.eraseEvent(99);});
        check(meta.songField("notes")==oldNotes&&meta.songField("events")==oldMeta&&meta.undoSteps()==undoCount,"rejected metadata atomic");
        auto metaOut=dir/"edit-metadata.ghx";fs::remove(metaOut);
        auto mr=meta.save(metaOut,{},true);check(mr.reusedRecords==5&&mr.written==5,"metadata-only block reuse");
        check(blocks(metaOut)==blocks(src),"metadata-only compressed bytes");
        GhxEditor reopened(metaOut);
        check(reopened.songField("events")==oldMeta&&reopened.songField("customPrecision")==meta.songField("customPrecision")&&reopened.songField("notes")==oldNotes,"metadata exact round trip");
        meta.clear();check(!meta.songField("customPrecision")&&!meta.songField("events")&&meta.edits()==0&&meta.editBytes()==0,"metadata clear");
        GhxEditOptions metaLimit;metaLimit.historyBytes=1;GhxEditor boundedMeta(src,metaLimit);
        rejects([&]{boundedMeta.setSongField("offset","5");});check(!boundedMeta.songField("offset"),"metadata history budget");
        GhxEditor conversion(src);
        conversion.erase(x);conversion.append(1,"  [ 300.000000000000000001 ,2,0,\"X\",{\"keep\":1e-40}]  ");
        conversion.setSongField("precision","1.000000000000000000001");
        auto jsonOut=dir/"edit-roundtrip.json",ghxOut=dir/"edit-roundtrip.ghx";fs::remove(jsonOut);fs::remove(ghxOut);
        auto jr=conversion.exportJson(jsonOut);check(jr.written==5&&jr.removed==1&&jr.added==1,"JSON edit export count");
        ghx::WriterOptions imported;imported.indexed=true;imported.max_notes=100;
        check(ghx::pack_json(jsonOut,ghxOut,imported)==5,"streaming JSON import count");
        GhxEditor roundtrip(ghxOut);check(roundtrip.songField("precision")==conversion.songField("precision"),"JSON metadata precision");
        roundtrip.reset("299","301");auto jp=roundtrip.next();
        check(jp.records.size()==1&&jp.records[0].json=="[ 300.000000000000000001 ,2,0,\"X\",{\"keep\":1e-40}]","JSON exact record round trip");
        rejects([&]{conversion.exportJson(jsonOut);});rejects([&]{ghx::pack_json(jsonOut,ghxOut,imported);});
        auto malformed=dir/"invalid-import.json",badOut=dir/"invalid-import.ghx";fs::remove(badOut);
        {std::ofstream bad(malformed);bad<<"{\"song\":{\"notes\":[{\"sectionNotes\":[[1,0,0],[2,0]]}]}}";}
        rejects([&]{ghx::pack_json(malformed,badOut,imported);});check(!fs::exists(badOut),"invalid import not published");
        // Full admission visitor must see exactly the physical record stream
        // for every supported directory layout, never a trusted shortcut.
        for(const auto* name:{"plain.ghx","indexed.ghx","rev3.ghx","rev3-unindexed.ghx"}){
            auto path=dir/name;std::vector<std::pair<uint32_t,std::string>> expectedRecords,admitted;
            ghx::Reader direct(path);
            direct.visit_all([&](const ghx::NoteRecord& n){expectedRecords.emplace_back(n.section,n.json);});
            ghx::TemporalReader verified(path,{},[&](const ghx::NoteRecord& n){admitted.emplace_back(n.section,n.json);});
            check(verified.fully_verified()&&admitted==expectedRecords&&verified.manifest_json()==direct.manifest_json(),"fused admission exact records");
            auto trust=ghx::StreamingOptions{};trust.trust_embedded_index=true;
            rejects([&]{ghx::TemporalReader invalid(path,trust,[](const ghx::NoteRecord&){});});
        }
        for(const auto* name:{"rev4.ghx","rev5.ghx","rev5-trained.ghx"}){
            auto path=dir/name;ghx::Reader direct(path);
            auto count=direct.visit_all();check(count==(std::string(name)=="rev5-trained.ghx"?3:5),"compact archive record count");
            GhxEditor editor(path);editor.reset("0","1000");
            check(editor.next().records.size()==count,"compact archive query");
            auto dest=dir/(std::string(name)+".copy.ghx");fs::remove(dest);
            ghx::WriterOptions options;options.indexed=true;options.page_rows=2;
            auto report=editor.save(dest,options,true);ghx::Reader copy(dest);
            check(copy.revision()==3&&copy.visit_all()==count&&report.written==count,"compact archive save");
            check(report.reusedBlocks==(std::string(name)=="rev5-trained.ghx"?0:5),"trained payload must be rewritten");
        }
        rejects([&]{GhxEditor invalid(dir/"rev5-bad-bank.ghx");});
        {ghx::Reader trained(dir/"rev5-entropy.ghx");
         size_t seen=0;trained.visit_all([&](const ghx::NoteRecord& n){
             check(n.section==0&&n.json=="[0,0,0]","trained rANS exact record");++seen;
         });
         check(seen==384&&trained.revision()==5,"trained entropy count");
         auto block=trained.read_verified_block(0);
         check(!block.reusable()&&block.notes()==128,"trained block portability");
         rejects([&]{ghx::Reader invalid(dir/"rev5-wrong-model.ghx");invalid.visit_all();});
         GhxEditor editor(dir/"rev5-entropy.ghx");
         auto dest=dir/"entropy-reframed.ghx";fs::remove(dest);
         ghx::WriterOptions options;options.indexed=true;options.page_rows=2;options.compact_blocks=true;
         auto report=editor.save(dest,options,true);
         check(report.written==384&&report.reusedBlocks==0,"trained entropy conversion");
         ghx::Reader copy(dest);check(copy.revision()==4&&copy.visit_all()==384,"trained entropy destination");}
        // Two-pass native trained import, forced revision 5 and whole
        // archive size selection (including model-bank overhead).
        {GhxEditor source(dir/"rev5-entropy.ghx");
         auto json=dir/"training-input.json";fs::remove(json);source.exportJson(json);
         auto base=dir/"training-base.ghx",best=dir/"training-best.ghx",forced=dir/"training-forced.ghx";
         fs::remove(base);fs::remove(best);fs::remove(forced);
         ghx::WriterOptions o;o.indexed=true;o.page_rows=2;o.compact_blocks=true;o.block_size=1920;
         check(ghx::pack_json(json,base,o)==384,"training baseline");
         check(ghx::pack_json(json,best,o,64u<<20,32u<<20,true)==384,"training selected");
         check(ghx::pack_json(json,forced,o,64u<<20,32u<<20,true,true)==384,"training forced");
         check(fs::file_size(best)<=fs::file_size(base),"trained whole-file regression");
         ghx::Reader rd(forced);check(rd.revision()==5&&rd.visit_all()==384,"native trained archive");
         GhxEditor reopened(forced);reopened.reset("0","1000");
         check(reopened.next().records.size()==384,"trained import temporal query");}
        // Native section-paged import with empty/unused sections and
        // exact numeric metadata tokens; both trained and plain output.
        {auto json=dir/"section-import.json";{
            std::ofstream out(json,std::ios::binary);
            out<<R"({"song":{"song":"paged","bpm":120,"notes":[{"sectionNotes":[[0,0,0],[0,0,0]],"mustHitSection":true,"x":1.00000000000000000000001},{"mustHitSection":false},{"sectionNotes":[],"changeBPM":true,"bpm":180},{"sectionNotes":[[500,4,0]],"custom":{"x":[1,2]}}]}})";
         }
         auto base=dir/"section-import6.ghx",best=dir/"section-import-best.ghx",trained=dir/"section-import7.ghx";
         fs::remove(base);fs::remove(best);fs::remove(trained);
         ghx::WriterOptions o;o.indexed=true;o.page_rows=2;o.compact_blocks=true;o.section_rows=2;o.block_size=32;
         check(ghx::pack_json(json,base,o)==3,"section import count");
         check(ghx::pack_json(json,best,o,64u<<20,32u<<20,true)==3,"section trained selection");
         check(ghx::pack_json(json,trained,o,64u<<20,32u<<20,true,true)==3,"section trained forced");
         check(fs::file_size(best)<=fs::file_size(base),"section trained size regression");
         for(const auto& file:{base,best,trained}){
             ghx::Reader rd(file);
             check(rd.sections()==4&&rd.section_pages()==2&&rd.section_page_rows()==2,"section import layout");
             check(rd.section_page_json(0)==R"([{"sectionNotes":[],"mustHitSection":true,"x":1.00000000000000000000001},{"mustHitSection":false}])","section import exact tokens");
             check(!rd.section_has_notes(1)&&rd.section_has_notes(2),"missing/empty note arrays");
             check(rd.visit_all()==3,"section import verified count");
             ghx::TemporalReader temporal(file);check(temporal.query("0","501")==3,"section import temporal query");
         }
         ghx::Reader a(base),b(trained);check(a.revision()==6&&b.revision()==7,"native section revisions");
         for(const auto& input:{base,trained}){
             GhxEditor editor(input);
             editor.replace({0,0},"[0.00000000000000000001,0,0]");
             editor.erase({0,1});
             rejects([&]{editor.append(1,"[1,0,0]");});
             editor.append(2,"[200,1,25]");
             editor.setSongField("song","\"edited paged\"");
             auto out=dir/(input.filename().string()+".edited.ghx");fs::remove(out);
             auto report=editor.save(out,{},true,true,true);
             check(report.revision==7&&report.written==3&&report.replaced==1&&report.removed==1&&report.added==1,"section paged edit report");
             ghx::Reader saved(out);
             check(saved.sections()==4&&saved.section_page_rows()==2&&saved.section_page_json(0)==a.section_page_json(0)&&saved.section_page_json(1)==a.section_page_json(1),"section paged edit preserved metadata");
             std::vector<std::pair<uint32_t,std::string>> records;
             saved.visit_all([&](const ghx::NoteRecord& n){records.emplace_back(n.section,n.json);});
             check(records==std::vector<std::pair<uint32_t,std::string>>{{0,"[0.00000000000000000001,0,0]"},{2,"[200,1,25]"},{3,"[500,4,0]"}},"section paged exact edited records");
             GhxEditor reopened(out);check(reopened.songField("song")==std::optional<std::string>("\"edited paged\""),"section paged edited root");
             auto exported=dir/(input.filename().string()+".edited.json");fs::remove(exported);
             check(editor.exportJson(exported).written==3,"section paged edited JSON export");
             std::vector<std::pair<uint32_t,std::string>> decoded;
             std::vector<std::string> sections;
             auto scan=ghx::scan_json(exported,[&](const ghx::NoteRecord& n){decoded.emplace_back(n.section,n.json);},100,[&](uint32_t id,std::string_view sec){
                 check(id==sections.size(),"JSON section ordinal");sections.emplace_back(sec);
             });
             check(decoded==records&&scan.notes==3&&sections.size()==4,"section JSON export records");
             check(sections[0]==R"({"sectionNotes":[],"mustHitSection":true,"x":1.00000000000000000000001})"&&sections[1]==R"({"mustHitSection":false})"&&sections[2]==R"({"sectionNotes":[],"changeBPM":true,"bpm":180})","section JSON export metadata");
             check(scan.skeleton.find("edited paged")!=std::string::npos,"section JSON root edit");
             rejects([&]{editor.exportJson(exported);});
             auto roundtrip=dir/(input.filename().string()+".reimport.ghx");fs::remove(roundtrip);
             check(ghx::pack_json(exported,roundtrip,o)==3,"section JSON reimport");
         }
         auto legacy=dir/"section-import-legacy.ghx";fs::remove(legacy);
         ghx::WriterOptions flat;flat.indexed=true;
         check(ghx::pack_json(json,legacy,flat)==3,"legacy section source");
         GhxEditor old(legacy);auto converted=dir/"legacy-to-section7.ghx";fs::remove(converted);
         check(old.save(converted,o,true,true,true).revision==7,"legacy direct section conversion");
         ghx::Reader cv(converted);check(cv.sections()==4&&cv.section_page_json(0)==a.section_page_json(0)&&cv.visit_all()==3,"legacy section conversion metadata");
         auto repaged=dir/"section-repaged.ghx";fs::remove(repaged);
         GhxEditor original(base);o.section_rows=3;
         check(original.save(repaged,o,true).revision==6,"section repaging");
         ghx::Reader rp(repaged);check(rp.sections()==4&&rp.section_page_rows()==3&&rp.visit_all()==3,"section repaging layout");
         rejects([&]{ghx::pack_json(json,trained,o);});}
        // Payload-preserving directory conversion, including trained and
        // section-paged bases. Automatic search includes the original.
        for(unsigned base:{4u,5u,6u,7u}){
            const auto tag=std::to_string(base);
            auto source=dir/("rev8-base"+tag+"-g16.ghx");
            auto flat=dir/("reframe-flat-"+tag+".ghx"),best=dir/("reframe-best-"+tag+".ghx");
            fs::remove(flat);fs::remove(best);
            auto a=ghx::reframe_groups(source,flat,{0},100,true);
            check(a.width==0&&a.notes==5,"forced flat reframe");
            ghx::Reader rd(flat);check(rd.revision()==base&&rd.visit_all()==5,"flat reframe base");
            auto b=ghx::reframe_groups(flat,best,{0,16,64,256},100);
            check(b.notes==5&&b.bytes<=b.source_bytes&&b.candidates.size()==4,"automatic complete archive comparison");
            rejects([&]{ghx::reframe_groups(source,best);});
        }
        {auto source=dir/"rev8-many.ghx",dest=dir/"reframe-many.ghx";fs::remove(dest);
         auto r=ghx::reframe_groups(source,dest,{64},100,true);
         ghx::Reader rd(dest);check(r.notes==70&&rd.directory_group_width()==64&&rd.visit_all()==70,"multiple groups reframe");
         auto bad=dir/"reframe-corrupt.ghx";fs::remove(bad);
         rejects([&]{ghx::reframe_groups(dir/"rev8-many-corrupt.ghx",bad);});
         check(!fs::exists(bad),"corrupt reframe published");}
        // Real codec 27 blocks must retain their exact verified bank.
        {
            ghx::Reader rd(dir/"rev5-entropy.ghx");
            auto block=rd.read_verified_block(0);
            check(!block.reusable(),"trained block treated as standalone");
            ghx::WriterOptions o;o.indexed=true;o.compact_blocks=true;o.page_rows=1;
            o.models=std::make_shared<const ghx::ModelBank>(rd.model_bank());
            auto dest=dir/"exact-trained-reuse.ghx";fs::remove(dest);
            {std::ofstream out(dest,std::ios::binary);ghx::Writer writer(out,o);
             for(size_t b=0;b<rd.blocks();++b)writer.append_verified_block(rd.read_verified_block(b),true);
             check(writer.finish(rd.chart_json())==384,"exact trained reuse count");}
            ghx::Reader copy(dest);
            check(copy.model_bank()==rd.model_bank()&&copy.visit_all()==384,"exact trained reuse verified");
            check(copy.blocks()==rd.blocks(),"exact trained reuse segmentation");
            // Compare compact block region directly, not just decoded records.
            std::ifstream a(dir/"rev5-entropy.ghx",std::ios::binary),b(dest,std::ios::binary);
            a.seekg(8);b.seekg(8);
            const auto first=rd.directory_entry(0),second=copy.directory_entry(0);
            auto end=[](std::string_view e){uint64_t n=0;for(unsigned i=0;i<8;++i)n|=uint64_t(static_cast<unsigned char>(e[i]))<<(8*i);return n;};
            check(end(first)==end(second),"trained block extent changed");
            for(uint64_t i=8;i<end(first);++i)check(a.get()==b.get(),"trained compressed payload changed");
            auto wrong=rd.model_bank();wrong[0].fill(16);o.models=std::make_shared<const ghx::ModelBank>(wrong);
            {std::ostringstream out;ghx::Writer writer(out,o);rejects([&]{writer.append_verified_block(block,true);});}
            o.models.reset();
            {std::ostringstream out;ghx::Writer writer(out,o);rejects([&]{writer.append_verified_block(block,true);});}
        }
        // Exhaustive finite layout search versus independently enumerated files.
        {
            auto json=dir/"global-search.json",dest=dir/"global-search.ghx";
            {std::ofstream out(json);out<<R"({"song":{"song":"search","bpm":120,"notes":[{"sectionNotes":[[0,0,0],[0,0,0],[25,1,0]],"mustHitSection":true},{"sectionNotes":[]}]}})";}
            fs::remove(dest);
            ghx::WriterOptions o;o.indexed=true;o.compact_blocks=true;o.profile=ghx::CompressionProfile::fast;
            ghx::OptimizationSearch s;s.block_sizes={32,64,32};s.page_targets={0,1};s.section_targets={0,1};s.group_targets={0,16};
            s.profiles={ghx::CompressionProfile::fast};s.compare_headers=true;s.train=true;
            auto best=ghx::optimize_json(json,dest,o,s);
            check(best.notes==3&&best.candidates==20&&best.bytes==fs::file_size(dest),"global enumeration count");
            check(best.compression_passes==2&&best.reused_layouts==10&&best.training_passes==2&&best.reused_trained_layouts==2,"global compression and training reuse count");
            check(best.source_parse_passes==3&&best.source_hash_passes==3,"source snapshot scan count");
            auto uncached=dir/"global-no-source-cache.ghx";fs::remove(uncached);
            s.cache_source_metadata=false;
            auto noCache=ghx::optimize_json(json,uncached,o,s);
            check(noCache.candidates==20&&noCache.source_parse_passes==12&&noCache.source_hash_passes==35,"uncached scan count");
            std::string hcache,huncached;
            check(sha256File(dest.string(),hcache)&&sha256File(uncached.string(),huncached)&&hcache==huncached,"source snapshot changed winner");
            s.cache_source_metadata=true;
            auto reference=dir/"global-no-reuse.ghx";fs::remove(reference);
            s.reuse_compressed_blocks=false;
            auto independent=ghx::optimize_json(json,reference,o,s);
            check(independent.candidates==best.candidates&&independent.compression_passes==12&&independent.reused_layouts==0&&independent.training_passes==4&&independent.reused_trained_layouts==0&&independent.bytes==best.bytes,
                  "global reuse/reference metrics");
            std::string h1,h2;
            check(sha256File(dest.string(),h1)&&sha256File(reference.string(),h2)&&h1==h2,"global reuse changed exact winner");
            s.reuse_compressed_blocks=true;
            std::uintmax_t minimum=UINT64_MAX;unsigned enumerated=0;
            auto tmp=dir/"global-independent.ghx";fs::remove(tmp);
            for(size_t block:{32u,64u})for(size_t page:{0u,1u})for(bool compact:{false,true}){
                if(!page&&compact)continue;
                for(size_t sec:{0u,1u})for(size_t group:{0u,16u})for(bool train:{false,true}){
                    if(!compact&&(sec||group||train))continue;
                    auto opt=o;opt.block_size=block;opt.page_rows=page;opt.compact_blocks=compact;opt.section_rows=sec;opt.directory_groups=group;
                    check(ghx::pack_json(json,tmp,opt,64u<<20,32u<<20,train,train)==3,"independent global candidate");
                    // Independent direct grouped writing may use a different manifest key order from reframing.
                    // Compare reframed layouts with the same representation as the search.
                    if(group){
                        fs::remove(tmp);opt.directory_groups=0;
                        ghx::pack_json(json,tmp,opt,64u<<20,32u<<20,train,train);
                        auto g=dir/"global-independent-group.ghx";fs::remove(g);
                        ghx::reframe_groups(tmp,g,{group},100,true);
                        minimum=std::min(minimum,fs::file_size(g));fs::remove(g);
                    }else minimum=std::min(minimum,fs::file_size(tmp));
                    fs::remove(tmp);++enumerated;
                }
            }
            check(enumerated==20&&best.bytes==minimum,"global winner differs from exact enumeration");
            check(independent.source_parse_passes==12&&independent.source_hash_passes==35,"reference source scan count");
            ghx::Reader rd(dest);check(rd.visit_all()==3&&rd.revision()==best.revision,"global winner count/revision");
            rejects([&]{ghx::optimize_json(json,dest,o,s);});
            auto second=dir/"global-profiles.ghx";fs::remove(second);
            ghx::OptimizationSearch p;p.block_sizes={64};p.page_targets={0};p.section_targets={0};p.group_targets={0};
            p.profiles={ghx::CompressionProfile::fast,ghx::CompressionProfile::balanced};p.compare_segments=true;p.compare_manifests=true;
            auto profileResult=ghx::optimize_json(json,second,o,p);
            check(profileResult.candidates==8&&profileResult.compression_passes==4&&profileResult.reused_layouts==4,"profile/segment/manifest enumeration");
            // Exact lexical root reconstruction, empty sections, note whitespace,
            // escaped field names and unrelated nested notes members.
            auto rich=dir/"global-rich.json",richA=dir/"global-rich-a.ghx",richB=dir/"global-rich-b.ghx";
            {std::ofstream out(rich);out<<R"({"song":{"notes":[{"sectionNotes":[[0, 0, 0],[0, 0, 0]],"foo":{"notes":[1,2]}},{"mustHitSection":false},{"sectionNotes":[]}],"bpm":120,"custom":1.00000000000000001},"notes":[1,2]})";}
            fs::remove(richA);fs::remove(richB);
            ghx::OptimizationSearch richSearch;richSearch.block_sizes={32};richSearch.page_targets={1,2};
            richSearch.section_targets={0,1};richSearch.group_targets={0,16};richSearch.train=true;
            auto a=ghx::optimize_json(rich,richA,o,richSearch);richSearch.cache_source_metadata=false;
            auto b=ghx::optimize_json(rich,richB,o,richSearch);
            check(a.notes==2&&a.candidates==b.candidates&&sha256File(richA.string(),h1)&&sha256File(richB.string(),h2)&&h1==h2,
                  "rich source snapshot exact equivalence");
            auto invalid=dir/"global-invalid.ghx";fs::remove(invalid);p.group_targets={16};
            rejects([&]{ghx::optimize_json(json,invalid,o,p);});check(!fs::exists(invalid),"invalid grid published");
        }
        // Native grouped import, training and transactional edit/export.
        {
            auto json=dir/"grouped-import.json";
            {std::ofstream out(json);out<<R"({"song":{"song":"grouped","bpm":120,"notes":[{"sectionNotes":[[0,0,0],[0,0,0],[500,4,0]],"mustHitSection":true},{"sectionNotes":[],"mustHitSection":false}]}})";}
            for(unsigned base:{4u,5u,6u,7u})for(size_t width:{16u,64u,256u}){
                const auto tag=std::to_string(base)+"-"+std::to_string(width);
                auto packed=dir/("native-group-"+tag+".ghx");fs::remove(packed);
                ghx::WriterOptions o;o.indexed=true;o.compact_blocks=true;o.page_rows=1;o.block_size=32;
                o.directory_groups=width;if(base>=6)o.section_rows=1;
                const bool train=base==5||base==7;
                check(ghx::pack_json(json,packed,o,64u<<20,32u<<20,train,train)==3,"grouped import");
                ghx::Reader rd(packed);
                check(rd.revision()==8&&rd.base_revision()==base&&rd.directory_group_width()==width&&rd.visit_all()==3,"grouped native layout");
                GhxEditor editor(packed);check(editor.sourceDirectoryGroups()==width,"grouped editor width");
                editor.replace({0,0},"[1,0,0]");
                auto changed=dir/("grouped-edit-"+tag+".ghx");fs::remove(changed);
                check(editor.save(changed,o,true,train,train).revision==8,"grouped editor report");
                ghx::Reader edited(changed);
                std::vector<std::string> notes;edited.visit_all([&](const ghx::NoteRecord& n){notes.emplace_back(n.json);});
                check(edited.base_revision()==base&&edited.directory_group_width()==width&&notes==std::vector<std::string>{"[1,0,0]","[0,0,0]","[500,4,0]"},"grouped edited exact records");
                auto flat=dir/("ungrouped-"+tag+".ghx");fs::remove(flat);o.directory_groups=0;
                check(editor.save(flat,o,true,train,train).revision==base,"grouped to base conversion");
                ghx::Reader ungrouped(flat);check(ungrouped.visit_all()==3&&ungrouped.revision()==base,"ungrouped verification");
                rejects([&]{editor.save(changed,o);});
            }
        }
        // Train directly from an edited GHX, with a precise replacement,
        // deletion and insertion. No intermediate JSON is involved.
        {GhxEditor editor(dir/"rev5-entropy.ghx");
         const std::string replacement="[0.00000000000000000001,0,0]";
         editor.replace({0,0},replacement);editor.erase({0,1});
         editor.append(0,"[999,0,0]");
         auto base=dir/"edited-train-base.ghx",best=dir/"edited-train-best.ghx",forced=dir/"edited-train-force.ghx";
         fs::remove(base);fs::remove(best);fs::remove(forced);
         ghx::WriterOptions o;o.indexed=true;o.page_rows=2;o.compact_blocks=true;o.block_size=1920;
         auto a=editor.save(base,o,true),b=editor.save(best,o,true,true),c=editor.save(forced,o,true,true,true);
         check(a.revision==4&&c.revision==5&&a.written==384&&b.written==384&&c.written==384,"trained edited count/revision");
         check(b.replaced==1&&b.removed==1&&b.added==1&&fs::file_size(best)<=fs::file_size(base),"trained edited selection");
         for(const auto& file:{base,best,forced}){
             ghx::Reader rd(file);uint64_t count=0;
             rd.visit_all([&](const ghx::NoteRecord& n){
                 check(n.section==0&&n.json==(count==0?replacement:count==383?"[999,0,0]":"[0,0,0]"),"trained edited record");
                 ++count;
             });
             check(count==384,"trained edited record count");
         }
         rejects([&]{editor.save(forced,o,true,true,true);});}
        // Native revision 4 write, exact payload reuse and conversion of
        // trained records into standalone compressed blocks.
        for(const auto* name:{"rev3.ghx","rev4.ghx","rev5-trained.ghx"}){
            auto path=dir/name;ghx::Reader src(path);
            std::vector<std::pair<uint32_t,std::string>> expected,actual;
            src.visit_all([&](const ghx::NoteRecord& n){expected.emplace_back(n.section,n.json);});
            GhxEditor editor(path);
            ghx::WriterOptions options;options.indexed=true;options.page_rows=2;options.compact_blocks=true;
            auto dest=dir/(std::string(name)+".rev4.ghx");fs::remove(dest);
            auto report=editor.save(dest,options,true);ghx::Reader copy(dest);
            copy.visit_all([&](const ghx::NoteRecord& n){actual.emplace_back(n.section,n.json);});
            check(copy.revision()==4&&expected==actual&&report.written==expected.size(),"revision 4 exact save");
            check(report.reusedBlocks==(std::string(name)=="rev5-trained.ghx"?0:5),"revision 4 reused payloads");
        }
        {auto json=dir/"edit-rev3.json"; // independent JSON is generated below
         (void)json;std::ostringstream out;
         ghx::WriterOptions bad;bad.compact_blocks=true;
         rejects([&]{ghx::Writer writer(out,bad);});}
        GhxEditor rev3(dir/"rev3.ghx");
        rev3.resetEffective("0","1000");
        size_t count3=0;for(;;){auto pg=rev3.nextEffective(1);count3+=pg.records.size();if(pg.done)break;}
        check(count3==5,"revision 3 page continuation");
        GhxEditor rev3Unindexed(dir/"rev3-unindexed.ghx");rev3Unindexed.reset("0","1000");
        check(rev3Unindexed.next().records.size()==5,"revision 3 unindexed scan");
        rejects([&]{GhxEditor invalid(dir/"rev3-wrong-bounds.ghx");});
        ghx::WriterOptions p3;p3.page_rows=2;p3.block_size=32;p3.indexed=true;
        auto out3=dir/"edit-rev3.ghx";fs::remove(out3);
        auto r3=rev3.save(out3,p3,true);
        ghx::Reader rd3(out3);
        check(rd3.revision()==3&&rd3.directory_pages()==3&&r3.reusedBlocks==5&&rd3.visit_all()==5,"revision 3 reused blocks");
        auto json3=dir/"edit-rev3.json";fs::remove(json3);GhxEditor again3(out3);
        check(again3.exportJson(json3).written==5,"revision 3 JSON export");
        auto import3=dir/"import-rev3.ghx";fs::remove(import3);
        check(ghx::pack_json(json3,import3,p3)==5,"revision 3 JSON import");
        ghx::Reader ri3(import3);check(ri3.revision()==3&&ri3.visit_all()==5,"revision 3 import verification");
        ghx::WriterOptions w;w.block_size=64;w.workers=2;w.profile=ghx::CompressionProfile::absolute;
        auto r=e.save(dest,w);check(r.original==5&&r.removed==1&&r.replaced==1&&r.added==3&&r.written==7,"save report");
        ghx::Reader reader(dest);std::vector<std::pair<uint32_t,std::string>> notes;
        reader.visit_all([&](auto n){notes.emplace_back(n.section,n.json);});
        const std::vector<std::pair<uint32_t,std::string>> expected={
            {0,"[100.000000000000000000001,0,0,\"type\",{\"extra\":1e-40}]"},
            {0,"[200,1,25,\"Alt Animation\"]"},{0,"[250,1,0]"},
            {1,"[300,2,0]"},{1,"[300,2,0]"},{2,"[350,2,0]"},{2,"[500,4,0]"}};
        check(notes==expected&&reader.revision()==2,"exact edited records");
        check(r.reusedBlocks==0,"full profile must not reuse");
        auto reuseOut=dir/"edit-reuse.ghx";fs::remove(reuseOut);
        auto reuseReport=e.save(reuseOut,w,true);
        check(reuseReport.reusedBlocks==1&&reuseReport.reusedRecords==2&&reuseReport.written==7,"partial block reuse");
        check(blocks(reuseOut).back()==blocks(src).back(),"unchanged compressed block bytes");
        ghx::Reader reused(reuseOut);notes.clear();
        reused.visit_all([&](auto n){notes.emplace_back(n.section,n.json);});
        check(notes==expected,"incremental exact records");
        GhxEditor unchanged(src);auto allOut=dir/"edit-reuse-all.ghx";fs::remove(allOut);
        auto allReport=unchanged.save(allOut,w,true);
        check(allReport.reusedBlocks==2&&allReport.reusedRecords==5&&blocks(allOut)==blocks(src),"all blocks reused exactly");
        GhxEditor spanning(dir/"spanning.ghx");spanning.append(1,"[300,1,0]");
        auto spanOut=dir/"edit-span.ghx";fs::remove(spanOut);
        auto spanReport=spanning.save(spanOut,w,true);
        check(spanReport.reusedBlocks==0&&spanReport.written==6,"insertion across sections forces rewrite");
        ghx::Reader spanReader(spanOut);std::vector<uint32_t> sections;
        spanReader.visit_all([&](auto n){sections.push_back(n.section);});
        check(sections==std::vector<uint32_t>({0,0,0,1,2,2}),"section insertion order");
        GhxEditor legacy(dir/"plain.ghx");auto upgrade=dir/"edit-legacy-reuse.ghx";fs::remove(upgrade);
        check(legacy.save(upgrade,w,true).reusedBlocks==2&&blocks(upgrade)==blocks(dir/"plain.ghx"),"revision 1 block reuse");
        check(ghx::Reader(upgrade).revision()==2,"revision 1 indexed upgrade");
        rejects([&]{e.save(dest,w);});rejects([&]{e.save(src,w);});
        check(sha256File(src.string(),after)&&before==after,"source mutated");
        auto failed=dir/"edit-failed.ghx";fs::remove(failed);w.max_notes=2;
        rejects([&]{e.save(failed,w);});check(!fs::exists(failed),"failed output published");
        GhxEditOptions limit;limit.maxEdits=1;GhxEditor bounded(src,limit);
        bounded.erase(x);rejects([&]{bounded.erase(y);});check(bounded.edits()==1,"edit budget");
        bounded.clear();check(bounded.edits()==0&&bounded.editBytes()==0,"clear");
        rejects([&]{GhxEditor bad(dir/"corrupt.ghx");});rejects([&]{GhxEditor bad(dir/"wrong-index.ghx");});
        auto emptyOut=dir/"edited-empty.ghx";fs::remove(emptyOut);
        GhxEditor empty(dir/"empty.ghx");empty.append(1,"[10,0,0]");
        w.max_notes=10;check(empty.save(emptyOut,w).written==1,"append empty chart");
        auto mutableSource=dir/"edit-mutable.ghx",mutableDest=dir/"edit-mutable-output.ghx";
        fs::remove(mutableDest);fs::copy_file(src,mutableSource,fs::copy_options::overwrite_existing);
        {GhxEditor mutableEditor(mutableSource);mutableEditor.erase(x);
         {std::ofstream alter(mutableSource,std::ios::binary|std::ios::app);alter.put('x');}
         rejects([&]{mutableEditor.save(mutableDest,w);});
         check(!fs::exists(mutableDest),"changed source output published");}
        std::cout<<"GHX transactional editor: exact duplicate addressing, precision, empty sections, rollback and verification passed\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

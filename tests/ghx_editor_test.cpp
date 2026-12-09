#include "ghx_editor.hpp"
#include "ghx/reader.hpp"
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
int main(int argc,char** argv){
    try{
        check(argc==2,"expected fixture directory");fs::path dir=argv[1],src=dir/"indexed.ghx",dest=dir/"edited.ghx";
        fs::remove(dest);std::string before,after;
        check(sha256File(src.string(),before),"source hash");
        GhxEditor e(src);check(e.count()==5,"original count");
        e.reset("99","101");auto page=e.next(1);check(page.records.size()==1&&!page.done,"page one");
        auto a=page.records[0];page=e.next(1);auto b=page.records.at(0);
        check(a.json==b.json&&(a.block!=b.block||a.row!=b.row),"duplicate identity");
        GhxEditAddress x{a.block,a.row},y{b.block,b.row};
        e.erase(x);check(!e.effective(x)&&e.effective(y)==b.json&&!e.preview(a)&&e.preview(b)==b.json,"independent duplicates");
        e.replace(y,"[100.000000000000000000001,0,0,\"type\",{\"extra\":1e-40}]");
        e.revert(y);check(e.effective(y)==b.json,"revert");
        e.replace(y,"[100.000000000000000000001,0,0,\"type\",{\"extra\":1e-40}]");
        e.append(0,"[250,1,0]");e.append(1,"[300,2,0]");e.append(1,"[300,2,0]");
        rejects([&]{e.append(99,"[1,0,0]");});rejects([&]{e.replace(y,"[1,0]");});
        rejects([&]{e.erase({SIZE_MAX,0});});check(e.edits()==5,"edit count");
        ghx::WriterOptions w;w.block_size=64;w.workers=2;w.profile=ghx::CompressionProfile::absolute;
        auto r=e.save(dest,w);check(r.original==5&&r.removed==1&&r.replaced==1&&r.added==3&&r.written==7,"save report");
        ghx::Reader reader(dest);std::vector<std::pair<uint32_t,std::string>> notes;
        reader.visit_all([&](auto n){notes.emplace_back(n.section,n.json);});
        const std::vector<std::pair<uint32_t,std::string>> expected={
            {0,"[100.000000000000000000001,0,0,\"type\",{\"extra\":1e-40}]"},
            {0,"[200,1,25,\"Alt Animation\"]"},{0,"[250,1,0]"},
            {1,"[300,2,0]"},{1,"[300,2,0]"},{2,"[350,2,0]"},{2,"[500,4,0]"}};
        check(notes==expected&&reader.revision()==2,"exact edited records");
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

#include "ghx_chart.hpp"
#include <algorithm>
#include <cctype>
#ifdef GH_ENABLE_GHX
#include "ghx/reader.hpp"
#include "json.hpp"
#include <cmath>
#include <filesystem>
#include <limits>
#include <stdexcept>
#endif

namespace gh {
bool hasGhxExtension(const std::string& path) {
    if(path.size()<4)return false;
    auto ext=path.substr(path.size()-4);
    for(char& c:ext)c=char(std::tolower(static_cast<unsigned char>(c)));
    return ext==".ghx";
}
#ifdef GH_ENABLE_GHX
namespace {
void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
std::filesystem::path utf8path(const std::string& path) {
    return std::filesystem::path(std::u8string(path.begin(),path.end()));
}
const json::Value& songOf(const json::Document& doc) {
    auto chart=doc.get(doc.root(),"chart");
    require(chart && chart->type==json::Type::Object,"missing GHX chart");
    auto song=doc.get(*chart,"song");
    require(song && song->type==json::Type::Object,"missing GHX song");
    return *song;
}
void member(std::string& out,std::string_view name,bool& first) {
    if(!first)out+=',';
    first=false;json::Document::dumpString(name,out);out+=':';
}
}
bool isGhxChart(const std::string& path) {
    if(!hasGhxExtension(path))return false;
    try{ghx::Reader reader(utf8path(path));return true;}catch(...){return false;}
}
ChartPeek peekGhxChart(const std::string& path) {
    ChartPeek pk;
    try {
        ghx::Reader reader(utf8path(path));json::Document doc;
        require(doc.parse(reader.manifest_json()),"invalid GHX manifest");
        const auto& song=songOf(doc);
        pk.song=doc.strOr(doc.get(song,"song"),doc.strOr(doc.get(song,"songName"),""));
        pk.player2=doc.strOr(doc.get(song,"player2"),"");
        pk.stage=doc.strOr(doc.get(song,"stage"),"");pk.isChart=true;
    } catch(...) {}
    return pk;
}
bool loadGhxChart(const std::string& path,const std::string& difficulty,Chart& out,std::string& err,bool extraKeys) {
    try {
        ghx::Reader reader(utf8path(path));
        require(reader.base_revision()<6,"section-paged GHX resident import not yet supported");
        // Current gameplay is resident. A strict budget prevents enormous allocations.
        constexpr uint64_t budget=10000000;
        require(reader.declared_notes()<=budget,"GHX exceeds experimental resident gameplay limit (10 million notes)");
        json::Document doc;
        require(doc.parse(reader.manifest_json()),"invalid GHX manifest");
        const auto& song=songOf(doc);
        auto sections=doc.get(song,"notes");
        require(sections && sections->type==json::Type::Array,"missing GHX sections");
        StreamedNotes sn;sn.preserveIndividualNotes=true;
        StreamedNotesBuilder builder(sn);
        std::string skeleton="{\"song\":{";
        bool first=true;
        for(size_t i=0;i<doc.size(song);++i) {
            auto k=doc.keyAt(song,i);member(skeleton,k,first);
            if(k!="notes"){doc.dump(doc.valAt(song,i),skeleton);continue;}
            skeleton+='[';size_t array=0;
            for(size_t j=0;j<doc.size(*sections);++j) {
                if(j)skeleton+=',';
                const auto& section=doc.at(*sections,j);skeleton+='{';bool f=true;
                for(size_t m=0;m<doc.size(section);++m) {
                    auto name=doc.keyAt(section,m);member(skeleton,name,f);
                    if(name=="sectionNotes")skeleton+="[{\"__gh_stream\":"+std::to_string(array++)+"}]";
                    else doc.dump(doc.valAt(section,m),skeleton);
                }
                skeleton+='}';
            }
            skeleton+=']';
        }
        skeleton+="}";
        const auto* chart=doc.get(doc.root(),"chart");
        for(size_t i=0;i<doc.size(*chart);++i) {
            auto k=doc.keyAt(*chart,i);if(k=="song")continue;
            skeleton+=",";json::Document::dumpString(k,skeleton);skeleton+=":";
            doc.dump(doc.valAt(*chart,i),skeleton);
        }
        skeleton+="}";
        size_t next=0;
        auto advance=[&](size_t end) {
            while(next<end) {
                if(doc.get(doc.at(*sections,next),"sectionNotes"))builder.beginArray();
                ++next;
            }
        };
        sn.notes.reserve(static_cast<size_t>(reader.declared_notes()));
        auto count=reader.visit_all([&](const ghx::NoteRecord& record) {
            advance(size_t(record.section)+1);
            json::Document note;
            require(note.parse(record.json),"invalid GHX note JSON");
            const auto& n=note.root();
            require(n.type==json::Type::Array && note.size(n)>=3 && note.size(n)<=4,
                    "unsupported GHX note fields (gameplay supports three or four)");
            double time=note.at(n,0).num,lane=note.at(n,1).num,length=note.at(n,2).num;
            require(std::isfinite(time) && std::isfinite(lane) && lane>=0 && lane<kNoteDataValues &&
                    std::floor(lane)==lane && std::isfinite(length) && length>=0 &&
                    length<=std::numeric_limits<float>::max(),"GHX note outside engine gameplay numeric range");
            require(length==0 || float(length)>0,"GHX sustain below gameplay float range");
            std::string type;bool alt=false;
            if(note.size(n)==4) {
                const auto& t=note.at(n,3);
                if(t.type==json::Type::String)type=note.str(t);
                else if(t.type==json::Type::Bool)alt=t.b;
                else require(t.type==json::Type::Null,"unsupported GHX note type");
            }
            if(!type.empty())require(sn.typeIndex(type)!=0,"too many GHX note types");
            builder.addCount(time,int(lane),length,type,Count(1),alt);
        },budget);
        advance(doc.size(*sections));builder.finish();
        require(sn.notes.size()==count && sn.rawCount==count,"GHX record count changed during import");
        Chart result;
        if(!parseChartStreamed(skeleton,sn,difficulty,result,err,extraKeys))return false;
        require(result.preserveIndividualNotes && !result.compressedSpam &&
                result.notes.size()==count && result.rawNoteCount==Count(count) &&
                result.playerNotes+result.opponentNotes==Count(count),"GHX gameplay count mismatch");
        for(const auto& n:result.notes)require(n.count32()==1 && !(n.flags&kFlagBigCount),"GHX note multiplier");
        out=std::move(result);return true;
    } catch(const std::exception& e){err=std::string("GHX: ")+e.what();return false;}
}
#else
bool isGhxChart(const std::string&){return false;}
ChartPeek peekGhxChart(const std::string&){return {};}
bool loadGhxChart(const std::string&,const std::string&,Chart&,std::string& err,bool) {
    err="GHX support is disabled in this build (GH_ENABLE_GHX)";return false;
}
#endif
}

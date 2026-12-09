#include "ghx_paged.hpp"
#ifdef GH_ENABLE_GHX
#include "ghx/reader.hpp"
#include "chart_stream.hpp"
#include "json.hpp"
#include "sha256.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <utility>
namespace gh {
namespace {
void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
struct RawNote {double time,length;int lane;std::string type;bool alt=false;};
RawNote parseRecord(const GhxPageRecord& r) {
    json::Document doc;require(doc.parse(r.json),"invalid GHX note");
    const auto& n=doc.root();
    require(n.type==json::Type::Array && doc.size(n)>=3 && doc.size(n)<=4,"unsupported GHX note fields");
    for(size_t i=0;i<3;++i)require(doc.at(n,i).type==json::Type::Number,"GHX numeric field expected");
    double t=doc.at(n,0).num,d=doc.at(n,1).num,l=doc.at(n,2).num;
    require(std::isfinite(t)&&std::isfinite(d)&&d>=0&&d<kNoteDataValues&&std::floor(d)==d&&
            std::isfinite(l)&&l>=0&&l<=std::numeric_limits<float>::max()&&
            (l==0||float(l)>0)&&std::isfinite(t+double(float(l))),"GHX note outside engine numeric range");
    RawNote out{t,l,int(d),{},false};
    if(doc.size(n)==4) {
        const auto& v=doc.at(n,3);
        if(v.type==json::Type::String)out.type=doc.str(v);
        else if(v.type==json::Type::Bool)out.alt=v.b;
        else require(v.type==json::Type::Null,"unsupported GHX note type");
    }
    return out;
}
void fingerprint(Sha256& hash,const GhxPageRecord& r) {
    unsigned char bytes[8];uint32_t n=uint32_t(r.json.size());
    for(unsigned i=0;i<4;++i){bytes[i]=uint8_t(r.section>>(8*i));bytes[i+4]=uint8_t(n>>(8*i));}
    hash.update(bytes,8);hash.update(r.json.data(),r.json.size());
    unsigned char address[16];uint64_t block=r.block;
    for(unsigned i=0;i<8;++i){address[i]=uint8_t(block>>(8*i));address[8+i]=uint8_t(r.row>>(8*i));}
    hash.update(address,16);
}
}
struct GhxGameplaySource::Impl {
    GhxPageSource source;
    Chart chart;
    GhxPageOptions options;
    size_t rows;
    struct PageIndex {GhxPageCursor cursor;uint64_t first;double maxStart,prefixEnd;std::array<uint8_t,32> hash;};
    std::vector<PageIndex> fingerprints;
    std::vector<GhxPageNote> cache;
    size_t current=0;
    uint64_t ordinal=0;
    bool sorted=true,v1=false,finished=false;
    Count normal[2];
    void reset() {
        source.reset("-1e309","1e309");current=0;ordinal=0;finished=false;cache.clear();
    }
    explicit Impl(const std::string& path,const std::string& difficulty,bool extraKeys,GhxPageOptions opts,size_t pageRows)
        :source(path,opts),options(opts),rows(pageRows) {
        require(rows>0 && rows<=65536,"invalid GHX gameplay page rows");
        ghx::Reader reader(std::filesystem::path(std::u8string(path.begin(),path.end())));
        require(reader.declared_notes()==source.notes(),"GHX metadata count changed");
        json::Document doc;require(doc.parse(reader.manifest_json()),"invalid GHX manifest");
        auto root=doc.get(doc.root(),"chart");require(root&&root->type==json::Type::Object,"missing GHX chart");
        auto song=doc.get(*root,"song");require(song&&song->type==json::Type::Object,"missing GHX song");
        auto sections=doc.get(*song,"notes");
        require(sections&&sections->type==json::Type::Array,"missing GHX sections");
        v1=doc.strOr(doc.get(*song,"format"),"").find("psych_v1")!=std::string_view::npos;
        std::string skeleton;doc.dump(*root,skeleton);
        StreamedNotes stats;stats.preserveIndividualNotes=true;
        reset();uint64_t total=0;double previous=0;bool first=true;
        for(;;) {
            auto cursor=source.cursor();uint64_t firstId=total;
            double maxStart=-std::numeric_limits<double>::infinity();
            double prefixEnd=fingerprints.empty()?maxStart:fingerprints.back().prefixEnd;
            auto page=source.next(rows);Sha256 hash;
            require(page.done||!page.records.empty(),"GHX pagination stalled");
            for(const auto& record:page.records) {
                require(total<source.notes(),"GHX count exceeds declaration");
                auto r=parseRecord(record);
                if(!first && r.time<previous)sorted=false;
                first=false;previous=r.time;maxStart=std::max(maxStart,r.time);
                prefixEnd=std::max(prefixEnd,r.time+double(float(r.length)));
                ++stats.dataCount[size_t(r.lane)];
                if(!r.type.empty())require(stats.typeIndex(r.type)!=0,"too many GHX types");
                fingerprint(hash,record);++total;
            }
            require(fingerprints.size()<options.indexBytes/(2*sizeof(fingerprints[0])),"GHX gameplay fingerprint index exceeds budget");
            fingerprints.push_back({cursor,firstId,maxStart,prefixEnd,hash.finish()});
            if(page.done)break;
        }
        require(total==source.notes(),"GHX timestamps outside finite gameplay range or count mismatch");
        stats.rawCount=total;
        std::string err;
        if(!parseChartStreamed(skeleton,stats,difficulty,chart,err,extraKeys))throw std::runtime_error(err);
        require(chart.preserveIndividualNotes && chart.notes.empty() && chart.sections.size()==doc.size(*sections),
                "unsupported GHX chart metadata");
        chart.rawNoteCount=Count(total);
        reset();
        while(!finished) {
            for(const auto& item:load()) {
                const auto& n=item.note;
                ++(n.side?chart.playerNotes:chart.opponentNotes);
                if(n.kind==kNormal)++normal[n.side];
                chart.lengthMs=std::max(chart.lengthMs,n.time+double(n.length));
            }
        }
        reset();source.clearCache();
    }
    Note map(const RawNote& r,uint32_t section) {
        require(section<chart.sections.size(),"invalid GHX section");
        const auto& sec=chart.sections[section];
        Note n;n.time=r.time;n.length=float(r.length);n.lane=uint16_t(r.lane%chart.keys);
        n.side=v1?(r.lane<chart.keys):((r.lane<chart.keys)?sec.mustHit:!sec.mustHit);
        if(chart.sideKeys[0]) {
            bool player=r.lane<chart.sideKeys[sec.mustHit?1:0]?sec.mustHit:!sec.mustHit;
            n.side=player?1:0;n.lane=uint16_t(r.lane%chart.sideKeys[n.side]);
        }
        if(!r.type.empty())applyNoteType(r.type,n,chart);
        if(r.alt||(sec.alt&&n.side==0))n.flags|=kFlagAlt;
        if(sec.gf&&r.lane<chart.keys)n.flags|=kFlagGF;
        return n;
    }
    const std::vector<GhxPageNote>& load() {
        if(finished){cache.clear();return cache;}
        auto raw=source.next(rows);Sha256 hash;cache.clear();
        require(raw.done||!raw.records.empty(),"GHX pagination stalled");
        require(current<fingerprints.size() && raw.records.size()<=source.notes()-ordinal,"GHX page changed");
        cache.reserve(raw.records.size());
        try {
            for(const auto& r:raw.records) {
                fingerprint(hash,r);cache.push_back({ordinal+cache.size(),map(parseRecord(r),r.section)});
            }
            require(hash.finish()==fingerprints[current].hash && ordinal==fingerprints[current].first,"GHX page changed after validation");
            require(raw.done==(current+1==fingerprints.size()),"GHX page boundary changed");
            if(raw.done)require(ordinal+cache.size()==source.notes(),"GHX count changed after validation");
        } catch(...) {cache.clear();throw;}
        ordinal+=cache.size();++current;finished=raw.done;
        return cache;
    }
};
GhxGameplaySource::GhxGameplaySource(const std::string& path,const std::string& difficulty,bool extraKeys,GhxPageOptions opts,size_t rows)
    :impl_(std::make_unique<Impl>(path,difficulty,extraKeys,opts,rows)) {}
GhxGameplaySource::~GhxGameplaySource()=default;
const Chart& GhxGameplaySource::metadata() const{return impl_->chart;}
uint64_t GhxGameplaySource::count() const{return impl_->source.notes();}
bool GhxGameplaySource::chronological() const{return impl_->sorted;}
Count GhxGameplaySource::normalPlayerNotes() const{return impl_->normal[1];}
Count GhxGameplaySource::normalOpponentNotes() const{return impl_->normal[0];}
const std::vector<GhxPageNote>& GhxGameplaySource::next(){return impl_->load();}
bool GhxGameplaySource::done() const{return impl_->finished;}
void GhxGameplaySource::restart(){impl_->reset();impl_->source.clearCache();}
size_t GhxGameplaySource::nextPageIndex() const{return impl_->current;}
const std::vector<GhxPageNote>& GhxGameplaySource::restorePage(size_t index) {
    require(index<impl_->fingerprints.size(),"invalid GHX gameplay page");
    const auto& p=impl_->fingerprints[index];
    impl_->source.resume(p.cursor);impl_->current=index;impl_->ordinal=p.first;
    impl_->finished=false;impl_->cache.clear();return impl_->load();
}
size_t GhxGameplaySource::seek(double target) {
    require(impl_->sorted&&std::isfinite(target),"GHX seek requires finite time and ordered records");
    auto it=std::lower_bound(impl_->fingerprints.begin(),impl_->fingerprints.end(),target,
        [](const auto& page,double t){return page.maxStart<t;});
    size_t index=it==impl_->fingerprints.end()?impl_->fingerprints.size()-1:size_t(it-impl_->fingerprints.begin());
    const auto& v=restorePage(index);
    return size_t(std::lower_bound(v.begin(),v.end(),target,[](const GhxPageNote& n,double t){return n.note.time<t;})-v.begin());
}
const std::vector<GhxPageNote>& GhxGameplaySource::currentPage() const{return impl_->cache;}
uint64_t GhxGameplaySource::currentOrdinal() const{return impl_->ordinal-impl_->cache.size();}
std::vector<GhxPageNote> GhxGameplaySource::crossingAt(double target,size_t maxRecords) {
    require(impl_->sorted&&std::isfinite(target)&&maxRecords>0&&maxRecords<=65536,"invalid GHX crossing query");
    auto first=std::upper_bound(impl_->fingerprints.begin(),impl_->fingerprints.end(),target,
        [](double t,const auto& p){return t<p.prefixEnd;});
    auto cursor=impl_->source.cursor();auto index=impl_->current;auto ordinal=impl_->ordinal;
    bool done=impl_->finished;auto saved=std::move(impl_->cache);
    auto restore=[&] {
        impl_->source.resume(cursor);impl_->current=index;impl_->ordinal=ordinal;
        impl_->finished=done;impl_->cache=std::move(saved);
    };
    std::vector<GhxPageNote> result;
    try {
        for(size_t i=size_t(first-impl_->fingerprints.begin());i<impl_->fingerprints.size();++i) {
            const auto& page=restorePage(i);
            bool past=false;
            for(const auto& item:page) {
                if(item.note.time>=target){past=true;break;}
                if(item.note.length>0&&item.note.time+double(item.note.length)>target) {
                    require(result.size()<maxRecords,"GHX crossing sustain budget exceeded");
                    result.push_back(item);
                }
            }
            if(past)break;
        }
    }catch(...){restore();throw;}
    restore();return result;
}
size_t GhxGameplaySource::cachedNotes() const{return impl_->cache.size();}
GhxPageStats GhxGameplaySource::stats() const{return impl_->source.stats();}
}
#endif

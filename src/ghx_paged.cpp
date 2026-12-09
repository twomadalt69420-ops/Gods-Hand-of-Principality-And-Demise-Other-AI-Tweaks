#include "ghx_paged.hpp"
#ifdef GH_ENABLE_GHX
#include "ghx/reader.hpp"
#include "ghx_page_index.hpp"
#include "ghx_psych_policy.hpp"
#include <mutex>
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
// Local, immutable after seal. Compact POD indices avoid retaining strings
// for every section. Original extras remain in authenticated archive pages;
// Only interpreted runtime fields are retained here, not arbitrary extras.
class DiskSectionTimeline final : public ChartSectionTimeline {
    struct Row {double time,beats,bpm;bool must,gf,alt,crossFade;};
    GhxPageIndex<Row> sections_{0};
    GhxPageIndex<TempoPoint> tempo_{0};
    TempoPoint last_{};
    bool sealed_=false;
    mutable std::mutex mutex_;
    mutable uint64_t cached_=UINT64_MAX;
    mutable Row row_{};
    // Cache the exact half-open range for which an upper-bound lookup
    // returns the same prefix count. Separate caches for time and beats.
    template<class T> struct Lookup {
        double lower=0,upper=0;
        uint64_t count=0;
        T value{};
        bool valid=false;
    };
    mutable Lookup<Row> sectionLookup_;
    mutable Lookup<TempoPoint> timeLookup_,beatLookup_;
    template<class T,class Key>
    static const Lookup<T>& locate(const GhxPageIndex<T>& index,Lookup<T>& cache,double query,Key key){
        if(cache.valid&&query>=cache.lower&&query<cache.upper)return cache;
        const auto n=index.partition([&](const T& x){return key(x)<=query;});
        cache.count=n;
        if(index.size())cache.value=index.at(n?n-1:0);
        const auto inf=std::numeric_limits<double>::infinity();
        cache.lower=n?key(cache.value):-inf;
        cache.upper=n<index.size()?(n?key(index.at(n)):key(cache.value)):inf;
        cache.valid=std::isfinite(query);
        return cache;
    }
public:
    explicit DiskSectionTimeline(double bpm):last_{0,bpm,0}{tempo_.append(last_);}
    void append(const SectionInfo& s,bool tempoChanged,bool crossFade){
        require(!sealed_,"sealed GHX section timeline");
        if(tempoChanged){
            TempoPoint next{s.timeMs,s.bpm,last_.beat+(s.timeMs-last_.timeMs)*last_.bpm/60000.0};
            require(std::isfinite(next.beat)&&next.beat>=last_.beat,"GHX tempo clock overflow");
            tempo_.append(next);last_=next;
        }
        sections_.append({s.timeMs,s.beats,s.bpm,s.mustHit,s.gf,s.alt,crossFade});
    }
    void seal(){if(!sealed_){sections_.seal();tempo_.seal();sealed_=true;}}
    uint64_t size()const noexcept override{return sections_.size();}
    SectionInfo section(uint64_t i)const override{
        std::lock_guard<std::mutex> lock(mutex_);
        if(cached_!=i){row_=sections_.at(i);cached_=i;}
        return {row_.time,row_.must,row_.gf,row_.alt,row_.beats,row_.bpm,{}};
    }
    bool crossFade(uint64_t i)const override{
        std::lock_guard<std::mutex> lock(mutex_);
        if(cached_!=i){row_=sections_.at(i);cached_=i;}
        return row_.crossFade;
    }
    int64_t at(double ms)const override{
        std::lock_guard<std::mutex> lock(mutex_);
        const auto& hit=locate(sections_,sectionLookup_,ms,[](const Row& x){return x.time;});
        if(hit.count){cached_=hit.count-1;row_=hit.value;}
        return hit.count?int64_t(hit.count-1):-1;
    }
    TempoPoint tempoAt(double ms)const override{
        std::lock_guard<std::mutex> lock(mutex_);
        return locate(tempo_,timeLookup_,ms,[](const TempoPoint& x){return x.timeMs;}).value;
    }
    TempoPoint tempoAtBeat(double beat)const override{
        std::lock_guard<std::mutex> lock(mutex_);
        return locate(tempo_,beatLookup_,beat,[](const TempoPoint& x){return x.beat;}).value;
    }
};
struct RawNote {double time,length;int lane;std::string type;bool alt=false;};
RawNote parseRecord(std::string_view raw,json::Document& doc) {
    require(doc.parse(raw),"invalid GHX note");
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
void fingerprint(Sha256& hash,size_t block,uint64_t row,uint32_t section,std::string_view raw) {
    unsigned char bytes[8];uint32_t n=uint32_t(raw.size());
    for(unsigned i=0;i<4;++i){bytes[i]=uint8_t(section>>(8*i));bytes[i+4]=uint8_t(n>>(8*i));}
    hash.update(bytes,8);hash.update(raw.data(),raw.size());
    unsigned char address[16];uint64_t b=block;
    for(unsigned i=0;i<8;++i){address[i]=uint8_t(b>>(8*i));address[8+i]=uint8_t(row>>(8*i));}
    hash.update(address,16);
}
}
struct GhxGameplaySource::Impl {
    std::unique_ptr<GhxPageSource> source;
    Chart chart;
    GhxPageOptions options;
    size_t rows;
    struct PageIndex {GhxPageCursor cursor;uint64_t first;double maxStart,prefixEnd;std::array<uint8_t,32> hash;};
    GhxPageIndex<PageIndex> fingerprints;
    std::vector<GhxPageNote> cache;
    // Thread-confined scratch DOM: parse() clears logical contents but
    // retains bounded allocations between individually validated notes.
    json::Document noteDoc;
    uint64_t current=0;
    uint64_t ordinal=0;
    bool sorted=true,v1=false,finished=false;
    Count normal[2];
    void reset() {
        source->reset("-1e309","1e309");current=0;ordinal=0;finished=false;cache.clear();
    }
    explicit Impl(const std::string& path,const std::string& difficulty,bool extraKeys,GhxPageOptions opts,size_t pageRows)
        :options(opts),rows(pageRows),fingerprints(opts.gameplayIndexBytes) {
        require(rows>0 && rows<=65536,"invalid GHX gameplay page rows");
        StreamedNotes stats;stats.preserveIndividualNotes=true;
        // Counts are summaries only, never archive rows or gameplay notes.
        // Fixed-size histograms suffice even when key inference is deferred.
        using Histogram=std::array<std::array<uint64_t,kNoteDataValues>,2>;
        Histogram all{},normalCounts{};
        std::vector<bool> sectionFocus,normalType{true};
        std::string skeleton;
        Chart sectionMeta;
        std::shared_ptr<DiskSectionTimeline> diskTimeline;
        bool pagedSections=false;
        uint64_t expectedSections=0,sectionPagesSeen=0;
        size_t sectionCharge=0;
        double secStart=0,curBpm=100;
        double maxEnd=0;
        uint64_t total=0,firstId=0;double previous=0;
        bool first=true;
        double maxStart=-std::numeric_limits<double>::infinity(),prefixEnd=maxStart;
        size_t pageCount=0,pageBytes=0;
        GhxPageCursor cursor{};
        Sha256 hash;
        auto finishPage=[&]{
            fingerprints.append({cursor,firstId,maxStart,prefixEnd,hash.finish()});
            pageCount=pageBytes=0;firstId=total;
            maxStart=-std::numeric_limits<double>::infinity();hash=Sha256{};
        };
        source=std::make_unique<GhxPageSource>(path,opts,[&](GhxPageCursor address,uint32_t section,std::string_view raw){
            // The same limits and boundary semantics as GhxPageSource::next.
            const size_t cost=8+raw.size();
            require(cost<=(8u<<20),"GHX gameplay record exceeds page budget");
            if(pageCount==rows||cost>(8u<<20)-pageBytes){finishPage();cursor=address;}
            auto r=parseRecord(raw,noteDoc);
            if(!first&&r.time<previous)sorted=false;
            first=false;previous=r.time;maxStart=std::max(maxStart,r.time);
            prefixEnd=std::max(prefixEnd,r.time+double(float(r.length)));
            if(diskTimeline)diskTimeline->seal();
            require(section<(diskTimeline?diskTimeline->size():pagedSections?sectionMeta.sections.size():sectionFocus.size()),"invalid GHX section");
            const auto lane=size_t(r.lane);const auto focus=(diskTimeline?diskTimeline->section(section).mustHit:pagedSections?sectionMeta.sections[section].mustHit:sectionFocus[section])?1u:0u;
            ++stats.dataCount[lane];++all[focus][lane];
            uint16_t type=0;
            if(!r.type.empty()){
                type=stats.typeIndex(r.type);require(type!=0,"too many GHX types");
                if(type==normalType.size()){
                    Note probe;applyNoteType(r.type,probe,chart);
                    normalType.push_back(probe.kind==kNormal);
                }
                require(type<normalType.size(),"invalid GHX type index");
            }
            if(normalType[type])++normalCounts[focus][lane];
            maxEnd=std::max(maxEnd,r.time+double(float(r.length)));
            fingerprint(hash,address.block,address.row,section,raw);
            ++total;++pageCount;pageBytes+=cost;
        },[&](std::string_view manifest){
            json::Document doc;require(doc.parse(manifest),"invalid GHX manifest");
            pagedSections=doc.get(doc.root(),"section_count")!=nullptr;
            auto root=doc.get(doc.root(),"chart");require(root&&root->type==json::Type::Object,"missing GHX chart");
            auto song=doc.get(*root,"song");require(song&&song->type==json::Type::Object,"missing GHX song");
            auto sections=doc.get(*song,"notes");
            require(sections&&sections->type==json::Type::Array,"missing GHX sections");
            v1=doc.strOr(doc.get(*song,"format"),"").find("psych_v1")!=std::string_view::npos;
            if(pagedSections){
                require(doc.size(*sections)==0,"section-paged root is not empty");
                const auto count=doc.get(doc.root(),"section_count");
                require(count&&count->type==json::Type::Number&&count->num>=0&&count->num<=double(UINT32_MAX)&&std::floor(count->num)==count->num,"section count exceeds engine indexing");
                expectedSections=uint64_t(count->num);
                constexpr size_t minimumCharge=sizeof(SectionInfo)+sizeof(TempoPoint)+sizeof(FocusPoint);
                if(!opts.diskSectionTimeline)require(expectedSections<=opts.sectionMetadataBytes/minimumCharge,"GHX resident section metadata budget exceeded");
                curBpm=json::Document::num(doc.get(*song,"bpm"),100.);
                if(!(curBpm>0)||!std::isfinite(curBpm))curBpm=100.;
                if(opts.diskSectionTimeline)diskTimeline=std::make_shared<DiskSectionTimeline>(curBpm);
                else sectionMeta.tempo.push_back({0,curBpm,0});
            }else require(!opts.diskSectionTimeline,"disk section timeline requires GHX revision 6 or 7");
            sectionFocus.reserve(doc.size(*sections));
            for(size_t i=0;i<doc.size(*sections);++i){
                const auto& sec=doc.at(*sections,i);
                require(sec.type==json::Type::Object,"invalid GHX section metadata");
                sectionFocus.push_back(json::Document::boolean(doc.get(sec,"mustHitSection"),true));
            }
            doc.dump(*root,skeleton);
        },[&](uint64_t page,std::string_view bytes){
            require(pagedSections&&page==sectionPagesSeen++,"unexpected GHX section page");
            json::Document doc;require(doc.parse(bytes),"invalid GHX section page");
            const auto& array=doc.root();require(array.type==json::Type::Array,"invalid GHX section array");
            for(size_t i=0;i<doc.size(array);++i){
                const auto& sec=doc.at(array,i);
                require(sec.type==json::Type::Object&&(diskTimeline?diskTimeline->size():sectionMeta.sections.size())<expectedSections,"invalid GHX section");
                if(diskTimeline){
                    sectionMeta.sections.clear();sectionMeta.tempo.clear();sectionMeta.focus.clear();
                }
                appendPsychSectionMetadata(doc,sec,sectionMeta,secStart,curBpm);
                const auto& s=sectionMeta.sections.back();
                require(std::isfinite(secStart)&&std::isfinite(s.timeMs)&&std::isfinite(s.bpm),"GHX section clock overflow");
                if(diskTimeline){diskTimeline->append(s,!sectionMeta.tempo.empty(),json::Document::boolean(doc.get(sec,"crossFade"),false));continue;}
                constexpr size_t fixed=sizeof(SectionInfo)+sizeof(TempoPoint)+sizeof(FocusPoint);
                require(fixed<=opts.sectionMetadataBytes-sectionCharge&&s.extras.size()<=opts.sectionMetadataBytes-sectionCharge-fixed,"GHX resident section metadata budget exceeded");
                sectionCharge+=fixed+s.extras.size();
            }
        });
        // Even an empty chart has the single terminal empty page.
        finishPage();fingerprints.seal();
        require(total==source->notes(),"GHX count mismatch");
        stats.rawCount=total;
        std::string err;
        if(!parseChartStreamed(skeleton,stats,difficulty,chart,err,extraKeys))throw std::runtime_error(err);
        require(chart.preserveIndividualNotes&&chart.notes.empty(),"unsupported GHX chart metadata");
        if(diskTimeline){
            diskTimeline->seal();
            require(chart.sections.empty()&&diskTimeline->size()==expectedSections,"GHX section count mismatch");
            chart.sectionTimeline=diskTimeline;
            std::vector<TempoPoint>().swap(chart.tempo);
            std::vector<FocusPoint>().swap(chart.focus);
        }else if(pagedSections){
            require(chart.sections.empty()&&sectionMeta.sections.size()==expectedSections,"GHX section count mismatch");
            chart.sections=std::move(sectionMeta.sections);
            chart.tempo=std::move(sectionMeta.tempo);
            chart.focus=std::move(sectionMeta.focus);
            chart.finalize(chart.tempo.front().bpm);
        }else{
            require(chart.sections.size()==sectionFocus.size(),"unsupported GHX chart metadata");
            for(size_t i=0;i<sectionFocus.size();++i)
                require(chart.sections[i].mustHit==sectionFocus[i],"GHX section mapping mismatch");
        }
        chart.rawNoteCount=Count(total);
        uint64_t sideCounts[2]{},sideNormal[2]{};
        for(unsigned focus=0;focus<2;++focus)for(int lane=0;lane<kNoteDataValues;++lane){
            auto side=sideFor(lane,focus!=0);
            sideCounts[side]+=all[focus][size_t(lane)];
            sideNormal[side]+=normalCounts[focus][size_t(lane)];
        }
        require(sideCounts[0]+sideCounts[1]==total,"GHX mapped count mismatch");
        chart.playerNotes=Count(sideCounts[1]);chart.opponentNotes=Count(sideCounts[0]);
        normal[0]=Count(sideNormal[0]);normal[1]=Count(sideNormal[1]);chart.lengthMs=maxEnd;
        reset();source->clearCache();
    }
    unsigned sideFor(int lane,bool must) const {
        if(chart.sideKeys[0])return lane<chart.sideKeys[must?1:0]?must:!must;
        return v1?lane<chart.keys:(lane<chart.keys?must:!must);
    }
    Note map(const RawNote& r,uint32_t section) {
        require(section<chart.sectionCount(),"invalid GHX section");
        // Avoid copying resident section extras on every note.
        SectionInfo disk;
        if(chart.sectionTimeline)disk=chart.sectionInfo(section);
        const auto& sec=chart.sectionTimeline?disk:chart.sections[section];
        Note n;n.time=r.time;n.length=float(r.length);n.lane=uint16_t(r.lane%chart.keys);
        n.side=uint8_t(sideFor(r.lane,sec.mustHit));
        if(chart.sideKeys[0])n.lane=uint16_t(r.lane%chart.sideKeys[n.side]);
        if(!r.type.empty())applyNoteType(r.type,n,chart);
        if(r.alt||(sec.alt&&n.side==0))n.flags|=kFlagAlt;
        if(sec.gf&&r.lane<chart.keys)n.flags|=kFlagGF;
        return n;
    }
    const std::vector<GhxPageNote>& load() {
        if(finished){cache.clear();return cache;}
        auto raw=source->next(rows);Sha256 hash;cache.clear();
        require(raw.done||!raw.records.empty(),"GHX pagination stalled");
        require(current<fingerprints.size() && raw.records.size()<=source->notes()-ordinal,"GHX page changed");
        cache.reserve(raw.records.size());
        try {
            for(const auto& r:raw.records) {
                fingerprint(hash,r.block,r.row,r.section,r.json);cache.push_back({ordinal+cache.size(),map(parseRecord(r.json,noteDoc),r.section)});
            }
            const auto entry=fingerprints.at(current);
            require(hash.finish()==entry.hash && ordinal==entry.first,"GHX page changed after validation");
            require(raw.done==(current+1==fingerprints.size()),"GHX page boundary changed");
            if(raw.done)require(ordinal+cache.size()==source->notes(),"GHX count changed after validation");
        } catch(...) {cache.clear();throw;}
        ordinal+=cache.size();++current;finished=raw.done;
        return cache;
    }
};
GhxGameplaySource::GhxGameplaySource(const std::string& path,const std::string& difficulty,bool extraKeys,GhxPageOptions opts,size_t rows)
    :impl_(std::make_unique<Impl>(path,difficulty,extraKeys,opts,rows)) {}
GhxGameplaySource::~GhxGameplaySource()=default;
const Chart& GhxGameplaySource::metadata() const{return impl_->chart;}
uint64_t GhxGameplaySource::count() const{return impl_->source->notes();}
bool GhxGameplaySource::chronological() const{return impl_->sorted;}
Count GhxGameplaySource::normalPlayerNotes() const{return impl_->normal[1];}
Count GhxGameplaySource::normalOpponentNotes() const{return impl_->normal[0];}
const std::vector<GhxPageNote>& GhxGameplaySource::next(){return impl_->load();}
bool GhxGameplaySource::done() const{return impl_->finished;}
void GhxGameplaySource::restart(){impl_->reset();impl_->source->clearCache();}
uint64_t GhxGameplaySource::nextPageIndex() const{return impl_->current;}
const std::vector<GhxPageNote>& GhxGameplaySource::restorePage(uint64_t index) {
    require(index<impl_->fingerprints.size(),"invalid GHX gameplay page");
    const auto p=impl_->fingerprints.at(index);
    impl_->source->resume(p.cursor);impl_->current=index;impl_->ordinal=p.first;
    impl_->finished=false;impl_->cache.clear();return impl_->load();
}
size_t GhxGameplaySource::seek(double target) {
    require(impl_->sorted&&std::isfinite(target),"GHX seek requires finite time and ordered records");
    auto index=impl_->fingerprints.partition([&](const auto& page){return page.maxStart<target;});
    if(index==impl_->fingerprints.size())--index;
    const auto& v=restorePage(index);
    return size_t(std::lower_bound(v.begin(),v.end(),target,[](const GhxPageNote& n,double t){return n.note.time<t;})-v.begin());
}
size_t GhxGameplaySource::seekOrdinal(uint64_t ordinal){
    require(ordinal<count(),"GHX physical ordinal outside archive");
    auto after=impl_->fingerprints.partition([&](const auto& page){return page.first<=ordinal;});
    require(after>0,"GHX ordinal index missing prefix");
    const auto& page=restorePage(after-1);
    require(!page.empty()&&ordinal>=page.front().id&&ordinal-page.front().id<page.size(),"GHX ordinal index mismatch");
    auto row=size_t(ordinal-page.front().id);
    require(page[row].id==ordinal,"GHX physical ordinal mismatch");
    return row;
}
const std::vector<GhxPageNote>& GhxGameplaySource::currentPage() const{return impl_->cache;}
uint64_t GhxGameplaySource::currentOrdinal() const{return impl_->ordinal-impl_->cache.size();}
std::vector<GhxPageNote> GhxGameplaySource::crossingAt(double target,size_t maxRecords) {
    require(impl_->sorted&&std::isfinite(target)&&maxRecords>0&&maxRecords<=65536,"invalid GHX crossing query");
    auto first=impl_->fingerprints.partition([&](const auto& p){return p.prefixEnd<=target;});
    auto cursor=impl_->source->cursor();auto index=impl_->current;auto ordinal=impl_->ordinal;
    bool done=impl_->finished;auto saved=std::move(impl_->cache);
    auto restore=[&] {
        impl_->source->resume(cursor);impl_->current=index;impl_->ordinal=ordinal;
        impl_->finished=done;impl_->cache=std::move(saved);
    };
    std::vector<GhxPageNote> result;
    try {
        for(uint64_t i=first;i<impl_->fingerprints.size();++i) {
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
bool GhxGameplaySource::diskBackedIndex() const{return impl_->fingerprints.diskBacked();}
uint64_t GhxGameplaySource::indexPages() const{return impl_->fingerprints.size();}
std::string GhxGameplaySource::admissionDigest() const{
    Sha256 digest;
    for(uint64_t i=0;i<impl_->fingerprints.size();++i){
        const auto row=impl_->fingerprints.at(i);
        digest.update(row.hash.data(),row.hash.size());
    }
    return digest.finishHex();
}
GhxPageStats GhxGameplaySource::stats() const{return impl_->source->stats();}
}
#endif

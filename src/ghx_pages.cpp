#include "ghx_pages.hpp"
#include <stdexcept>
#include <utility>
#ifdef GH_ENABLE_GHX
#include "ghx/temporal.hpp"
#include "ghxs_source.hpp"
#include <filesystem>
#endif

namespace gh {
#ifdef GH_ENABLE_GHX
struct GhxPageSource::Impl {
    PreparedGhxSource prepared;
    ghx::TemporalReader reader;
    ghx::PagePosition position;
    std::string begin,end;
    ghx::QueryMode mode=ghx::QueryMode::starts;
    bool ready=false;
    Impl(const std::string& path,GhxPageOptions o,const GhxAdmissionVisitor& admission,const GhxMetadataVisitor& metadata,const GhxSectionPageVisitor& sections):
        prepared(std::filesystem::path(std::u8string(path.begin(),path.end())),o.maxNotes),
        reader(prepared.path(),
               ghx::StreamingOptions{o.maxNotes,o.cacheBytes,o.indexBytes,false,o.workers,true,o.validationWorkers,o.validationBufferBytes},{},
               admission?ghx::AddressedVisitor([&](size_t block,uint64_t row,size_t offset,const ghx::NoteRecord& n){admission({block,row,false,offset},n.section,n.json);}):ghx::AddressedVisitor{},metadata,sections) {
        if(!reader.fully_verified())throw std::runtime_error("GHX page index not verified");
    }
};
GhxPageSource::GhxPageSource(const std::string& path,GhxPageOptions options,const GhxAdmissionVisitor& admission,const GhxMetadataVisitor& metadata,const GhxSectionPageVisitor& sections):
    impl_(std::make_unique<Impl>(path,options,admission,metadata,sections)){}
GhxPageSource::~GhxPageSource()=default;
uint64_t GhxPageSource::notes() const{return impl_->reader.notes();}
size_t GhxPageSource::blocks() const{return impl_->reader.blocks();}
const std::string& GhxPageSource::manifestJson() const{return impl_->reader.manifest_json();}
unsigned GhxPageSource::revision() const{return impl_->reader.revision();}
uint64_t GhxPageSource::sections() const{return impl_->reader.sections();}
uint64_t GhxPageSource::sectionPages() const{return impl_->reader.section_pages();}
size_t GhxPageSource::sectionPageRows() const{return impl_->reader.section_page_rows();}
std::string GhxPageSource::sectionPageJson(uint64_t page){return impl_->reader.section_page_json(page);}
void GhxPageSource::reset(std::string begin,std::string end,bool overlaps) {
    // Validate syntax and interval ordering even on an empty chart, without
    // decoding blocks. A bad reset leaves the prior cursor unchanged.
    impl_->reader.prefetch(begin,end,0);
    impl_->begin=std::move(begin);impl_->end=std::move(end);
    impl_->mode=overlaps?ghx::QueryMode::overlaps:ghx::QueryMode::starts;
    impl_->position={};impl_->ready=true;
}
GhxPage GhxPageSource::next(size_t maxRecords,size_t maxRawBytes) {
    if(!impl_->ready)throw std::runtime_error("GHX page source needs reset");
    if(!maxRecords || maxRecords>65536 || !maxRawBytes || maxRawBytes>(8u<<20))
        throw std::runtime_error("GHX page budget outside supported range");
    GhxPage result;
    auto next=impl_->reader.page(impl_->begin,impl_->end,impl_->position,maxRecords,maxRawBytes,
        [&](ghx::RecordAddress id,const ghx::NoteRecord& note) {
            result.records.push_back({id.block,id.row,note.section,std::string(note.json)});
            result.rawBytes+=8+note.json.size();
        },impl_->mode);
    result.done=next.done;impl_->position=next;
    return result;
}
GhxPageCursor GhxPageSource::cursor() const {
    if(!impl_->ready)throw std::runtime_error("GHX page source needs reset");
    const auto& p=impl_->position;return {p.next.block,p.next.row,p.done,p.byte_offset};
}
void GhxPageSource::resume(GhxPageCursor p) {
    if(!impl_->ready||p.block>blocks())throw std::runtime_error("invalid GHX continuation");
    impl_->position={{p.block,p.row},p.done,p.byteOffset};
}
void GhxPageSource::prefetch(size_t maxBlocks) {
    if(!impl_->ready)throw std::runtime_error("GHX page source needs reset");
    if(maxBlocks>4)throw std::runtime_error("GHX prefetch limit is four blocks");
    impl_->reader.prefetch(impl_->begin,impl_->end,maxBlocks,impl_->mode);
}
GhxPageStats GhxPageSource::stats() const {
    auto s=impl_->reader.stats();
    return {s.hits,s.misses,s.decoded_blocks,s.evictions,s.cached_bytes,s.cached_blocks};
}
void GhxPageSource::clearCache(){impl_->reader.clear_cache();}
#else
struct GhxPageSource::Impl {};
GhxPageSource::GhxPageSource(const std::string&,GhxPageOptions,const GhxAdmissionVisitor&,const GhxMetadataVisitor&,const GhxSectionPageVisitor&){
    throw std::runtime_error("GHX support disabled");
}
GhxPageSource::~GhxPageSource()=default;
uint64_t GhxPageSource::notes() const{return 0;}
size_t GhxPageSource::blocks() const{return 0;}
const std::string& GhxPageSource::manifestJson() const{throw std::runtime_error("GHX support disabled");}
unsigned GhxPageSource::revision() const{return 0;}
uint64_t GhxPageSource::sections() const{return 0;}
uint64_t GhxPageSource::sectionPages() const{return 0;}
size_t GhxPageSource::sectionPageRows() const{return 0;}
std::string GhxPageSource::sectionPageJson(uint64_t){throw std::runtime_error("GHX support disabled");}
void GhxPageSource::reset(std::string,std::string,bool){throw std::runtime_error("GHX support disabled");}
GhxPage GhxPageSource::next(size_t,size_t){throw std::runtime_error("GHX support disabled");}
GhxPageCursor GhxPageSource::cursor() const{throw std::runtime_error("GHX support disabled");}
void GhxPageSource::resume(GhxPageCursor){throw std::runtime_error("GHX support disabled");}
void GhxPageSource::prefetch(size_t){throw std::runtime_error("GHX support disabled");}
GhxPageStats GhxPageSource::stats() const{return {};}
void GhxPageSource::clearCache(){}
#endif
}

#pragma once
#include <cstddef>
#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <cstdint>
#include <memory>
#include <functional>
#include <string_view>
#include <string>
#include <vector>

namespace gh {
struct GhxPageOptions {
    // Explicit admission limit, not a resident note limit. Construction
    // performs a full verification pass without retaining all records.
    uint64_t maxNotes=1000000000ULL;
    size_t cacheBytes=32u<<20;
    size_t indexBytes=64u<<20;
    unsigned workers=2;
    // Separate memory budget for gameplay page fingerprints. Zero forces disk.
    size_t gameplayIndexBytes=32u<<20;
    // Logical charge for resident interpreted section metadata (rev6/7).
    size_t sectionMetadataBytes=64u<<20;
    bool diskSectionTimeline=false; // opt-in native-only rev6/7 timeline
    unsigned validationWorkers=1;
    size_t validationBufferBytes=64u<<20;
};
// Desktop opt-in only. CLI tools continue to use explicit flags and the
// ordinary default. Reject malformed or zero limits, never silently wrap.
inline uint64_t ghxParseAdmissionLimit(std::string_view text){
    uint64_t value=0;
    const auto r=std::from_chars(text.data(),text.data()+text.size(),value);
    if(text.empty()||r.ec!=std::errc{}||r.ptr!=text.data()+text.size()||!value)
        throw std::runtime_error("invalid GHX_MAX_NOTES (expected positive uint64)");
    return value;
}
inline GhxPageOptions ghxDesktopAdmission(){
    GhxPageOptions o;
    if(const char* limit=std::getenv("GHX_MAX_NOTES"))o.maxNotes=ghxParseAdmissionLimit(limit);
    if(const char* limit=std::getenv("GHX_SECTION_METADATA_BYTES")){
        uint64_t value=0;std::string_view text(limit);
        auto r=std::from_chars(text.data(),text.data()+text.size(),value);
        if(text.empty()||r.ec!=std::errc{}||r.ptr!=text.data()+text.size()||!value||value>SIZE_MAX)
            throw std::runtime_error("invalid GHX_SECTION_METADATA_BYTES (expected positive native-size integer)");
        o.sectionMetadataBytes=size_t(value);
    }
    if(const char* disk=std::getenv("GHX_DISK_SECTIONS")){
        std::string_view flag(disk);if(flag!="0"&&flag!="1")throw std::runtime_error("GHX_DISK_SECTIONS must be 0 or 1");
        o.diskSectionTimeline=flag=="1";
    }
    return o;
}
struct GhxPageRecord {
    size_t block=0;
    uint64_t row=0;
    uint32_t section=0;
    std::string json;
    bool replacement=false,appended=false; // effective editor view only
};
struct GhxPage {
    std::vector<GhxPageRecord> records;
    size_t rawBytes=0;
    bool done=false;
};
// Internal continuation for the same immutable query; never deserialize untrusted tokens.
struct GhxPageCursor {size_t block=0;uint64_t row=0;bool done=false;size_t byteOffset=0;};
using GhxAdmissionVisitor=std::function<void(GhxPageCursor,uint32_t,std::string_view)>;
using GhxMetadataVisitor=std::function<void(std::string_view)>;
using GhxSectionPageVisitor=std::function<void(uint64_t,std::string_view)>;
struct GhxPageStats {
    uint64_t hits=0,misses=0,decodedBlocks=0,evictions=0;
    size_t cachedBytes=0,cachedBlocks=0;
};
// Thread-confined immutable-file reader. Call reset() for a new seek.
// Pages preserve archive order and exact JSON. A failed next() never advances
// the cursor; returned pages are owned by the caller.
class GhxPageSource {
public:
    explicit GhxPageSource(const std::string& path,GhxPageOptions options={},const GhxAdmissionVisitor& admission={},const GhxMetadataVisitor& metadata={},const GhxSectionPageVisitor& sections={});
    ~GhxPageSource();
    GhxPageSource(const GhxPageSource&)=delete;
    GhxPageSource& operator=(const GhxPageSource&)=delete;
    uint64_t notes() const;
    size_t blocks() const;
    const std::string& manifestJson() const;
    unsigned revision() const;
    uint64_t sections() const;
    uint64_t sectionPages() const;
    size_t sectionPageRows() const;
    // Exact authenticated metadata page, without materializing other sections.
    std::string sectionPageJson(uint64_t page);
    void reset(std::string begin,std::string end,bool overlaps=false);
    GhxPage next(size_t maxRecords=65536,size_t maxRawBytes=8u<<20);
    GhxPageCursor cursor() const;
    void resume(GhxPageCursor cursor);
    void prefetch(size_t maxBlocks=4);
    GhxPageStats stats() const;
    void clearCache();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

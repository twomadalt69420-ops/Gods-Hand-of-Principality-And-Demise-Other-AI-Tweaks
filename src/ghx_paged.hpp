#pragma once
#include "chart.hpp"
#include "ghx_pages.hpp"
#include <memory>
#include <vector>
namespace gh {
struct GhxPageNote {uint64_t id; Note note;};
class GhxGameplaySource {
public:
    GhxGameplaySource(const std::string& path,const std::string& difficulty="Normal",
                      bool extraKeys=true,GhxPageOptions opts={},size_t rows=8192);
    ~GhxGameplaySource();
    GhxGameplaySource(const GhxGameplaySource&)=delete;
    GhxGameplaySource& operator=(const GhxGameplaySource&)=delete;
    const Chart& metadata() const;
    uint64_t count() const;
    bool chronological() const;
    Count normalPlayerNotes() const;
    Count normalOpponentNotes() const;
    const std::vector<GhxPageNote>& next();
    bool done() const;
    void restart(); // retain verified metadata; reread and fingerprint pages
    uint64_t nextPageIndex() const;
    const std::vector<GhxPageNote>& restorePage(uint64_t pageIndex);
    // Return page-local offset of first head >= target; original physical IDs retained.
    size_t seek(double target);
    // Locate an exact global physical ordinal, independent of timestamp.
    size_t seekOrdinal(uint64_t ordinal);
    const std::vector<GhxPageNote>& currentPage() const;
    uint64_t currentOrdinal() const;
    // Read-only crossing sustains (head < target < end). Does not move the gameplay cursor.
    std::vector<GhxPageNote> crossingAt(double target,size_t maxRecords=65536);
    size_t cachedNotes() const;
    bool diskBackedIndex() const;
    uint64_t indexPages() const;
    // Ordered digest of all admission page fingerprints (includes physical record identity).
    std::string admissionDigest() const;
    GhxPageStats stats() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

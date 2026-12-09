#pragma once
#include "ghx_pages.hpp"
#include "ghx/writer.hpp"
#include <filesystem>
#include <memory>
#include <optional>
namespace gh {
struct GhxEditAddress {
    size_t block=0;uint64_t row=0;
    // SIZE_MAX is reserved for session-local inserted record identities.
    bool appended() const noexcept {return block==SIZE_MAX;}
    bool operator<(const GhxEditAddress& o) const {
        return block<o.block||(block==o.block&&row<o.row);
    }
};
// In-process cursor valid only for the same query and journal state.
struct GhxEditViewCursor {
    GhxPageCursor original{};
    size_t overlay=0;
    uint64_t generation=0;
    bool originalDone=false;
};
struct GhxEditOptions {
    GhxPageOptions reader{};
    size_t maxEdits=100000;
    size_t editBytes=64u<<20;
    size_t historySteps=512;
    size_t historyBytes=16u<<20;
};
struct GhxEditReport {
    uint64_t original=0,removed=0,added=0,replaced=0,written=0;
    uint64_t reusedBlocks=0,reusedRecords=0;
    unsigned revision=0; // 0 for JSON; reuse counters refer to baseline pass
};
// Thread-confined transactional editor. Source must stay immutable.
// Original addresses remain stable; inserted addresses use {SIZE_MAX,id}.
// IDs are monotonic within the editor session, never reused after deletion,
// undo, divergent edits or clear. Saving does not serialize these IDs.
class GhxEditor {
public:
    explicit GhxEditor(const std::filesystem::path&,GhxEditOptions={});
    ~GhxEditor();
    GhxEditor(const GhxEditor&)=delete;
    GhxEditor& operator=(const GhxEditor&)=delete;
    uint64_t count() const;
    uint64_t admissionLimit() const;
    unsigned sourceRevision() const;
    size_t sourceDirectoryGroups() const; // 0 for ungrouped layouts
    size_t sourcePageRows() const; // 0 for flat revisions
    uint64_t sourceSections() const;
    size_t sourceSectionPageRows() const;
    std::string sourceSectionPage(uint64_t page);
    double audioOffsetMs() const; // playback projection only
    std::optional<std::string> songField(std::string_view key) const;
    void setSongField(std::string_view key,std::string json);
    std::vector<std::string> events() const;
    void replaceEvent(size_t index,std::string json);
    void eraseEvent(size_t index);
    void appendEvent(std::string json);
    size_t edits() const;
    size_t editBytes() const;
    void reset(std::string begin,std::string end,bool overlaps=true);
    GhxPage next(size_t rows=512);
    // In-process continuation for the current original query only.
    GhxPageCursor cursor() const;
    void resume(GhxPageCursor);
    // Unchanged matching originals, then matching replacements and appends.
    // Not sorted by time or saved-file order. Appends have session-stable IDs.
    // Successful journal mutations invalidate the effective query.
    void resetEffective(std::string begin,std::string end,bool overlaps=true);
    GhxPage nextEffective(size_t rows=512);
    GhxEditViewCursor effectiveCursor() const;
    void resumeEffective(GhxEditViewCursor);
    // Inspect exact original record, independently of the current query.
    GhxPageRecord original(GhxEditAddress);
    std::optional<std::string> effective(GhxEditAddress);
    // Overlay on a record already returned by this editor's original query.
    std::optional<std::string> preview(const GhxPageRecord&) const;
    void replace(GhxEditAddress,std::string json);
    void erase(GhxEditAddress);
    // One atomic history step, including mixed original/inserted identities.
    void eraseMany(const std::vector<GhxEditAddress>&);
    void shiftMany(const std::vector<GhxEditAddress>&,int64_t deltaMs);
    void transformMany(const std::vector<GhxEditAddress>&,int64_t timeDelta,int64_t laneDelta,int64_t sustainDelta);
    void revert(GhxEditAddress); // original addresses only; use erase/undo for inserts
    // Append one explicit record; returns its session-stable address.
    GhxEditAddress append(uint32_t section,std::string json);
    // History is bounded independently of the active edit journal. Clear is a barrier.
    bool undo();
    bool redo();
    size_t undoSteps() const;
    size_t redoSteps() const;
    void clear();
    // Fresh destination only. Stream, verify, then publish by no-overwrite link.
    // Optional reuse preserves compressed bytes of unmodified source blocks,
    // rather than applying the requested compression profile to those blocks.
    GhxEditReport save(const std::filesystem::path&,ghx::WriterOptions={},bool reuseUnchanged=false,bool trainModels=false,bool forceModels=false);
    GhxEditReport exportJson(const std::filesystem::path&);
private:
    GhxEditReport exportPagedJson(const std::filesystem::path&);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

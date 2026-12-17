#pragma once
#include "ghx_chart.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <ostream>
#include <stdexcept>

namespace gh {
// Only feed this writer physical cells, before any gameplay sorting or stacking.
struct PhysicalGhx {
    std::ostream& out;
    uint64_t limit;
    std::function<void(uint64_t,uint64_t)> progress;
    uint64_t expected = 0, seen = 0;
    void begin(uint64_t count) {
        if (!count || count > limit) throw std::runtime_error("physical note count outside GHX admission limit");
        expected = count;
        progress(0, count);
    }
    void note() {
        if (seen >= expected) throw std::runtime_error("more physical notes than declared");
        if (!(++seen & 1023)) progress(seen, expected);
    }
};
#ifdef GH_ENABLE_GHX
using PhysicalImport = bool (*)(const std::string&, PhysicalGhx&, std::string&);
bool stageThrNotes(const std::string&, PhysicalGhx&, std::string&);
bool writePhysicalGhx(const std::string&, const std::string&, PhysicalImport, std::string&, GhxWriteStats*);
void exportPhysicalGhx(const std::filesystem::path&, const std::filesystem::path&,
                       const std::function<void(PhysicalGhx&)>&, GhxProgress*, GhxWriteStats*);
#endif
}  // namespace gh

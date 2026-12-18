#pragma once

#include "chart_stream.hpp"
#include "json.hpp"
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace gh::ghx_detail {

struct GameplayNote {
    double time = 0, length = 0;
    int lane = 0;
    std::string type;
    bool alt = false;
};

// Only called after the archive reader validates the complete note token.
// Up to 15 unsigned digits convert exactly to double. Keep decimal, typed
// and extended records on the engine parser with its usual rounding rules.
inline bool integerTriplet(std::string_view raw, GameplayNote& out) {
    if (raw.size() < 7 || raw.size() > 38 || raw.front() != '[' || raw.back() != ']') return false;
    std::uint64_t values[3]{};
    std::size_t p = 1;
    for (unsigned field = 0; field < 3; ++field) {
        const auto start = p;
        while (raw[p] >= '0' && raw[p] <= '9') {
            if (p - start == 15) return false;
            values[field] = values[field] * 10 + unsigned(raw[p++] - '0');
        }
        if (p == start || (p - start > 1 && raw[start] == '0')) return false;
        if (raw[p] != (field == 2 ? ']' : ',')) return false;
        ++p;
    }
    if (p != raw.size() || values[1] >= kNoteDataValues) return false;
    out = {double(values[0]), double(values[2]), int(values[1]), {}, false};
    return true;
}

inline GameplayNote parseRecord(std::string_view raw, json::Document& doc) {
    GameplayNote out;
    if (integerTriplet(raw, out)) return out;
    if (!doc.parse(raw)) throw std::runtime_error("invalid GHX note JSON");
    const auto& n = doc.root();
    if (n.type != json::Type::Array || doc.size(n) < 3 || doc.size(n) > 4)
        throw std::runtime_error("unsupported GHX note fields (gameplay supports three or four)");
    for (std::size_t i = 0; i < 3; ++i)
        if (doc.at(n, i).type != json::Type::Number) throw std::runtime_error("GHX numeric field expected");
    const double t = doc.at(n, 0).num, d = doc.at(n, 1).num, l = doc.at(n, 2).num;
    if (!std::isfinite(t) || !std::isfinite(d) || d < 0 || d >= kNoteDataValues || std::floor(d) != d ||
        !std::isfinite(l) || l < 0 || l > std::numeric_limits<float>::max() || !std::isfinite(t + double(float(l))))
        throw std::runtime_error("GHX note outside engine numeric range");
    if (l != 0 && float(l) == 0) throw std::runtime_error("GHX sustain below gameplay float range");
    out.time = t;
    out.length = l;
    out.lane = int(d);
    if (doc.size(n) == 4) {
        const auto& v = doc.at(n, 3);
        if (v.type == json::Type::String) out.type = doc.str(v);
        else if (v.type == json::Type::Bool) out.alt = v.b;
        else if (v.type != json::Type::Null) throw std::runtime_error("unsupported GHX note type");
    }
    return out;
}

}  // namespace gh::ghx_detail

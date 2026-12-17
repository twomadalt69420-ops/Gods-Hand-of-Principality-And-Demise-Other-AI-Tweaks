#pragma once
#include <filesystem>
#include <cstdint>
#include <string_view>
#include <stdexcept>
#include <fstream>
#ifdef GH_ENABLE_GHX
#include <cstdlib>
#include <random>
#include "ghx/strict_transport.hpp"
#include "ghx_pages.hpp"
#include "../third_party/ghx/src/limits.hpp"
#endif

namespace gh {
inline bool isGhxsExtension(std::string_view name) {
    constexpr std::string_view suffix = ".ghxs";
    if (name.size() < suffix.size()) return false;
    name.remove_prefix(name.size() - suffix.size());
    for (std::size_t i = 0; i < name.size(); ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        if (c != suffix[i]) return false;
    }
    return true;
}

// Keep one private ordinary archive alive for the lifetime of a paged
// session. Prefetch workers reopen that file, never the outer transport.
class PreparedGhxSource {
    using Path = std::filesystem::path;
    struct Scratch {
        Path directory;
        ~Scratch() {
            if (directory.empty()) return;
            std::error_code ec;
            std::filesystem::remove(directory / "play.ghx", ec);
            std::filesystem::remove(directory, ec);
        }
    } scratch;
    Path file;
public:
    PreparedGhxSource(const PreparedGhxSource&) = delete;
    PreparedGhxSource& operator=(const PreparedGhxSource&) = delete;
    const Path& path() const noexcept { return file; }
    PreparedGhxSource(const Path& source, std::uint64_t notes) : file(source) {
        const auto ext = source.extension().u8string();
        if (!isGhxsExtension(std::string(ext.begin(),ext.end()))) return;
#ifdef GH_ENABLE_GHX
        namespace fs = std::filesystem;
        std::ifstream input(source,std::ios::binary);
        if (!input) throw std::runtime_error("cannot open GHXS");
        const auto env = std::getenv("GHX_MAX_ARCHIVE_BYTES");
        const auto cap = env ? ghxParseAdmissionLimit(env) : (8ull << 30);
        const auto records = std::getenv("GHX_MAX_RECORD_BYTES");
        const auto raw = records ? ghxParseAdmissionLimit(records) : cap;
        const ghx::research::V10ProjectionLimits limits{
            cap,cap,notes,notes,ghx::limits::manifest_bytes(),ghx::limits::manifest_nodes(),raw};
        const auto parent = fs::temp_directory_path();
        std::random_device random;
        for (int attempt=0; attempt<64; ++attempt) {
            auto dir = parent / ("ghxs-" + std::to_string(random()) + "-" + std::to_string(random()));
            if (!fs::create_directory(dir)) continue;
            scratch.directory = std::move(dir);
            break;
        }
        if (scratch.directory.empty()) throw std::runtime_error("cannot reserve GHXS scratch directory");
#ifndef _WIN32
        fs::permissions(scratch.directory,fs::perms::owner_all,fs::perm_options::replace);
#endif
        file = scratch.directory / "play.ghx";
        std::ofstream out(file,std::ios::binary);
        if (!out) throw std::runtime_error("cannot create GHXS gameplay cache");
        ghx::research::restore_v10_ghx(input,limits,out,cap);
        out.close();
        if (!out) throw std::runtime_error("cannot finish GHXS gameplay cache");
#else
        (void)notes;
        throw std::runtime_error("GHXS playback requires GH_ENABLE_GHX");
#endif
    }
};
}

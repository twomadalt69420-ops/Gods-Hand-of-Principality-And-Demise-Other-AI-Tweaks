// Filesystem failures must not leave the editor's chart formats out of sync.
#include "editor_save.hpp"
#include <fstream>
#include <iostream>
#ifdef __linux__
#include <csignal>
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;
using gh::editor_files::Save;

static void check(bool ok) {
    if (!ok) throw std::runtime_error("editor save test failed");
}
static void write(const fs::path& path, const char* text) {
    std::ofstream out(path);
    out << text;
    out.close();
    check(bool(out));
}
static std::string read(const fs::path& path) {
    std::string text;
    std::ifstream in(path);
    std::getline(in, text);
    check(bool(in));
    return text;
}

int main(int argc, char** argv) {
    if (argc != 2 || !fs::create_directory(argv[1])) return 1;
    const fs::path dir = argv[1];
    const auto json = dir / "chart.json", binary = dir / "chart.ghc", events = dir / "events.json", old = dir / "chart.GHB";
    write(json, "original");
    write(binary, "binary");
    write(old, "legacy");
    write(dir / "chart.json.bak", "earliest");
    // Simulate a lost staged file. JSON installs first, GHC publication
    // fails, then both originals and the displaced chart must return.
    bool failed = false;
    try {
        Save save;
        write(save.stage(json), "edited");
        const auto staged = save.stage(binary);
        write(staged, "edited-binary");
        fs::remove(staged);
        save.displace(old);
        save.commit();
    } catch (const fs::filesystem_error&) {
        failed = true;
    }
    check(failed && read(json) == "original" && read(binary) == "binary" && read(old) == "legacy");
    check(read(dir / "chart.json.bak") == "earliest" && !fs::exists(dir / "chart.ghc.bak"));
    check(!fs::exists(dir / "chart.GHB.bak"));
    // A new file has no previous version to restore.
    failed = false;
    try {
        Save save;
        write(save.stage(events), "new");
        save.stage(json);
        save.commit();
    } catch (const fs::filesystem_error&) {
        failed = true;
    }
    check(failed && !fs::exists(events) && read(json) == "original");
    // Existing backups are not overwritten or removed, including at the former limit.
    for (int i = 1; i < 1000; ++i)
        write(dir / ("chart.GHB.bak" + (i == 1 ? std::string() : std::to_string(i))), "keep");
    {
        Save save;
        write(save.stage(json), "edited");
        write(save.stage(binary), "updated");
        write(save.stage(events), "events");
        save.displace(old);
        save.commit();
    }
    check(read(json) == "edited" && read(binary) == "updated" && read(events) == "events");
    check(!fs::exists(old) && read(dir / "chart.GHB.bak1000") == "legacy");
    check(read(dir / "chart.GHB.bak999") == "keep" && read(dir / "chart.GHB.bak") == "keep");
    check(read(dir / "chart.json.bak") == "earliest" && read(dir / "chart.ghc.bak") == "binary");
    check(read(dir / "chart.json.bak2") == "original");
    // A change during staging, including deletion, must abort the whole save.
    auto snapshot = [](const fs::path& path) {
        if (path.empty() || read(path) != "events") throw std::runtime_error("stale events");
    };
    for (bool remove : {false, true}) {
        Save save;
        write(save.stage(json), "next");
        write(save.stage(events, snapshot), "stale");
        if (remove) fs::remove(events);
        else write(events, "concurrent");
        failed = false;
        try { save.commit(); } catch (const std::runtime_error&) { failed = true; }
        check(failed && read(json) == "edited");
        check(remove ? !fs::exists(events) : read(events) == "concurrent");
        write(events, "events");
    }
    {
        Save save;
        int checks = 0;
        write(save.stage(events, [&](const fs::path& path) {
            if (++checks == 2) write(path, "late change");
            snapshot(path);
        }), "stale");
        failed = false;
        try { save.commit(); } catch (const std::runtime_error&) { failed = true; }
        check(failed && checks == 2 && read(events) == "late change");
        write(events, "events");
    }
    for (bool links : {true, false}) {
        Save save(links);
        const std::string payload(17000, 'a');
        write(save.stage(events, snapshot), payload.c_str());
        save.stage(json); // second installation fails after a guarded publication
        failed = false;
        try { save.commit(); } catch (const fs::filesystem_error&) { failed = true; }
        check(failed && read(events) == "events" && read(json) == "edited");
    }
#ifdef __linux__
    // A copy may fail after exclusive creation, including during fclose.
    for (bool existing : {false, true}) {
        Save save(false);
        const auto dest = existing ? events : dir / "fresh.ghx";
        write(save.stage(dest, [](const fs::path&) {}), std::string(4096, 'z').c_str());
        struct rlimit original{};
        check(getrlimit(RLIMIT_FSIZE, &original) == 0);
        auto small = original;
        small.rlim_cur = 1024;
        auto previous = std::signal(SIGXFSZ, SIG_IGN);
        check(setrlimit(RLIMIT_FSIZE, &small) == 0);
        failed = false;
        try { save.commit(); } catch (const std::runtime_error&) { failed = true; }
        check(setrlimit(RLIMIT_FSIZE, &original) == 0);
        std::signal(SIGXFSZ, previous);
        check(failed && (existing ? read(dest) == "events" : !fs::exists(dest)));
        check(!fs::exists(dir / "events.json.bak"));
    }
#endif
    // A concurrent creator owns the new destination, even if its opening
    // bytes happen to match what was staged.
    for (bool links : {true, false}) {
        Save save(links);
        const auto dest = dir / "new.ghx";
        write(save.stage(dest, [&](const fs::path& path) {
            check(path.empty());
            write(dest, "theirs");
        }), "theirs too");
        failed = false;
        try { save.commit(); } catch (const fs::filesystem_error&) { failed = true; }
        check(failed && read(dest) == "theirs");
        fs::remove(dest);
    }
    {
        Save save;
        write(save.stage(events, snapshot), "after");
        save.commit();
        check(read(events) == "after" && read(dir / "events.json.bak") == "events");
    }
    {
        const auto lock = dir / ".gh-save-lock";
        fs::create_directory(lock);
        write(lock / "recovery.txt", "earlier transaction");
        Save save;
        write(save.stage(json), "lost");
        failed = false;
        try { save.commit(); } catch (const std::runtime_error&) { failed = true; }
        check(failed && read(json) == "edited" && read(lock / "recovery.txt") == "earlier transaction");
        fs::remove_all(lock);
    }
    for (const auto& entry : fs::directory_iterator(dir))
        check(entry.is_regular_file());
    fs::remove_all(dir);
    std::cout << "Editor save rollback, original backups and publication passed\n";
}

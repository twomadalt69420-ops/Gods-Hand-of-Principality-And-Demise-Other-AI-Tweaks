// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

// Song audio decoded while it plays (audio_decode.cpp): the streamed samples
// match the file, resampling, decoding where the song plays first, and long
// tracks keeping only a window in memory. Built when raylib (whose decoders
// these are) is part of the build.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "audio.hpp"
#include "audio_decode.hpp"
#include "process.hpp"
#include "render_mode.hpp"
#include "settings.hpp"
#include "sysinfo.hpp"

using namespace gh;
namespace fs = std::filesystem;

extern int g_fail, g_pass;
#define ACHECK(cond)                                                             \
    do {                                                                         \
        if (cond) ++g_pass;                                                      \
        else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

namespace {

int16_t sampleL(size_t k) { return int16_t(int((k * 7) % 65536) - 32768); }
int16_t sampleR(size_t k) { return int16_t(int((k * 13 + 5) % 65536) - 32768); }
int16_t sampleM(size_t k) { return int16_t(int((k * 3) % 20000) - 10000); }

bool writeTestWav(const std::string& path, unsigned rate, unsigned ch, size_t frames, bool stereoPattern) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const uint32_t bytes = uint32_t(frames * ch * 2);
    auto w32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto w16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f);
    w32(36 + bytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    w32(16); w16(1); w16(uint16_t(ch)); w32(rate); w32(rate * ch * 2); w16(uint16_t(ch * 2)); w16(16);
    std::fwrite("data", 1, 4, f);
    w32(bytes);
    std::vector<int16_t> d(frames * ch);
    for (size_t k = 0; k < frames; ++k) {
        if (stereoPattern) {
            d[k * ch] = sampleL(k);
            d[k * ch + 1] = sampleR(k);
        } else {
            d[k * ch] = sampleM(k);
        }
    }
    std::fwrite(d.data(), 2, d.size(), f);
    return std::fclose(f) == 0;
}

// Waits until block b of the stream is decoded (or 5 s pass).
bool waitBlock(const PcmStream& s, size_t b) {
    for (int i = 0; i < 1000; ++i) {
        if (s.get(b)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

bool waitFinished(const PcmStream& s) {
    for (int i = 0; i < 1000 && !s.finished.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return s.finished.load();
}

void testStreamExact(const std::string& dir) {
    // Stereo at 44.1 kHz: every streamed frame is the file's.
    const std::string path = dir + "/stereo.wav";
    const size_t frames = 100000;
    ACHECK(writeTestWav(path, 44100, 2, frames, true));
    auto pcm = openAudioStream(path, 0.5);
    ACHECK(pcm && pcm->stream);
    if (!pcm || !pcm->stream) return;
    ACHECK(pcm->frames() == frames);
    ACHECK(pcm->channels == 2);
    const PcmStream& s = *pcm->stream;
    // Decoding starts where playing will (half way), then does the rest.
    ACHECK(waitFinished(s));
    bool same = true;
    for (size_t k = 0; k < frames && same; ++k) {
        const size_t b = k / PcmStream::kBlockFrames, o = k % PcmStream::kBlockFrames;
        const int16_t* p = s.get(b);
        same = p && p[o * 2] == sampleL(k) && p[o * 2 + 1] == sampleR(k);
    }
    ACHECK(same);
    ACHECK(s.ready(0, frames));

    // The whole-file decoder gives the same samples.
    Pcm whole;
    std::string err;
    ACHECK(decodeAudioFile(path, whole, err, size_t(1) << 30));
    ACHECK(whole.frames() == frames && whole.channels == 2 && !whole.stream);
    ACHECK(whole.data.size() == frames * 2 && whole.data[2 * 777] == sampleL(777) && whole.data[2 * 777 + 1] == sampleR(777));
    ACHECK(!decodeAudioFile(path, whole, err, 1000) && !err.empty());  // over the limit: refused, with a reason

    // A streamed track written back as WAV is decoded again from its file.
    const std::string back = dir + "/back.wav";
    ACHECK(writeWavFile(back, *pcm));
    Pcm again;
    ACHECK(decodeAudioFile(back, again, err, size_t(1) << 30));
    ACHECK(again.data == whole.data);
}

void testResample(const std::string& dir) {
    // Mono at 22.05 kHz: twice the frames at 44.1 kHz, linearly interpolated.
    const std::string path = dir + "/mono22.wav";
    const size_t frames = 50000;
    ACHECK(writeTestWav(path, 22050, 1, frames, false));
    auto pcm = openAudioStream(path);
    ACHECK(pcm && pcm->stream);
    if (!pcm || !pcm->stream) return;
    ACHECK(pcm->frames() == frames * 2);
    ACHECK(pcm->channels == 1);
    ACHECK(waitFinished(*pcm->stream));
    bool same = true;
    for (size_t o = 0; o + 2 < frames * 2 && same; ++o) {
        const size_t i = o / 2;
        const int a = sampleM(i), b = sampleM(i + 1);
        const int want = (o % 2) ? a + ((b - a) * 22050) / 44100 : a;
        const int16_t* p = pcm->stream->get(o / PcmStream::kBlockFrames);
        same = p && p[o % PcmStream::kBlockFrames] == want;
        if (!same) std::printf("  resample differs at %zu: %d vs %d\n", o, p ? p[o % PcmStream::kBlockFrames] : -1, want);
    }
    ACHECK(same);
}

void testWindow(const std::string& dir) {
    // A track too long to keep whole: decoded around the play position only.
    const std::string path = dir + "/long.wav";
    const size_t frames = 6000000;  // 367 blocks
    ACHECK(writeTestWav(path, 44100, 1, frames, false));
    auto pcm = openAudioStream(path, 0.0, 1 << 20);
    ACHECK(pcm && pcm->stream && pcm->stream->windowed);
    if (!pcm || !pcm->stream) return;
    PcmStream& s = *pcm->stream;
    const size_t B = PcmStream::kBlockFrames;
    ACHECK(waitBlock(s, PcmStream::kAheadBlocks - 1));  // the window ahead of the start fills...
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    ACHECK(!s.get(PcmStream::kAheadBlocks + 5));         // ...and stops there
    ACHECK(s.inMemory.load() <= PcmStream::kAheadBlocks + 1);

    // A jump far ahead (a seek): that part comes next.
    s.playPos.store(300 * B + 123);
    ACHECK(waitBlock(s, 300));
    ACHECK(waitBlock(s, s.blocks - 1));
    const int16_t* p = s.get(300);
    ACHECK(p && p[0] == sampleM(300 * B) && p[B - 1] == sampleM(301 * B - 1));
    const int16_t* last = s.get(s.blocks - 1);
    const size_t lastFrames = s.framesIn(s.blocks - 1);
    ACHECK(last && lastFrames == frames - (s.blocks - 1) * B && last[lastFrames - 1] == sampleM(frames - 1));

    // Back to the middle: past the memory budget, the blocks far from the
    // play position (the start, the end) go away.
    s.playPos.store(170 * B);
    ACHECK(waitBlock(s, 299));
    bool evicted = false;
    for (int i = 0; i < 400 && !evicted; ++i) {
        evicted = !s.get(0) && !s.get(s.blocks - 1);
        if (!evicted) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ACHECK(evicted);
    ACHECK(s.get(170) && s.get(170 - PcmStream::kBehindBlocks + 1));  // the window stays
    ACHECK(s.inMemory.load() <= PcmStream::kBehindBlocks + PcmStream::kAheadBlocks + 16);

    // Back to the start (a restart): decoded again.
    s.playPos.store(0);
    ACHECK(waitBlock(s, 0));
    p = s.get(0);
    ACHECK(p && p[5] == sampleM(5));
}

void testLoopHold(const std::string& dir) {
    // A long track looping (the Freeplay preview): the loop's start stays in
    // memory while the window moves on, so the jump back never waits.
    const std::string path = dir + "/long.wav";  // written by testWindow
    auto pcm = openAudioStream(path, 0.0, 1 << 20);
    ACHECK(pcm && pcm->stream && pcm->stream->windowed);
    if (!pcm || !pcm->stream) return;
    PcmStream& s = *pcm->stream;
    const size_t B = PcmStream::kBlockFrames;
    s.holdPos.store(2 * B + 100);
    s.playPos.store(300 * B);
    ACHECK(waitBlock(s, 300) && waitBlock(s, s.blocks - 1));
    ACHECK(waitBlock(s, 2) && waitBlock(s, 2 + PcmStream::kHoldBlocks - 1));
    s.playPos.store(170 * B);  // more memory needed: the far blocks go, the held ones stay
    ACHECK(waitBlock(s, 299));
    bool evicted = false;
    for (int i = 0; i < 400 && !evicted; ++i) {
        evicted = !s.get(0) && !s.get(2 + PcmStream::kHoldBlocks);
        if (!evicted) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ACHECK(evicted);
    ACHECK(s.get(2) && s.get(2 + PcmStream::kHoldBlocks - 1));
    const int16_t* p = s.get(2);
    ACHECK(p && p[100] == sampleM(2 * B + 100));
}

void testNotAudio(const std::string& dir) {
    const std::string path = dir + "/notes.txt";
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f) {
        std::fputs("not audio at all", f);
        std::fclose(f);
    }
    ACHECK(!openAudioStream(path));
    Pcm p;
    std::string err;
    ACHECK(!decodeAudioFile(path, p, err, size_t(1) << 30) && err.empty());  // not ours: the caller tries raylib
    ACHECK(!openAudioStream(dir + "/missing.ogg"));
}

void testRenderMode(const std::string& dir) {
    // A second of video gets exactly a second of audio, whatever the frame rate.
    for (int fps : {24, 30, 60, 120, 144, 240}) {
        uint64_t sum = 0;
        unsigned lo = ~0u, hi = 0;
        for (long long k = 0; k < fps * 3; ++k) {
            const unsigned n = renderAudioFrames(k, fps);
            sum += n;
            lo = std::min(lo, n);
            hi = std::max(hi, n);
        }
        ACHECK(sum == 3 * 44100);
        ACHECK(hi - lo <= 1);
    }
    RenderOptions o;
    o.width = 1920;
    o.height = 1080;
    o.fps = 60;
    o.bitrateMbps = 20;
    std::vector<std::string> a = renderVideoArgs(o, "out.mp4");
    auto has = [&](const std::string& x) { return std::find(a.begin(), a.end(), x) != a.end(); };
    ACHECK(has("1920x1080") && has("libx264") && has("20M") && has("vflip") && a.back() == "out.mp4");
    o.encoder = 2;
    a = renderVideoArgs(o, "out.webm");
    ACHECK(has("libvpx-vp9"));
    a = renderMuxArgs(o, "v.webm", "a.wav", "out.webm");
    ACHECK(has("libopus") && has("-shortest") && a.back() == "out.webm");
    ACHECK(renderEncoders().size() == 8 && std::string(renderEncoders()[2].ext) == "webm" && std::string(renderEncoders()[7].label) == "Auto");
    // Lossless (issue #94): RGB by the processor's encoder of each format, the sound in Apple Lossless.
    o.bitrateMbps = 0;
    for (int e : {0, 3, 5, 6}) {
        o.encoder = e;
        a = renderVideoArgs(o, "out.mp4");
        ACHECK(has("libx264rgb") && has("-qp") && has("bgr0") && !has("-b:v") && a.back() == "out.mp4");
    }
    o.encoder = 4;
    a = renderVideoArgs(o, "out.mp4");
    ACHECK(has("libx265") && has("lossless=1:log-level=error") && has("gbrp"));
    o.encoder = 2;
    a = renderVideoArgs(o, "out.webm");
    ACHECK(has("libvpx-vp9") && has("-lossless") && has("gbrp"));
    o.encoder = 0;
    a = renderMuxArgs(o, "v.mp4", "a.wav", "out.mp4");
    ACHECK(has("alac") && !has("aac"));
#if !defined(_WIN32)
    // What is written goes to the program's standard input (here cat, into a file).
    const std::string log = dir + "/pipe.txt";
    PipeProcess p;
    ACHECK(p.start("cat", {}, log));
    ACHECK(p.write("frames go here", 14));
    ACHECK(p.finish() == 0);
    FILE* f = std::fopen(log.c_str(), "rb");
    char buf[32] = {};
    if (f) {
        buf[std::fread(buf, 1, sizeof buf - 1, f)] = 0;
        std::fclose(f);
    }
    ACHECK(std::string(buf) == "frames go here");
    ACHECK(!p.write("x", 1));  // after finish nothing goes anywhere
#endif
}

}  // namespace

// Hitsounds (issue #22): each starts on its note's own sample. In the "cut"
// mode a new one cuts the one still playing (the level does not pile up),
// and a spam of 16 notes a step at 520 BPM sounds as a tone of 554.67 Hz, as
// in FL Studio. Polyphony (issue #36): notes on one tick add up, under a
// limiter or not.
void testHitsounds() {
    Mixer m;  // offline: no sound device needed
    m.setOffline(true);
    m.setHitMode(Mixer::kHitCut);
    auto silent = std::make_shared<Pcm>();
    silent->channels = 2;
    silent->data.assign(size_t(2) * 44100 * 3, 0);
    m.setTracks(silent, nullptr, nullptr);
    std::vector<float> click(400);
    float peak = 0;
    for (size_t i = 0; i < click.size(); ++i) {
        click[i] = float(0.5 * std::sin(2 * 3.14159265358979 * 3000.0 * double(i + 1) / 44100.0) * std::exp(-double(i) / 90.0));
        peak = std::max(peak, std::fabs(click[i]));
    }
    m.setHitSound(click);
    auto render = [&](double seconds) {
        std::vector<float> out(size_t(seconds * 44100) * 2);
        for (size_t at = 0; at < out.size() / 2; at += 512) {
            const unsigned n = unsigned(std::min<size_t>(512, out.size() / 2 - at));
            m.mixOffline(out.data() + at * 2, n);
        }
        return out;
    };
    // One note at 0.5 s: its sound starts on sample 22050, not a buffer later.
    m.play(0);
    m.hitAt(0.5, 0, 1.0f);
    std::vector<float> one = render(1.0);
    size_t first = 0;
    while (first < one.size() / 2 && one[first * 2] == 0) ++first;
    ACHECK(first == 22050);
    // The spam: 16 notes a step at 520 BPM.
    const double stepSec = 60.0 / 520.0 / 4.0, gap = stepSec / 16.0;
    m.play(0);
    for (double t = 0.1; t < 1.9; t += gap) m.hitAt(t, 0, 1.0f);
    std::vector<float> spam = render(2.0);
    float top = 0;
    for (size_t i = 0; i < spam.size(); i += 2) top = std::max(top, std::fabs(spam[i]));
    ACHECK(top <= peak * 1.6f);  // added up, 400-sample sounds every 80 would reach ~5x
    // The strongest frequency between 300 and 900 Hz is the notes' rate.
    double best = 0, bestF = 0;
    for (double f = 300; f <= 900; f += 1.0) {
        double re = 0, im = 0;
        for (size_t k = 22050; k < 77175; ++k) {  // 0.5 s to 1.75 s
            const double ph = 2 * 3.14159265358979 * f * double(k) / 44100.0;
            re += spam[k * 2] * std::cos(ph);
            im += spam[k * 2] * std::sin(ph);
        }
        const double mag = re * re + im * im;
        if (mag > best) {
            best = mag;
            bestF = f;
        }
    }
    std::printf("  hitsounds: 16 notes a step at 520 BPM sound at %.1f Hz (554.67 expected), peak %.2fx one hitsound\n", bestF,
                top / peak);
    ACHECK(std::fabs(bestF - 1.0 / gap) < 2.0);
    // A seek forgets the notes scheduled for where the song was.
    m.play(0);
    m.hitAt(1.5, 1, 1.0f);
    m.seek(0);
    std::vector<float> after = render(2.0);
    ACHECK(std::all_of(after.begin(), after.end(), [](float x) { return x == 0; }));

    // Polyphony. The loudest sample of a short render after a few notes.
    auto loudest = [&](const std::vector<std::pair<double, double>>& notes, float vol) {
        m.play(0);
        m.clearHits();
        for (const auto& [t, count] : notes) m.hitAt(t, 0, vol, count);
        const std::vector<float> o = render(0.4);
        float top = 0;
        for (size_t i = 0; i < o.size(); i += 2) top = std::max(top, std::fabs(o[i]));
        return top;
    };
    m.setHitMode(Mixer::kHitLimiter);
    const float single = loudest({{0.1, 1}}, 0.4f);  // 0.2: under the limiter
    ACHECK(std::fabs(single - peak * 0.4f) < 1e-4f);
    // Two notes on the same tick, or a stack of three: as loud as all of them.
    ACHECK(std::fabs(loudest({{0.1, 1}, {0.1, 1}}, 0.4f) - 2 * single) < 1e-4f);
    ACHECK(std::fabs(loudest({{0.1, 3}}, 0.4f) - 3 * single) < 1e-4f);
    // Notes 100 samples apart: the first still sounds under the second.
    ACHECK(loudest({{0.1, 1}, {0.1 + 100.0 / 44100.0, 1}}, 0.4f) > single * 1.05f);
    // Ten at once: 2.0 together; the limiter keeps it at 1, unlimited does not.
    const float limited = loudest({{0.1, 10}}, 0.4f);
    ACHECK(limited <= 1.0001f && limited > 0.9f);
    m.setHitMode(Mixer::kHitUnlimited);
    ACHECK(std::fabs(loudest({{0.1, 10}}, 0.4f) - 10 * single) < 1e-3f);
    // A seek stops what is sounding as well.
    m.play(0);
    m.hitAt(0.05, 0, 0.4f);
    render(0.06);
    m.seek(0);
    const std::vector<float> stopped = render(0.3);
    ACHECK(std::all_of(stopped.begin(), stopped.end(), [](float x) { return x == 0; }));
    std::printf("  hitsound polyphony: 2 at once %.2fx, 3 stacked %.2fx, 10 at once %.2f limited (%.2f unlimited)\n",
                loudest({{0.1, 1}, {0.1, 1}}, 0.4f) / single, loudest({{0.1, 3}}, 0.4f) / single, limited,
                loudest({{0.1, 10}}, 0.4f));
}

// Compare offline PCM exactly: batching must preserve enqueue order,
 // including out-of-order timestamps, same-sample hits and both sides.
void testHitBatch(){
    std::vector<Mixer::HitRequest> requests;
    for(size_t i=0;i<100000;++i){
        double at=0.1+double((i*37)%12000)/44100.0;
        requests.push_back({at,int(i%2),float(1+(i%3))*0.03f,1});
    }
    requests.push_back({0.2,0,0,1});
    requests.push_back({0.2,1,1,0});
    auto run=[&](int mode,bool batch){
        Mixer m;m.setOffline(true);m.setHitMode(mode);
        auto silent=std::make_shared<Pcm>();silent->channels=2;silent->data.assign(44100*2,0);
        m.setTracks(silent,nullptr,nullptr);
        m.setHitSound({0.125f,-0.0625f,0.03125f});
        m.play(0);
        if(batch)m.hitAtBatch(requests.data(),requests.size());
        else for(const auto& r:requests)m.hitAt(r.songSec,r.side,r.volume,r.count);
        std::vector<float> out(44100*2);
        for(size_t at=0;at<44100;at+=512)
            m.mixOffline(out.data()+at*2,unsigned(std::min<size_t>(512,44100-at)));
        return out;
    };
    for(int mode:{Mixer::kHitLimiter,Mixer::kHitUnlimited,Mixer::kHitCut}){
        auto single=run(mode,false),batch=run(mode,true);
        ACHECK(single==batch);
        ACHECK(std::any_of(single.begin(),single.end(),[](float v){return v!=0;}));
    }
}

// The chart editor's preview window is kept between sessions (issue #36).
void testEditorPreviewSettings(const std::string& dir) {
    const std::string path = dir + "/settings.cfg";
    Settings a;
    a.editorPreview = 2;
    a.editorPreviewDown = true;
    a.editorPreviewBox[0] = 312;
    a.editorPreviewBox[1] = 190;
    a.editorPreviewBox[2] = 555;
    a.editorPreviewBox[3] = 456;
    ACHECK(a.save(path));
    Settings b;
    ACHECK(b.load(path));
    ACHECK(b.editorPreview == 2 && b.editorPreviewDown);
    ACHECK(b.editorPreviewBox[0] == 312 && b.editorPreviewBox[1] == 190 && b.editorPreviewBox[2] == 555 && b.editorPreviewBox[3] == 456);
    const Settings fresh;
    ACHECK(fresh.editorPreview == 1 && !fresh.editorPreviewDown);  // the notes, as before
    // Issues #54 and #57: the strum light up style (BPM-Based by default, as
    // asked) and Rainbow's shift speed (JS Engine's 5 s by default), kept.
    ACHECK(fresh.strumLitStyle == 0 && fresh.rainbowTime == 5.0f);
    Settings c;
    c.strumLitStyle = 1;
    c.rainbowTime = 0.0f;  // once a beat
    ACHECK(c.save(path));
    Settings e;
    ACHECK(e.load(path));
    ACHECK(e.strumLitStyle == 1 && e.rainbowTime == 0.0f);
    c.rainbowTime = 37.5f;
    ACHECK(c.save(path));
    ACHECK(e.load(path) && e.rainbowTime == 37.5f);
    // Issue #53: Enable note colors (on by default, as JS Engine's), kept;
    // off, no preset is used whatever is chosen.
    ACHECK(fresh.noteColorsOn && e.noteColorsOn);
    c.notePreset = 4;
    c.noteColorsOn = false;
    ACHECK(c.save(path) && e.load(path) && !e.noteColorsOn && e.notePreset == 4 && e.colorPreset() == 0);
    e.noteColorsOn = true;
    ACHECK(e.colorPreset() == 4);
}

// threadripper's system figures (getCpuUsage, getCpuTemp...): the game's
// processor use from the second look on, a temperature with where it came
// from - or, where the system keeps it, -1 and nothing.
void testSystemFigures() {
    sysinfo::processCpuPercent();
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    volatile double sink = 0;
    while (std::chrono::steady_clock::now() < until) sink = sink + std::sqrt(double(rand()));
    const double cpu = sysinfo::processCpuPercent();
    ACHECK(cpu >= 0 && cpu <= 100);
    std::string src;
    const double t = sysinfo::cpuTemperature(&src);
    ACHECK((t < 0 && src.empty()) || (t > 0 && t < 150 && !src.empty()));
    ACHECK(sysinfo::processMemory() > 0);
}

void runAudioTests() {
    const fs::path dir = fs::temp_directory_path() / "gh_audio_tests";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const std::string d = dir.string();
    startAudioDecoders();
    testStreamExact(d);
    testResample(d);
    testWindow(d);
    testLoopHold(d);
    testNotAudio(d);
    testRenderMode(d);
    testHitsounds();
    testHitBatch();
    testEditorPreviewSettings(d);
    testSystemFigures();
    stopAudioDecoders();
    ACHECK(liveAudioDecoders() == 0);
    fs::remove_all(dir, ec);
}

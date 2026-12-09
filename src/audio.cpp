// God's Hand of Principality and Demise. Copyright (c) 2026 deatuamae67-crypto.
// All rights reserved; see LICENSE. Forking is not allowed: contribute through issues.

#include "audio.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <thread>

#include "audio_decode.hpp"
#include "common.hpp"
#include "platform.hpp"
#include "raylib.h"
#include "synth.hpp"

namespace gh {

// ------------------------------------------------------------- decoding --

// Whole tracks decoded at once stay under this (an hour and a half of stereo).
constexpr size_t kMaxWholeBytes = size_t(1) << 30;

bool loadAudioFile(const std::string& path, Pcm& out, std::string& err) {
    // Ogg Vorbis, MP3 and WAV: straight to 16-bit 44.1 kHz with no raylib
    // copies (raylib's own 32-bit sizes overflow on songs of several hours).
    if (decodeAudioFile(path, out, err, kMaxWholeBytes)) {
        platform::log("decoded " + path);
        return true;
    }
    if (!err.empty()) {
        platform::log(err);
        return false;
    }
    Wave w = LoadWave(path.c_str());
    if (w.data == nullptr || w.frameCount == 0) {
        err = "could not decode audio: " + path;
        platform::log(err);
        if (w.data) UnloadWave(w);
        return false;
    }
    platform::log("decoded " + path);
    WaveFormat(&w, Mixer::kRate, 16, 2);
    out.channels = 2;
    const int16_t* p = static_cast<const int16_t*>(w.data);
    out.data.assign(p, p + size_t(w.frameCount) * 2);
    UnloadWave(w);
    return true;
}

PcmPtr loadSongAudio(const std::string& path, double startFraction) {
    if (path.empty()) return nullptr;
    if (auto s = openAudioStream(path, startFraction)) {
        platform::log("streaming " + path);
        return s;
    }
    auto p = std::make_shared<Pcm>();
    std::string err;
    if (!loadAudioFile(path, *p, err)) return nullptr;
    return p;
}

// ---------------------------------------------------------------- mixer --

static Mixer* g_mixer = nullptr;
static std::atomic<unsigned> g_seq{0};

static void streamCallback(void* buffer, unsigned int frames) {
    if (g_mixer) g_mixer->audioCallback(static_cast<float*>(buffer), frames);
    else std::memset(buffer, 0, size_t(frames) * 2 * sizeof(float));
}

bool Mixer::init(bool useDevice) {
    due_[0].reserve(16384);
    due_[1].reserve(16384);
    g_mixer = this;
    startAudioDecoders();
    for (auto& v : trackVol_) v.store(1.0f);
    audioOk_ = false;
    if (!useDevice || !IsAudioDeviceReady()) return false;
    auto* s = new AudioStream(LoadAudioStream(kRate, 32, 2));
    if (!IsAudioStreamValid(*s)) {
        delete s;
        return false;
    }
    SetAudioStreamCallback(*s, streamCallback);
    PlayAudioStream(*s);
    stream_ = s;
    audioOk_ = true;
    return true;
}

void Mixer::shutdown() {
    playing_ = false;
    if (stream_) {
        auto* s = static_cast<AudioStream*>(stream_);
        StopAudioStream(*s);
        UnloadAudioStream(*s);
        delete s;
        stream_ = nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& t : tracks_) t.reset();
    }
    g_mixer = nullptr;
    stopAudioDecoders();
}

void Mixer::setOffline(bool on) {
    offline_ = on;
    stalled_ = false;
    haveLast_ = false;
    if (!on && !audioOk_ && playing_) {  // the fallback clock goes on from the mixed position
        fbStart_ = nowSec();
        fbStartPos_ = pos_.load() / kRate;
    }
}

void Mixer::hintStreams(double sec) {
    // tracks_ is only replaced on the main thread, where this runs.
    const size_t at = sec > 0 ? size_t(sec * kRate) : 0;
    for (const PcmPtr& t : tracks_)
        if (t && t->stream) t->stream->playPos.store(at, std::memory_order_relaxed);
}

void Mixer::setTracks(PcmPtr inst, PcmPtr vp, PcmPtr vo) {
    clearHits();  // hitsounds belong to where the song was
    playing_ = false;
    paused_ = false;
    std::lock_guard<std::mutex> lk(mtx_);
    tracks_[kInst] = std::move(inst);
    tracks_[kVoicePlayer] = std::move(vp);
    tracks_[kVoiceOpponent] = std::move(vo);
    pos_ = 0.0;
    loop_ = false;
    for (int i = 0; i < kTrackCount; ++i) { trackVol_[i] = 1.0f; curVol_[i] = 1.0f; }
    fadeGain_ = 1.0f;
    fadeTarget_ = 1.0f;
    fadeStep_ = 0.0f;
    haveLast_ = false;
    stalled_ = false;
}

void Mixer::play(double fromSec) {
    clearHits();  // hitsounds belong to where the song was
    hintStreams(fromSec);
    pos_ = fromSec * kRate;
    fbStart_ = nowSec();
    fbStartPos_ = fromSec;
    paused_ = false;
    haveLast_ = false;
    stalled_ = false;
    playing_ = true;
}

void Mixer::pause() {
    if (!playing_) return;
    if (!audioOk_) fbStartPos_ = fbStartPos_ + (nowSec() - fbStart_) * rate_.load();
    playing_ = false;
    paused_ = true;
}

void Mixer::resume() {
    if (!paused_) return;
    fbStart_ = nowSec();
    paused_ = false;
    haveLast_ = false;
    playing_ = true;
}

void Mixer::stop() {
    clearHits();  // hitsounds belong to where the song was
    playing_ = false;
    paused_ = false;
    pos_ = 0.0;
    fbStartPos_ = 0;
}

void Mixer::seek(double sec) {
    clearHits();  // hitsounds belong to where the song was
    hintStreams(sec);
    pos_ = sec * kRate;
    fbStart_ = nowSec();
    fbStartPos_ = sec;
    haveLast_ = false;
}

void Mixer::setLoop(bool loop, double startSec, double endSec) {
    if (endSec < 0) endSec = lengthSec();
    loopStart_ = startSec * kRate;
    loopEnd_ = endSec * kRate;
    loop_ = loop && endSec > startSec;
    // A long streamed track keeps the loop's start in memory for the jump back.
    const size_t hold = loop_.load() ? size_t(std::max(0.0, startSec) * kRate) : ~size_t(0);
    for (const PcmPtr& t : tracks_)
        if (t && t->stream) t->stream->holdPos.store(hold, std::memory_order_relaxed);
}

void Mixer::setRate(double r) {
    r = clampv(r, 0.25, 4.0);
    if (!audioOk_ && playing_) {
        const double now = nowSec();
        fbStartPos_ = fbStartPos_ + (now - fbStart_) * rate_.load();
        fbStart_ = now;
    }
    rate_ = r;
    haveLast_ = false;
}

void Mixer::setTrackVolume(int track, float v) {
    if (track >= 0 && track < kTrackCount) trackVol_[track] = v;
}

void Mixer::fadeTo(float v, float seconds) {
    fadeTarget_ = v;
    fadeStep_ = seconds <= 0 ? 1.0f : 1.0f / (seconds * kRate);
    if (!audioOk_) fadeGain_ = v;
}

double Mixer::lengthSec() const {
    // tracks_ is only replaced on the main thread, so reading here is safe.
    const PcmPtr& t = tracks_[kInst];
    return t ? double(t->frames()) / kRate : 0.0;
}

double Mixer::rawTime() const {
    if (offline_.load()) return pos_.load() / kRate;
    if (!audioOk_) {
        if (!playing_) return fbStartPos_;
        return fbStartPos_ + (nowSec() - fbStart_) * rate_.load();
    }
    return pos_.load() / kRate;
}

bool Mixer::ended() const {
    const double len = lengthSec();
    return !loop_ && len > 0 && rawTime() >= len;
}

double Mixer::estimate(double now) const {
    if (!audioOk_) {
        if (!playing_) return fbStartPos_;
        return fbStartPos_ + (now - fbStart_) * rate_.load();
    }
    double pos, t;
    unsigned n;
    for (;;) {
        const unsigned s0 = g_seq.load(std::memory_order_acquire);
        if (s0 & 1u) continue;
        pos = pos_.load(std::memory_order_relaxed);
        t = cbTime_.load(std::memory_order_relaxed);
        n = cbFrames_.load(std::memory_order_relaxed);
        if (g_seq.load(std::memory_order_acquire) == s0) break;
    }
    const double end = pos / kRate;
    if (!playing_) return end;
    double est = end - double(n) * rate_.load() / kRate + (now - t) * rate_.load();
    return std::min(est, end);
}

double Mixer::time(double now) {
    if (offline_.load()) return pos_.load() / kRate;  // the rendering mode: exactly what was mixed
    if (stalled_.load() && haveLast_ && playing_) {  // waiting for a streamed track: the clock holds
        lastNow_ = now;
        return lastValue_;
    }
    const double m = estimate(now);
    if (!playing_ || !haveLast_) {
        haveLast_ = playing_.load();
        lastValue_ = m;
        lastNow_ = now;
        return m;
    }
    const double dt = std::max(0.0, now - lastNow_);
    const double pred = lastValue_ + dt * rate_.load();
    const double diff = m - pred;
    double v;
    if (std::fabs(diff) > 0.035) {
        v = m;  // hard resync (seek, loop, hiccup)
    } else {
        v = pred + diff * std::min(1.0, dt * 6.0);
        v = std::max(v, lastValue_);
    }
    lastValue_ = v;
    lastNow_ = now;
    return v;
}

static inline float softClip(float x) {
    const float a = std::fabs(x);
    if (a <= 0.9f) return x;
    const float y = 0.9f + 0.1f * std::tanh((a - 0.9f) * 10.0f);
    return x < 0 ? -y : y;
}

void Mixer::audioCallback(float* out, unsigned frames) {
    const double now = nowSec();
    auto publish = [&](double pos) {
        g_seq.fetch_add(1, std::memory_order_acq_rel);
        pos_.store(pos, std::memory_order_relaxed);
        cbTime_.store(now, std::memory_order_relaxed);
        cbFrames_.store(frames, std::memory_order_relaxed);
        g_seq.fetch_add(1, std::memory_order_acq_rel);
    };
    std::unique_lock<std::mutex> lk(mtx_, std::try_to_lock);
    // In the background (Android) the song holds its place instead of playing
    // on; in the rendering mode the game mixes the song itself (mixOffline).
    const bool offline = offline_.load();
    if (offline || !playing_ || !lk.owns_lock() || platform::inBackground()) {
        std::memset(out, 0, size_t(frames) * 2 * sizeof(float));
        if (!offline) publish(pos_.load());
        return;
    }
    double pos = pos_.load();
    const double pos0 = pos;
    const bool stalled = mixTracks(out, frames, pos);
    stalled_.store(stalled);
    if (!stalled) mixHits(out, frames, pos0, rate_.load());
    publish(pos);
}

void Mixer::mixOffline(float* out, unsigned frames) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!playing_) {
        std::memset(out, 0, size_t(frames) * 2 * sizeof(float));
        return;
    }
    double pos = pos_.load();
    const double pos0 = pos;
    // Every sample is wanted here: wait for a streamed track's decoder rather
    // than leave a gap (it decodes far faster than a video renders).
    for (int tries = 0; mixTracks(out, frames, pos); ++tries) {
        if (tries >= 5000) break;  // ~5 s: something is wrong, leave the silence
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    mixHits(out, frames, pos0, rate_.load());
    pos_.store(pos);
}

void Mixer::scope(float* out, size_t n, size_t behind) const {
    const uint64_t w = scopeWrite_.load(std::memory_order_acquire);
    behind = std::min(behind, kScopeSize / 2);
    n = std::min(n, kScopeSize - behind);
    const uint64_t end = w > behind ? w - behind : 0;
    for (size_t i = 0; i < n; ++i) {
        const uint64_t at = end - n + i;  // may wrap below 0: before the first sample
        out[i] = end >= n - i ? scopeBuf_[at & (kScopeSize - 1)].load(std::memory_order_relaxed) : 0.0f;
    }
}

void Mixer::hitAt(double songSec, int side, float volume, double count) {
    side = side ? 1 : 0;
    if (volume <= 0 || !(count > 0)) return;
    std::lock_guard<std::mutex> lk(hitMtx_);
    enqueueHitLocked(songSec,side,volume,count);
}

void Mixer::hitAtBatch(const HitRequest* requests,size_t size) {
    // Limit lock duration even for a frame with millions of events.
    for(size_t begin=0;begin<size;){
        const size_t end=begin+std::min(kHitBatch,size-begin);
        {
            std::lock_guard<std::mutex> lk(hitMtx_);
            for(size_t i=begin;i<end;++i){
                const auto& r=requests[i];
                if(r.volume<=0||!(r.count>0))continue;
                enqueueHitLocked(r.songSec,r.side?1:0,r.volume,r.count);
            }
        }
        begin=end;
    }
}

void Mixer::enqueueHitLocked(double songSec,int side,float volume,double count) {
    if (hitVersion_ != sfxVersion()) {  // the hitsound itself (a mod may bring its own)
        hitVersion_ = sfxVersion();
        hitPcm_ = std::make_shared<const std::vector<float>>(sfxSamples(Sfx::Hit));
    }
    const double at = songSec * kRate;
    std::deque<Grain>& q = hits_[side];
    // In order of time; one per sample at most: notes on the same sample as
    // another add their count to it (they sound together, louder).
    if (!q.empty() && at < q.back().at) {
        auto it = std::upper_bound(q.begin(), q.end(), at, [](double v, const Grain& g) { return v < g.at; });
        if (it != q.begin() && at - std::prev(it)->at < 1.0) std::prev(it)->count += count;
        else q.insert(it, Grain{at, volume, count});
    } else if (q.empty() || at - q.back().at >= 1.0) {
        q.push_back(Grain{at, volume, count});
    } else {
        q.back().count += count;
    }
    if (q.size() > 200000) q.pop_front();  // never a backlog without end
}

void Mixer::setHitSound(std::vector<float> mono) {
    std::lock_guard<std::mutex> lk(hitMtx_);
    hitPcm_ = std::make_shared<const std::vector<float>>(std::move(mono));
    hitVersion_ = sfxVersion();
}

void Mixer::clearHits() {
    std::lock_guard<std::mutex> lk(hitMtx_);
    hits_[0].clear();
    hits_[1].clear();
    clearVoices_.store(true);  // the voices sounding stop too (the audio thread clears them)
}

void Mixer::mixHits(float* out, unsigned frames, double pos0, double rate) {
    constexpr double kLate = 0.25 * kRate;  // later than this: dropped
    constexpr int kFade = 48;               // the cut sound fades out in ~1 ms
    const double end = pos0 + double(frames) * rate;
    due_[0].clear();
    due_[1].clear();
    {
        std::unique_lock<std::mutex> lk(hitMtx_, std::try_to_lock);
        if (lk.owns_lock()) {
            hitPcmAudio_ = hitPcm_;
            for (int s = 0; s < 2; ++s) {
                std::deque<Grain>& q = hits_[s];
                while (!q.empty() && q.front().at < pos0 - kLate) q.pop_front();
                while (!q.empty() && q.front().at < end) {
                    due_[s].push_back(q.front());
                    q.pop_front();
                }
            }
        }
    }
    const std::vector<float>* pcm = hitPcmAudio_.get();
    if (!pcm || pcm->empty()) return;
    const size_t n = pcm->size();
    if (clearVoices_.exchange(false)) {
        poly_.clear();
        voice_[0] = voice_[1] = HitVoice{};
    }
    const int mode = hitMode_.load();
    if (mode != kHitCut) {
        mixHitsPoly(out, frames, pos0, rate, *pcm, mode == kHitLimiter);
        return;
    }
    poly_.clear();
    for (int s = 0; s < 2; ++s) {
        HitVoice& v = voice_[s];
        const std::vector<Grain>& due = due_[s];
        if (v.pos < 0 && v.oldPos < 0 && due.empty()) continue;
        size_t gi = 0;
        for (unsigned f = 0; f < frames; ++f) {
            const double t = pos0 + double(f) * rate;
            bool started = false;
            float vol = 0;
            while (gi < due.size() && due[gi].at < t + rate) {  // the last one starting here wins
                vol = due[gi].vol;
                started = true;
                ++gi;
            }
            if (started) {
                if (v.pos >= 0) {  // cut: the sound playing fades out under the new one
                    v.oldPos = v.pos;
                    v.oldVol = v.vol;
                    v.fade = kFade;
                }
                v.pos = 0;
                v.vol = vol;
            }
            float smp = 0;
            if (v.pos >= 0) {
                const size_t i = size_t(v.pos);
                if (i < n) {
                    smp += (*pcm)[i] * v.vol;
                    v.pos += 1;
                } else {
                    v.pos = -1;
                }
            }
            if (v.oldPos >= 0 && v.fade > 0) {
                const size_t i = size_t(v.oldPos);
                if (i < n) smp += (*pcm)[i] * v.oldVol * float(v.fade) / float(kFade);
                v.oldPos += 1;
                if (--v.fade == 0 || i >= n) v.oldPos = -1;
            }
            out[2 * f] += smp;
            out[2 * f + 1] += smp;
        }
    }
}

// Every hit its own voice, playing to its end over the others; a stack (or
// notes landing on the same sample) one voice as loud as all of them.
void Mixer::mixHitsPoly(float* out, unsigned frames, double pos0, double rate, const std::vector<float>& pcm, bool limit) {
    constexpr size_t kMaxVoices = 4096;  // a spam of thousands a second: the oldest end first
    const size_t n = pcm.size();
    if (hitBus_.size() < frames) hitBus_.resize(frames);
    float* bus = hitBus_.data();
    std::fill(bus, bus + frames, 0.0f);
    // The voices already sounding, then this buffer's new ones from their frame.
    auto play = [&](PolyVoice& v, unsigned from) {
        const size_t start = size_t(v.pos);
        if (start >= n) return;
        const unsigned len = unsigned(std::min<size_t>(n - start, frames - from));
        const float* src = pcm.data() + start;
        for (unsigned i = 0; i < len; ++i) bus[from + i] += src[i] * v.vol;
        v.pos += len;
    };
    for (PolyVoice& v : poly_) play(v, 0);
    for (int s = 0; s < 2; ++s)
        for (const Grain& g : due_[s]) {
            const double f = std::ceil((g.at - pos0) / rate);
            poly_.push_back(PolyVoice{0, float(double(g.vol) * g.count)});
            play(poly_.back(), unsigned(std::clamp(f, 0.0, double(frames - 1))));
        }
    poly_.erase(std::remove_if(poly_.begin(), poly_.end(), [n](const PolyVoice& v) { return v.pos >= double(n); }), poly_.end());
    if (poly_.size() > kMaxVoices) poly_.erase(poly_.begin(), poly_.begin() + ptrdiff_t(poly_.size() - kMaxVoices));
    // The limiter: instant attack, ~60 ms release, never past 1.
    const float release = 0.99962f;  // exp(-1 / (0.06 s * 44100))
    for (unsigned f = 0; f < frames; ++f) {
        float x = bus[f];
        if (limit) {
            const float a = std::fabs(x);
            limEnv_ = a > limEnv_ ? a : limEnv_ * release + a * (1.0f - release);
            if (limEnv_ > 1.0f) x /= limEnv_;
        }
        out[2 * f] += x;
        out[2 * f + 1] += x;
    }
}

bool Mixer::mixTracks(float* out, unsigned frames, double& posInOut) {
    double pos = posInOut;
    const double rate = rate_.load();
    const bool loop = loop_.load();
    const double ls = loopStart_.load(), le = loopEnd_.load();
    const float vol = volume_.load();
    const float fTarget = fadeTarget_.load(), fStep = fadeStep_.load();
    float tv[kTrackCount];
    // A track's samples: all in `flat`, or in the blocks of a stream (the
    // two blocks used last are remembered for this callback).
    struct View {
        const int16_t* flat = nullptr;
        const PcmStream* s = nullptr;
        size_t n = 0;
        int ch = 2;
        size_t b0 = ~size_t(0), b1 = ~size_t(0);
        const int16_t *p0 = nullptr, *p1 = nullptr;
        const int16_t* block(size_t b) {
            if (b == b0) return p0;
            if (b == b1) return p1;
            const int16_t* p = s->get(b);
            b1 = b0;
            p1 = p0;
            b0 = b;
            p0 = p;
            return p;
        }
    } v[kTrackCount];
    bool any = false;
    for (int t = 0; t < kTrackCount; ++t) {
        tv[t] = trackVol_[t].load();
        if (const Pcm* p = tracks_[t].get()) {
            v[t].flat = p->data.data();
            v[t].s = p->stream.get();
            v[t].n = p->frames();
            v[t].ch = p->channels;
            any = any || v[t].s;
        }
    }
    constexpr size_t B = PcmStream::kBlockFrames;
    if (any) audioReadBegin();  // blocks stay in memory until audioReadEnd()
    // A streamed track must hold everything this callback plays; if not, the
    // whole callback waits (silence, the position and clock held).
    bool stalled = false;
    if (any && pos + double(frames) * rate > 0) {
        const double endPos = pos + double(frames) * rate + 2;
        const size_t from = pos > 0 ? size_t(pos) : 0;
        const bool wraps = loop && le > ls && endPos >= le;
        for (const View& w : v) {
            if (!w.s || stalled) continue;
            const auto upTo = [&](double x) { return size_t(std::min(x, double(w.n))); };
            stalled = wraps ? !w.s->ready(from, upTo(le + 2)) || !w.s->ready(size_t(ls), upTo(ls + (endPos - le) + 2))
                            : !w.s->ready(from, upTo(endPos));
        }
    }
    unsigned f = 0;
    uint64_t sw = scopeWrite_.load(std::memory_order_relaxed);
    for (; f < frames && !stalled; ++f) {
        float l = 0, r = 0;
        for (int t = 0; t < kTrackCount; ++t) curVol_[t] += (tv[t] - curVol_[t]) * 0.004f;
        if (pos >= 0) {
            const size_t i = size_t(pos);
            const float fr = float(pos - double(i));
            for (int t = 0; t < kTrackCount && !stalled; ++t) {
                View& w = v[t];
                if (!w.n || curVol_[t] < 1e-4f || i >= w.n) continue;
                const size_t j = (i + 1 < w.n) ? i + 1 : i;
                const int16_t *a, *b;
                if (w.s) {
                    const int16_t* qa = w.block(i / B);
                    const int16_t* qb = j / B == i / B ? qa : w.block(j / B);
                    if (!qa || !qb) {  // not decoded yet: the song waits here
                        stalled = true;
                        break;
                    }
                    a = qa + (i % B) * size_t(w.ch);
                    b = qb + (j % B) * size_t(w.ch);
                } else {
                    a = w.flat + i * size_t(w.ch);
                    b = w.flat + j * size_t(w.ch);
                }
                const float g = curVol_[t] * (1.0f / 32768.0f);
                if (w.ch == 2) {
                    l += (a[0] + (b[0] - a[0]) * fr) * g;
                    r += (a[1] + (b[1] - a[1]) * fr) * g;
                } else {
                    const float s = (a[0] + (b[0] - a[0]) * fr) * g;
                    l += s;
                    r += s;
                }
            }
            if (stalled) break;
        }
        scopeBuf_[sw++ & (kScopeSize - 1)].store(0.5f * (l + r), std::memory_order_relaxed);
        if (fadeGain_ < fTarget) fadeGain_ = std::min(fTarget, fadeGain_ + fStep);
        else if (fadeGain_ > fTarget) fadeGain_ = std::max(fTarget, fadeGain_ - fStep);
        const float g = vol * fadeGain_;
        out[2 * f] = softClip(l * g);
        out[2 * f + 1] = softClip(r * g);
        pos += rate;
        if (loop && le > ls && pos >= le) pos -= (le - ls);
    }
    if (stalled) std::memset(out + 2 * size_t(f), 0, size_t(frames - f) * 2 * sizeof(float));
    scopeWrite_.store(sw, std::memory_order_release);
    if (any) {
        audioReadEnd();
        const size_t at = pos > 0 ? size_t(pos) : 0;  // the decoders work from here
        for (const View& w : v)
            if (w.s) w.s->playPos.store(at, std::memory_order_relaxed);
    }
    posInOut = pos;
    return stalled;
}

// ------------------------------------------------------------------ sfx --

namespace {
constexpr int kAliases = 6;
struct SfxSlot {
    Sound base{};
    Sound alias[kAliases]{};
    int next = 0;
    bool ok = false;
    // A sound from a file played instead (the Psych Engine interface).
    Sound over{};
    Sound overAlias[kAliases]{};
    bool hasOver = false;
    std::vector<float> pcm, overPcm;  // mono samples of base and over
};
SfxSlot g_sfx[int(Sfx::kCount)];
float g_sfxVol = 0.7f;
std::atomic<unsigned> g_sfxVersion{1};

void loadSlot(Sfx id, const synth::Stereo& s) {
    std::vector<int16_t> mono(s.size());
    float peak = 1e-6f;
    for (size_t i = 0; i < s.size(); ++i) peak = std::max(peak, std::fabs(s.l[i] + s.r[i]) * 0.5f);
    const float g = std::min(4.0f, 0.8f / peak);
    for (size_t i = 0; i < s.size(); ++i)
        mono[i] = int16_t(std::clamp((s.l[i] + s.r[i]) * 0.5f * g, -1.0f, 1.0f) * 32767.0f);
    g_sfx[int(id)].pcm.resize(mono.size());
    for (size_t i = 0; i < mono.size(); ++i) g_sfx[int(id)].pcm[i] = float(mono[i]) / 32768.0f;
    Wave w{};
    w.frameCount = unsigned(mono.size());
    w.sampleRate = synth::SR;
    w.sampleSize = 16;
    w.channels = 1;
    w.data = mono.data();
    SfxSlot& slot = g_sfx[int(id)];
    slot.base = LoadSoundFromWave(w);
    slot.ok = IsSoundValid(slot.base);
    if (!slot.ok) return;
    for (auto& a : slot.alias) a = LoadSoundAlias(slot.base);
}
}  // namespace

void sfxInit() {
    if (!IsAudioDeviceReady()) return;
    using namespace synth;
    auto buf = [](double sec) { return Stereo(size_t(sec * SR)); };
    {
        Stereo s = buf(0.12);
        bell(s, nullptr, 0, 96, 0.5f, 0);
        loadSlot(Sfx::Scroll, s);
    }
    {
        Stereo s = buf(1.2);
        bell(s, nullptr, 0, 76, 0.8f, -0.2f);
        bell(s, nullptr, 0.05, 79, 0.7f, 0.2f);
        bell(s, nullptr, 0.1, 83, 0.7f, 0);
        bell(s, nullptr, 0.15, 88, 0.6f, 0);
        loadSlot(Sfx::Confirm, s);
    }
    {
        Stereo s = buf(0.35);
        pluck(s, nullptr, 0, 0.08, 69, 0.9f, 0, 1);
        pluck(s, nullptr, 0.08, 0.12, 62, 0.9f, 0, 1);
        loadSlot(Sfx::Cancel, s);
    }
    {
        Stereo s = buf(0.08);
        for (size_t i = 0; i < s.size(); ++i) {
            const double t = double(i) / SR;
            const float v = float(std::sin(2 * kPi * 2100 * t) * std::exp(-t * 90.0));
            s.l[i] = s.r[i] = v;
        }
        loadSlot(Sfx::Hit, s);
    }
    {
        Stereo s = buf(0.35);
        tom(s, nullptr, 0, 95, 0.9f);
        snare(s, nullptr, 0.0, 0.25f);
        loadSlot(Sfx::Miss, s);
    }
    {
        Stereo s = buf(0.3);
        for (size_t i = 0; i < s.size(); ++i) {
            const double t = double(i) / SR;
            const float sq = std::fmod(t * 110.0, 1.0) < 0.5 ? 1.0f : -1.0f;
            const float v = std::tanh(sq * 2.0f + float(std::sin(2 * kPi * 233 * t))) * float(std::exp(-t * 9.0));
            s.l[i] = s.r[i] = v * 0.6f;
        }
        loadSlot(Sfx::Mine, s);
    }
    const double cnt[3] = {69, 71, 74};
    for (int k = 0; k < 3; ++k) {
        Stereo s = buf(1.0);
        bell(s, nullptr, 0, cnt[k], 0.9f, 0);
        bell(s, nullptr, 0, cnt[k] + 12, 0.4f, 0);
        loadSlot(Sfx(int(Sfx::Count3) + k), s);
    }
    {
        Stereo s = buf(2.0);
        for (int n : {62, 66, 69, 74, 78}) bell(s, nullptr, 0, n, 0.7f, 0);
        crash(s, nullptr, 0, 0.6f);
        loadSlot(Sfx::CountGo, s);
    }
    {
        Stereo s = buf(3.0);
        impact(s, nullptr, 0, 1.0f);
        padNote(s, nullptr, 0.1, 2.0, 38, 1.0f, 3, 0);
        padNote(s, nullptr, 0.1, 2.0, 39, 0.8f, 3, 0);
        loadSlot(Sfx::Death, s);
    }
    {
        Stereo s = buf(1.6);
        const int notes[6] = {74, 78, 81, 86, 90, 93};
        for (int k = 0; k < 6; ++k) bell(s, nullptr, k * 0.06, notes[k], 0.6f, (k % 2) ? 0.4f : -0.4f);
        loadSlot(Sfx::Unlock, s);
    }
}

bool sfxOverride(Sfx id, const std::string& path) {
    if (!IsAudioDeviceReady()) return false;
    SfxSlot& s = g_sfx[int(id)];
    if (s.hasOver) {
        for (auto& a : s.overAlias) UnloadSoundAlias(a);
        UnloadSound(s.over);
        s.hasOver = false;
        s.overPcm.clear();
        ++g_sfxVersion;
    }
    if (path.empty()) return true;
    Pcm pcm;
    std::string err;
    if (!loadAudioFile(path, pcm, err) || pcm.data.empty()) return false;
    Wave w{};
    w.frameCount = unsigned(pcm.frames());
    w.sampleRate = Mixer::kRate;
    w.sampleSize = 16;
    w.channels = unsigned(pcm.channels);
    w.data = const_cast<int16_t*>(pcm.data.data());
    s.over = LoadSoundFromWave(w);
    if (!IsSoundValid(s.over)) return false;
    for (auto& a : s.overAlias) a = LoadSoundAlias(s.over);
    s.hasOver = true;
    s.overPcm.resize(pcm.frames());
    for (size_t i = 0; i < pcm.frames(); ++i) {
        float v = 0;
        for (int c = 0; c < pcm.channels; ++c) v += float(pcm.data[i * size_t(pcm.channels) + size_t(c)]);
        s.overPcm[i] = v / (32768.0f * float(pcm.channels));
    }
    ++g_sfxVersion;
    return true;
}

std::vector<float> sfxSamples(Sfx id) {
    const SfxSlot& s = g_sfx[int(id)];
    return s.hasOver ? s.overPcm : s.pcm;
}

unsigned sfxVersion() { return g_sfxVersion.load(); }

void sfxClearOverrides() {
    for (int i = 0; i < int(Sfx::kCount); ++i) sfxOverride(Sfx(i), "");
}

void sfxShutdown() {
    sfxClearOverrides();
    for (SfxSlot& s : g_sfx) {
        if (!s.ok) continue;
        for (auto& a : s.alias) UnloadSoundAlias(a);
        UnloadSound(s.base);
        s.ok = false;
    }
}

void sfxSetVolume(float v) { g_sfxVol = v; }

static bool g_sfxMuted = false;
void sfxMute(bool on) { g_sfxMuted = on; }

void sfxPlay(Sfx id, float volume, float pitch) {
    if (g_sfxMuted) return;
    SfxSlot& s = g_sfx[int(id)];
    if (!s.ok && !s.hasOver) return;
    Sound& snd = s.hasOver ? s.overAlias[s.next] : s.alias[s.next];
    s.next = (s.next + 1) % kAliases;
    SetSoundVolume(snd, std::clamp(volume * g_sfxVol, 0.0f, 1.0f));
    SetSoundPitch(snd, pitch);
    PlaySound(snd);
}

}  // namespace gh

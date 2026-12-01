#pragma once
// The pieces worker thread: it writes a held snapshot to a slot folder while the audio thread plays on, and loads a
// slot into the engine once the audio thread lends it.
//
// Handoff, all through state_ (release on each store that hands something over, acquire on each load that takes it):
//   audio thread: Idle -> Save | Load (start*: the job's fields written before), WantEngine -> Lent (lendEngine: no
//                 engine call after it), Done -> Idle (poll: result_ read, then the engine is the audio thread's again)
//   worker:       Load -> WantEngine (every check passed), * -> Done (result_ and loaded_ written before)
//   halt():       Done -> Idle, with no audio thread running; the worker turns WantEngine back to Load itself.
// The audio thread's calls are wait-free: atomics only. cancel_ and halt_ are flags the worker reads between chunks.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <utility>
#include "extra/Thread.hpp"
#include "dsp/Looper.hpp"
#include "pieces/PieceFile.hpp"
#include "pieces/AudioFile.hpp"
#include "pieces/FileList.hpp"

namespace ouro { namespace pieces {

class PieceWorker : public DISTRHO::Thread {
public:
    enum class Result : int { None, Saved, DiskFull, SaveError, Cancelled, Loaded, Empty, TooBig, LoadError,
                              FileLoaded, NotAudio, ListChanged };   // a file load's (startFileLoad)

    // Non-RT. root: piecesDir(); "" when pieces are unavailable (a save fails, a load finds nothing, no file call).
    // The files listed for the File knob are under root's folder (Audio Loops), root itself skipped.
    PieceWorker(Looper& engine, std::string root)
        : engine_(engine), root_(std::move(root)), files_(root_.substr(0, std::min(root_.size(), root_.rfind('/')))) {
        startThread();
    }
    ~PieceWorker() override { halt(); stopThread(-1); }

    // Audio thread.
    bool idle() const { return state_.load(std::memory_order_acquire) == Idle; }
    // The snapshot stays held until poll() returns the result; refusals: engine.audioRefusals() at the snapshot.
    void startSave(int slot, const PieceMeta& m, uint32_t refusals) {
        if (!idle()) return;
        slot_ = slot; job_ = m; refusals_ = refusals;
        cancel_.store(false, std::memory_order_relaxed);
        state_.store(Save, std::memory_order_release);
    }
    void watch(uint32_t refusals) {   // per block: a save cancels itself once the pool refused an audio block
        if (state_.load(std::memory_order_relaxed) == Save && refusals != refusals_) cancel();
    }
    void startLoad(int slot) {        // the engine's rate, capacity and track limit read now
        if (!idle()) return;
        slot_ = slot;
        rate_ = uint32_t(std::lround(engine_.sampleRate()));
        capacity_ = engine_.capacityBlocks();
        maxLen_ = engine_.maxTrackLength();
        progress_.store(0.0f, std::memory_order_relaxed);
        state_.store(Load, std::memory_order_release);
    }
    // A file into an empty session: the gen-th list's entry index (1-based) is decoded, resampled to the engine's rate
    // and imported as the first loop (Looper::importFileEnd). ListChanged when the list was rebuilt since gen.
    void startFileLoad(uint32_t gen, int index) {
        if (!idle()) return;
        fileGen_ = gen; fileIndex_ = index;
        rate_ = uint32_t(std::lround(engine_.sampleRate()));
        maxLen_ = engine_.maxTrackLength();
        progress_.store(0.0f, std::memory_order_relaxed);
        state_.store(LoadFile, std::memory_order_release);
    }
    // The File knob's list, published whole (double-buffered): names relative to Audio Loops, at most 63 bytes.
    // ponytail: a reader racing the second rebuild after its read could see a name change mid-copy; rebuilds come
    // seconds apart (requestRescan), reads take microseconds.
    uint32_t listGeneration() const { return gen_.load(std::memory_order_acquire); }
    int listCount() const { return count_[pub_.load(std::memory_order_acquire)]; }
    const char* listName(int i) const {
        const int b = pub_.load(std::memory_order_acquire);
        return i >= 0 && i < count_[b] ? names_[b][i] : "";
    }
    void requestRescan() { rescanFiles_.store(true, std::memory_order_relaxed); }
    bool wantsEngine() const { return state_.load(std::memory_order_acquire) == WantEngine; }
    void lendEngine() {               // from now until poll() returns the load's result: no engine call
        int s = WantEngine;
        state_.compare_exchange_strong(s, Lent, std::memory_order_release, std::memory_order_relaxed);
    }
    void cancel() { cancel_.store(true, std::memory_order_relaxed); }   // a save stops between chunks, drops NN.new
    Result poll() {                   // the finished job's result once, else None
        if (state_.load(std::memory_order_acquire) != Done) return Result::None;
        const Result r = result_;
        state_.store(Idle, std::memory_order_release);
        return r;
    }
    float progress() const { return progress_.load(std::memory_order_relaxed); }   // 0..1 of the load's samples
    const PieceMeta& loaded() const { return loaded_; }                            // after Loaded, until the next load
    uint32_t fullSlots() const { return full_.load(std::memory_order_relaxed); }   // bit s-1; rescanned after each job, ~1 s idle

    // Non-RT, no audio thread running (activate, sampleRateChanged, destructor): the job stops (a save drops NN.new, a
    // load not lent ends untouched, a lent one empties the engine), its result is dropped; returns once idle.
    void halt() {
        halt_.store(true, std::memory_order_relaxed);
        for (int s; (s = state_.load(std::memory_order_acquire)) != Idle; d_msleep(1))
            if (s == Done || !isThreadRunning()) { state_.store(Idle, std::memory_order_relaxed); break; }
        halt_.store(false, std::memory_order_relaxed);
    }

private:
    enum : int { Idle, Save, Load, WantEngine, Lent, Done, LoadFile };
    static constexpr int kMaxFiles = 999, kNameLen = 64;
    static constexpr uint32_t kChunk = 4096;

    // An exception (a path's allocation) would end the thread in DPF's catch with the job never Done: each step catches.
    void run() override {
        try { if (!root_.empty()) recoverSlots(root_); } catch (...) {}
        rescan();
        rescanFiles();
        for (int idle = 0; !shouldThreadExit();) {
            const int s = state_.load(std::memory_order_acquire);
            if (s != Save && s != Load && s != LoadFile) {
                if (++idle == 10) { idle = 0; rescan(); }   // about every 1 s: slots copied or deleted by hand (file manager)
                if (rescanFiles_.exchange(false, std::memory_order_relaxed)) rescanFiles();
                d_msleep(100);
                continue;
            }
            try { result_ = s == Save ? save() : s == Load ? load() : loadFile(); }
            catch (...) {
                if (state_.load(std::memory_order_acquire) == Lent) engine_.importBegin();   // every part empty
                result_ = s == Save ? Result::SaveError : Result::LoadError;
            }
            rescan();                 // whatever the result: a commit can fail after its swap
            state_.store(Done, std::memory_order_release);
        }
    }
    void rescan() { try { if (!root_.empty()) full_.store(scanSlots(root_), std::memory_order_relaxed); } catch (...) {} }
    void rescanFiles() {
        try {
            paths_ = root_.empty() ? std::vector<std::string>() : scanAudioFiles(files_, root_, kMaxFiles);
            const int b = 1 - pub_.load(std::memory_order_relaxed);
            for (size_t i = 0; i < paths_.size(); ++i) {
                std::string n = paths_[i].substr(std::min(paths_[i].size(), files_.size() + 1));
                n.resize(n.size() - 4);                                  // the shown name: no .wav (all have it)
                std::snprintf(names_[b][i], kNameLen, "%s", n.c_str());
            }
            count_[b] = int(paths_.size());
            pub_.store(b, std::memory_order_release);
            gen_.fetch_add(1, std::memory_order_acq_rel);
        } catch (...) {}
    }
    bool saveStopped() const { return cancel_.load(std::memory_order_relaxed) || halt_.load(std::memory_order_relaxed); }

#ifdef _WIN32
    Result save() { return Result::SaveError; }   // no pieces folder
    Result load() { return Result::Empty; }
    Result loadFile() { return Result::NotAudio; }
#else
    static Result saveResult(Err e) { return e == Err::None ? Result::Saved : e == Err::NoSpace ? Result::DiskFull : Result::SaveError; }

    // Only readSnapshot() on the engine; the lengths are job_'s.
    Result save() {
        if (root_.empty()) return Result::SaveError;
        const std::string dir = stagingDir(root_, slot_);
        Result r = writeSlot(dir);
        if (r == Result::Saved && saveStopped()) r = Result::Cancelled;
        if (r == Result::Saved) r = saveResult(commitSlot(root_, slot_));
        if (r != Result::Saved) removeTree(dir);
        return r;
    }
    Result writeSlot(const std::string& dir) {
        for (int p = 0; p < kParts; ++p)
            for (int t = 0; t < kTracks; ++t) {
                const uint32_t len = job_.track[p][t].len;
                if (!len) continue;
                const bool stereo = job_.track[p][t].stereo;
                WavWriter w;
                if (!w.open(dir + "/" + trackName(p, t) + ".wav", job_.rate, stereo ? 2 : 1)) return saveResult(errFromErrno());
                for (uint32_t i = 0; i < len; i += kChunk) {
                    if (saveStopped()) return Result::Cancelled;
                    const uint32_t n = std::min(len - i, uint32_t(kChunk));
                    engine_.readSnapshot(p, t, i, buf_, n);
                    if (stereo) {
                        engine_.readSnapshot(p, t, i, bufR_, n, 1);
                        for (uint32_t k = 0; k < n; ++k) { two_[2 * k] = buf_[k]; two_[2 * k + 1] = bufR_[k]; }
                    }
                    const Err e = w.write(stereo ? two_ : buf_, n);
                    if (e != Err::None) return saveResult(e);
                }
                const Err e = w.close();
                if (e != Err::None) return saveResult(e);
            }
        const std::string text = formatPiece(job_);
        const int fd = ::open((dir + "/piece.txt").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) return saveResult(errFromErrno());
        Err e = writeAll(fd, text.data(), text.size()) && fsync(fd) == 0 ? Err::None : errFromErrno();
        if (::close(fd) != 0 && e == Err::None) e = errFromErrno();
        return saveResult(e);
    }

    // No engine call until lent; then the worker's until Done. Each track read within its len from piece.txt.
    Result load() {
        if (root_.empty()) return Result::Empty;
        const std::string dir = slotDir(root_, slot_);
        if (!exists(dir + "/piece.txt")) return Result::Empty;
        char text[8192];              // piece.txt is under 1 KB; a larger file is not one
        FILE* f = fopen((dir + "/piece.txt").c_str(), "rb");
        const size_t got = f ? fread(text, 1, sizeof text, f) : 0;
        const bool ok = f && !ferror(f) && got < sizeof text;
        if (f) fclose(f);
        PieceMeta m;
        if (!ok || !parsePiece(std::string(text, got), m) || m.rate != rate_ || m.loop > maxLen_) return Result::LoadError;
        WavReader wav[kParts][kTracks];
        uint64_t total = 0;
        for (int p = 0; p < kParts; ++p)
            for (int t = 0; t < kTracks; ++t) {
                const uint32_t len = m.track[p][t].len;
                if (len > maxLen_) return Result::LoadError;   // before blocksFor(), which it could overflow
                if (len && (!wav[p][t].open(dir + "/" + trackName(p, t) + ".wav") || wav[p][t].rate() != m.rate ||
                            wav[p][t].frames() != len)) return Result::LoadError;
                m.track[p][t].stereo = len && wav[p][t].channels() == 2;   // the WAV says it (before blocksFor)
                total += len;
            }
        if (!total) return Result::LoadError;   // no audio (L 0 would divide by zero at the restart): not a piece
        if (blocksFor(m) > capacity_) return Result::TooBig;
        if (!borrowEngine()) return Result::Cancelled;
        engine_.importBegin();
        uint64_t done = 0;
        for (int p = 0; p < kParts; ++p)
            for (int t = 0; t < kTracks; ++t)
                for (uint32_t i = 0, len = m.track[p][t].len; i < len; i += kChunk) {
                    const uint32_t n = std::min(len - i, uint32_t(kChunk));
                    const bool halted = halt_.load(std::memory_order_relaxed), stereo = m.track[p][t].stereo;
                    bool ok = !halted && wav[p][t].read(stereo ? two_ : buf_, n);
                    if (ok && stereo)
                        for (uint32_t k = 0; k < n; ++k) { buf_[k] = two_[2 * k]; bufR_[k] = two_[2 * k + 1]; }
                    ok = ok && engine_.importTrack(p, t, i, buf_, n) && (!stereo || engine_.importTrack(p, t, i, bufR_, n, 1));
                    if (!ok) {
                        engine_.importBegin();   // every part empty
                        return halted ? Result::Cancelled : Result::LoadError;
                    }
                    done += n;
                    progress_.store(float(double(done) / double(total)), std::memory_order_relaxed);
                }
        engine_.importEnd(m);
        loaded_ = m;
        progress_.store(1.0f, std::memory_order_relaxed);
        return Result::Loaded;
    }
    Result loadFile() {
        if (fileGen_ != gen_.load(std::memory_order_acquire) || fileIndex_ < 1 || fileIndex_ > int(paths_.size()))
            return Result::ListChanged;
        WavDecoder wav;
        if (!wav.open(paths_[size_t(fileIndex_ - 1)])) return Result::NotAudio;
        Resampler rs, rsR;                        // left, right: the same input counts, so the same output counts
        rs.reset(wav.rate(), rate_);
        rsR.reset(wav.rate(), rate_);
        const double total = double(wav.frames()) * rate_ / wav.rate();   // 0: streamed, no progress
        std::vector<float> out(size_t(kChunk) * (rate_ / std::max(1u, wav.rate()) + 2) + 64), outR(out.size());
        const bool two = wav.channels() == 2;     // only a 2-channel file imports a right side (others load as mono)
        bool sil = true, same = true;             // mono unless the right side has a sound of its own (as a take)
        if (!borrowEngine()) return Result::Cancelled;
        engine_.importBegin();
        const int part = engine_.part();
        uint32_t at = 0;
        for (bool end = false; !end && at < maxLen_;) {
            const uint32_t n = wav.read2(buf_, bufR_, kChunk);
            uint32_t k = n ? rs.process(buf_, n, out.data(), uint32_t(out.size())) : rs.flush(out.data(), uint32_t(out.size()));
            const uint32_t kR = n ? rsR.process(bufR_, n, outR.data(), uint32_t(outR.size())) : rsR.flush(outR.data(), uint32_t(outR.size()));
            end = n == 0;
            k = std::min(std::min(k, kR), maxLen_ - at);
            for (uint32_t i = 0; two && i < k; ++i) {
                sil = sil && std::fabs(outR[i]) <= kSilenceFloor;
                same = same && std::fabs(outR[i] - out[i]) <= kSilenceFloor;
            }
            if (halt_.load(std::memory_order_relaxed) ||
                (k && !(engine_.importTrack(part, 0, at, out.data(), k) && (!two || engine_.importTrack(part, 0, at, outR.data(), k, 1))))) {
                const bool halted = halt_.load(std::memory_order_relaxed);
                engine_.importBegin();
                return halted ? Result::Cancelled : Result::LoadError;
            }
            at += k;
            if (total > 0.0) progress_.store(float(std::min(1.0, at / total)), std::memory_order_relaxed);
        }
        if (at < engine_.minLoopLength()) { engine_.importBegin(); return Result::NotAudio; }   // too short to loop
        engine_.importFileEnd(at, two && !(sil || same));
        progress_.store(1.0f, std::memory_order_relaxed);
        return Result::FileLoaded;
    }
    bool borrowEngine() {             // false: halted before the audio thread lent it
        state_.store(WantEngine, std::memory_order_release);
        for (;; d_msleep(1)) {
            if (state_.load(std::memory_order_acquire) == Lent) return true;
            int s = WantEngine;
            if (halt_.load(std::memory_order_relaxed) &&
                state_.compare_exchange_strong(s, Load, std::memory_order_relaxed)) return false;
        }
    }
#endif

    Looper& engine_;
    const std::string root_;
    std::atomic<int> state_{Idle};
    std::atomic<bool> cancel_{false}, halt_{false};
    std::atomic<float> progress_{0.0f};
    std::atomic<uint32_t> full_{0};
    // The job, written by the audio thread before it publishes Save or Load.
    int slot_ = 0;
    PieceMeta job_;
    uint32_t refusals_ = 0, rate_ = 0, capacity_ = 0, maxLen_ = 0;
    // Written by the worker before it publishes Done.
    Result result_ = Result::None;
    int fileIndex_ = 0;
    uint32_t fileGen_ = 0;
    // The file list: the worker's paths, and what the audio thread reads (names_[pub_], count_[pub_], gen_).
    const std::string files_;                     // Audio Loops
    std::vector<std::string> paths_;
    char names_[2][kMaxFiles][kNameLen] = {};
    int count_[2] = {0, 0};
    std::atomic<int> pub_{0};
    std::atomic<uint32_t> gen_{0};
    std::atomic<bool> rescanFiles_{false};
    PieceMeta loaded_;
    float buf_[kChunk], bufR_[kChunk], two_[2 * kChunk];   // a chunk's left, right, and both interleaved
};

} }

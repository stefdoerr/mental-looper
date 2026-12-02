#pragma once
#include "BlockPool.hpp"
#include "Constants.hpp"
#include "Delta.hpp"
#include "Piece.hpp"
#include "TrackBuf.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>

// The per-sample loops over a part's tracks, unrolled. Left to itself GCC unrolls them or not as unrelated code grows,
// and a loop left gets the MOD toolchain's -fprefetch-loop-arrays prefetches: on the Dwarf's in-order core the bench
// moved ~10% with that alone (see process()). The __builtin_expect hints in Ramp and play() are for the same core.
#if defined(__GNUC__) && !defined(__clang__)
#define OURO_UNROLL _Pragma("GCC unroll 4")
#else
#define OURO_UNROLL
#endif

namespace ouro {

enum class TrackState : uint8_t { Empty, Recording, Playing, Overdubbing };
enum class NextAction : uint8_t { Rec, Play, Dub };
enum class Transport : uint8_t { Running, Stopping, Stopped };
enum class StopMode : uint8_t { Instant, EndOfLoop, Fade };

// Dry's level: its bottom (-60 dB) and NaN are off, not -60 dB.
inline float dryGain(float db) { return db > -60.0f ? std::pow(10.0f, std::min(db, 6.0f) / 20.0f) : 0.0f; }

// A gain that moves linearly to a new target over n samples, from wherever it is.
// Constructors, not member defaults, here and in the other small structs brace-initialised: the MOD Duo and Duo X
// toolchains are GCC 4.9, which cannot brace-initialise a struct whose members have defaults (C++14).
struct Ramp {
    float v, to, step;
    uint32_t left;
    Ramp(float v0 = 0.0f, float to0 = 0.0f, float step0 = 0.0f, uint32_t left0 = 0) : v(v0), to(to0), step(step0), left(left0) {}
    float next(float target, uint32_t n) {
        if (__builtin_expect(target != to, 0)) { to = target; left = n; step = n ? (to - v) / float(n) : 0.0f; }
        v = left && --left ? v + step : to;
        return v;
    }
    void snap(float target) { v = to = target; left = 0; }
};

// The loop gain's schedule: after wait samples it moves from g0 over len samples, linearly up to 1 or down to 0
// along g0 * (1 - t)^3, t = done / len.
struct LoopGain {
    float v = 1.0f, g0 = 1.0f;
    uint32_t wait = 0, len = 0, done = 0;
    bool up = true;
    void start(bool toOne, uint32_t w, uint32_t n) { g0 = v; up = toOne; wait = w; len = n; done = 0; }
    bool ended() const { return !wait && done == len; }
    float next() {
        if (wait) --wait;
        else if (done < len) {
            const float t = float(++done) / float(len), u = 1.0f - t;
            v = up ? 1.0f - (1.0f - g0) * u : g0 * u * u * u;   // exactly 1 or 0 at the end
        }
        return v;
    }
};

// The output safety net: unchanged below the knee, then bends smoothly towards +-1.
inline float softclip(float y) {
    const float k = kSoftClipKnee, a = std::fabs(y);
    return a < k ? y : std::copysign(k + (1.0f - k) * std::tanh((a - k) / (1.0f - k)), y);
}

// The looper engine. init() is the only allocating call (non-RT). process() and the
// controls are RT-safe and single-threaded: controls are called between process() calls
// and take effect at the start of the next one.
class Looper {
public:
    Looper() = default;
    Looper(const Looper&) = delete;
    Looper& operator=(const Looper&) = delete;
    ~Looper() { release(); }

    // False => disabled: process() outputs only the dry path, and the actions (rec, undo, redo, clear) are ignored.
    // poolBytes: the pool for the tracks' audio and the undo layers; 0 = as much as was reserved before they shared
    // it (kTracks full-length tracks plus kMaxBudgetMb), halving on failure down to one full-length track plus 16 MB.
    // A size given (tests) is used as it is.
    bool init(double sampleRate, uint32_t /*maxBlock: the engine runs per sample, no block scratch*/, size_t poolBytes = 0) {
        release();
        // Positions are uint32_t: reject rates whose reservation would not fit (also NaN and absurdly low rates).
        const double bufLen = (double(kMaxLoopSeconds) + 1.0) * sampleRate;   // 5 min + 1 s slack (tail, history)
        if (!(sampleRate >= 1000.0) || bufLen > double(UINT32_MAX)) return false;
        sr_ = sampleRate;
        cap_ = uint32_t(bufLen);
        maxRec_ = msToSamples(kMaxLoopSeconds * 1000.0f, sr_);
        minLoop_ = msToSamples(kMinLoopMs, sr_);
        fadeIn_ = msToSamples(kFadeInMs, sr_);
        fadeOut_ = msToSamples(kPunchOutFadeMs, sr_);
        ramp_ = msToSamples(kRampMs, sr_);
        histLen_ = msToSamples(kHistoryMs, sr_);
        margin_ = msToSamples(kTrimMarginMs, sr_);
        trimRest_ = msToSamples(kTrimRestMs, sr_);
        ringLen_ = std::max(histLen_, margin_);        // the ring keeps a margin; back-dates still stop at histLen_
        rawCap_ = cap_ + 2 * margin_;                  // index space plus the raw margins either side
        for (Part& pt : parts_)
            for (Track& tr : pt)
                if (!tr.buf.init(rawCap_) || !tr.bufR.init(rawCap_)) return fail();
        for (Part& pt : snap_)
            for (Track& tr : pt)
                if (!tr.buf.init(rawCap_) || !tr.bufR.init(rawCap_)) return fail();
        if (!rawBuf_.init(rawCap_) || !rawBufR_.init(rawCap_)) return fail();
        if (!(hist_ = static_cast<float*>(std::calloc(ringLen_, sizeof(float))))) return fail();
        if (!(histR_ = static_cast<float*>(std::calloc(ringLen_, sizeof(float))))) return fail();
        rightSeen_ = false;
        dryR_.snap(0.0f);
        if (!(histUsed_ = static_cast<float*>(std::calloc(ringLen_, sizeof(float))))) return fail();
        seamCap_ = msToSamples(500.0f, sr_) + fadeIn_ + 1;   // the Tail setting's longest blend, and the end's fade
        nPeaks_ = rawCap_ / kPeakChunk + 1;
        if (!(peaks_ = static_cast<uint8_t*>(std::calloc(nPeaks_, 1)))) return fail();
        if (!(seam_ = static_cast<float*>(std::calloc(seamCap_, sizeof(float))))) return fail();
        if (!(seamR_ = static_cast<float*>(std::calloc(seamCap_, sizeof(float))))) return fail();
        nWave_ = rawCap_ / kWaveChunk + 1;
        waveAside_ = (cap_ - ringLen_) / kWaveChunk;
        for (Part& pt : parts_)
            for (Track& tr : pt)
                for (uint8_t*& w : tr.wave) if (!(w = static_cast<uint8_t*>(std::calloc(nWave_, 1)))) return fail();
        const uint64_t track = uint64_t(cap_) * sizeof(float), least = track + (uint64_t(16) << 20);
        uint64_t bytes = poolBytes ? poolBytes : kTracks * track + (uint64_t(kMaxBudgetMb) << 20);
        while (bytes > SIZE_MAX || !pool_.reserve(size_t(bytes))) {
            if (poolBytes || bytes == least) return fail();
            bytes = std::max(bytes / 2, least);
        }
        pool_.setBudgetBytes(size_t(200) << 20);   // reserve() reset it to everything; 200 MB is the default
        pool_.setMarginBlocks(uint32_t(sr_ / BlockPool::kBlock) + 1);   // FULL holds until about 1 s is free again
        // A stacked layer holds at least one block, so a track has at most one layer per block (+1 in progress).
        const size_t layers = size_t(bytes / (BlockPool::kBlock * sizeof(float))) + 1;
        for (Part& pt : parts_)
            for (Track& tr : pt)
                if (!(tr.layers = new (std::nothrow) Layer[layers]())) return fail();
        histW_ = 0;
        enabled_ = true;
        reset();
        return true;
    }

    // Every track of every part empty, L unset, all undo/redo gone. Settings (on, volume, dry, bypass, ...) and the part
    // stay; a queued switch acts now, as it would with nothing recorded (see setPart()), a new part's as a plain one. With
    // Song on: step 1's part, the song back to not playing.
    void reset() {
        for (Part& pt : parts_)
            for (Track& tr : pt) {                       // hand every delta back to the pool
                drop(tr);
                tr.state = TrackState::Empty;
                tr.gain.snap(0.0f);
            }
        if (queued_ >= 0) part_ = queued_;
        if (songPart() >= 0) part_ = songPart();
        cp_ = &parts_[part_];
        queued_ = out_ = step_ = newRec_ = startRec_ = -1;
        pass_ = 0;
        L_ = pos_ = rec_ = recD_ = 0;
        recTrack_ = armed_ = -1;
        pend_ = {};
        tp_ = Transport::Running;
        restartQueued_ = false;
        lg_ = LoopGain{};
        xf_ = 0;
        endRaw();
    }

    // The mix is in mono units (a centred track: 1 on both sides); kCentre, the constant-power law's centre, is its
    // last gain before each side's soft clip. Either input may alias either output: each sample is read before it is
    // written. inR is the right input: an unwired one is zeros, and everything then runs as with a mono input.
    void process(const float* inL, const float* inR, float* outL, float* outR, uint32_t n) {
        const float dryTo = dryGain_;
        if (!enabled_) {
            for (uint32_t i = 0; i < n; ++i) {
                const float x = inL[i], xr = inR[i], d = dry_.next(dryTo, ramp_);
                outL[i] = kCentre * (d * x); outR[i] = kCentre * (d * dryRight(x, xr));
            }
            return;
        }
        for (uint32_t i = 0; i < n; ++i) {
            const float x = inL[i], xr = inR[i];        // read first: inputs and outputs may alias
            if (pend_.kind) {                            // the waiting action acts on the line (no grid now: at once)
                double ph;                               // Sync off: never waiting, so only this test per sample
                at_ = i;
                if (!gridPhase(ph) || ph < 1.0) {
                    const Pending p = pend_;
                    pend_ = {};
                    if (p.retrig) retrigger();           // MOD's start first: a press then acts on the new timeline
                    if (p.kind == Pending::Press) pressRec(p.t);
                    else if (p.kind == Pending::Arm) fireArm(p.t);
                    else if (p.kind == Pending::Restart) restart();
                    else if (p.kind == Pending::Close && recTrack_ >= 0) close(recTrack_, false);   // see dropStart()
                }
                at_ = 0;
            }
            if (armed_ >= 0 && std::max(std::fabs(x), std::fabs(xr)) >= thr_) {   // the arm fires (either side)
                const int t = armed_;
                armed_ = -1;
                at_ = i; fireArm(t); at_ = 0;
            }
            // Max length, or memory full (the last write was refused, see below): close as if B were pressed, but at
            // once (with a grid, on the last line passed). A press waiting to close it goes; one waiting on another
            // track starts that track on the next line.
            if (recTrack_ >= 0 && (rec_ == maxRec_ || pool_.full())) {
                if (pend_.t == recTrack_) pend_ = {};
                at_ = i; closeFirst(recToDub_); at_ = 0;
            }
            // Length: the first recording closes on its Nth line, as a press waiting for it would. Sync off: flag tests.
            if (fixedBars_ && recTrack_ >= 0 && gValid_) {
                double ph;
                at_ = i;
                if (gridPhase(ph) && ph < 1.0 && std::lround((rec_ - ph) / spb_) >= long(fixedBars_)) {
                    if (pend_.t == recTrack_) pend_ = {};
                    closeFirst(recToDub_);
                }
                at_ = 0;
            }
            // A recording onto the loop at the most whole loops in 5 min, or a take whose write was refused (memory full,
            // see write()): close as if B were pressed.
            const Part& C = cur();                       // once: per sample, cur()[u] costs measurably (the bench)
            OURO_UNROLL for (int u = 0; u < kTracks; ++u) {
                const Track& tr = C[u];
                if (writing(tr) && (tr.dub.full || (tr.len == cap_ && tr.pos == maxRec_ / L_ * L_))) close(u, recToDub_);
            }
            // The last track of every part went empty and its ramp ended: L resets. Stopped, the gains don't move: empty
            // is enough.
            // An arm stays, and so does a track's waiting action: it then starts the first loop. MOD's retrigger goes.
            if (L_ && (tp_ == Transport::Stopped ? allEmpty() : idle())) {
                const int a = armed_; const Pending p = pend_;
                reset();
                armed_ = a; if (p.t >= 0) pend_ = {p.kind, p.t};
            }
            const uint32_t h = histW_;
            hist_[h] = x;
            histR_[h] = xr;
            if (++histW_ == ringLen_) histW_ = 0;
            const float d = dry_.next(dryTo, ramp_);
            float yL = d * x, yR = d * dryRight(x, xr), used = 0.0f;
            if (recTrack_ >= 0) {                        // first recording, into an empty buffer (see startFirst)
                // closeFirst() rewrites the last D. fadeInGain(rec_), over recFadeIn_ (0 after a lead-in). Refused
                // (memory full), x is not recorded: the next sample closes the loop at rec_.
                Track& rt = cur()[recTrack_];
                if (float* s = sample(rt, rec_)) {
                    used = rec_ < recFadeIn_ ? float(rec_) / float(fadeIn_) : 1.0f;
                    const float vr = seeIn(rt, false, *s = x * used, xr * used);
                    if (rt.right) if (float* q = sample(rt, rt.bufR, rec_)) *q = vr;   // refused: FULL closes it next
                    waveRaise(rt, rec_, *s, rt.right ? vr : *s);
                    ++rec_;
                    rawPut(x, xr);                       // the raw take: unfaded, in step with rec_
                }
            } else if (L_ && tp_ != Transport::Stopped) {   // stopped: only the dry path, nothing moves
                Part& P = cur();                         // the current part's tracks (a switch below changes it)
                float wetL = 0.0f, wetR = 0.0f;
                OURO_UNROLL for (Track& tr : P) {        // read before write: the player hears the dry path
                    float vr;
                    const float v = play(tr, vr);
                    wetL += v * tr.pl.next(tr.panL, ramp_);
                    wetR += vr * tr.pr.next(tr.panR, ramp_);
                }
                if (xf_) crossfade(wetL, wetR);          // a retrigger's 3 ms; else only this test
                if (out_ >= 0) finishOut(x, xr, used, wetL, wetR);   // a switch's outgoing part; else only this test
                const float g = lg_.next();
                yL += g * wetL; yR += g * wetR;
                OURO_UNROLL for (Track& tr : P)          // tails and fades first: the one track
                    if (tr.tailEnd || tr.fade.left) used += writeOut(tr, x, xr);
                OURO_UNROLL for (Track& tr : P) if (writing(tr)) used += writeIn(tr, x, xr, used);   // recording: the rest
                if (++pos_ == L_) pos_ = 0;
                OURO_UNROLL for (Track& tr : P) if (tr.len && ++tr.pos == tr.len) tr.pos = 0;   // all playheads in step
                if (queued_ >= 0 || song_ || trimPend_) partEnd();   // a queued switch, the song, a trim (R2: tests only)
                // Tails and fades done too. A queued restart then asks the grid at the next sample, its first.
                if (tp_ == Transport::Stopping && lg_.ended() && !overlap()) { at_ = i + 1; park(); at_ = 0; }
            } else if (pvLeft_) {                        // stopped: a trim's preview (see moveTrim)
                const Track& tr = cur()[trim_.track];
                float vr;
                const float v = preview(vr);
                yL += v * tr.panL; yR += vr * tr.panR;
            }
            histUsed_[h] = used;
            outL[i] = softclip(kCentre * yL);
            outR[i] = softclip(kCentre * yR);
        }
        if (rawPost_) postRoll(n);                      // after a first close: once per block, not per sample
        if (gValid_) modPh_ = phaseIn(modPh_ + n, spb_);  // MOD's grid moves on: once per block, never with Sync off
        if (restLeft_ && (restLeft_ -= std::min(restLeft_, n)) == 0) auditionTrim();   // heard from the next block
        waveFollow(cur(), n);                            // the bins the play heads finished
        if (out_ >= 0) waveFollow(parts_[out_], n);
        waveScan();                                      // a track whose audio changed out of sight: a little per block
    }

    // Only one track records at a time: a press while another track records or overdubs first closes that one
    // (to Playing, never Rec->Dub), then does this track's own action. Not running, it only restarts.
    // Auto-record: an empty track arms instead (one at a time). A press cancels the arm; on another track it then acts.
    // Sync, with a grid: a press that starts a recording (first or onto the loop) or closes the first one goes on a bar
    // line. Up to kSyncGraceMs after a line it acts now, back-dated to the line instead of by the trigger latency;
    // earlier, it waits for the next line. One action waits at a time, like the arm: a press cancels it, and on another
    // track then acts (a waiting restart, any press only cancels). An arm's start and a restart go on a line too (see
    // fireArm() and restart()). MOD's retrigger waiting for its line stays (see modStarted()). A new part waiting (see
    // newPart()): any press cancels it, and only that (stopped: the restart that would start it, with it).
    void pressRec(int t) {
        if (!valid(t)) return;
        pvLeft_ = restLeft_ = 0;                         // any press ends a trim's preview first
        if (cancelNewPart()) return;
        if (pend_.kind && pend_.kind != Pending::Retrigger) {
            const bool same = pend_.t == t || pend_.kind == Pending::Restart;
            cancelWaiting();
            if (same) return;
        }
        if (tp_ != Transport::Running) { restart(); return; }
        if (armed_ >= 0) {
            const bool same = armed_ == t;
            armed_ = -1;
            if (same) return;
        }
        double ph;                                       // the free grid's first line (nothing recorded, MOD stopped)
        const bool snap = (recTrack_ >= 0 || (cur()[t].state == TrackState::Empty && !autoRec_ && (L_ || gPlaying_)))
                          && gridPhase(ph);              // is the press: back-dated by the trigger latency, no snap
        const uint32_t since = snap ? uint32_t(ph) : 0;
        if (since > msToSamples(kSyncGraceMs, sr_)) { pend_ = {Pending::Press, t, pend_.retrig}; return; }
        const Handover h = closeOthers(t);
        Track& tr = cur()[t];
        if (tr.state == TrackState::Empty && autoRec_) { armed_ = t; return; }
        const uint32_t D = snap ? since : msToSamples(trigMs_, sr_);
        switch (tr.state) {
        case TrackState::Empty:   if (L_) startDub(tr, D, h.cont, true, h.offset, h.trim); else startFirst(t, D); break;
        case TrackState::Playing: startDub(tr, D, h.cont, false, h.offset); break;
        default:                  close(t, recToDub_); break;
        }
    }

    void undo(int t) {
        if (valid(t) && t == trimTrack()) lockTrim();   // an undo or redo on the first loop
        if (!valid(t)) return;
        if (armed_ >= 0) { armed_ = -1; return; }       // an undo (the web UNDO) cancels the arm, and only that;
        if (userWaiting()) { cancelWaiting(); return; } // likewise the user's wait, on any track (not MOD's)
        Track& tr = cur()[t];
        if (tr.state == TrackState::Recording) {         // abort: the track is empty again. None of the take was heard
            tr.state = TrackState::Empty;                // (a recording onto the loop plays ahead of its writer): its
            abortTake(tr);                               // blocks go back now
            if (recTrack_ == t) noFirstLoop();
            ++changes_;
            return;
        }
        if (tr.state == TrackState::Overdubbing) {
            endDub(tr, true);                            // cancel: subtracted, not kept for redo (counted there)
        } else if (tr.undoTop > 0) {
            if (tr.nOps >= kMaxPendingOps) return;       // layer undo/redo past the cap is ignored
            const uint32_t i = --tr.undoTop;
            // ponytail: undone during its 5 ms punch-out fade, the layer keeps a hard cut where the fade stopped, which
            // a redo brings back; let the fade finish into the delta if that is heard
            if (tr.fade.left && tr.fade.layer == int32_t(i)) { tr.fade.left = 0; maybeSettle(tr); }   // stop writing into it
            addOp(tr, tr.layers[i].d, tr.layers[i].dR, -1.0f, true, int32_t(i));
            ++changes_;
        } else if (tr.state == TrackState::Playing) {    // the base: the output ramps out, the buffer stays for redo
            tr.state = TrackState::Empty;
            tr.baseUndone = true;
            ++changes_;
        }
    }

    void redo(int t) {
        if (valid(t) && t == trimTrack()) lockTrim();   // an undo or redo on the first loop
        if (!valid(t)) return;
        Track& tr = cur()[t];
        if (tr.baseUndone) {
            tr.baseUndone = false;
            tr.state = TrackState::Playing;
            if (armed_ == t) armed_ = -1;                // an arm is for an empty track only, and so is an action
            if (pend_.t == t) cancelWaiting();           // waiting for the line on it
            ++changes_;
        } else if (tr.undoTop < tr.redoTop && tr.nOps < kMaxPendingOps) {
            if (tr.layers[tr.undoTop].madeR && !tr.right) makeRight(tr, true);   // its right side is built again
            addOp(tr, tr.layers[tr.undoTop].d, tr.layers[tr.undoTop].dR, 1.0f, true, int32_t(tr.undoTop));
            ++tr.undoTop;
            ++changes_;
        }
    }

    // B's hold: t's press wait and running overdub are dropped, then its newest layer above the base is undone as
    // undo() does (duplicated from it, which stays untouched). Never aborts a recording, never undoes the base.
    void peel(int t) {
        if (valid(t) && t == trimTrack()) lockTrim();   // an undo or redo on the first loop
        if (!valid(t)) return;
        if (pend_.kind == Pending::Press && pend_.t == t) cancelWaiting();
        Track& tr = cur()[t];
        if (tr.state == TrackState::Overdubbing) endDub(tr, true);
        if (tr.state != TrackState::Playing || tr.undoTop == 0 || tr.nOps >= kMaxPendingOps) return;
        const uint32_t i = --tr.undoTop;
        if (tr.fade.left && tr.fade.layer == int32_t(i)) { tr.fade.left = 0; maybeSettle(tr); }   // stop writing into it
        addOp(tr, tr.layers[i].d, tr.layers[i].dR, -1.0f, true, int32_t(i));
        ++changes_;
    }
    // Cancels t's arm, its press wait or a pending restart (every track's); true if one was. A waiting new part (any
    // track's) is cancelled alone, as a press cancels it (a first loop's close waiting for its line stays; stopped, the
    // restart that would start the new part goes with it).
    bool cancelWait(int t) {
        if (!valid(t)) return false;
        if (cancelNewPart()) return true;
        const bool arm = armed_ == t, wait = userWaiting(t);
        if (arm) armed_ = -1;
        if (wait) cancelWaiting();
        return arm || wait;
    }
    // B's double-tap, its second press (see newPart()): t's arm, and a press or arm on t waiting for its line to start
    // a recording, go. The takes that waiting press would close first (a recording onto the loop, an overdub) close now,
    // as a press on them would: a closed take stays. A press waiting to close the first recording stays, and so does
    // the close in a waiting handover to t (the first recording's close, then t's start): either way only the close
    // lands on the line, never Rec->Dub.
    void dropStart(int t) {
        if (!valid(t)) return;
        if (armed_ == t) armed_ = -1;
        if (pend_.t != t) return;                        // none on t (a restart, MOD's lone retrigger: t -1)
        if (recTrack_ < 0) {                             // a start: first recording, onto the loop, or an arm's
            cancelWaiting();
            closeOthers(t);                              // the handover's closes (an arm's were done when it armed)
            return;
        }
        pend_.kind = Pending::Close;                     // the close alone: no Rec->Dub, no start after it
        pend_.t = recTrack_;
    }
    // t recording onto the loop or overdubbing closes as its B press would, ending in Playing; else nothing.
    void closeTake(int t) {
        if (!valid(t) || recTrack_ == t || !writing(cur()[t])) return;
        close(t, false);
    }

    // Drops the track's layers and redo; it goes Empty and ramps out. The buffer and the pending ops stay.
    void clearTrack(int t) {
        if (!valid(t)) return;
        if (t == trimTrack()) lockTrim();
        pvLeft_ = restLeft_ = 0;
        Track& tr = cur()[t];
        ++changes_;                                      // clearAll() counts here too
        if (armed_ == t) armed_ = -1;
        if (pend_.t == t) cancelWaiting();
        dropLayers(tr);                                  // an op still reading a layer keeps it: the ramp-out is smooth
        if (tr.state == TrackState::Recording) abortTake(tr);   // a take none of which was heard (see undo())
        tr.state = TrackState::Empty;
        if (recTrack_ == t) noFirstLoop();
    }
    // Every track of every part, then part A (Song on: step 1's part, the song rewound). The parts still heard (the
    // current one, a switch's outgoing one) ramp out and A is queued: L's reset (see reset()) goes there; with nothing
    // recorded, at once. A waiting new part goes (stopped: its start's recording too).
    void clearAll() {
        lockTrim();
        if (!enabled_) return;
        for (int t = 0; t < kTracks; ++t) clearTrack(t);
        for (int p = 0; p < kParts; ++p)                 // frozen at gain 0, the others give their blocks back now
            for (Track& tr : parts_[p])
                if (p != part_) { dropLayers(tr); tr.state = TrackState::Empty; if (p != out_) drop(tr); }
        step_ = -1; pass_ = 0;
        const int to = std::max(songPart(), 0);
        queued_ = to != part_ ? to : -1;
        newRec_ = startRec_ = -1;
        if (!L_ && queued_ >= 0) switchPart(queued_);
    }

    // Parts: kParts sets of kTracks tracks; every per-track call acts on the current part's track t. Part p plays next:
    // from the current part's end (see switchPart()); stopped or with nothing recorded, at once; during the first
    // recording, at the first part end after its close. The current part cancels a queued switch, and another replaces
    // it: a waiting new part goes either way (see newPart()). Another part turns the song off (the song's own switches
    // don't come here).
    void setPart(int p) {
        pvLeft_ = restLeft_ = 0;
        if (!enabled_ || p < 0 || p >= kParts) return;
        newRec_ = startRec_ = -1;                        // stopped, a new part's start records nothing (it still comes)
        if (p == part_) { queued_ = -1; return; }
        song_ = false; step_ = -1; pass_ = 0;
        if (tp_ == Transport::Stopped || (!L_ && recTrack_ < 0)) switchPart(p);
        else queued_ = p;
    }
    // B's double-tap: the next part (D wraps to A), Song off as setPart() turns it. An empty one starts from track t at
    // the switch (see switchPart()): the tracks below t copied, t recording from the switch sample (Auto Rec: armed),
    // nothing above; one holding audio is a plain switch. Running, it is queued as setPart() queues it. While it waits,
    // a press (any track) or cancelWait() cancels it, and so do a stop, Clear All, Song on and a load; Part replaces it.
    // Stopped: switched at once, then restart(), whose start records t; with Sync it can wait for the line (a restart
    // already waiting is kept), and cancelled the looper stays stopped in the new part, nothing recording. Stopping:
    // queued for the park, and restart() (see there: the park restarts in the new part; a sounding End of loop or Fade
    // stop is cancelled instead, and the switch waits as running). Nothing recorded: switched at once, then t's press as
    // B's tap (the first recording, an arm or a Sync wait).
    void newPart(int t) {
        lockTrim();
        if (!valid(t)) return;
        const int p = (part_ + 1) % kParts;
        if (!L_ && recTrack_ < 0) { setPart(p); pressRec(t); return; }
        song_ = false; step_ = -1; pass_ = 0;            // as setPart()
        queued_ = p;
        newRec_ = emptyPart(p) ? t : -1;
        if (tp_ == Transport::Stopped) switchPart(p);
        if (tp_ != Transport::Running && pend_.kind != Pending::Restart) restart();
    }
    // The track a waiting new part records (stopped: once its start comes), -1: none.
    int newPartTrack() const { return newRec_ >= 0 ? newRec_ : startRec_; }
    int part() const { return part_; }
    int queuedPart() const { return queued_; }           // -1: none
    // A pass of the current part: its longest track; L if it has none; 0 before L.
    uint32_t partLength() const { uint32_t len; longest(len); return len; }

    // The song (Song on): kSteps steps of a part played for repeats (1-16) passes, up to the first Loop (back to step
    // 1) or Stop. At each part end it counts a pass; once a step's repeats are done the next step's part plays (see
    // switchPart(), copy on entry included; a step on the part playing just goes on). A Stop step stops with the Stop
    // Mode kRampMs before the last pass ends (Instant and End of loop end on it, Fade fades out from there); once
    // stopped, or that stop cancelled by B, the song is back to not playing, Song still on. Turned on while playing,
    // the song starts at the next part end; any restart (from stopped, or MOD's start) starts it from the top. From
    // nothing, the first loop is recorded in step 1's part and the song starts at its close. Clear All rewinds it. On,
    // it drops a queued switch (a waiting new part with it).
    void setSong(bool on) {
        if (on == song_) return;
        song_ = on; step_ = -1; pass_ = 0;
        ++changes_;
        if (on) queued_ = newRec_ = startRec_ = -1;
        songHome();
    }
    // Step i (0-15): part 0-3, kStepLoop or kStepStop, played repeats (1-16) times. Default: A x1, then Loop.
    void setStep(int i, int part, uint32_t repeats) {
        if (i < 0 || i >= kSteps || part < 0 || part > kStepStop) return;
        const Step was = steps_[i];
        steps_[i] = {int8_t(part), uint8_t(std::max(1u, std::min(repeats, 16u)))};
        changes_ += was.part != steps_[i].part || was.reps != steps_[i].reps;
        if (i == 0) songHome();
    }
    // The Stop Mode a Stop step uses (stop() takes its own).
    void setStopMode(StopMode m, float fadeMs) { songStop_ = m; songFadeMs_ = fadeMs; }
    bool songOn() const { return song_; }
    int songStep() const { return step_; }               // the step playing, -1: not playing
    uint32_t songPass() const { return pass_; }          // its passes done
    uint32_t songLength() const {                        // the steps before the first Loop or Stop
        uint32_t n = 0;
        while (n < kSteps && steps_[n].part < kParts) ++n;
        return n;
    }
    int stepPart(int i) const { return i >= 0 && i < kSteps ? steps_[i].part : kStepLoop; }
    uint32_t stepRepeats(int i) const { return i >= 0 && i < kSteps ? steps_[i].reps : 1; }

    // Closes every writer and cancels an arm or a waiting action, then fades the loops out (stopped: it only cancels a
    // waiting restart, a new part's recording with it). Any stop cancels a waiting new part, its switch too (one queued
    // with Part happens at the park).
    // Stopping never changes the loop: the engine parks (see park()) once the fade, every tail and every punch-out fade
    // have ended. Instant: kRampMs now.
    // EndOfLoop: kRampMs ending where the longest track's pass ends (measured after the closes). A rest of
    // kFadeInMs..kRampMs fades at once over the rest, still ending there; a shorter rest fades over kFadeInMs, and the
    // park then jumps back to the longest track's beginning. Fade: fadeMs (kRampMs..10 s) now,
    // cubic. A second stop cancels a queued restart and, while the loops still sound, cuts to Instant from the current
    // gain. A stop that closes the first recording parks silently in every mode (R7): Instant from loop gain 0.
    void stop(StopMode mode, float fadeMs = 3000.0f) {
        if (!enabled_) return;
        songStopping_ = false;                           // the song's own sets it after (see partEnd())
        pend_ = {};
        cancelNewPart();
        if (tp_ == Transport::Stopped) return;
        if (tp_ == Transport::Stopping) {
            restartQueued_ = false;
            if (lg_.v > 0.0f) { stopMode_ = StopMode::Instant; lg_.start(false, 0, ramp_); }
            return;
        }
        armed_ = -1;
        const bool first = recTrack_ >= 0;
        for (int u = 0; u < kTracks; ++u) if (writing(cur()[u])) close(u, false);
        if (!L_ || allEmpty()) return;                   // nothing to stop
        tp_ = Transport::Stopping;
        stopMode_ = first ? StopMode::Instant : mode;
        restartQueued_ = false;
        if (first) { lg_.v = 0.0f; lg_.start(false, 0, ramp_); return; }
        uint32_t wait = 0, len = ramp_;
        if (mode == StopMode::EndOfLoop) {
            // ponytail: started while the loop gain still rises (within kFadeInMs of a restart or kRampMs of a cancel;
            // automation or MIDI only), the wait holds the partial gain; let the rise finish during the wait if heard
            uint32_t ml;
            const uint32_t mp = longest(ml), r = ml - mp;
            if (r > ramp_) wait = r - ramp_; else len = std::max(r, fadeIn_);
        } else if (mode == StopMode::Fade) {             // clamped in ms first: msToSamples(NaN or < 0) is undefined
            len = msToSamples(std::min(10000.0f, std::max(kRampMs, fadeMs)), sr_);
        }
        lg_.start(false, wait, len);
    }
    // Stopped: plays again from the top. The track gains did not move while stopped: they snap, and the loops fade in.
    // With a grid it goes on a line, as a press does: up to kSyncGraceMs after one it starts now, every playhead
    // advanced by the samples since, as if it had started on the line; earlier, it waits for the next line. MOD
    // stopped, the loop's own grid is at its top (the park put it there), so at once. Again while it waits: cancelled.
    // Stopping: a pending End of loop or Fade stop is cancelled (the loops ramp back up; the song's Stop rewinds the
    // song: step 1 at the next part end, as the park would); otherwise the restart waits for the park.
    void restart() {
        pvLeft_ = restLeft_ = 0;
        if (tp_ == Transport::Stopping) {
            if (stopMode_ != StopMode::Instant && !lg_.ended()) {
                tp_ = Transport::Running;
                lg_.start(true, 0, ramp_);
                if (songStopping_) { step_ = -1; pass_ = 0; }
            }
            else restartQueued_ = true;
            return;
        }
        if (tp_ != Transport::Stopped) return;
        if (pend_.kind == Pending::Restart) { cancelWaiting(); return; }
        double ph;
        const uint32_t since = gridPhase(ph) ? uint32_t(ph) : 0;
        if (since > msToSamples(kSyncGraceMs, sr_)) { pend_ = {Pending::Restart, -1}; return; }
        start(since);
    }

    // Sync = Bars: MOD's transport started (the plugin calls it on the edge, before process()). atLine: on a bar line,
    // at this block's first sample; else on the next line. Running: every track retriggers (see retrigger()); a later
    // line makes it the waiting action, or joins the one waiting (it goes first on the line), and a press or C keeps
    // it: only a stop or Sync off cancels it. Stopped: it starts from the top, or the restart waits for the line.
    // Stopping: a stop still sounding (End of loop, Fade) is cancelled as B cancels it, then as Running; else it
    // restarts at the park, on MOD's grid (see restart()). A first recording ignores it, and so do empty tracks.
    void modStarted(bool atLine) {
        if (!enabled_ || recTrack_ >= 0 || allEmpty()) return;
        if (tp_ == Transport::Stopping) { restart(); if (tp_ != Transport::Running) return; }
        if (tp_ == Transport::Stopped) {                 // only a restart can wait: kept, never toggled
            if (atLine) { pend_ = {}; start(0); } else pend_ = {Pending::Restart, -1};
            return;
        }
        if (!atLine) { if (!pend_.kind) pend_.kind = Pending::Retrigger; pend_.retrig = true; return; }
        pend_.retrig = false;
        if (pend_.kind == Pending::Retrigger) pend_ = {};
        retrigger();
    }
    // MOD's transport stopped: a stop with the Stop Mode. A first recording closes on the last line passed, or under a
    // bar is dropped (see closeFirst()).
    void modStopped(StopMode mode, float fadeMs) { stop(mode, fadeMs); }

    // Playback gains: settings, stored even while disabled; every gain ramps to its target over kRampMs.
    void setOn(int t, bool on) { if (inRange(t) && cur()[t].on != on) { cur()[t].on = on; ++changes_; } }
    // Part p's, any part: a C double-tap puts back a track in the part a song stop has just left.
    void setOnIn(int p, int t, bool on) {
        if (p >= 0 && p < kParts && inRange(t) && parts_[p][t].on != on) { parts_[p][t].on = on; ++changes_; }
    }
    void toggleOn(int t) { if (inRange(t)) { cur()[t].on = !cur()[t].on; ++changes_; } }
    bool isOn(int t) const { return inRange(t) && cur()[t].on; }
    // The track keeps a right side of its own (a stereo take, or a stereo piece or file); else its audio plays on both.
    bool isStereo(int t) const {
        const Track& tr = valid(t) ? cur()[t] : cur()[0];
        return valid(t) && tr.state != TrackState::Empty && tr.right && (!tr.deciding || !tr.wasMono);
    }
    void setVolumeDb(int t, float db) {
        if (!inRange(t)) return;
        db = std::max(-60.0f, std::min(db, 6.0f));                // NaN -> -60, +inf -> +6
        if (db == cur()[t].volDb) return;
        cur()[t].volDb = db;
        cur()[t].vol = std::pow(10.0f, db / 20.0f);
        ++changes_;
    }
    float volumeDb(int t) const { return inRange(t) ? cur()[t].volDb : 0.0f; }
    // Constant power: theta = (pan / 100 + 1) pi/4, left cos, right sin; in mono units (x sqrt 2: centre 1 each, kCentre
    // is the mix's last gain). Clamped to -100..100; NaN is centre (a bit test: the build's -ffast-math drops x != x).
    void setPan(int t, float pan) {
        if (!inRange(t)) return;
        uint32_t bits; std::memcpy(&bits, &pan, sizeof bits);
        pan = (bits & 0x7fffffffu) > 0x7f800000u ? 0.0f : std::max(-100.0f, std::min(pan, 100.0f));
        Track& tr = cur()[t];
        if (pan == tr.pan) return;
        const double th = (double(pan) / 100.0 + 1.0) * M_PI / 4.0;   // double: the centre lands on exactly 1.0f
        tr.pan = pan;
        tr.panL = float(std::sqrt(2.0) * std::cos(th));
        tr.panR = float(std::sqrt(2.0) * std::sin(th));
        ++changes_;
    }
    float pan(int t) const { return inRange(t) ? cur()[t].pan : 0.0f; }
    void setDryGain(float g) { dryGain_ = g; }          // dryGain(Dry's dB)
    void setBypass(bool on) { bypass_ = on; }            // mutes the loops (they keep running); dry is unchanged
    void snapGains() {                                   // jump every gain to its target (first run after load)
        for (Track& tr : cur()) { tr.gain.snap(target(tr)); snapPan(tr); }
        dry_.snap(dryGain_);
    }

    void setTailMs(float ms) { tailMs_ = std::max(0.0f, std::min(ms, kMaxLoopSeconds * 1000.0f)); }
    // At most kMinLoopMs (kHistoryMs before it grew for Sync): startDub's write position needs a back-date within 2 L.
    void setTriggerLatencyMs(float ms) { trigMs_ = std::max(0.0f, std::min(ms, kMinLoopMs)); }
    void setRecToDub(bool on) { recToDub_ = on; }
    void setFixedBars(uint32_t n) { fixedBars_ = n; }   // Length: 0 = free
    // Snap (0-kSnapMax of a loop): how far off a loop top a recording onto the loop may start or stop and still count
    // as on it (see closeOntoLoop()).
    void setSnap(float f) { snapWin_ = std::max(0.0f, std::min(f, kSnapMax)); }
    float snap() const { return snapWin_; }
    void setAdvanceMs(float ms) { advMs_ = std::max(0.0f, std::min(ms, 30.0f)); }   // earlier only (R7)
    void setAutoRec(bool on) {                           // off: nothing starts by itself
        autoRec_ = on;
        if (!on) { armed_ = -1; if (pend_.kind == Pending::Arm) cancelWaiting(); }
    }
    void setThresholdDb(float db) {                      // NaN -> -60
        thr_ = std::pow(10.0f, std::max(-60.0f, std::min(db, -10.0f)) / 20.0f);
    }
    // Sync = Bars (off: no grid, everything as before). setGrid comes once per block, before process(): MOD's bar
    // grid at the block start. toNextBar: samples to the next bar line, in [0, samplesPerBar). A bar outside
    // kMinLoopMs..kMaxLoopSeconds is no grid. Off: the grid is ignored and nothing kept up; MOD's waiting retrigger
    // goes (off: don't follow MOD), a waiting press acts at once.
    void setSync(bool on) {
        sync_ = on;
        if (on) return;
        gValid_ = false;
        pend_.retrig = false;
        if (pend_.kind == Pending::Retrigger) pend_ = {};
    }
    void setGrid(bool valid, bool playing, double samplesPerBar, double toNextBar) {
        gValid_ = sync_ && valid && samplesPerBar >= minLoop_ && samplesPerBar <= maxRec_;   // NaN fails
        gPlaying_ = playing;
        spb_ = samplesPerBar;
        modPh_ = toNextBar > 0.0 && toNextBar <= spb_ ? spb_ - toNextBar : 0.0;
    }

    // Not clamped here (the plugin's parameter range does that); the pool clamps to what it reserved.
    // Lowering it below the current use only takes effect at the next allocation.
    void setBudgetMb(float mb) { pool_.setBudgetBytes(mb > 0.0f ? size_t(double(mb) * 1048576.0) : 0); }   // NaN -> 0
    size_t undoBytes() const { return size_t(pool_.undoUsed()) * BlockPool::kBlock * sizeof(float); }
    // A write of track audio found the pool full with no undo layer left to give up; until a block comes back.
    bool memoryFull() const { return pool_.latched(); }
    uint32_t blocksUsed() const { return pool_.used() - pool_.spareUsed(); }   // the loops and undo, not the raw take

    TrackState state(int t) const { return valid(t) ? cur()[t].state : TrackState::Empty; }
    NextAction nextAction(int t) const {
        switch (state(t)) {
        case TrackState::Empty:     return NextAction::Rec;
        case TrackState::Recording: return recToDub_ ? NextAction::Dub : NextAction::Play;
        case TrackState::Playing:   return NextAction::Dub;
        default:                    return NextAction::Play;
        }
    }
    bool canUndo(int t) const { return state(t) != TrackState::Empty; }
    bool canRedo(int t) const { return valid(t) && (cur()[t].baseUndone || cur()[t].undoTop < cur()[t].redoTop); }
    uint32_t undoDepth(int t) const { return valid(t) ? cur()[t].undoTop : 0; }
    // The layers heard now: 0 empty, else the recording plus its dubs still applied (one in progress, and those the
    // budget merged into the base, count). It follows the presses: an undo counts at once, not as its pass applies it.
    uint32_t layerCount(int t) const {
        if (state(t) == TrackState::Empty) return 0;
        const Track& tr = cur()[t];
        return 1 + tr.baked + tr.undoTop + (tr.state == TrackState::Overdubbing ? 1 : 0);
    }
    uint32_t pendingOps(int t) const { return valid(t) ? cur()[t].nOps : 0; }
    uint32_t loopLength() const { return L_; }
    uint32_t position() const { return pos_; }
    // A whole number of loops; 0 while it records, and once it is empty with no base kept for redo.
    uint32_t trackLength(int t) const {
        if (!valid(t) || cur()[t].state == TrackState::Recording) return 0;
        return cur()[t].state != TrackState::Empty || cur()[t].baseUndone ? cur()[t].len : 0;
    }
    // Samples since the track's beginning, the pass start where it started (so it is position() mod L). Recording onto
    // the loop it still grows: the base phase at the start plus the samples since.
    uint32_t trackPosition(int t) const {
        if (state(t) == TrackState::Recording) return cur()[t].len ? cur()[t].phase + cur()[t].pos : 0;
        return trackLength(t) ? (cur()[t].pos + cur()[t].phase) % cur()[t].len : 0;
    }
    Transport transport() const { return tp_; }
    int armedTrack() const { return armed_; }            // -1: none
    bool waiting() const { return pend_.kind; }          // an action waits for the next bar line
    // The wait is the user's own: a press or arm on t, a close on t (the first recording's, see dropStart()), or a
    // restart (not MOD's lone retrigger). No t: on any track.
    bool userWaiting() const { return pend_.kind && pend_.kind != Pending::Retrigger; }
    bool userWaiting(int t) const {
        const bool onT = pend_.kind == Pending::Press || pend_.kind == Pending::Arm || pend_.kind == Pending::Close;
        return pend_.kind == Pending::Restart || (onT && pend_.t == t);
    }
    int waitingTrack() const { return pend_.t; }         // its track; -1: none, or a restart
    // A REC waits: an Auto Rec arm, a new part's recording, or a press, arm or close waiting for the bar line (not a
    // restart, unless it starts a new part's recording; not MOD's retrigger).
    bool recWaiting() const {
        return armed_ >= 0 || newPartTrack() >= 0 || pend_.kind == Pending::Press || pend_.kind == Pending::Arm
            || pend_.kind == Pending::Close;
    }
    uint32_t bars() const { return L_ ? bars_ : 0; }     // the first loop's bars (1 if recorded without a grid)
    // What L would be if closed now (with a grid: before the rounding to bars). An arm's start can be back-dated less
    // than the close: 0 until rec_ passes recD_.
    uint32_t recordedSamples() const { return recTrack_ >= 0 && rec_ > recD_ ? rec_ - recD_ : 0; }
    double sampleRate() const { return sr_; }
    bool enabled() const { return enabled_; }
    // The face's waveform of the current part's track t, n bars of samplesPerBar samples of track time each (as
    // trackPosition() counts it; the first take: 0..recordedSamples()): bar k is the loudest bin starting in its span
    // (none starts there: the one it lies in), 0..255. side 1: the right side (a track without one: its audio).
    // Returns n, 0 for an empty track. Cheap: no sample is read, only the bins.
    // The largest of bins [q0, q1): a plain byte max, kept out of line so it vectorizes.
    static __attribute__((noinline)) uint8_t peakOf(const uint8_t* w, uint32_t q0, uint32_t q1) {
        uint8_t m = 0;
        for (uint32_t q = q0; q < q1; ++q) m = w[q] > m ? w[q] : m;
        return m;
    }
    uint32_t waveBars(int t, int side, uint8_t* out, uint32_t n, double samplesPerBar) const {
        if (!valid(t) || state(t) == TrackState::Empty || !nWave_) return 0;
        const Track& tr = cur()[t];
        const uint8_t* w = tr.wave[side && tr.right ? 1 : 0];
        const bool first = recTrack_ == t, onto = !first && tr.state == TrackState::Recording;
        const uint64_t len = first || onto ? uint64_t(nWave_) * kWaveChunk : tr.len, phase = tr.phase;   // linear: no wrap
        if (!len) return 0;
        for (uint32_t k = 0; k < n; ++k) {
            uint64_t a = uint64_t(k * samplesPerBar), b = std::max(a + 1, uint64_t((k + 1) * samplesPerBar));
            if (onto) {                                  // index = track time - phase; nothing before the phase
                if (b <= phase) { out[k] = 0; continue; }
                a = std::max(a, phase) - phase; b -= phase;
            } else if (!first) {                         // index = (track time - phase) mod len
                const uint64_t c = b - a;
                a = (a % len + len - phase % len) % len; b = a + c;
            }
            uint8_t m = 0;
            bool any = false;
            auto bins = [&](uint64_t x, uint64_t y) {    // the bins starting in index [x, y): one plain byte max
                const uint32_t q0 = uint32_t(std::min<uint64_t>((x + kWaveChunk - 1) / kWaveChunk, nWave_));
                const uint32_t q1 = uint32_t(std::min<uint64_t>((y + kWaveChunk - 1) / kWaveChunk, nWave_));
                if (q0 < q1) { m = std::max(m, peakOf(w, q0, q1)); any = true; }
            };
            bins(a, std::min(b, len));
            if (b > len) bins(0, std::min(b - len, len));   // past the track's end: its beginning
            if (!any) { const uint64_t q = std::min(a, len - 1) / kWaveChunk; if (q < nWave_) m = w[q]; }
            out[k] = m;
        }
        return n;
    }
    // Tests: the bins of track t a clear would zero (its aside's apart).
    uint32_t waveUsed(int t) const { return valid(t) ? cur()[t].waveHi : 0; }
    // Part p's track t holds audio (any part; not Empty).
    bool hasAudio(int p, int t) const { return p >= 0 && p < kParts && inRange(t) && parts_[p][t].state != TrackState::Empty; }
    bool rightInputSeen() const { return rightSeen_; }   // the right input has passed the floor since init()

    // Saved pieces. A save takes a snapshot here, and a worker thread writes it out while the audio thread plays on; a
    // load lends the worker the whole engine (no process() or control call meanwhile), which imports the piece.
    // Settled: nothing writes into a track (no take, first loop's tail or punch-out fade in any part, no outgoing part).
    bool settled() const {
        if (out_ >= 0) return false;
        for (const Part& pt : parts_)
            for (const Track& tr : pt) if (writing(tr) || tr.tailEnd || tr.fade.left) return false;
        return true;
    }
    // Settled and none held: every track shared into the snapshot as copy on entry shares it (blocks and pending ops by
    // reference, no allocation), m filled but for bpm. A base undone for redo is not heard: an empty track in m.
    bool takeSnapshot(PieceMeta& m) {
        if (snapHeld_ || !settled()) return false;
        for (int p = 0; p < kParts; ++p)
            for (int t = 0; t < kTracks; ++t) {
                const Track& s = parts_[p][t];
                copy(snap_[p][t], s);
                m.track[p][t] = PieceTrack(s.state == TrackState::Empty ? 0 : s.len, s.volDb, s.on, s.pan,
                                           s.state != TrackState::Empty && s.right);
            }
        m.rate = uint32_t(std::lround(sr_)); m.loop = L_; m.bars = bars_; m.part = part_; m.song = song_;
        for (int i = 0; i < kSteps; ++i) { m.stepPart[i] = steps_[i].part; m.stepReps[i] = steps_[i].reps; }
        snapHeld_ = true;
        return true;
    }
    bool snapshotHeld() const { return snapHeld_; }
    // Worker thread, while held: n samples of track (p, t) (len > 0 in m) from sample `from` of its beginning (index
    // len - phase), as heard once every pending op has passed. It touches only the snapshot's tracks, which nothing else
    // touches while it is held, and blocks they hold a reference to (their buffers', their ops' deltas), which the audio
    // thread never writes or frees meanwhile: a write copies a shared block first, a delta held is complete. It writes no
    // refcount or free list; its delta cursors are its own, and get()'s cache is the snapshot buffer's.
    // side 1: the right side (a track without one: its audio, which plays on both).
    void readSnapshot(int p, int t, uint32_t from, float* dst, uint32_t n, int side = 0) const {
        const Track& tr = snap_[p][t];
        const uint32_t len = tr.len;
        const TrackBuf& b = side && tr.right ? tr.bufR : tr.buf;
        DeltaCursor c[kOpSlots];
        uint32_t i = (len - tr.phase + from % len) % len;
        for (uint32_t k = 0; k < n; ++k) {
            float v = b.get(pool_, i);
            for (uint32_t j = 0; j < tr.nOps; ++j) {      // what each op still owes at i, added as commit() adds it
                const Op& op = tr.ops[j];
                if ((i + len - op.at) % len >= op.len - op.done) continue;
                if (op.fold) v += b.get(pool_, i + len);
                else {
                    const Delta& d = side && tr.right ? op.dR : op.d;
                    const uint32_t off = (i + len - d.start()) % len;
                    if (off < d.length()) v += op.sign * d.read(pool_, c[j], off);
                }
            }
            dst[k] = v;
            if (++i == len) i = 0;
        }
    }
    void dropSnapshot() {
        for (Part& pt : snap_) for (Track& tr : pt) { drop(tr); tr.state = TrackState::Empty; }
        snapHeld_ = false;
    }
    // Worker thread, the engine lent. A load: importBegin(), each track's audio from its beginning (from + n <= its len,
    // checked against maxTrackLength() before), importEnd().
    // Every part empty, L unset, running (a failed load ends here). Unlike Clear All, which goes to A (Song on: step 1's
    // part), the current part stays (a queued part, or Song on: step 1's, is taken).
    void importBegin() { reset(); }
    // side 1: the track's right side (it then keeps one).
    bool importTrack(int p, int t, uint32_t from, const float* src, uint32_t n, int side = 0) {   // false: the pool refused
        Track& tr = parts_[p][t];
        if (side) tr.right = true;
        TrackBuf& b = side ? tr.bufR : tr.buf;
        const bool file = p == part_ && t == 0;           // a file's raw take: its peaks (a piece's: harmless)
        for (uint32_t i = 0; i < n; ++i) {
            float* s = b.at(pool_, from + i);
            if (!s) return false;
            *s = src[i];
            if (file) peak(from + i, src[i]);
        }
        ++trimRev_;
        return true;
    }
    // Worker thread, lent, after importBegin() and importTrack() into the current part's first track: the file (len
    // samples, at most maxTrackLength()) becomes the first loop with its trim open, stopped at its top (the plugin
    // starts it). With Sync = Bars and a tempo: the nearest whole number of bars, at least one; past the file, silence.
    // stereo false: the right side imported (if any) goes; the file plays as mono.
    void importFileEnd(uint32_t len, bool stereo = false) {
        if (!stereo) { cur()[0].bufR.clear(pool_); cur()[0].right = false; }
        uint32_t e = std::min(len, maxRec_);
        if (gValid_ && spb_ > 0.0) {
            const double bars = std::max(1.0, std::min(std::round(double(e) / spb_), std::floor(double(maxRec_) / spb_)));
            e = uint32_t(std::lround(bars * spb_));
        }
        trim_ = Trim();
        trim_.open = trim_.file = trim_.swapped = true;
        trim_.track = 0;
        trim_.start = trim_.defStart = 0; trim_.end = trim_.defEnd = e;
        rawW_ = std::max(len, e); rawOn_ = false; rawPost_ = 0;
        cur()[0].state = TrackState::Playing;
        applyTrim(false);
        for (int p = 0; p < kParts; ++p) waveDirtyPart(p);
        ++changes_;
        tp_ = Transport::Stopped;
    }
    // Every track at its beginning (pos, phase 0), one layer, stopped at the top: restart() plays the piece from there.
    // On and volume through their setters (the clamp: the file is the user's to edit), which act on the current part.
    // Song on, stopped in step 1's part (see songHome()): stopped only once the steps and Song are in, so neither
    // setter switches on the old Song or the old step 1.
    void importEnd(const PieceMeta& m) {
        L_ = m.loop; bars_ = m.bars;
        for (int p = 0; p < kParts; ++p) {
            cp_ = &parts_[p];
            for (int t = 0; t < kTracks; ++t) {
                cur()[t].len = m.track[p][t].len;
                cur()[t].state = cur()[t].len ? TrackState::Playing : TrackState::Empty;
                setOn(t, m.track[p][t].on);
                setVolumeDb(t, m.track[p][t].volDb);
                setPan(t, m.track[p][t].pan);
            }
        }
        part_ = m.part; cp_ = &parts_[part_];
        for (int p = 0; p < kParts; ++p) waveDirtyPart(p);
        for (int i = 0; i < kSteps; ++i) setStep(i, m.stepPart[i], m.stepReps[i]);   // L set, running: no switch
        setSong(m.song);
        tp_ = Transport::Stopped;
        songHome();
    }
    // Trimming the first loop. Positions are raw: 0 is the earliest sample kept (the first loop's pre-roll, or a file's
    // start); lo..hi is what is kept, start..end the loop, defStart..defEnd where it was before any trim.
    struct TrimInfo { bool open, file; uint32_t lo, hi, start, end, defStart, defEnd; };
    TrimInfo trim() const {
        return TrimInfo{trim_.open, trim_.file, 0, rawW_, trim_.start, trim_.end, trim_.defStart, trim_.defEnd};
    }
    int trimTrack() const { return trim_.open ? trim_.track : -1; }
    bool previewing() const { return pvLeft_ > 0; }    // a stopped trim's preview plays (the transport stays Stopped)
    // The raw position heard (trim() lo..hi): the loop's while it runs, the preview's while stopped; UINT32_MAX: none.
    uint32_t trimPlayhead() const {
        if (!trim_.open) return UINT32_MAX;
        if (pvLeft_) return appStart_ + pvPos_;
        return tp_ == Transport::Stopped ? UINT32_MAX : appStart_ + trackPosition(trim_.track);
    }
    // A file may load: nothing recorded, or only a loaded file still trimmable (it is replaced).
    bool canImport() const { return allEmpty() || (trim_.open && trim_.file); }
    // The raw take's level, n columns over lo..hi: the largest |sample| per column, 0..255. Returns trimRevision().
    uint32_t trimPeaks(uint8_t* cols, uint32_t n) const {
        const uint64_t hi = rawW_;
        for (uint32_t c = 0; c < n; ++c) {
            const uint32_t a = uint32_t(hi * c / n / kPeakChunk), b = std::max(a + 1, uint32_t((hi * (c + 1) / n + kPeakChunk - 1) / kPeakChunk));
            uint8_t m = 0;
            for (uint32_t k = a; k < b && k < nPeaks_; ++k) m = std::max(m, peaks_[k]);
            cols[c] = m;
        }
        return trimRev_;
    }
    uint32_t trimRevision() const { return trimRev_; }   // changes with the raw take's audio or the window
    float trimRaw(uint32_t r) const { return r < rawW_ ? rawSrc().raw(pool_, r) : 0.0f; }   // the raw take at r
    // Moves Start (edge 0) or End (edge 1) by samples, clamped to what is kept (lo..hi) and to a loop of minLoop_ to
    // maxRec_. Sync = Bars with a grid: whole bars, at least one: End moves a bar per call (by the sign), Start slides
    // the window. It is heard once the knob rests kTrimRestMs (see auditionTrim()); until then what plays goes on (a
    // preview fades out), and on MOD's grid only at the next pass top. Nothing while the trim is closed.
    void moveTrim(int edge, int32_t samples) {
        if (!trim_.open) return;
        const int64_t hi = rawW_, minL = minLoop_, maxL = maxRec_, d = samples;
        int64_t s = trim_.start, e = trim_.end;
        if (gValid_ && spb_ > 0.0) {
            const int64_t len = e - s;
            if (edge == 1) {
                if (!d) return;
                const int64_t bars = std::max<int64_t>(1, std::llround(double(len) / spb_) + (d > 0 ? 1 : -1));
                const int64_t nl = std::llround(double(bars) * spb_);
                if (s + nl > hi || nl > maxL) return;    // a bar past the audio kept: no move
                e = s + nl;
            } else {
                s = std::max<int64_t>(0, std::min(s + d, hi - len));
                e = s + len;
            }
        } else if (edge == 0) s = std::max(std::max<int64_t>(0, e - maxL), std::min(s + d, e - minL));
        else e = std::max(s + minL, std::min(e + d, std::min(hi, s + maxL)));
        trim_.start = uint32_t(s); trim_.end = uint32_t(e);
        trimPend_ = trim_.start != appStart_ || trim_.end != appEnd_;
        if (pvLeft_ > fadeIn_) pvLeft_ = fadeIn_;
        restEdge_ = edge; restLeft_ = trimRest_;
    }
    // The knob rested: stopped, the window and a preview; running off MOD's grid, the window at once (playTrim()).
    void auditionTrim() {
        if (!trim_.open) return;
        if (tp_ == Transport::Stopped) { applyTrim(false); startPreview(restEdge_); }
        else if (tp_ == Transport::Running && !gValid_) playTrim(restEdge_);
    }
    uint32_t capacityBlocks() const { return pool_.reserved(); }
    uint32_t maxTrackLength() const { return maxRec_; }
    uint32_t minLoopLength() const { return minLoop_; }
    uint32_t audioRefusals() const { return pool_.refusals(); }
    // +1 when what a save writes may have changed: a take's close, an accepted undo or redo, a clear, on, volume, a step
    // or Song changed, a copy on entry. Not on playback, the song advancing, or a switch without a copy.
    uint32_t changes() const { return changes_; }
    bool empty() const { return allEmpty(); }

private:
    static constexpr uint32_t kOpSlots = 2 * (kMaxPendingOps + 1);
    // refs: pending ops reading d (and dR). dR: the right side's delta (empty on a track without one; it can begin later
    // than d, see rightAlive()). madeR: this overdub turned a mono track stereo (its undo makes it mono again).
    struct Layer { Delta d, dR; uint32_t seq = 0; uint8_t refs = 0; bool madeR = false; };
    struct Op {                          // pending undo/redo: adds sign*d at the playhead over the len positions it owes
        Delta d;                         // a copy of the handle: the blocks are shared with the layer
        DeltaCursor c;
        Delta dR;                        // the same on the right side (added only while the track has one)
        DeltaCursor cR;
        float sign = 0.0f;
        uint32_t at = 0;                 // the next position it owes: it applies only when the playhead is there
        uint32_t done = 0, len = 0;      // positions applied; ramps for ramp_, ends at len (at most one pass)
        int32_t layer = -1;              // its layer while d is in a stack, else -1
        bool owns = false, ramp = false; // owns: releases d when it ends (see endOp)
        bool fold = false;               // a fold op: adds buf[at + len] instead (a rounded-down close's overshoot)
        bool mono = false;               // the undo of a madeR layer: once in, the track is mono again
    };
    struct Writer {                      // writes the overdub (or a recording onto the loop), or its punch-out fade
        int32_t layer = -1;              // index in layers; -1 = no delta (a recording onto the loop: the base)
        uint32_t w = 0, n = 0;           // write position; samples written (delta offset = n mod L)
        uint32_t left = 0;               // punch-out fade samples to go (0 = idle)
        float env = 0.0f, peak = 0.0f;   // last envelope; peak |v| written
        DeltaCursor c;
        uint32_t nR = 0;                 // samples stored in the right delta since it began (its offset = nR mod L)
        DeltaCursor cR;
        bool cont = false, lost = false; // cont: envelope = 1 - what others write (Rec->Dub, handover); lost: pool full
        bool offset = true;              // written at the Offset behind the playhead (see startDub)
        bool full = false;               // a write was refused: memory full (see write())
        bool echo = false;               // a copy's punch-out fade, writing what the outgoing track's writes (see copy())
    };
    struct Track {
        TrackBuf buf;                    // the base, plus every layer still in the undo stack
        TrackBuf bufR;                   // the right side, while right: laid out as buf (same cycle, origin, ops)
        bool right = false;              // bufR is the track's right side; else buf plays on both sides
        // The take under way (from its start to its last write, see beginTake()): its right input silent so far (sil),
        // the same as the left so far (same); right was off when it began (wasMono).
        bool deciding = false, sil = true, same = true, wasMono = false;
        int32_t monoLayer = -1;          // the layer of the lone overdub that began it on a mono track (-1: none)
        uint32_t groupSeq = 0;           // the seq its first layer takes: its layers are those from there on
        Layer* layers = nullptr;         // [0, undoTop) undo stack, [undoTop, redoTop) redo stack, top at undoTop
        uint32_t undoTop = 0, redoTop = 0;
        uint32_t baked = 0;              // dubs left in buf without a layer (evicted, or not stored): layerCount() keeps them
        // In start order, a jump's split parts first. The spare slot lets a cancel past the cap go through. x2: one
        // is added only at nOps <= cap, and a jump (advance(): a park, a late restart, a retrigger) can split every op
        // once. Parts that split again at a later jump take the slots left; past them advance() keeps ops whole.
        Op ops[kOpSlots];
        uint32_t nOps = 0;
        Writer dub, fade;
        TrackState state = TrackState::Empty;
        // The track's cycle (a whole number of loops, 0 = none) and playhead in buf. It outlives a clear or an abort
        // until the ramp-out ends (see play()): the ramp-out and the pending ops still read it. Recording onto the loop
        // (and after its abort) len is cap_: buf is linear from the start press, index 0, and started empty.
        uint32_t len = 0, pos = 0;
        uint32_t xpos = 0;               // a retrigger's crossfade: the old playhead
        uint32_t phase = 0;              // the base phase at index 0: the track's beginning is phase samples before it
        uint32_t leadIn = 0;             // recording onto the loop: back-dated samples before index 0, at cap_ - leadIn
        uint32_t tailEnd = 0;            // > 0: the input blends into [tailAt, tailEnd) on the pass after the close
        uint32_t tailAt = 0;             // where: the playhead, on the timeline a retrigger leaves (see retrigger())
        Ramp gain;                       // output gain, towards target()
        float volDb = 0.0f, vol = 1.0f;  // volume in dB and linear
        float pan = 0.0f;                // -100 (left) .. 100 (right)
        float panL = 1.0f, panR = 1.0f;  // its gains in mono units (centre: 1 each), what pl and pr glide to
        Ramp pl{1.0f, 1.0f}, pr{1.0f, 1.0f};
        bool on = true;
        bool baseUndone = false;         // the base is on top of the redo stack
        // The waveform: per kWaveChunk samples of buf (index order) the largest |sample|, 0..255, left and right (a
        // mono track: both the same). init() allocates them for parts_, never for snap_. See waveRaise().
        uint8_t* wave[2] = {nullptr, nullptr};
        uint32_t wavePos = 0;            // pos at the last block's end (waveFollow())
        uint32_t waveHi = 0;             // bins [0, waveHi) may be non-zero
        bool waveAside = false;          // and so may the aside's (Looper::waveAside_ on)
        bool waveDirty = false;          // the audio changed out of sight (a load, a trim): rescan
    };
    using Part = Track[kTracks];
    Part& cur() { return *cp_; }                         // a pointer kept with part_: several uses per sample
    const Part& cur() const { return *cp_; }

    static bool inRange(int t) { return t >= 0 && t < kTracks; }
    bool valid(int t) const { return enabled_ && inRange(t); }
    float fadeInGain(uint32_t i) const { return i < fadeIn_ ? float(i) / float(fadeIn_) : 1.0f; }
    static bool writing(const Track& tr) { return tr.state == TrackState::Recording || tr.state == TrackState::Overdubbing; }
    static void snapPan(Track& tr) { tr.pl.snap(tr.panL); tr.pr.snap(tr.panR); }
    float target(const Track& tr) const {                // no branches (per sample for every track): & not &&, vol read
        const float v = tr.vol;
        return (tr.state != TrackState::Empty) & tr.on & !bypass_ ? v : 0.0f;
    }
    // Cancels the waiting press, arm, close or restart (one starting a new part: its recording too, see newPart()).
    // MOD's retrigger stays: only a stop or Sync off cancels it.
    void cancelWaiting() {
        pend_ = {pend_.retrig ? Pending::Retrigger : Pending::None, -1, pend_.retrig};
        startRec_ = -1;
    }
    // Cancels a waiting new part, its switch with it (stopping: the park's restart too), or stopped the restart that
    // would start it; true if one was.
    bool cancelNewPart() {
        if (startRec_ >= 0) { cancelWaiting(); return true; }   // stopped, only a restart can wait
        if (newRec_ < 0) return false;
        queued_ = newRec_ = -1;
        restartQueued_ = false;
        return true;
    }
    bool emptyPart(int p) const {                        // every track of part p empty
        for (const Track& tr : parts_[p]) if (tr.state != TrackState::Empty) return false;
        return true;
    }
    // Every track of every part empty (idle: and ramped out). The current part first: per sample, it usually answers.
    bool idle() const { return all([](const Track& t) { return t.state == TrackState::Empty && t.gain.v == 0.0f; }); }
    bool allEmpty() const { return all([](const Track& tr) { return tr.state == TrackState::Empty; }); }
    template <class F> bool all(F f) const {             // plain loops: std::all_of's find_if was a call per sample
        for (const Track& tr : cur()) if (!f(tr)) return false;
        for (const Part& pt : parts_) for (const Track& tr : pt) if (!f(tr)) return false;
        return true;
    }
    // A first recording ended without a loop (aborted, cleared, too short): nothing is recorded, so a queued switch
    // happens now, as setPart() does then.
    void noFirstLoop() { recTrack_ = -1; endRaw(); if (queued_ >= 0) switchPart(queued_); }
    // The longest non-empty track's position; its length goes to len. Lowest index on ties; none longer than L: pos_, L.
    uint32_t longest(uint32_t& len) const {
        uint32_t p = pos_;
        len = L_;
        for (int t = 0; t < kTracks; ++t)
            if (state(t) != TrackState::Empty && trackLength(t) > len) { len = trackLength(t); p = trackPosition(t); }
        return p;
    }
    bool overlap() const {                               // some track still takes a share of the input
        for (int p = 0; p < kParts; ++p)                 // the current part's, and a switch's outgoing part's
            if (p == part_ || p == out_)
                for (const Track& tr : parts_[p]) if (tr.tailEnd || tr.fade.left) return true;
        return false;
    }
    // Per sample while a switch is queued or the song is on, running. The part end is the sample the current part's
    // pass ends, its longest track (or the loop) back at its beginning: a queued switch happens there, and the song goes
    // on (see songNext()). kRampMs before it, the song stops when a Stop step follows. Stopping, the park does a queued
    // switch and the song waits. Out of line: inlined, it costs ~3% in the bench.
    [[gnu::noinline]] void partEnd() {
        if (tp_ != Transport::Running) return;
        if (trimPend_ && !pos_) { applyTrim(true); if (queued_ < 0 && !song_) return; }   // a trim waits for the top
        uint32_t len;
        if (!pos_) {
            if (longest(len)) return;
            if (song_) songNext(); else switchPart(queued_);
        } else if (song_ && pos_ == L_ - ramp_) {        // L_ >= minLoop_ > ramp_
            const int i = nextStep();
            if (i >= 0 && steps_[i].part == kStepStop && longest(len) == len - ramp_) {
                stop(songStop_, songFadeMs_);
                songStopping_ = true;
            }
        }
    }
    // The step after this pass: -1 while the step playing has repeats to go, else the next one. Past the song's end
    // (after step 16, a Loop, or a Stop, edited in at or before the step playing too): that Stop, else step 1. Step 1
    // when not playing.
    int nextStep() const {
        if (step_ >= 0 && pass_ + 1 < steps_[step_].reps) return -1;
        const int i = step_ + 1, n = int(songLength());
        return i < n ? i : n < kSteps && steps_[n].part == kStepStop ? n : 0;
    }
    // At a part end, or a restart from not playing: the song goes on to nextStep() and plays its part (switchPart(): the
    // part playing is no switch). A Stop there was done kRampMs before (see partEnd()); missed (the step edited within
    // kRampMs of the part end), the part plays one more pass. A Loop first: no steps, the song plays nothing.
    void songNext() {
        const int i = nextStep();
        if (i < 0) { ++pass_; return; }
        const int p = steps_[i].part;
        if (p == kStepStop) return;
        step_ = p == kStepLoop ? -1 : i;
        pass_ = 0;
        if (p < kParts) switchPart(p);
    }
    int songPart() const { return song_ && steps_[0].part < kParts ? steps_[0].part : -1; }   // step 1's, Song on
    // Song on with nothing recorded: the current part is step 1's, so the first loop is recorded there (R1). Song on
    // and stopped, likewise: the part that will start is the one the controls judge (C's gestures and label).
    void songHome() {
        if (enabled_ && songPart() >= 0 && ((!L_ && recTrack_ < 0) || tp_ == Transport::Stopped)) switchPart(songPart());
    }

    // Stopped: plays from the top, every playhead since samples on (see restart()); the loops fade in. Song on: from its
    // top, step 1's part (switched to at once). A new part switched to while stopped (see newPart()): its track records
    // onto the loop from the start, back-dated by since as a press within the grace is (Auto Rec: armed).
    void start(uint32_t since) {
        pvLeft_ = restLeft_ = 0;
        if (trimPend_) applyTrim(false);                 // a move not yet heard: the loop starts with it
        if (song_) { step_ = -1; songNext(); }
        if (since) { advance(since); pos_ = (pos_ + since) % L_; }   // stopped: L_ is set
        tp_ = Transport::Running;
        for (Track& tr : cur()) { tr.gain.snap(target(tr)); snapPan(tr); }   // a pan set while stopped holds at once
        lg_.v = 0.0f;
        lg_.start(true, 0, fadeIn_);
        if (startRec_ >= 0) {
            const int t = startRec_;
            startRec_ = -1;
            if (autoRec_) armed_ = t; else startDub(cur()[t], since, false, true);
        }
    }

    // MOD started on a line, the looper running: every writer closes as a stop closes it, and every playhead moves on
    // as a park moves it (the longest track on its beginning). For fadeIn_ the old positions fade out under the new
    // ones (see crossfade()), read from the buffer only: so their pending ops are applied ahead now, as their playhead
    // would, over the punch-out fade too. What still writes on the old timeline, the punch-out fades and the first
    // loop's tail (see writeOut()), goes on in step. Only the current part moves: a switch's outgoing part ramps out.
    // ponytail: the old read lacks an undo or redo's hold-back while it ramps in (pressed within kRampMs before): it
    // steps by the part held back; carry each track's adj into the crossfade if that is heard
    // ponytail: two retriggers can overlap: a waiting one fires on a block's last sample, then a stop edge and a start
    // edge on a line come in the next two blocks (the start cancels a sounding stop, see modStarted(), or B does). The
    // second drops the rest of the first's old read: a step of the share left, xf_ / fadeIn_ of the first's old - new
    // (about 0.1 at 128-frame blocks and 48 kHz, larger with smaller blocks); keep a second old read if that is heard
    void retrigger() {
        if (allEmpty()) return;                          // every track cleared while it waited
        for (int u = 0; u < kTracks; ++u) if (writing(cur()[u])) close(u, false);
        if (song_) {                                     // the song from its top: step 1's part, if another, from its
            const int from = part_;                      // beginning, crossfaded in as at a switch (see switchPart())
            step_ = -1;
            songNext();
            if (part_ != from) { pos_ = 0; return; }
        }
        for (Track& tr : cur()) {
            tr.xpos = tr.pos;
            for (uint32_t k = 0; tr.len && k < fadeOut_; ++k) { float adjR; commit(tr, adjR); if (++tr.pos == tr.len) tr.pos = 0; }
            tr.pos = tr.xpos;                            // the ops keep their place: a later playhead skips what's done
        }
        toTop();
        xf_ = fadeIn_;
    }
    // Per sample while a retrigger's crossfade runs: linear, the new positions in as a fade-in, the old ones out.
    void crossfade(float& wetL, float& wetR) {           // each old read on its track's side
        const float g = float(xf_--) / float(fadeIn_);
        float oldL = 0.0f, oldR = 0.0f;
        for (Track& tr : cur()) {
            const float v = tr.gain.v * tr.buf.get(pool_, tr.xpos);
            const float vr = tr.right ? tr.gain.v * tr.bufR.get(pool_, tr.xpos) : v;
            oldL += v * tr.pl.v; oldR += vr * tr.pr.v;
            if (++tr.xpos == tr.len) tr.xpos = 0;
        }
        wetL = (1.0f - g) * wetL + g * oldL;
        wetR = (1.0f - g) * wetR + g * oldR;
    }

    // The bar grid at the next sample; false if there is none (Sync off, or no valid grid). ph: samples since the last
    // line, fractional; the sample is on a line when ph < 1. The grid is MOD's bars while it plays, else the loop's
    // bars, else (nothing recorded) the press is the line. The first recording counts lines from its start (a line)
    // unless it started on MOD's grid and MOD still plays: a recording started with MOD stopped keeps that grid, and
    // one started with no grid has none (it closes free, as with Sync off).
    bool gridPhase(double& ph) const {
        if (!gValid_ || (recTrack_ >= 0 && recNoGrid_)) return false;   // also false with Sync off (see setSync)
        if (recTrack_ >= 0 && (recFree_ || !gPlaying_)) ph = phaseIn(rec_, spb_);
        else if (gPlaying_) ph = phaseIn(modPh_ + at_, spb_);
        else if (L_) ph = phaseIn(pos_, double(L_) / bars_);
        else ph = 0.0;
        return true;
    }
    // p mod bar in [0, bar): a few scalar ops (no fmod), as gridPhase runs per sample while a press waits.
    static double phaseIn(double p, double bar) {
        const double r = p - std::floor(p / bar) * bar;
        return r > 0.0 && r < bar ? r : 0.0;             // rounding past either end: on the line
    }

    // An arm fires (its threshold crossing, or the line it waited for), back-dated by the pre-roll. With a grid it goes
    // on a line as a press does: up to kSyncGraceMs after one it starts there, the pre-roll a lead-in just before it;
    // earlier, it waits for the next line (it is then the waiting action).
    void fireArm(int t) {
        const uint32_t P = msToSamples(kPreRollMs, sr_);
        double ph;
        const bool grid = gridPhase(ph);
        const uint32_t since = grid ? uint32_t(ph) : 0;
        if (since > msToSamples(kSyncGraceMs, sr_)) { pend_ = {Pending::Arm, t, pend_.retrig}; return; }
        if (L_) startDub(cur()[t], since + P, false, true, true, true); else startFirst(t, since + P, grid ? P : 0);
    }

    // Back-date by back (<= histLen_): the last back inputs from the history ring become buf[0..back). Without a grid
    // the close is back-dated by the trigger latency recD_ whatever back was (a press: the same; an arm: the pre-roll).
    // lead: the first lead of them are a lead-in before the start line (an arm's pre-roll on a grid). They go aside to
    // the buffer's end, so buf[0] is the line, and closeFirst() adds them just before the loop's end. The fade-in is
    // theirs. The buffer is empty: L unset, every track was reset or threw its take away (see undo()).
    void startFirst(int t, uint32_t back, uint32_t lead = 0) {
        // The raw take: up to a margin of history before index 0 (a lead-in included), then the back-dated start, raw.
        endRaw();
        rawOn_ = true;
        trim_.track = t;
        Track& tr = cur()[t];
        beginTake(tr, false);                            // first: the raw take keeps a right side if the track does
        const uint32_t take = back - lead, pre = std::min(margin_, ringLen_ - take);
        for (uint32_t k = 0; k < pre + take; ++k) {
            const uint32_t h = (histW_ + ringLen_ - (pre + take) + k) % ringLen_;
            rawPut(hist_[h], histR_[h]);
        }
        trim_.defStart = pre;
        for (uint32_t i = 0; i < back; ++i) {
            const uint32_t k = (histW_ + ringLen_ - back + i) % ringLen_, at = i < lead ? cap_ - lead + i : i - lead;
            const float v = hist_[k] * fadeInGain(i), vr = seeIn(tr, false, v, histR_[k] * fadeInGain(i));
            if (float* s = sample(tr, at)) { *s = v; waveRaise(tr, at, v, tr.right ? vr : v); }
            if (tr.right) if (float* s = sample(tr, tr.bufR, at)) *s = vr;
        }
        rec_ = back - lead;
        recLead_ = lead;
        recFadeIn_ = lead ? 0 : fadeIn_;                 // the lead-in had the fade-in (lead = the pre-roll > fadeIn_)
        recD_ = msToSamples(trigMs_, sr_);               // <= minLoop_ <= histLen_ (trigMs_ <= kMinLoopMs)
        recTrack_ = t;
        recFree_ = gValid_ && !gPlaying_;
        recNoGrid_ = !gValid_;
        cur()[t].state = TrackState::Recording;
    }

    // Closes every writer of the current part but t's (to Playing, never Rec->Dub), as a press on t does, for a writer t
    // starts next. cont: it complements the closed one's tail or fade, at that one's offset (the first recording has
    // none); trim: a first loop closed off this press's back-date (a tempo change, see closeFirst): it fades in under
    // the rest.
    struct Handover { bool cont = false, offset = true, trim = false; };
    Handover closeOthers(int t) {
        Handover h;
        for (int u = 0; u < kTracks; ++u)
            if (u != t && writing(cur()[u])) {
                const bool first = recTrack_ == u;
                h.cont = close(u, false);
                h.offset = !first && (!h.cont || cur()[u].fade.offset);
                h.trim = first && !h.cont;
            }
        return h;
    }

    // Ends u's recording or overdub as its B press would. True if u still takes a share of the input after it
    // (a tail or punch-out fade): a track starting now takes the complement.
    bool close(int u, bool toDub) {
        Track& tr = cur()[u];
        if (recTrack_ == u) return closeFirst(toDub);
        const bool base = tr.state == TrackState::Recording;   // a recording onto the loop
        if (base) closeOntoLoop(tr);
        endDub(tr, false);
        if (base && toDub) startDub(tr, 0, true, false, tr.fade.offset);   // Rec->Dub: the fade input splits g / 1-g
        return tr.fade.left > 0;
    }

    // A recording onto the loop stops at the press, n samples after its start (the playhead). Its whole loops count
    // from the start, or from the next loop top if the start was less than Snap of a loop before it: e samples, which
    // then end the track, leading into its beginning (that top, not the one before the start). It is k whole loops
    // long, rounded down within Snap of a loop past them, never below one; the overshoot past len stays under L. From
    // now on its writer (the punch-out fade) and playhead wrap at len. Nothing long happens here: rounded up, the
    // unrecorded rest already reads 0 (the buffer started empty, see startDub()); rounded down, a fold op adds what the
    // writer put past len onto the beginning on the next pass. Only the lead-in kept aside is placed now, at the end,
    // just before index 0.
    void closeOntoLoop(Track& tr) {
        const uint32_t n = tr.pos, L = L_, b = tr.leadIn;
        const float w = snapWin_ * float(L);
        const uint32_t e = float(L - tr.phase) < w ? L - tr.phase : 0, m = n > e ? n - e : 0;   // phase: at the start
        const uint32_t k = m < L ? 1 : float(m % L) <= w ? m / L : m / L + 1;
        const uint32_t len = k * L, a = (n + cap_ - tr.dub.w) % cap_;   // a: the writer's lag (the offset)
        if (e) tr.phase += len - L;                     // the beginning: index len - phase = e
        tr.len = len;
        tr.pos = n % len;
        tr.dub.w = (n + len - a) % len;                 // index n - a, wrapped
        const uint32_t from = len - std::min(b, len);   // the lead-in covers [from, len): all of it if b > len
        if (n >= from) tr.gain.snap(0.0f);              // the playhead lands on recorded audio, mid-wave: ramp in (R7)
        if (n > len + a) addFold(tr, 0, n - a - len);   // [len, n - a) onto [0, n - a - len); its end frees them (endOp)
        sides(tr, [&](TrackBuf& bf) {
            for (uint32_t i = 0; i < b; ++i)            // index i - b
                if (float* s = sample(tr, bf, (i + len - b % len) % len)) *s += bf.get(pool_, cap_ - b + i);
            if (n <= len + a) bf.zeroFrom(pool_, len);   // past len nothing is read again: its blocks go back
        });
    }

    // Without a grid the close is back-dated by the trigger latency: L = r - recD_. With one it lands on the last line
    // passed (a press past the grace window waited for the next): L is whole bars of the bar length now, counted from
    // the start line, and under one bar (a double press, a stop before the first line) drops the recording. Either way
    // the D samples recorded past L are its tail and playback goes on from r: D is the back-date unless the tempo
    // changed during the recording. Rounded up past r, there is no tail and the rest plays silence. A lead-in (see
    // startFirst) goes just before the loop's end. True if a writer back-dated as the press was takes exactly the rest
    // (cont); false if dropped, or if the tempo changed: D is then not that back-date, and the writer has to fade in
    // under the rest instead (trim).
    bool closeFirst(bool toDub) {
        ++changes_;
        Track& tr = cur()[recTrack_];
        uint32_t L = recordedSamples(), bars = 1;        // rec_ - recD_, never below 0
        bool exact = true;                               // D is the press's back-date
        double ph;
        if (gridPhase(ph)) {
            const uint32_t span = rec_ - std::min(rec_, uint32_t(ph));   // up to the last line
            const double most = std::floor(maxRec_ / spb_);           // L <= maxRec_
            bars = uint32_t(std::max(1.0, std::min(std::round(span / spb_), most)));
            // The span itself when it is off bars x spb only by the lines' own rounding (a fractional bar; the tempo
            // held): round(bars x spb) can be a sample past a waited close, which would leave no tail, only a dip
            const double b = bars * spb_;
            L = span < minLoop_ ? 0 : std::fabs(span - b) < 2.0 ? span : uint32_t(std::lround(b));
            exact = L == span;
        }
        recTrack_ = -1;
        if (L < minLoop_) {                              // an accidental double press
            tr.state = TrackState::Empty;
            abortTake(tr);
            noFirstLoop();
            return false;
        }
        const uint32_t D = rec_ > L ? rec_ - L : 0, T = std::min(std::max(msToSamples(tailMs_, sr_), fadeIn_), L / 2);
        sides(tr, [&](TrackBuf& bf) {                                 // fold the tail recorded so far (tail 0: 3 ms)
            for (uint32_t i = 0; i < std::min(D, T); ++i)
                if (float* s = sample(tr, bf, i)) *s += bf.get(pool_, L + i) * float(T - i) / float(T);
        });
        const uint32_t n = std::min(D, histLen_);                     // the share the last n inputs went to the base
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t k = D - n + i;
            histUsed_[(histW_ + ringLen_ - n + i) % ringLen_] = k < T ? float(T - k) / float(T) : 0.0f;
        }
        tr.tailEnd = rec_ >= L && D < T ? T : 0;                      // the rest goes straight in while playing
        const uint32_t lead = recLead_;                               // a lead-in covers [L - lead, L)
        if (rec_ < L) {                                 // rounded up: fade out, shares too; the rest was never written
            for (uint32_t i = 0; i < std::min(fadeIn_, rec_); ++i) {
                const float g = float(i) / float(fadeIn_);
                sides(tr, [&](TrackBuf& bf) { if (float* s = sample(tr, bf, rec_ - 1 - i)) *s *= g; });
                histUsed_[(histW_ + ringLen_ - 1 - i) % ringLen_] *= g;   // fadeIn_ <= histLen_
            }
        }
        sides(tr, [&](TrackBuf& bf) {
            for (uint32_t i = 0; i < lead; ++i)                       // just before the top
                if (float* s = sample(tr, bf, L - lead + i)) *s += bf.get(pool_, cap_ - lead + i);
            bf.zeroFrom(pool_, L);                                    // the tail and lead-in are in: past L is dead
        });
        L_ = L;
        bars_ = bars;
        // D mod L (D can exceed L), or r if rounded up. After a tempo change during the recording D is not the
        // back-date, so the loop's top lands D - back off the close line. Accepted: keeping the recording's timeline
        // keeps the tail and the seam click-free, and a MOD start re-aligns it (aligning here would click every pass).
        pos_ = rec_ % L;
        tr.len = L;
        tr.pos = tr.tailAt = pos_;                                    // the tail, if any, starts here (pos_ = D)
        tr.phase = 0;                                                 // laid out by base phase
        tr.state = TrackState::Playing;
        if (rawOn_) {                                   // the raw take is whole: the trim opens; a margin more follows
            trim_.open = true;
            trim_.start = trim_.defStart; trim_.end = trim_.defEnd = trim_.defStart + L;
            appStart_ = trim_.start; appEnd_ = trim_.end;
            rawPost_ = margin_;
            rawPostFrom_ = at_;                        // this block's samples from at_ on came after the close
        }
        if (songPart() == part_) { step_ = 0; pass_ = 0; }           // the song counts from here; else at the part end
        // No track ramp: the loops fade in instead. Rounded up onto the lead-in's middle, though, the track ramps in.
        tr.gain.snap(rec_ < L && rec_ + lead > L ? 0.0f : target(tr));
        snapPan(tr);                                                  // nothing played before the loop: no glide from there
        // Playback starts D past the recording's own fade-in: the loops fade in over the part it skips, the restart's
        // kFadeInMs once D reaches it (R10). D = 0 skips nothing.
        if (D) { lg_.v = 0.0f; lg_.start(true, 0, std::min(D, fadeIn_)); }
        maybeSettle(tr);                                              // no tail left to write: decided now
        // Rec->Dub: back-dated over the inputs whose share histUsed_ now holds, D (rounded up: the fade-out's length).
        // Within the history it takes exactly the rest (the tail input splits g / 1-g); past it, it fades in (trim).
        const uint32_t b = rec_ < L ? std::min(fadeIn_, rec_) : D;
        if (toDub) startDub(tr, std::min(b, histLen_), b <= histLen_, false, false, b > histLen_);
        return T > 0 && exact;
    }

    // Punch-in, back-dated by D: the last D inputs go to the D positions before the write position.
    // cont (Rec->Dub, handover): the layer takes exactly the complement of what the others write. Otherwise it
    // fades in, capped by the complement of a tail or punch-out fade still writing, so it never steps where it starts.
    // base: a recording onto the loop (L set, track Empty). It becomes the track's base, with no delta, written
    // linearly from index 0 at the press (len = cap_) until close() picks its length. The part back-dated before index
    // 0 goes aside to the buffer's end. The buffer starts empty (see wipe()): the track plays silence.
    // offset: written at the Offset. A cont writer takes the offset of the one it complements, so a one-press chain
    // stays aligned: none after the first recording (Rec->Dub, handover before L), which has no offset.
    // trim: an arm's pre-roll. Its start is apart from the press that closed the last writer, so it always takes only
    // the history's remaining share: it never re-records input that writer took, whether or not its tail still runs.
    // Likewise a writer after a first loop whose close did not match its back-date (closeFirst): it fades in under it.
    // ponytail: the emptying does not ramp; a re-record within kRampMs of a clear or base undo cuts that ramp-out
    // ponytail: a cancel or abort leaves its shares in the history; an arm firing within the pre-roll after one trims
    // that part of its pre-roll (not reachable by foot); take the shares back out on a cancel if that is hit
    void startDub(Track& tr, uint32_t D, bool cont, bool base = false, bool offset = true, bool trim = false) {
        lockTrim();                                      // something is recorded against the first loop's length
        const uint32_t back = D + (offset ? msToSamples(advMs_, sr_) : 0);   // the offset writes behind the playhead
        if (base) {                                      // a stale base or its pending ops never come back
            wipe(tr);
            tr.len = cap_; tr.pos = 0; tr.phase = pos_; tr.leadIn = back;
        } else {
            clearRedo(tr);
        }
        beginTake(tr, !base);
        const uint32_t len = tr.len, p = tr.pos;
        Writer& dub = tr.dub;
        dub = Writer{};
        dub.w = (p + 2 * len - back) % len;
        dub.cont = cont;
        dub.offset = offset;
        if (!base) {                                     // base: the writer starts in the aside and wraps to 0
            dub.layer = int32_t(tr.undoTop);
            Layer& ly = tr.layers[tr.undoTop];
            ly.d.begin(dub.w);
            ly.dR.begin(dub.w);
            ly.madeR = false;
            ly.seq = ++seq_;
            ly.refs = 0;
        }
        tr.state = base ? TrackState::Recording : TrackState::Overdubbing;   // first: evict() counts the new slot
        const bool split = trim || overlap();            // a press: else the history's shares may be stale (a cancel)
        // ponytail: a press within D of a close whose tail or punch-out fade has already ended (D > 5 ms, or Tail <= D
        // on the first loop) back-dates inputs the closed writer already took (split is false): they double. Not
        // reachable by foot at the 3 ms default (MIDI/automation only); fix by trimming presses as well, once a cancel
        // takes its shares back out of the history. An arm always trims.
        for (uint32_t i = 0; i < D; ++i) {
            const uint32_t k = (histW_ + ringLen_ - D + i) % ringLen_;
            const float rest = std::max(0.0f, 1.0f - histUsed_[k]);
            const float e = cont ? rest : split ? std::min(fadeInGain(i), rest) : fadeInGain(i);
            write(tr, dub, hist_[k] * e, histR_[k] * e);
            dub.env = e;
            histUsed_[k] += e;
        }
    }

    // Punch-out (a layer, then a 5 ms fade that is not back-dated), or cancel/silent (subtracted, no layer).
    // A recording onto the loop (no delta) just gets the fade: it is the base.
    void endDub(Track& tr, bool cancel) { punchOut(tr, cancel); maybeSettle(tr); }
    void punchOut(Track& tr, bool cancel) {
        ++changes_;
        Writer& dub = tr.dub;
        tr.state = TrackState::Playing;
        if (dub.layer >= 0) {
            Delta& d = tr.layers[dub.layer].d;
            Delta& dR = tr.layers[dub.layer].dR;
            if (dub.lost) {                              // the pool was full: the audio stays, without undo
                d.release(pool_);
                dR.release(pool_);
                pool_.markFull();                        // the release frees plenty, but FULL says why the take was cut
                dub.layer = -1;
                ++tr.baked;
            } else if (d.length() == 0) {
                return;                                  // nothing written (D = 0, both presses in one gap)
            } else if (cancel ? tr.nOps <= kMaxPendingOps : dub.peak < kSilenceFloor && tr.nOps < kMaxPendingOps) {
                addOp(tr, d, dR, -1.0f, cancel, -1);     // the op owns the blocks now
                d.begin(0);
                dR.begin(0);
                if (tr.monoLayer == dub.layer) tr.sil = true;   // the overdub that would have made it stereo is gone
                return;                                  // all of it is subtracted: nothing to fade out
            } else {                                     // a layer (silent, or a cancel, only if no op slot is free)
                // ponytail: one spare slot: a 2nd cancel within one pass at the cap keeps its layer; more spares if hit
                tr.redoTop = ++tr.undoTop;
            }
        }
        // ponytail: a fade still running (PLAY, DUB, PLAY within 5 ms) is cut short; give it a second slot if heard
        tr.fade = dub;
        tr.fade.left = fadeOut_;
    }

    // Commits the pending ops that owe the playhead (see commit(); with none, no call), then reads it through the track's
    // gain. An empty track whose ramp-out has ended is no longer heard (its gain also mutes a retrigger's old read, and it
    // has no writer): its ops and blocks go, the cycle with them. A base undone for redo stays.
    // vr: the right side (the same for a track without one).
    float play(Track& tr, float& vr) {
        float adjR = 0.0f;
        const float adj = tr.nOps ? commit(tr, adjR) : 0.0f;
        const float g = tr.gain.next(target(tr), ramp_);
        if (__builtin_expect(g != 0.0f, 1)) {
            const float v = g * (tr.buf.get(pool_, tr.pos) + adj);
            vr = tr.right ? g * (tr.bufR.get(pool_, tr.pos) + adjR) : v;
            return v;
        }
        if (tr.len && tr.state == TrackState::Empty && !tr.baseUndone) drop(tr);
        vr = 0.0f;
        return 0.0f;
    }
    // The waveform bins (waveBars()). Every write raises the bin it lands in; once per block each bin the play head
    // finished is recomputed from the buffer (so it goes down after an undo, off or not); the rest by waveScan().
    static uint8_t waveByte(float a) { return a >= 1.0f ? 255 : uint8_t(a * 255.0f); }
    void waveRaise(Track& tr, uint32_t i, float s, float sr) {   // per sample written at index i (sr: the right side)
        const uint32_t k = i / kWaveChunk;
        if (k >= nWave_) return;
        const uint8_t a = waveByte(std::fabs(s)), b = waveByte(std::fabs(sr));
        if (a > tr.wave[0][k]) tr.wave[0][k] = a;
        if (b > tr.wave[1][k]) tr.wave[1][k] = b;
        if (k >= waveAside_) tr.waveAside = true;        // a back-date's aside at the buffer's end: zeroed apart
        else if (k >= tr.waveHi) tr.waveHi = k + 1;
    }
    void waveBin(Track& tr, uint32_t k, uint32_t end) {  // bin k, ending at index end, from the buffer
        const uint32_t from = k * kWaveChunk;
        const float m = tr.buf.peak(pool_, from, end - from);
        tr.wave[0][k] = waveByte(m);
        tr.wave[1][k] = waveByte(tr.right ? tr.bufR.peak(pool_, from, end - from) : m);
        if (k >= tr.waveHi) tr.waveHi = k + 1;
    }
    // Once per block: the bins P's play heads finished since the last block (a jump: those of the block's last n
    // samples; reading the buffer is the truth either way).
    void waveFollow(Part& P, uint32_t n) {
        for (Track& tr : P) {
            const uint32_t to = tr.pos, from = tr.wavePos, len = tr.len;
            tr.wavePos = to;
            if ((to == from && n < len) || !len || tr.state == TrackState::Empty || !tr.wave[0]) continue;
            uint32_t d = from < len ? (to + len - from) % len : len;
            if (d > n || n >= len) d = std::min(n, len);  // n >= len: a whole pass may end where it began
            for (uint32_t a = (to + len - d) % len; d;) {
                const uint32_t e = std::min(len, (a / kWaveChunk + 1) * kWaveChunk), k = std::min(d, e - a);
                a += k; d -= k;
                if (a == e && (e - 1) / kWaveChunk < nWave_) { waveBin(tr, (e - 1) / kWaveChunk, e); if (a == len) a = 0; }
            }
        }
    }
    void waveZero(Track& tr) {                           // its buffer emptied: the bins it used
        if (!tr.wave[0] || !tr.wave[1]) return;          // a snapshot track keeps none (nor a failed init())
        for (uint8_t* w : tr.wave) {
            std::memset(w, 0, std::min(tr.waveHi, waveAside_));
            if (tr.waveAside || tr.waveHi > waveAside_) std::memset(w + waveAside_, 0, nWave_ - waveAside_);
        }
        tr.waveHi = 0;
        tr.waveAside = false;
        tr.waveDirty = false;
        if (scanTr_ == &tr) scanTr_ = nullptr;
    }
    // At most kWaveScanPerBlock samples of the current part's first dirty track, its bins recomputed in index order.
    void waveScan() {
        int t = 0;
        while (t < kTracks && !cur()[t].waveDirty) ++t;
        if (t == kTracks) return;
        Track& tr = cur()[t];
        if (scanTr_ != &tr) { scanTr_ = &tr; scanI_ = 0; }
        const uint32_t len = std::min(tr.len, (nWave_ - 1) * kWaveChunk);
        const uint32_t end = std::min(len, scanI_ + kWaveScanPerBlock);
        for (; scanI_ < end; scanI_ += kWaveChunk) waveBin(tr, scanI_ / kWaveChunk, std::min(len, scanI_ + kWaveChunk));
        if (scanI_ >= len) { tr.waveDirty = false; scanTr_ = nullptr; }
    }
    void markWave(Track& tr) { tr.waveDirty = true; if (scanTr_ == &tr) scanTr_ = nullptr; }   // a scan under way restarts
    void waveDirtyPart(int p) { for (Track& tr : parts_[p]) markWave(tr); }
    // Per sample while a switch's outgoing part finishes (see switchPart()): it ramps out, its pending ops and punch-out
    // fades go on (their share of the input counts in used: a copy's echo does not), its playheads move on. Once none of
    // its tracks sounds or writes, it freezes.
    void finishOut(float x, float xr, float& used, float& wetL, float& wetR) {   // adds to wetL, wetR, each track on its side
        bool busy = false;
        for (Track& tr : parts_[out_]) {
            float adjR = 0.0f;
            const float adj = commit(tr, adjR);
            const float g = tr.gain.next(0.0f, fadeIn_);     // under the new part's fade-in (see switchPart())
            if (g != 0.0f) {
                const float v = g * (tr.buf.get(pool_, tr.pos) + adj);
                const float vr = tr.right ? g * (tr.bufR.get(pool_, tr.pos) + adjR) : v;
                wetL += v * tr.pl.v; wetR += vr * tr.pr.v;
            }
            used += writeOut(tr, x, xr);
            if (tr.len && ++tr.pos == tr.len) tr.pos = 0;
            busy = busy || g != 0.0f || tr.fade.left || tr.tailEnd;
        }
        if (!busy) freeze(out_);
    }
    // Applies the pending ops that owe the playhead. Returns what holds back their change during their ramp.
    // A recording onto the loop reads ahead of its writer: silence, as its buffer started empty (startDub()).
    // Out of line, like writeOut(): rare, and kept out of the unrolled per-sample loops.
    // adjR: the right side's hold-back.
    [[gnu::noinline]] float commit(Track& tr, float& adjR) {
        float adj = 0.0f;                                // holds back the ops' change during their ramp
        for (uint32_t k = 0; k < tr.nOps;) {
            Op& op = tr.ops[k];
            if (op.at != tr.pos) { ++k; continue; }      // a split part waiting for its stretch
            if (op.fold) {
                if (float* s = sample(tr, tr.pos)) *s += tr.buf.get(pool_, tr.pos + tr.len);
                if (tr.right) if (float* s = sample(tr, tr.bufR, tr.pos)) *s += tr.bufR.get(pool_, tr.pos + tr.len);
            } else {
                const float hold = op.ramp && op.done < ramp_ ? 1.0f - float(op.done) / float(ramp_) : 0.0f;
                const uint32_t off = (tr.pos + tr.len - op.d.start()) % tr.len;
                if (off < op.d.length()) {
                    const float v = op.sign * op.d.read(pool_, op.c, off);
                    if (float* s = sample(tr, tr.pos)) *s += v;
                    adj -= v * hold;
                }
                const uint32_t offR = tr.right ? (tr.pos + tr.len - op.dR.start()) % tr.len : UINT32_MAX;
                if (offR < op.dR.length()) {
                    const float v = op.sign * op.dR.read(pool_, op.cR, offR);
                    if (float* s = sample(tr, tr.bufR, tr.pos)) *s += v;
                    adjR -= v * hold;
                }
            }
            if (++op.at == tr.len) op.at = 0;
            if (++op.done == op.len) endOp(tr, k); else ++k;
        }
        return adj;
    }

    // The outgoing shares of the input: the first recording's tail and the punch-out fade; returns their sum.
    // The take's last writes: once they end, it is decided (maybeSettle).
    [[gnu::noinline]] float writeOut(Track& tr, float x, float xr) {
        float used = 0.0f;
        if (tr.tailEnd) {                                // tail of the first recording, g: 1 -> 0 over T = tailEnd
            const float g = float(tr.tailEnd - tr.tailAt) / float(tr.tailEnd), v = x * g, vr = seeIn(tr, true, v, xr * g);
            float* s = sample(tr, tr.tailAt);
            if (s) *s += v;
            float* q = tr.right ? sample(tr, tr.bufR, tr.tailAt) : s;
            if (q && q != s) *q += vr;
            if (s) waveRaise(tr, tr.tailAt, *s, q ? *q : *s);
            used += g;
            if (++tr.tailAt == tr.tailEnd) tr.tailEnd = 0;
        }
        if (tr.fade.left) {                              // punch-out fade: env -> 0
            const float e = tr.fade.env * float(tr.fade.left) / float(fadeOut_);
            write(tr, tr.fade, x * e, xr * e);
            if (!tr.fade.echo) used += e;                // a copy's echo: the outgoing track's fade counts it
            --tr.fade.left;
        }
        maybeSettle(tr);
        return used;
    }

    // The recording or overdub takes what the others left (used): all of it (cont), else its fade-in capped by it.
    float writeIn(Track& tr, float x, float xr, float used) {
        const float rest = std::max(0.0f, 1.0f - used);
        const float e = tr.dub.cont ? rest : std::min(fadeInGain(tr.dub.n), rest);
        write(tr, tr.dub, x * e, xr * e);
        tr.dub.env = e;
        return e;
    }

    // Refused (memory full), v is not written (nor stored: the delta stays in step) and the take ends at the next
    // sample (see process()); a punch-out fade just goes on.
    // vr: the right input's share (see seeIn() for what the right side gets).
    void write(Track& tr, Writer& wr, float v, float vr) {
        vr = seeIn(tr, wr.layer >= 0 || &wr == &tr.fade, v, vr);   // an overdub's, or a closed take's fade: heard
        if (float* s = sample(tr, wr.w)) {
            *s += v;
            float* q = tr.right ? sample(tr, tr.bufR, wr.w) : s;
            if (q) { if (q != s) *q += vr; } else { vr = 0.0f; wr.full = true; }
            waveRaise(tr, wr.w, *s, q ? *q : *s);
        }
        else { v = vr = 0.0f; wr.full = true; }
        if (wr.layer >= 0 && !wr.lost) store(tr, wr, v);
        if (wr.layer >= 0 && !wr.lost && tr.right) storeR(tr, wr, vr);
        wr.peak = std::max(wr.peak, std::max(std::fabs(v), tr.right ? std::fabs(vr) : 0.0f));
        if (++wr.w == tr.len) wr.w = 0;
        ++wr.n;
    }

    // Sample i of tr's buffer, writable (see TrackBuf::at). Loops win over undo: a full pool gives up an undone base,
    // then undo layers for it (evict()). nullptr when none is left to give up: memory full (memoryFull()).
    // Stereo takes. Every take records its right side from its first sample: the left input's share while the right
    // input has stayed silent (a mono take goes to both sides), the right input's from the first sample it passes the
    // floor. Once its last write is done (tail, punch-out fade) it is decided: right silent or the same as the left the
    // whole take is mono, and a track that was mono gives its right side back. A take starting while the last one is
    // undecided joins it (Rec->Dub). Until the right input has ever sounded (rightSeen_), a take on a mono track keeps
    // no right side at all: an unwired second input costs nothing (see rightAlive()).
    void beginTake(Track& tr, bool delta) {
        if (tr.deciding) {                               // joins the take still undecided (Rec->Dub)
            const bool mono = tr.wasMono && (tr.sil || tr.same);
            tr.monoLayer = mono && delta ? int32_t(tr.undoTop) : -1;
            if (mono) tr.sil = tr.same = true;           // mono so far: from here on as a lone take on a mono track
            return;
        }
        tr.deciding = true;
        tr.sil = tr.same = true;
        tr.wasMono = !tr.right;
        tr.monoLayer = !tr.right && delta ? int32_t(tr.undoTop) : -1;   // the layer startDub() opens next
        tr.groupSeq = seq_ + 1;                          // the seq it gives that layer
        if (!tr.right && rightSeen_) makeRight(tr, delta);
    }
    void makeRight(Track& tr, bool copy) {               // copy: the right side starts as the left (shared blocks)
        if (copy) tr.bufR.shareFrom(pool_, tr.buf); else tr.bufR.clear(pool_);
        tr.right = true;
    }
    // The flags, per sample written into a take (v, vr: the left and right shares). Returns the right side's share.
    // heard: what the take wrote so far may have been heard (an overdub, or a closed take's tail or punch-out fade).
    float seeIn(Track& tr, bool heard, float v, float vr) {
        if (std::fabs(vr - v) > kSilenceFloor) tr.same = false;
        if (tr.sil && std::fabs(vr) > kSilenceFloor) { tr.sil = false; rightAlive(tr, heard); }
        return tr.sil ? v : vr;
    }
    // The right input first passed the floor in this take: what the right side got so far (the left's copy) goes.
    // A recording not yet heard (no delta, before its close) just starts its right side again, empty.
    // An overdub hands its right delta so far (the copy) to an op that subtracts it as the playhead passes, as an undo
    // does, and starts a new one.
    // The raw take's right side (the trim's) follows the track's. Every overdub writer still running (the overdub, a
    // punch-out fade) starts its right delta again where it writes now.
    void rightAlive(Track& tr, bool heard) {
        const bool had = tr.right, raw = trimTrackIs(tr) && !trim_.swapped;
        // ponytail: a take begun before the right input ever sounded, a recording's tail or punch-out fade (already
        // playing), or an overdub with no op slot free keeps the left's copy written so far on its right side; take it
        // back with an op if that is heard
        if (!had) {
            makeRight(tr, heard);
            if (raw) { if (heard) rawBufR_.shareFrom(pool_, rawBuf_); else rawBufR_.clear(pool_); }
        } else if (!heard) {
            tr.bufR.clear(pool_);
            if (raw) rawBufR_.clear(pool_);
        }
        Writer* const ws[2] = {writing(tr) ? &tr.dub : nullptr, tr.fade.left ? &tr.fade : nullptr};
        for (Writer* w : ws) {
            if (!w || w->layer < 0) continue;
            Delta& dR = tr.layers[w->layer].dR;
            if (had && dR.length() && tr.nOps < kOpSlots) addOp(tr, Delta(), dR, -1.0f, true, -1);   // owns the copy
            dR.begin(w->w); w->nR = 0; w->cR = DeltaCursor{};
        }
    }
    // Mono and the track was mono: its right side and the right deltas of the take's layers go back. Else those deltas
    // count toward the undo budget from now on, and a lone overdub that made the track stereo is marked (madeR).
    void maybeSettle(Track& tr) {                        // the take's writes all done: decided
        if (!tr.deciding || writing(tr) || tr.tailEnd || tr.fade.left) return;
        tr.deciding = false;
        const bool drop = (tr.sil || tr.same) && tr.wasMono;
        for (uint32_t i = 0; i < tr.redoTop; ++i) {
            Layer& ly = tr.layers[i];
            if (ly.seq < tr.groupSeq) continue;
            // ponytail: a layer of the take already undone and still read by its op keeps its right delta (as undo) till
            // the layer goes; free it once the op ends if the memory matters
            if (drop && !ly.refs) ly.dR.release(pool_); else ly.dR.retag(pool_, BlockPool::Kind::Undo);
        }
        if (!drop && tr.wasMono && tr.right && tr.monoLayer >= 0 && tr.monoLayer < int32_t(tr.redoTop))
            tr.layers[tr.monoLayer].madeR = true;
        if (drop && tr.right) {
            tr.bufR.clear(pool_);                        // (once the trim swapped it in, the raw take's right side)
            tr.right = false;
            if (trimTrackIs(tr)) rawBufR_.clear(pool_);
        }
    }
    void abortTake(Track& tr) {                          // a recording none of which was heard: every block goes back
        waveZero(tr);
        tr.buf.clear(pool_); tr.bufR.clear(pool_);
        tr.right = tr.deciding = false;
    }
    template <class F> void sides(Track& tr, F f) { f(tr.buf); if (tr.right) f(tr.bufR); }   // the same on each side

    float* sample(Track& tr, uint32_t i) { return sample(tr, tr.buf, i); }
    float* sample(Track& tr, TrackBuf& b, uint32_t i) {  // b: tr.buf or tr.bufR
        float* s = b.at(pool_, i);
        return s ? s : makeRoom(tr, b, i);
    }
    [[gnu::noinline]] float* makeRoom(Track& tr, TrackBuf& b, uint32_t i) {   // out of line: sample() runs per sample written
        float* s = nullptr;
        while (!s && (dropRaw() || dropUndoneBase(tr) || evict())) s = b.at(pool_, i);
        return s;
    }
    // R3: an undone base is redo only, the oldest redo entry: a refused loop write gives it up whole (its redo layers
    // with it), in any part. Not while it still ramps out, nor on the track being written.
    bool dropUndoneBase(const Track& self) {
        for (Part& pt : parts_)
            for (Track& tr : pt)
                if (tr.baseUndone && &tr != &self && tr.gain.v == 0.0f) { drop(tr); return true; }
        return false;
    }

    // The one place deltas grow: append on the first pass, accumulate after. If the pool is full the writer
    // stops storing; endDub() then releases the overdub's delta. A full pool first frees a redo entry, then the
    // globally-oldest undo layer.
    // ponytail: a punch-out fade that hits a full pool keeps a truncated delta (undo leaves <= 5 ms of fade)
    void store(Track& tr, Writer& wr, float v) {
        // evict() moves layer slots: re-resolve the delta by index after each one
        if (wr.n >= tr.len) tr.layers[wr.layer].d.accumulate(pool_, wr.c, wr.n % tr.len, v);
        else {
            while (!tr.layers[wr.layer].d.append(pool_, v))
                if (!dropRaw() && !evict()) { wr.lost = true; pool_.markFull(); break; }   // the raw take goes first
        }
    }
    // The right delta's twin. Its blocks are Pending while the take is undecided: they count toward the undo budget only
    // once it turns out stereo (see maybeSettle()).
    void storeR(Track& tr, Writer& wr, float v) {
        if (wr.nR >= tr.len) tr.layers[wr.layer].dR.accumulate(pool_, wr.cR, wr.nR % tr.len, v);
        else {
            while (!tr.layers[wr.layer].dR.append(pool_, v, BlockPool::Kind::Pending))
                if (!dropRaw() && !evict()) { wr.lost = true; pool_.markFull(); break; }
        }
        ++wr.nR;
    }

    // Frees one layer, in any part: a redo entry, else the oldest undo layer. A track offers the redo entry undone
    // longest ago (the far end of its redo stack, redone last), so its next redo stays the layer just undone; across tracks
    // the lowest seq goes. Layers read by a pending op (refs) or still written by a punch-out fade are skipped. A
    // track whose far end is still read offers no redo entry, though one nearer the top may be free (parks that move
    // the playhead can end ops out of order): it may then drop an undo layer instead. Safe, not optimal. False if
    // nothing could be freed.
    // ponytail: O(tracks x layers) scan plus an array shift per call. Lowering the budget far below the use with
    // thousands of layers evicts them all in one block (multi-ms, an xrun); keep a per-track oldest index / a ring
    // of layers, or spread the evictions over blocks, if that is hit.
    bool evict() {
        Track* bt = nullptr;
        uint32_t bi = 0, best = UINT32_MAX;
        for (int pass = 0; pass < 2 && !bt; ++pass)      // pass 0: redo stacks, pass 1: undo stacks
            for (Part& pt : parts_)
                for (Track& tr : pt) {
                    const uint32_t hi = pass ? tr.undoTop : tr.redoTop, lo = pass ? 0 : hi > tr.undoTop ? hi - 1 : hi;
                    for (uint32_t i = lo; i < hi; ++i) {
                        const Layer& ly = tr.layers[i];
                        if (ly.refs || (tr.fade.left && tr.fade.layer == int32_t(i)) || ly.seq >= best) continue;
                        best = ly.seq; bt = &tr; bi = i;
                    }
                }
        if (!bt) return false;
        Track& tr = *bt;
        tr.layers[bi].d.release(pool_);
        tr.layers[bi].dR.release(pool_);
        const uint32_t top = tr.redoTop + (tr.state == TrackState::Overdubbing ? 1 : 0);   // + the overdub's slot
        std::copy(tr.layers + bi + 1, tr.layers + top, tr.layers + bi);
        auto fix = [&](int32_t& l) { if (l > int32_t(bi) && l < int32_t(top)) --l; };
        fix(tr.dub.layer);
        fix(tr.fade.layer);
        fix(tr.monoLayer);
        for (uint32_t k = 0; k < tr.nOps; ++k) fix(tr.ops[k].layer);
        if (bi < tr.undoTop) { --tr.undoTop; ++tr.baked; }   // an undo layer: its sound stays in buf
        --tr.redoTop;
        return true;
    }

    void clearRedo(Track& tr) {
        for (uint32_t i = tr.undoTop; i < tr.redoTop; ++i) dropLayer(tr, i);
        tr.redoTop = tr.undoTop;
    }

    // Layer i left both stacks: release its blocks, or hand them to the newest op still reading them (endOp passes
    // them on if another reader ends later).
    void dropLayer(Track& tr, uint32_t i) {
        Layer& ly = tr.layers[i];
        if (ly.refs == 0) { ly.d.release(pool_); ly.dR.release(pool_); return; }
        Op* newest = nullptr;
        for (uint32_t k = 0; k < tr.nOps; ++k)
            if (tr.ops[k].layer == int32_t(i)) { tr.ops[k].layer = -1; newest = &tr.ops[k]; }
        newest->owns = true;
        ly.refs = 0;
        ly.d.begin(0);
        ly.dR.begin(0);
    }

    // Empties both stacks (and the overdub in progress) and stops the track's writers. The buffer stays.
    void dropLayers(Track& tr) {
        const uint32_t top = tr.redoTop + (tr.state == TrackState::Overdubbing ? 1 : 0);   // + the overdub's slot
        for (uint32_t i = 0; i < top; ++i) dropLayer(tr, i);
        tr.undoTop = tr.redoTop = tr.baked = 0;
        tr.dub = tr.fade = Writer{};
        tr.tailEnd = 0;
        tr.baseUndone = false;
        tr.deciding = false;                             // no writer left: the track is emptied (its right goes with it)
    }

    // dropLayers, the pending ops too, and the buffer: the track is empty and holds no blocks.
    void wipe(Track& tr) {
        dropLayers(tr);                                  // first: it hands layers still read to their ops
        for (uint32_t k = 0; k < tr.nOps; ++k) if (tr.ops[k].owns) { tr.ops[k].d.release(pool_); tr.ops[k].dR.release(pool_); }
        tr.nOps = 0;
        waveZero(tr);
        tr.buf.clear(pool_);
        tr.bufR.clear(pool_);
        tr.right = false;
    }
    void drop(Track& tr) {                               // wipe, and no cycle left
        wipe(tr);
        tr.len = tr.pos = tr.phase = 0;
        tr.buf.setOrigin(0); tr.bufR.setOrigin(0);
    }

    // layer >= 0: d is that layer's delta; -1: the op owns d.
    // ponytail: an op lasts one pass of its track, up to 5 min on a long one, and holds its slot that long: presses past
    // kMaxPendingOps within one long pass are ignored; more slots if a foot ever gets there
    void addOp(Track& tr, const Delta& d, const Delta& dR, float sign, bool ramp, int32_t layer) {
        Op& op = tr.ops[tr.nOps++];
        op = Op{};
        op.d = d;
        op.dR = dR;
        op.sign = sign;
        op.at = tr.pos;
        op.len = tr.len;
        op.layer = layer;
        op.owns = layer < 0;
        op.ramp = ramp;
        op.mono = layer >= 0 && sign < 0.0f && tr.layers[layer].madeR;
        if (layer >= 0) ++tr.layers[layer].refs;
    }

    // A fold op (no delta), owing n positions from at.
    void addFold(Track& tr, uint32_t at, uint32_t n) {
        Op& op = tr.ops[tr.nOps++];
        op = Op{};
        op.fold = true;
        op.at = at;
        op.len = n;
    }

    // An owner hands its delta to another op still reading it, else releases it: parks that land a track on different
    // indices can change which reader ends last.
    void endOp(Track& tr, uint32_t k) {
        Op& op = tr.ops[k];
        if (op.owns) {
            uint32_t j = 0;
            while (j < tr.nOps && (j == k || !(tr.ops[j].d.shares(op.d) || tr.ops[j].dR.shares(op.dR)))) ++j;
            if (j < tr.nOps) tr.ops[j].owns = true; else { op.d.release(pool_); op.dR.release(pool_); }
        } else if (op.layer >= 0) {
            --tr.layers[op.layer].refs;
        }
        // The undo of the overdub that made the track stereo is in, the layer still undone or gone (redo cleared): mono
        // again. A take deciding now keeps the right side till its own decision, as a take on a mono track.
        if (op.mono && tr.right && (op.layer < 0 || op.layer >= int32_t(tr.undoTop))) {
            if (tr.deciding) tr.wasMono = true;
            else { tr.bufR.clear(pool_); tr.right = false; }
        }
        const bool fold = op.fold;
        std::copy(tr.ops + k + 1, tr.ops + tr.nOps, tr.ops + k);   // keep start order
        --tr.nOps;
        // A fold op's last part: the overshoot is in, nothing past len is read again, its blocks go back
        if (fold && std::none_of(tr.ops, tr.ops + tr.nOps, [](const Op& o) { return o.fold; })) {
            tr.buf.zeroFrom(pool_, tr.len);
            if (tr.right) tr.bufR.zeroFrom(pool_, tr.len);
        }
    }

    // The stop's end: every playhead goes to the top (see toTop()). A switch's outgoing part freezes (its fades ended
    // too, see overlap()); a queued switch then happens, as stopped; a queued restart then starts. The song is back to
    // not playing, its part step 1's (see songHome()).
    void park() {
        toTop();
        tp_ = Transport::Stopped;
        step_ = -1; pass_ = 0;
        if (out_ >= 0) freeze(out_);
        if (queued_ >= 0) switchPart(queued_);
        songHome();
        if (restartQueued_) { restartQueued_ = false; restart(); }
    }

    // Every playhead moves on by the same shift, which puts the longest track on its beginning (so one-loop tracks land
    // at the top, base phase 0): a park, or a retrigger.
    void toTop() {
        uint32_t ml;
        const uint32_t mp = longest(ml);
        advance((ml - mp) % ml);
        pos_ = 0;
    }

    // Every track's playhead moves on by shift: a park's or a late restart's (stopped), or a retrigger's (its crossfade
    // covers the jump). P is the same index at every park for one-loop tracks and those whose length divides the
    // longest's; otherwise (or when the longest changes, after a late restart or a retrigger) parts of an earlier split
    // can split again (see jump()).
    void advance(uint32_t shift) {
        for (Track& tr : cur()) if (tr.len) jump(tr, (tr.pos + shift % tr.len) % tr.len);
    }
    // tr's playhead jumps to P (tr.len > 0). An op whose owed stretch wraps past P splits there: a new part A owes
    // [P, wrap end) and the op keeps [at, P), with the delta ownership.
    // ponytail: past the op slots (many pending ops and repeated jumps), the rest stay whole: each plays its unapplied
    // part once (a step where it ends) and finishes within two passes; more slots if that is ever heard
    void jump(Track& tr, uint32_t P) {
        auto rel = [&](const Op& o) { return (o.at + tr.len - P) % tr.len; };   // owed start, counted from P
        auto wraps = [&](const Op& o) { return rel(o) != 0 && rel(o) + (o.len - o.done) > tr.len; };
        uint32_t w = 0;
        for (uint32_t k = 0; k < tr.nOps; ++k) {
            tr.ops[k].ramp = false;                      // after a jump the playhead only reads applied audio
            w += wraps(tr.ops[k]);
        }
        w = std::min(w, kOpSlots - tr.nOps);             // the first w that wrap split
        std::copy_backward(tr.ops, tr.ops + tr.nOps, tr.ops + tr.nOps + w);
        for (uint32_t k = w, a = 0; a < w; ++k) {
            Op& o = tr.ops[k];
            if (!wraps(o)) continue;
            Op& A = tr.ops[a++];
            A = o;
            A.at = P;
            A.len = rel(o) + (o.len - o.done) - tr.len;
            A.done = 0;
            A.owns = false;
            A.c = A.cR = DeltaCursor{};
            if (A.layer >= 0) ++tr.layers[A.layer].refs;
            o.len = tr.len - rel(o);
            o.done = 0;
        }
        tr.nOps += w;
        tr.pos = P;
    }

    // The switch to part p (see setPart()): at the current part's end (pos_ 0), or at once when stopped or with nothing
    // recorded. A take still running here closes as a press on this sample would; a waiting press or an arm goes (both
    // were on this part). An empty part p is filled from this one (see copy()); for a new part (see newPart()) only below
    // its track t: t and those above get only on/off and volume, and t, turned on, records onto the loop from this
    // sample (no back-date; Auto Rec: armed), taking the input after a take closed here as a one-press handover does.
    // With nothing recorded that is a plain switch; stopped, start() records t instead (see newPart()). Every switch
    // forgets the new part (stopped: one waiting for its start too). Part p's tracks start from their beginning.
    // Running, they ramp in over kFadeInMs (the restart's fade-in: a downbeat's attack survives) as this part ramps out
    // under them, a linear crossfade (seamless where a copy plays the same audio); this part goes on until its
    // punch-out fades end, then freezes (see finishOut()). The current part is no switch.
    void switchPart(int p) {
        if (p != part_) lockTrim();                      // the part it goes to is filled from this one
        const int rec = newRec_;
        queued_ = newRec_ = startRec_ = -1;
        if (p == part_) return;                          // finishOut() would play it twice
        const Handover h = closeOthers(-1);
        armed_ = -1;
        if (pend_.kind == Pending::Press || pend_.kind == Pending::Arm) cancelWaiting();
        if (out_ >= 0) freeze(out_);                     // an earlier switch's outgoing part (within kFadeInMs)
        xf_ = 0;                                         // a retrigger's crossfade reads this part: it ramps out instead
        const int from = part_;
        const bool fill = emptyPart(p);
        const int t = fill && L_ ? rec : -1;             // the new part's track
        changes_ += fill;
        part_ = p;
        cp_ = &parts_[p];
        for (int u = 0; u < kTracks; ++u) {
            Track& tr = cur()[u];
            if (fill) copy(tr, parts_[from][u], t < 0 || u < t);
            if (u == t) tr.on = true;
            if (tr.len) jump(tr, (tr.len - tr.phase) % tr.len);   // the track's beginning: base phase 0
            const float g = target(tr);                  // from 0, as Ramp::next() would start it, over fadeIn_
            tr.gain = Ramp{0.0f, g, g / float(fadeIn_), fadeIn_};
            snapPan(tr);
        }
        if (L_ && tp_ != Transport::Stopped) out_ = from; else freeze(from);
        if (t >= 0) {
            if (tp_ == Transport::Stopped) startRec_ = t;
            else if (autoRec_) armed_ = t;
            else startDub(cur()[t], 0, h.cont, true, h.offset, h.trim);
        }
    }
    // d becomes what s plays, as one layer: its audio shared (no allocation; a write copies a block first), its on/off,
    // volume, length, phase and pending ops (each delta with one owner here), and its punch-out fade, which writes the
    // same into d while s's own goes on (an echo: the input's share counts once, in s). An empty s, or audio false (a
    // new part's track and those above), gives d only its on/off and volume.
    void copy(Track& d, const Track& s, bool audio = true) {
        d.on = s.on; d.vol = s.vol; d.volDb = s.volDb; d.pan = s.pan; d.panL = s.panL; d.panR = s.panR;
        if (!audio || s.state == TrackState::Empty) return;
        drop(d);                                         // a base kept for redo goes: the part counted as empty
        d.buf.shareFrom(pool_, s.buf);
        if ((d.right = s.right)) d.bufR.shareFrom(pool_, s.bufR);
        d.deciding = s.deciding; d.sil = s.sil; d.same = s.same; d.wasMono = s.wasMono;   // a copy during a punch-out
        d.groupSeq = s.groupSeq; d.monoLayer = -1;                                         // fade decides on its own
        d.state = TrackState::Playing;
        d.len = s.len; d.pos = s.pos; d.phase = s.phase;
        if (d.wave[0] && s.wave[0]) {                    // the bins of the used range (a snapshot track keeps none)
            const uint32_t n = std::min(nWave_, s.len / kWaveChunk + 1);
            for (int i = 0; i < 2; ++i) std::memcpy(d.wave[i], s.wave[i], n);
            d.waveHi = n;
            if (s.waveDirty) markWave(d);
            d.wavePos = d.pos;
        }
        for (uint32_t k = 0; k < s.nOps; ++k) {
            Op& o = d.ops[k] = s.ops[k];
            o.layer = -1;
            o.c = o.cR = DeltaCursor{};
            o.owns = std::none_of(d.ops, d.ops + k, [&](const Op& e) { return e.d.shares(o.d) || e.dR.shares(o.dR); });
            if (o.owns) { o.d.retain(pool_); o.dR.retain(pool_); }
        }
        d.nOps = s.nOps;
        d.fade = s.fade;
        d.fade.layer = -1;
        d.fade.echo = true;
    }
    // Part p is no longer heard: its gains rest at 0 (so idle() can pass) and its emptied tracks give their blocks back.
    void freeze(int p) {
        for (Track& tr : parts_[p]) {
            tr.gain.snap(0.0f);
            if (tr.state == TrackState::Empty && !tr.baseUndone) drop(tr);
        }
        if (out_ == p) out_ = -1;
    }

    // The raw take's next sample, written softly: a refused block stops the raw take for good (the trim yields).
    // The right side goes beside it while the trim track keeps one, by the track's rule (see seeIn(), rightAlive()).
    void rawPut(float x, float xr) {
        if (!rawOn_) return;
        if (float* s = rawW_ < rawCap_ ? rawSrc().rawAt(pool_, rawW_, true) : nullptr) {
            *s = x;
            float a = std::fabs(x);
            const Track& tr = cur()[trim_.track];
            if (tr.right) {                              // as the track's right side: the left's while it stays silent
                const float r = tr.sil ? x : xr;
                if (float* q = rawSrcR().rawAt(pool_, rawW_, true)) { *q = r; a = std::max(a, std::fabs(r)); }
            }
            peak(rawW_, a);
            if (++rawW_ % kPeakChunk == 0) ++trimRev_;
        }
        else rawOn_ = false;
    }
    // The raw take: the side buffer until the first trim, then the track's own (its blocks are the loop from then on).
    TrackBuf& rawSrc() { return trim_.swapped ? cur()[trim_.track].buf : rawBuf_; }
    const TrackBuf& rawSrc() const { return trim_.swapped ? cur()[trim_.track].buf : rawBuf_; }
    TrackBuf& rawSrcR() { return trim_.swapped ? cur()[trim_.track].bufR : rawBufR_; }
    bool trimTrackIs(const Track& tr) const { return trim_.track >= 0 && &tr == &cur()[trim_.track]; }
    // The window the trim set becomes the loop: the raw take (swapped in the first time) from Start, End - Start long,
    // with a seam crossfaded from the audio past End. Running (at the top): a fade-in from what would have followed
    // the old End, so the change itself does not click.
    void applyTrim(bool running) {
        Track& tr = cur()[trim_.track];
        markWave(tr);                                    // its origin moves
        const uint32_t oldEnd = appEnd_, len = trim_.end - trim_.start;
        if (!trim_.swapped) {
            tr.buf.swapWith(rawBuf_);
            rawBuf_.clear(pool_);
            rawBuf_.setOrigin(0);
            tr.buf.retag(pool_, BlockPool::Kind::Audio);
            if (tr.right) { tr.bufR.swapWith(rawBufR_); tr.bufR.retag(pool_, BlockPool::Kind::Audio); }
            rawBufR_.clear(pool_);
            rawBufR_.setOrigin(0);
            trim_.swapped = true;
        } else restoreSeam();
        tr.buf.setOrigin(trim_.start);
        tr.bufR.setOrigin(trim_.start);
        writeSeam();
        tr.len = len; tr.pos = tr.phase = tr.tailAt = tr.tailEnd = 0;
        L_ = len; pos_ = 0;
        bars_ = gValid_ && spb_ > 0.0 ? uint32_t(std::max(1L, std::lround(double(len) / spb_))) : 1;
        appStart_ = trim_.start; appEnd_ = trim_.end; trimPend_ = false;
        ++trimRev_;
        if (running) { xf_ = fadeIn_; tr.xpos = oldEnd - trim_.start; }   // index of the old End's continuation
    }
    // The seam, in raw positions of rawSrc(): [Start, Start + T) crossfades from the audio past End into Start's, T the
    // Tail setting but no more than the audio kept past End (at least kFadeInMs); with less than T kept, the rest is
    // silence and the last fadeIn_ before End fade out. Both regions are
    // kept aside first, so the next trim starts from the raw take again.
    void writeSeam() {
        const uint32_t s = trim_.start, e = trim_.end, len = e - s, post = rawW_ > e ? rawW_ - e : 0;
        // No longer than the audio kept past End (a file's own end: only the fades, so its first hit keeps its attack)
        const uint32_t want = std::min(std::max(msToSamples(tailMs_, sr_), fadeIn_), post);
        const uint32_t T = std::min(std::min(std::max(want, fadeIn_), len / 2), seamCap_ - fadeIn_);
        const uint32_t f = post < T ? std::min(fadeIn_, len / 2) : 0;
        seamA_ = s; seamAn_ = T; seamB_ = e - f; seamBn_ = f;
        writeSeam(rawSrc(), seam_, post);
        if (cur()[trim_.track].right) writeSeam(rawSrcR(), seamR_, post);
    }
    void writeSeam(TrackBuf& b, float* seam, uint32_t post) {   // one side: [seamA_, +T) blends in, [seamB_, +f) fades
        const uint32_t s = seamA_, e = trim_.end, T = seamAn_, f = seamBn_;
        for (uint32_t i = 0; i < T; ++i) seam[i] = b.raw(pool_, s + i);
        for (uint32_t i = 0; i < f; ++i) seam[T + i] = b.raw(pool_, e - f + i);
        for (uint32_t i = 0; i < T; ++i) {
            const float g = float(i) / float(T), c = i < post ? b.raw(pool_, e + i) : 0.0f;
            if (float* x = b.rawAt(pool_, s + i)) *x = seam[i] * g + c * (1.0f - g);
        }
        for (uint32_t i = 0; i < f; ++i)
            if (float* x = b.rawAt(pool_, e - f + i)) *x = seam[T + i] * float(f - i) / float(f);
    }
    // Running, after a move: the new window at once, Start's from the start, End's from a margin before the end (as the
    // preview); the old read, where it was in the raw take, crossfades out.
    void playTrim(int edge) {
        const uint32_t heard = appStart_ + cur()[trim_.track].pos, len = trim_.end - trim_.start;
        applyTrim(true);
        Track& tr = cur()[trim_.track];
        tr.xpos = heard - trim_.start;                   // a raw position before Start wraps: the origin maps it back
        if (edge && len > margin_) tr.pos = pos_ = len - margin_;
    }
    // Stopped, after a move: Start plays from the start; End from a margin before the end, through the seam. One pass
    // from there, through the track's volume and on/off, with kFadeInMs fades in and out.
    void startPreview(int edge) {
        const uint32_t len = trim_.end - trim_.start;
        pvPos_ = edge && len > margin_ ? len - margin_ : 0;
        pvLeft_ = len;
        pvIn_ = 0;
    }
    float preview(float& vr) {                           // vr: the right side
        const Track& tr = cur()[trim_.track];
        const float in = pvIn_ < fadeIn_ ? float(pvIn_++) / float(fadeIn_) : 1.0f;
        const float out = pvLeft_ < fadeIn_ ? float(pvLeft_) / float(fadeIn_) : 1.0f;
        const float g = target(tr) * std::min(in, out), v = g * tr.buf.get(pool_, pvPos_);
        vr = tr.right ? g * tr.bufR.get(pool_, pvPos_) : v;
        if (++pvPos_ == tr.len) pvPos_ = 0;
        --pvLeft_;
        return v;
    }
    void restoreSeam() {
        restoreSeam(rawSrc(), seam_);
        if (cur()[trim_.track].right) restoreSeam(rawSrcR(), seamR_);
        seamAn_ = seamBn_ = 0;
    }
    void restoreSeam(TrackBuf& b, const float* seam) {
        for (uint32_t i = 0; i < seamAn_; ++i) if (float* x = b.rawAt(pool_, seamA_ + i)) *x = seam[i];
        for (uint32_t i = 0; i < seamBn_; ++i) if (float* x = b.rawAt(pool_, seamB_ + i)) *x = seam[seamAn_ + i];
    }
    // The trim closes for good: what lies outside the loop goes (a change still waiting for the top with it).
    void lockTrim() {
        if (!trim_.open) return;
        if (trim_.swapped) {
            Track& tr = cur()[trim_.track];
            markWave(tr);
            sides(tr, [&](TrackBuf& b) {
                b.zeroFrom(pool_, tr.len);                                  // past the loop
                b.zero(pool_, 0u - b.origin(), 0u);                         // before it (raw 0 to the origin)
                b.retag(pool_, BlockPool::Kind::Audio);                     // a post-roll block written since
            });
        }
        endRaw();
    }
    bool dropRaw() {                                     // a refused loop write: the raw take goes first, the trim with it
        if (trim_.swapped || !rawBuf_.blocks()) return false;   // once swapped in, it is the loop
        endRaw();
        return true;
    }
    // The block's inputs from rawPostFrom_ on go to the raw take (unheard), from the history ring: in may alias out.
    void postRoll(uint32_t n) {
        const uint32_t k = std::min(n - std::min(rawPostFrom_, n), rawPost_);
        for (uint32_t i = 0; i < k; ++i) {
            const uint32_t h = (histW_ + ringLen_ - (n - rawPostFrom_) + i) % ringLen_;
            rawPut(hist_[h], histR_[h]);
        }
        rawPost_ = rawOn_ ? rawPost_ - k : 0;
        rawPostFrom_ = 0;
    }
    void peak(uint32_t r, float x) {
        const float a = std::fabs(x);
        const uint8_t v = a >= 1.0f ? 255 : uint8_t(a * 255.0f);
        uint8_t& p = peaks_[r / kPeakChunk];
        if (v > p) p = v;
    }
    void endRaw() {                                      // no raw take, no trim
        rawBuf_.clear(pool_);
        rawBuf_.setOrigin(0);
        rawBufR_.clear(pool_);
        rawBufR_.setOrigin(0);
        rawW_ = rawPost_ = 0;
        rawOn_ = false;
        trimPend_ = false;
        seamAn_ = seamBn_ = pvLeft_ = restLeft_ = 0;
        trim_ = Trim();
        if (peaks_) std::fill(peaks_, peaks_ + nPeaks_, uint8_t(0));
        ++trimRev_;
    }

    bool fail() { release(); return false; }
    void release() {
        reset();                                         // returns the blocks while the pool still exists (raw too)
        dropSnapshot();
        for (Part& pt : parts_)                          // a buffer's table stays to its next init
            for (Track& tr : pt) {
                delete[] tr.layers; tr.layers = nullptr;
                for (uint8_t*& w : tr.wave) { std::free(w); w = nullptr; }
            }
        std::free(hist_); hist_ = nullptr;
        std::free(histR_); histR_ = nullptr;
        std::free(histUsed_); histUsed_ = nullptr;
        std::free(seam_); seam_ = nullptr;
        std::free(seamR_); seamR_ = nullptr;
        std::free(peaks_); peaks_ = nullptr;
        pool_.reserve(0);                                // frees the pool, reserves nothing
        enabled_ = false;
    }

    Part parts_[kParts];
    int part_ = 0, queued_ = -1;     // the current part; a switch queued to its end (-1: none); with it newRec_, below
    Part* cp_ = parts_;              // &parts_[part_]
    int out_ = -1;                   // the part a switch left, while it finishes (see finishOut()), else -1
    struct Step {                    // a constructor: see Ramp
        int8_t part; uint8_t reps;
        Step(int8_t p = kStepLoop, uint8_t r = 1) : part(p), reps(r) {}
    };
    Step steps_[kSteps] = {{0, 1}};  // the song: A x1, then Loop
    bool song_ = false;              // Song on: the steps drive the part
    int step_ = -1;                  // the step playing, -1: not playing
    uint32_t pass_ = 0;              // its passes done
    bool songStopping_ = false;      // the stop under way is the song's Stop step (B cancelling it rewinds the song)
    StopMode songStop_ = StopMode::Instant;   // the Stop Mode and Fade Time a Stop step uses
    float songFadeMs_ = 3000.0f;
    BlockPool pool_;                 // the tracks' audio (Audio) and the overdub layer deltas for undo/redo (Undo)
    float* hist_ = nullptr;          // input history ring, for back-dating presses
    float* histR_ = nullptr;         // the right input's, beside it
    float* histUsed_ = nullptr;      // per history input: the envelope share already written somewhere (splits)
    uint32_t histLen_ = 0, histW_ = 0;   // histLen_: the back-date limit (kHistoryMs); the ring is ringLen_ long
    uint32_t ringLen_ = 0, margin_ = 0, rawCap_ = 0;
    // The first loop's raw take (the trim): the input before its first press, the take and after its close, unprocessed,
    // in raw positions from 0. Until a trim the track plays its own processed buffer, as without a trim.
    TrackBuf rawBuf_;
    TrackBuf rawBufR_;                  // its right side: the raw right input, while the trim track keeps a right side
    uint32_t rawW_ = 0, rawPost_ = 0;   // the next raw position; post-roll samples still to write after the close
    uint32_t rawPostFrom_ = 0;          // the post-roll's first sample in the block the close came in (else 0)
    bool rawOn_ = false;                // raw writes go on (a refused block ends them)
    struct Trim {                       // a constructor, not member defaults: GCC 4.9 (see Ramp)
        bool open, file, swapped; int track; uint32_t start, end, defStart, defEnd;
        Trim() : open(false), file(false), swapped(false), track(-1), start(0), end(0), defStart(0), defEnd(0) {}
    };
    Trim trim_;
    uint32_t appStart_ = 0, appEnd_ = 0;   // the window playing (trim_ holds the one set; running, it waits for the top)
    bool trimPend_ = false;
    uint32_t restLeft_ = 0, trimRest_ = 0;   // samples until the trim knobs count as rested (0: none waits)
    int restEdge_ = 0;                       // the edge moved last
    uint32_t pvPos_ = 0, pvLeft_ = 0, pvIn_ = 0;   // the stopped preview: its position, samples left, fade-in done
    static constexpr uint32_t kPeakChunk = 1024;   // raw samples per peak (the Trim widget's waveform)
    uint8_t* peaks_ = nullptr;
    uint32_t nPeaks_ = 0, trimRev_ = 0;
    uint32_t nWave_ = 0;                // waveform bins per track side (Track::wave)
    uint32_t waveAside_ = 0;            // the first bin of the buffer's end a back-date sets aside (cap_ - ringLen_)
    const Track* scanTr_ = nullptr;     // the dirty track being rescanned (waveScan()), and the index it got to
    uint32_t scanI_ = 0;
    float* seam_ = nullptr;             // the seam's regions as they were (seamCap_ samples, init)
    float* seamR_ = nullptr;            // the right side's
    uint32_t seamCap_ = 0, seamA_ = 0, seamAn_ = 0, seamB_ = 0, seamBn_ = 0;
    double sr_ = 48000.0;
    uint32_t cap_ = 0;               // samples per track buffer: maxRec_ plus 1 s of slack (the lead-in aside)
    uint32_t maxRec_ = 0, minLoop_ = 0, fadeIn_ = 0, fadeOut_ = 0, ramp_ = 0;
    uint32_t L_ = 0, pos_ = 0;       // shared loop length (0 = unset) and base phase (position in the first loop)
    uint32_t rec_ = 0, recD_ = 0;    // first recording: write index and its back-date D
    uint32_t seq_ = 0;               // global layer sequence number (oldest first, across tracks)
    int recTrack_ = -1;              // the track making the first recording (L unset), else -1
    float tailMs_ = 50.0f, trigMs_ = 3.0f, advMs_ = 0.0f, dryGain_ = 0.0f, snapWin_ = kSnapDefault;
    Ramp dry_;
    // Dry's right side: the left input until the right input first passes the floor, then the right one (dryR_ glides
    // 0 -> 1 over kRampMs). Sticky until init(): an unwired second input (zeros) keeps today's centred dry.
    // ponytail: unplugging the second input mid-session leaves dry left-only until a reload; a hold timer if that bites
    bool rightSeen_ = false;
    Ramp dryR_;
    float dryRight(float x, float xr) {                  // until the right input sounds, no ramp per sample (the bench)
        if (__builtin_expect(!rightSeen_, 1)) {
            if (std::fabs(xr) <= kSilenceFloor) return x;
            rightSeen_ = true;
        }
        return x + dryR_.next(1.0f, ramp_) * (xr - x);
    }
    LoopGain lg_;                    // multiplies the tracks' output only: the stop's fade-out, the restart's fade-in
    Transport tp_ = Transport::Running;
    StopMode stopMode_ = StopMode::Instant;
    bool restartQueued_ = false;     // B during a stop that cannot cancel: restart as soon as the engine parks
    int armed_ = -1;                 // the track auto-record starts at the threshold, else -1
    struct Pending {                 // Sync: the action waiting for the next bar line: a press or an arm firing on
        enum Kind : uint8_t { None, Press, Arm, Restart, Retrigger, Close } kind;   // track t, a restart (t -1),
        int t;                       // only MOD's retrigger (t -1), or the first recording's close alone (t its track)
        bool retrig;                 // MOD's retrigger goes first on that line (see modStarted())
        Pending(Kind k = None, int t0 = -1, bool r = false) : kind(k), t(t0), retrig(r) {}   // a constructor: see Ramp
    };
    Pending pend_;
    uint32_t recLead_ = 0;           // first recording: its lead-in before buf[0], kept aside at the buffer's end
    uint32_t recFadeIn_ = 0;         // first recording: its fade-in length from buf[0] (fadeIn_, or 0 after a lead-in)
    uint32_t bars_ = 1;              // the first loop's bars
    uint32_t fixedBars_ = 0;         // Length: the first loop closes itself after this many bars (0: free)
    bool sync_ = false, gValid_ = false, gPlaying_ = false;   // Sync = Bars; MOD's grid: usable, transport playing
    bool recFree_ = false;           // the first recording started on the free grid (MOD stopped): it keeps it
    bool recNoGrid_ = false;         // the first recording started with no grid: it keeps none
    double spb_ = 0.0, modPh_ = 0.0; // MOD's samples per bar, and samples since its last line at the block start
    uint32_t xf_ = 0;                // a retrigger's crossfade: samples to go
    uint32_t at_ = 0;                // the sample process() is at in its block, while it asks gridPhase (else 0)
    float thr_ = 0.01f;              // auto-record threshold, linear (-40 dB)
    bool autoRec_ = false;
    bool recToDub_ = false, enabled_ = false, bypass_ = false;
    // Saved pieces, last: the members process() uses keep their places.
    Part snap_[kParts];              // the snapshot a save reads (see takeSnapshot()): reset(), clearAll(), switches leave it
    bool snapHeld_ = false;
    uint32_t changes_ = 0;           // see changes()
    // Last too, for the same reason: with queued_, a new part's track to record (see newPart()), else -1.
    int newRec_ = -1;
    int startRec_ = -1;              // stopped in a new part: the track start() records (see newPart()), else -1
};

} // namespace ouro

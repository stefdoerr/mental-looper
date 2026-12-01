// CPU bench: time Looper::process() over a 4-track session. Build once against main's engine, once against the
// tempo-sync branch's. SYNC=0: the plugin with Sync Off (no setSync/setGrid calls). SYNC=1: Sync = Bars, MOD playing.
// STEREO=1: a distinct right input (330 Hz), so every take is stereo; STEREO=0: the right input unwired (zeros).
#include "dsp/Looper.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>
#if defined(__aarch64__)
#include <sched.h>   // the Dwarf has no taskset: pin to one core here
#endif

#ifndef SYNC
#define SYNC 0
#endif
#ifndef STEREO
#define STEREO 0
#endif

int main() {
#if defined(__aarch64__)
    { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(1, &cs); sched_setaffinity(0, sizeof cs, &cs); }
#endif
    const double sr = 48000.0; const uint32_t B = 128;
    const double spb = 96000.0;                       // 120 BPM 4/4
    double modPos = 0.0;
    ouro::Looper lp; lp.init(sr, B); lp.setTriggerLatencyMs(0.0f);
#if SYNC
    lp.setSync(true);
#endif
    std::vector<float> in(B), inR(B, 0.0f), out(B), outR(B);   // out: the left side; inR: an unwired right input
    uint64_t n = 0;
    auto block = [&] {
        for (uint32_t i = 0; i < B; ++i) {
            in[i] = 0.1f * std::sin(2.0 * M_PI * 220.0 * double(n + i) / sr);
            if (STEREO) inR[i] = 0.1f * std::sin(2.0 * M_PI * 330.0 * double(n + i) / sr);
        }
#if SYNC
        const double ph = std::fmod(modPos, spb);
        lp.setGrid(true, true, spb, ph == 0.0 ? 0.0 : spb - ph);
#endif
        lp.process(in.data(), inR.data(), out.data(), outR.data(), B);
        n += B; modPos += B;
    };
    auto run = [&](double secs) { for (uint64_t k = 0, m = uint64_t(secs * sr / B); k < m; ++k) block(); };

    // Session: track 0 records 2 bars, tracks 1-3 record onto the loop, then 3 dubs on each track.
    lp.pressRec(0); run(4.0); lp.pressRec(0); run(0.5);
    for (int t = 1; t < 4; ++t) { lp.pressRec(t); run(4.0); lp.pressRec(t); run(0.2); }
    for (int d = 0; d < 3; ++d)
        for (int t = 0; t < 4; ++t) { lp.pressRec(t); run(2.0); lp.pressRec(t); run(0.2); }

    double best = 1e9;
    for (int rep = 0; rep < 7; ++rep) {
        const auto a = std::chrono::steady_clock::now();
        for (int k = 0; k < 7; ++k) { lp.setPart(1 - lp.part()); run(4.0); }   // 28 s of 4 tracks, A and B by turns:
        run(2.0);                                     // a part crossfade every 2-bar pass (B starts as A's copy)
        lp.pressRec(rep % 4); run(4.0); lp.pressRec(rep % 4);   // plus an overdub
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
        if (s < best) best = s;
    }
    std::printf("STEREO=%d SYNC=%d best of 7: %.4f s for 34 s of audio (%.3f%% of real time) out=%g\n",
                STEREO, SYNC, best, 100.0 * best / 34.0, double(out[0]));
#if SNAP
    // -DSNAP=1 (branch only): takeSnapshot() + dropSnapshot() on a full piece, 4 parts x 4 tracks recorded (about a 20 s
    // loop; each part entered as a copy, then overdubbed on every track so the blocks are not all shared). The audio
    // thread runs this once per Save; one block is 128 samples / 48 kHz = 2.67 ms.
    {
        ouro::Looper sp; sp.init(sr, B); sp.setTriggerLatencyMs(0.0f);
        uint64_t m = 0;
        auto blk = [&] {
            for (uint32_t i = 0; i < B; ++i) in[i] = 0.1f * std::sin(2.0 * M_PI * 220.0 * double(m + i) / sr);
            sp.process(in.data(), inR.data(), out.data(), outR.data(), B); m += B;
        };
        auto go = [&](double secs) { for (uint64_t k = 0, c = uint64_t(secs * sr / B); k < c; ++k) blk(); };
        sp.pressRec(0); go(20.0); sp.pressRec(0); go(0.5);
        for (int t = 1; t < 4; ++t) { sp.pressRec(t); go(20.0); sp.pressRec(t); go(0.2); }
        for (int pt = 1; pt < 4; ++pt) {
            sp.setPart(pt); go(21.0);                         // queued to the pass end, entered as a copy
            for (int t = 0; t < 4; ++t) { sp.pressRec(t); go(2.0); sp.pressRec(t); go(0.2); }   // overdub each track
        }
        go(1.0);
        double take = 0.0, drop = 0.0; int ok = 0;   // worst of each, in us
        const auto us = [](std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
            return 1e6 * std::chrono::duration<double>(b - a).count();
        };
        for (int rep = 0; rep < 200; ++rep) {
            ouro::PieceMeta pm;
            const auto a = std::chrono::steady_clock::now();
            const bool got = sp.takeSnapshot(pm);
            const auto b = std::chrono::steady_clock::now();
            if (got) { sp.dropSnapshot(); ++ok; }
            const auto c = std::chrono::steady_clock::now();
            take = std::max(take, us(a, b)); drop = std::max(drop, us(b, c));
            go(0.01);                                         // a few blocks between, as in the plugin
        }
        std::printf("SNAP worst of 200: take %.1f us, drop %.1f us (%d ok) part=%d L=%u\n", take, drop, ok, sp.part(), unsigned(sp.loopLength()));
    }
#endif
}

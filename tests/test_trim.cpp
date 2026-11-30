#include "looper_rig.hpp"
#include <cstdio>

// Trimming the first loop (docs/superpowers/specs/2026-11-30-first-loop-trim-and-file-import-design.md).

// A ramp continuous across calls: sample n of the whole input is 1e-6 * n, so raw positions are checkable.
struct RampSrc {
    uint64_t n = 0;
    std::vector<float> next(uint32_t k) {
        std::vector<float> v(k);
        for (uint32_t i = 0; i < k; ++i) v[i] = 1e-6f * float(n + i);
        n += k;
        return v;
    }
};

static void marginsKeepASecondEachSide() {
    Rig r; r.lp.setTailMs(0); RampSrc g;
    r.feed(g.next(48000 * 2));                                             // 2 s of history first
    r.lp.pressRec(0); r.feed(g.next(48000)); r.lp.pressRec(0); r.feed(g.next(48000 * 2));
    const auto t = r.lp.trim();
    CHECK(t.open && !t.file && r.lp.trimTrack() == 0);
    CHECK(t.defStart - t.lo == 48000 && t.hi - t.defEnd == 48000);         // a second before and after
    CHECK(t.start == t.defStart && t.end == t.defEnd && t.end - t.start == r.lp.loopLength());
    float worst = 0.0f;                                                    // the input itself: no fade, fold or gap
    for (uint32_t p = t.lo; p + 1 < t.hi; ++p) worst = std::max(worst, std::fabs(r.lp.trimRaw(p + 1) - r.lp.trimRaw(p) - 1e-6f));
    CHECK(worst < 1e-7f);
    CHECK(std::fabs(r.lp.trimRaw(t.defStart) - 1e-6f * 96000.0f) < 1e-7f); // the take starts at the press
}

static void untrimmedSoundsExactlyAsBefore() {      // the reference: tests/data/record24000.f32, from the engine before
    Rig a; a.lp.setTailMs(50); const auto img = recordBase(a, 24000, 0.1f);
    std::vector<float> want(24000);
    FILE* f = std::fopen("tests/data/record24000.f32", "rb");
    CHECK(f != nullptr && std::fread(want.data(), sizeof(float), want.size(), f) == want.size());
    if (f) std::fclose(f);
    CHECK(img.size() == 24000 && maxAbsDiff(img, want) < 1e-7f);
}

static void postRollStopsAtMemoryFull() {           // Review Focus 2: the raw copy yields; the take never does
    Rig r(48000.0, 128, size_t(50) * 4096 * 4);     // 50 blocks: the take, its raw copy, and part of a post-roll
    r.lp.pressRec(0); r.feed(sine(220, 0.1f, 36000)); r.lp.pressRec(0); r.silence(96000);
    CHECK(r.lp.loopLength() == 36000 && !r.lp.memoryFull());
    const auto t = r.lp.trim();
    CHECK(t.open && t.hi > t.defEnd && t.hi - t.defEnd < 48000);           // shorter, no crash
}

int main() {
    marginsKeepASecondEachSide(); untrimmedSoundsExactlyAsBefore(); postRollStopsAtMemoryFull();
    REPORT();
}

#include "looper_rig.hpp"

// Stereo output and per-track pan: constant power, a centred track at -3 dB on each side (kCentre).

static void centredTrackIsMinus3dBOnBothSides() {   // against the input itself, not against Rig::out
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    const auto in = sine(220, 0.1f, 24000);
    const auto lr = r.loopImageLR();                                 // image index = recorded sample
    for (uint32_t i = 200; i < 23000; ++i)                           // clear of the record fade-in
        CHECK(lr.first[i] == lr.second[i] && std::fabs(lr.first[i] - ouro::kCentre * in[i]) < 1e-6f);
}
static void dryIsCentred() {
    Rig r; r.lp.setDryGain(1.0f); r.lp.snapGains();
    const auto s = sine(220, 0.1f, 4800); r.feed(s);
    for (size_t i = 0; i < s.size(); ++i) CHECK(r.left[i] == ouro::kCentre * s[i] && r.right[i] == r.left[i]);
}
static void processInPlaceMatches() {                // Review Focus 1: the input buffer is also an output
    Rig a, b; a.lp.setDryGain(0.5f); b.lp.setDryGain(0.5f); a.lp.snapGains(); b.lp.snapGains();
    recordBase(a, 24000, 0.1f); recordBase(b, 24000, 0.1f);
    std::vector<float> in = sine(330, 0.1f, 128), l(128), rr(128), buf = in, r2(128);
    a.lp.process(in.data(), l.data(), rr.data(), 128);
    b.lp.process(buf.data(), buf.data(), r2.data(), 128);    // left aliases the input
    CHECK(maxAbsDiff(buf, l) == 0.0f && maxAbsDiff(r2, rr) == 0.0f);
}

int main() {
    centredTrackIsMinus3dBOnBothSides(); dryIsCentred(); processInPlaceMatches();
    REPORT();
}

#include "looper_rig.hpp"

// Stereo input and stereo tracks (spec: docs/superpowers/specs/2026-12-01-stereo-tracks-design.md).

// Task 1: the stereo input, dry and auto-record.
static void unwiredRightKeepsDryCentred() {
    Rig r; r.lp.setDryGain(1.0f); r.lp.snapGains();
    const auto s = sine(220, 0.1f, 4800); r.feed(s);
    for (size_t i = 0; i < s.size(); ++i) CHECK(r.left[i] == ouro::kCentre * s[i] && r.right[i] == r.left[i]);
    CHECK(!r.lp.rightInputSeen());
}
static void dryGoesStereoOnceTheRightSounds() {
    Rig r; r.lp.setDryGain(1.0f); r.lp.snapGains();
    const auto l = sine(220, 0.1f, 4800), rr = sine(330, 0.1f, 4800);
    r.feed2(l, std::vector<float>(4800, 0.0f));
    r.feed2(l, rr);                                   // the right sounds from sample 4800 + 1 on
    CHECK(r.lp.rightInputSeen());
    for (size_t i = 0; i < 4800; ++i) CHECK(r.left[4800 + i] == ouro::kCentre * l[i]);
    CHECK(maxStep(slice(r.right, 4790, 5600)) < 2.5f * sineStep(330, 0.1f));    // a crossfade, no jump
    for (size_t i = 1500; i < 4800; ++i) CHECK(std::fabs(r.right[4800 + i] - ouro::kCentre * rr[i]) < 1e-6f);
}
static void autoRecordFiresOnTheRight() {
    Rig r; r.lp.setAutoRec(true); r.lp.setThresholdDb(-40.0f); r.lp.pressRec(0);
    std::vector<float> l(4800, 0.0f), rr(4800, 0.0f); rr[1000] = 0.5f;
    r.feed2(l, rr);
    CHECK(r.lp.state(0) == ouro::TrackState::Recording);
}
static void stereoInPlaceMatches() {                  // Review Focus 1
    Rig a, b; a.lp.setDryGain(0.5f); b.lp.setDryGain(0.5f); a.lp.snapGains(); b.lp.snapGains();
    const auto l = sine(330, 0.1f, 128), rr = sine(440, 0.1f, 128);
    std::vector<float> ol(128), orr(128), bl = l, br = rr;
    a.lp.process(l.data(), rr.data(), ol.data(), orr.data(), 128);
    b.lp.process(bl.data(), br.data(), bl.data(), br.data(), 128);
    CHECK(maxAbsDiff(bl, ol) == 0.0f && maxAbsDiff(br, orr) == 0.0f);
}

int main() {
    unwiredRightKeepsDryCentred();
    dryGoesStereoOnceTheRightSounds();
    autoRecordFiresOnTheRight();
    stereoInPlaceMatches();
    REPORT();
}

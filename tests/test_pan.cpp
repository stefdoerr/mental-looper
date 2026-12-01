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
    const std::vector<float> z(128, 0.0f);
    a.lp.process(in.data(), z.data(), l.data(), rr.data(), 128);
    b.lp.process(buf.data(), z.data(), buf.data(), r2.data(), 128);    // left aliases the input
    CHECK(maxAbsDiff(buf, l) == 0.0f && maxAbsDiff(r2, rr) == 0.0f);
}

// Per-track pan. At 48 kHz a pan move glides over kRampMs (720 samples); a part switch fades over kFadeInMs (144).
static void panGainsFollowTheConstantPowerLaw() {
    Rig r; r.lp.setTailMs(0); const auto base = recordBase(r, 24000, 0.1f);   // mono units
    const auto side = [&](float pan, float wl, float wr) {
        r.lp.setPan(0, pan); r.silence(2000); const auto lr = r.loopImageLR();
        for (uint32_t i = 0; i < 24000; i += 7)
            CHECK(std::fabs(lr.first[i] - wl * base[i]) < 1e-6f && std::fabs(lr.second[i] - wr * base[i]) < 1e-6f);
    };
    side(-100, 1.0f, 0.0f); side(100, 0.0f, 1.0f); side(50, 0.38268343f, 0.92387953f); side(0, ouro::kCentre, ouro::kCentre);
}
static void panClampsAndNaNIsCentre() {
    Rig r;
    r.lp.setPan(0, 150); CHECK(r.lp.pan(0) == 100.0f);
    r.lp.setPan(0, -1e9f); CHECK(r.lp.pan(0) == -100.0f);
    r.lp.setPan(0, std::nanf("")); CHECK(r.lp.pan(0) == 0.0f);
    CHECK(r.lp.pan(-1) == 0.0f && r.lp.pan(4) == 0.0f);
}
static void panMoveGlides() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f); r.silence(2000);
    r.lp.setPan(0, 100); const auto lr = r.captureLR(1440);
    CHECK(peak(slice(lr.first, 0, 100)) > 0.03f);                    // still there at first: no jump at sample 0
    CHECK(maxStep(lr.first) < 2.5f * sineStep(220, 0.1f));           // nor later: a jump is up to 0.07
    CHECK(peak(slice(lr.first, 800, 1440)) < 1e-6f);                 // the left side is gone after the ramp
}
static void panSetWhileStoppedHoldsFromTheRestart() {                // Review Focus 3
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.setPan(0, -100); r.lp.restart();
    const auto lr = r.captureLR(2000);
    CHECK(peak(lr.second) < 1e-6f && peak(lr.first) > 0.05f);
}
static void panSetBeforeTheFirstLoopHoldsFromTheClose() {            // final review 1: nothing plays before the loop
    Rig r; r.lp.setTailMs(0); r.lp.setPan(0, -100);
    r.lp.pressRec(0); r.feed(sine(220, 0.1f, 24000)); r.lp.pressRec(0);
    const auto lr = r.captureLR(2000);
    CHECK(peak(lr.second) < 1e-6f && peak(lr.first) > 0.05f);
}
static void loudHardPannedTracksStayBounded() {                      // Review Focus 2
    Rig r; r.lp.setTailMs(0); recordBase(r, 24064, 0.4f);
    for (int t = 1; t < 4; ++t) recordBaseOn(r, t, 0.4f, 220.0 + 110.0 * t);
    for (int t = 0; t < 4; ++t) { r.lp.setVolumeDb(t, 6.0f); r.lp.setPan(t, -100); }
    r.silence(2000); const auto lr = r.loopImageLR();
    CHECK(peak(lr.first) <= 1.0f && peak(lr.first) > 0.9f && peak(lr.second) < 1e-6f);
}
static void switchKeepsEachPartsSides() {                            // Review Focus 5
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f); r.lp.setPan(0, -100);
    r.lp.setPart(1); r.silence(24000); CHECK(r.lp.part() == 1 && r.lp.pan(0) == -100.0f);   // copied with its pan
    r.lp.setPan(0, 100); r.lp.setOnIn(0, 0, false); r.silence(2000);   // B on the right; A's track off (silent)
    r.lp.setPart(0);
    const uint32_t at = 24000 - r.lp.position();                     // the switch, within a sample
    const auto lr = r.captureLR(at + 4000);
    CHECK(r.lp.part() == 0 && r.lp.pan(0) == -100.0f);               // A kept its own pan
    CHECK(peak(lr.first) < 1e-6f);                                   // B never reaches the left, its fade-out included
    CHECK(peak(slice(lr.second, at, at + 100)) > 0.01f);             // B fades out on its own side
    CHECK(peak(slice(lr.second, at + 200, at + 4000)) < 1e-6f);
}
static void retriggerCrossfadeKeepsSides() {                         // set up as modStartRetriggersOnTheLine (test_sync)
    SyncRig r; r.lp.setSync(true); r.lp.setTailMs(0); r.toPhase(0);
    r.lp.pressRec(0); r.feedSync(sine(240, 0.1f, 96000)); r.lp.pressRec(0);
    r.lp.setPan(0, -100); r.silenceSync(40064); const size_t from = r.left.size();
    r.phase = 0.0; r.lp.modStarted(true); r.silenceSync(4800);
    CHECK(r.lp.position() < 4800 + 128);                             // it did retrigger
    CHECK(peak(slice(r.right, from, r.right.size())) < 1e-6f && peak(slice(r.left, from, r.left.size())) > 0.05f);
}

int main() {
    centredTrackIsMinus3dBOnBothSides(); dryIsCentred(); processInPlaceMatches();
    panGainsFollowTheConstantPowerLaw(); panClampsAndNaNIsCentre(); panMoveGlides(); panSetWhileStoppedHoldsFromTheRestart();
    panSetBeforeTheFirstLoopHoldsFromTheClose();
    loudHardPannedTracksStayBounded(); switchKeepsEachPartsSides(); retriggerCrossfadeKeepsSides();
    REPORT();
}

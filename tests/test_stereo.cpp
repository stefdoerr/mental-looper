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

// Task 2: stereo tracks exist and play. A one-track piece, imported as a load does it (stopped at the top).
static void importPiece(Rig& r, const std::vector<float>& l, const std::vector<float>* rr) {
    const uint32_t len = uint32_t(l.size());
    r.lp.importBegin();
    CHECK(r.lp.importTrack(0, 0, 0, l.data(), len));
    if (rr) CHECK(r.lp.importTrack(0, 0, 0, rr->data(), len, 1));
    ouro::PieceMeta m; m.rate = 48000; m.loop = len;
    m.track[0][0] = ouro::PieceTrack(len, 0.0f, true, 0.0f, rr != nullptr);
    r.lp.importEnd(m);
}
static void importedStereoTrackPlaysEachSide() {
    Rig r; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000);
    importPiece(r, l, &rr); r.lp.restart(); r.silence(1000);
    CHECK(r.lp.isStereo(0));
    const auto lr = r.loopImageLR();
    for (uint32_t i = 0; i < 24000; i += 7)
        CHECK(std::fabs(lr.first[i] - ouro::kCentre * l[i]) < 1e-6f && std::fabs(lr.second[i] - ouro::kCentre * rr[i]) < 1e-6f);
}
static void stereoPanIsBalance() {                    // hard right: the right side at 0 dB, the left silent
    Rig r; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000);
    importPiece(r, l, &rr); r.lp.setPan(0, 100); r.lp.restart(); r.silence(2000);
    const auto lr = r.loopImageLR();
    CHECK(peak(lr.first) < 1e-6f);
    for (uint32_t i = 0; i < 24000; i += 7) CHECK(std::fabs(lr.second[i] - rr[i]) < 1e-6f);
}
static void stereoUsesTwiceTheBlocks() {
    Rig a, b; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000);
    importPiece(a, l, nullptr); importPiece(b, l, &rr);
    CHECK(a.lp.blocksUsed() > 0 && b.lp.blocksUsed() == 2 * a.lp.blocksUsed() && !a.lp.isStereo(0));
}
static void copyOnEntryKeepsStereo() {
    Rig r; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000);
    importPiece(r, l, &rr); r.lp.restart(); r.lp.setPart(1); r.silence(24000 + 2000);
    CHECK(r.lp.part() == 1 && r.lp.isStereo(0));
    const auto lr = r.loopImageLR();
    for (uint32_t i = 0; i < 24000; i += 7) CHECK(std::fabs(lr.second[i] - ouro::kCentre * rr[i]) < 1e-6f);
}
static void clearMakesMonoAndFreesTheRight() {
    Rig r; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000);
    importPiece(r, l, &rr); r.lp.restart(); r.silence(100); r.lp.clearTrack(0); r.silence(4000);
    CHECK(!r.lp.isStereo(0) && r.lp.blocksUsed() == 0);
}
static void snapshotReadsBothSides() {
    Rig r; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000);
    importPiece(r, l, &rr); ouro::PieceMeta m; CHECK(r.lp.takeSnapshot(m) && m.track[0][0].stereo);
    std::vector<float> got(24000); r.lp.readSnapshot(0, 0, 0, got.data(), 24000, 1);
    CHECK(maxAbsDiff(got, rr) == 0.0f);
    r.lp.readSnapshot(0, 0, 0, got.data(), 24000);
    CHECK(maxAbsDiff(got, l) == 0.0f);
    r.lp.dropSnapshot();
}

int main() {
    unwiredRightKeepsDryCentred();
    dryGoesStereoOnceTheRightSounds();
    autoRecordFiresOnTheRight();
    stereoInPlaceMatches();
    importedStereoTrackPlaysEachSide();
    stereoPanIsBalance();
    stereoUsesTwiceTheBlocks();
    copyOnEntryKeepsStereo();
    clearMakesMonoAndFreesTheRight();
    snapshotReadsBothSides();
    REPORT();
}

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

// Task 3: recordings (the first loop, onto the loop) take both sides and decide when their last write is done.
static uint32_t monoBlocks(const std::vector<float>& l) {   // the same take recorded with the right input unwired
    Rig m; m.lp.setTailMs(0); m.lp.pressRec(0); m.feed(l); m.lp.pressRec(0); m.silence(2000);
    return m.lp.blocksUsed();
}
static void silentRightRecordsMono() {
    Rig r; r.lp.setTailMs(0); const auto l = sine(220, 0.1f, 24000);
    r.lp.pressRec(0); r.feed2(l, std::vector<float>(24000, 0.0f)); r.lp.pressRec(0); r.silence(2000);
    CHECK(!r.lp.isStereo(0) && r.lp.blocksUsed() == monoBlocks(l));
    const auto lr = r.loopImageLR(); CHECK(lr.first == lr.second);
}
static void sameRightRecordsMono() {
    Rig r; r.lp.setTailMs(0); const auto l = sine(220, 0.1f, 24000);
    r.lp.pressRec(0); r.feed2(l, l); r.lp.pressRec(0); r.silence(2000);
    CHECK(!r.lp.isStereo(0) && r.lp.blocksUsed() == monoBlocks(l));
}
static void rightBelowTheFloorStaysMono() {
    Rig r; r.lp.setTailMs(0); const auto l = sine(220, 0.1f, 24000);
    r.lp.pressRec(0); r.feed2(l, std::vector<float>(24000, 4e-4f)); r.lp.pressRec(0); r.silence(2000);
    CHECK(!r.lp.isStereo(0));
}
static void differentRightRecordsStereoFromItsFirstSamples() {
    Rig r; r.lp.setTailMs(0); const auto l = sine(220, 0.1f, 24000);
    std::vector<float> rr(24000, 0.0f); for (int k = 200; k < 248; ++k) rr[k] = 0.2f;   // 4 ms in, past the fade-in
    r.lp.pressRec(0); r.feed2(l, rr); r.lp.pressRec(0); r.silence(2000);
    CHECK(r.lp.isStereo(0) && r.lp.blocksUsed() == 2 * monoBlocks(l));
    const auto lr = r.loopImageLR();
    for (int k = 200; k < 248; ++k) CHECK(std::fabs(lr.second[k] - ouro::kCentre * 0.2f) < 1e-6f);
    CHECK(peak(slice(lr.second, 1000, 23000)) < 1e-6f);        // silence where the right was: no copy of the left
}
static void recordingOntoTheLoopDecidesToo() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(1); r.feed2(sine(550, 0.1f, 24000), sine(660, 0.1f, 24000)); r.lp.pressRec(1); r.silence(2000);
    CHECK(!r.lp.isStereo(0) && r.lp.isStereo(1));
}
static void abortDropsTheRight() {
    Rig r; r.lp.pressRec(0); r.feed2(sine(220, 0.1f, 9600), sine(330, 0.1f, 9600)); r.lp.undo(0); r.silence(1000);
    CHECK(r.lp.state(0) == ouro::TrackState::Empty && r.lp.blocksUsed() == 0);
}
static void theTailIsPartOfTheTake() {                // Tail 50 ms: right sound only in the tail makes it stereo
    Rig r; r.lp.setTailMs(50.0f); const auto l = sine(220, 0.1f, 24000);
    r.lp.pressRec(0); r.feed2(l, std::vector<float>(24000, 0.0f)); r.lp.pressRec(0);
    std::vector<float> rr(2400, 0.0f); rr[100] = 0.3f;
    r.feed2(sine(220, 0.1f, 2400), rr); r.silence(2000);
    CHECK(r.lp.isStereo(0));
}
static void backDatedStartKeepsTheRight() {           // Review Focus 5: a 3 ms trigger latency back-dates the press
    Rig r; r.lp.setTailMs(0); r.lp.setTriggerLatencyMs(3.0f);
    std::vector<float> l = sine(220, 0.1f, 4800), rr(4800, 0.0f); rr[4800 - 100] = 0.3f;   // 100 samples before the press
    r.feed2(l, rr); r.lp.pressRec(0); r.feed2(sine(220, 0.1f, 24000), std::vector<float>(24000, 0.0f));
    r.lp.pressRec(0); r.silence(2000);
    CHECK(r.lp.isStereo(0));
}

// Task 4: overdubs, undo and redo. Pass 2 of a dub is captured while still overdubbing (captureLR feeds zeros, so the
// dub adds nothing): it plays what pass 1 wrote. A dub pressed at position p writes input sample k at position
// (p + k) % L (Offset 0, latency 0).
static void wireRight(Rig& r) {                       // the right input sounds once (dry off): takes keep a right side
    std::vector<float> l(128, 0.0f), rr(128, 0.0f); rr[64] = 0.01f; r.feed2(l, rr);
    CHECK(r.lp.rightInputSeen());
}
static void monoOverdubOnAMonoTrackStaysMono() {     // blocksUsed() counts the loops and undo, as a mono rig does
    Rig r, m; r.lp.setTailMs(0); m.lp.setTailMs(0); wireRight(r); recordBase(r, 24000, 0.1f); recordBase(m, 24000, 0.1f);
    const auto d = sine(550, 0.05f, 24000);
    r.lp.pressRec(0); r.feed2(d, std::vector<float>(24000, 0.0f)); r.lp.pressRec(0); r.silence(2000);
    m.lp.pressRec(0); m.feed(d); m.lp.pressRec(0); m.silence(2000);
    CHECK(!r.lp.isStereo(0) && r.lp.blocksUsed() == m.lp.blocksUsed());   // the right copy and its delta went back
}
static void stereoOverdubMakesStereoAndUndoMakesMonoAgain() {
    Rig r; r.lp.setTailMs(0); const auto b = recordBase(r, 24000, 0.1f);   // mono units
    const auto dl = sine(550, 0.05f, 24000), dr = sine(660, 0.05f, 24000);
    r.lp.pressRec(0); r.feed2(dl, dr); r.lp.pressRec(0); r.silence(2000);
    CHECK(r.lp.isStereo(0));
    r.lp.undo(0); r.silence(24000 + 2000);
    CHECK(!r.lp.isStereo(0));
    auto lr = r.loopImageLR(); for (uint32_t i = 0; i < 24000; i += 7) CHECK(std::fabs(lr.second[i] - ouro::kCentre * b[i]) < 1e-5f);
    r.lp.redo(0); r.silence(24000 + 2000);
    CHECK(r.lp.isStereo(0));
    lr = r.loopImageLR();
    for (uint32_t k = 1000; k < 23000; k += 7) CHECK(std::fabs(lr.second[k] - ouro::kCentre * (b[k] + dr[k])) < 1e-4f);
}
static void monoOverdubOnAStereoTrackIsHeardOnBothSidesFromItsSecondPass() {
    Rig r; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000), d = sine(550, 0.05f, 24000);
    importPiece(r, l, &rr); r.lp.restart(); r.silence(1000);                // position 1000
    r.lp.pressRec(0); r.feed2(d, std::vector<float>(24000, 0.0f));           // pass 1
    const auto two = r.captureLR(24000);                                     // pass 2, index k = dub sample k
    for (uint32_t k = 1000; k < 23000; k += 7)
        CHECK(std::fabs(two.second[k] - ouro::kCentre * (rr[(1000 + k) % 24000] + d[k])) < 1e-4f);
    r.lp.pressRec(0); r.silence(2000); CHECK(r.lp.isStereo(0));
    r.lp.undo(0); r.silence(24000 + 2000);                                   // the dub's right side goes too
    const auto lr = r.loopImageLR();
    for (uint32_t i = 0; i < 24000; i += 7) CHECK(std::fabs(lr.second[i] - ouro::kCentre * rr[i]) < 1e-5f);
}
static void stereoOverdubOnAMonoTrackIsHeardInStereoDuringTheTake() {
    Rig r; r.lp.setTailMs(0); const auto b = recordBase(r, 24000, 0.1f);    // mono units; position 0 after it
    const auto dl = sine(550, 0.05f, 24000), dr = sine(660, 0.05f, 24000);
    r.lp.pressRec(0); r.feed2(dl, dr);
    const auto two = r.captureLR(24000);
    for (uint32_t k = 1000; k < 23000; k += 7) {
        CHECK(std::fabs(two.first[k] - ouro::kCentre * (b[k] + dl[k])) < 1e-4f);
        CHECK(std::fabs(two.second[k] - ouro::kCentre * (b[k] + dr[k])) < 1e-4f);
    }
    r.lp.pressRec(0);
}
static void rightComingAliveMidTakeLeavesNoLeftCopy() {
    Rig r; r.lp.setTailMs(0); wireRight(r); const auto b = recordBase(r, 24000, 0.1f);
    const auto dl = sine(550, 0.05f, 24000), dr = sine(660, 0.05f, 24000);
    r.lp.pressRec(0); r.feed2(dl, std::vector<float>(24000, 0.0f)); r.feed2(dl, dr); r.lp.pressRec(0);
    r.silence(24000 + 2000);
    CHECK(r.lp.isStereo(0));
    const auto lr = r.loopImageLR();
    for (uint32_t k = 1000; k < 23000; k += 7) {
        CHECK(std::fabs(lr.first[k] - ouro::kCentre * (b[k] + 2.0f * dl[k])) < 1e-4f);
        CHECK(std::fabs(lr.second[k] - ouro::kCentre * (b[k] + dr[k])) < 1e-4f);   // pass 1's left copy is gone
    }
}
static void runningRightDeltaDoesNotCountTowardTheBudget() {
    Rig r; r.lp.setTailMs(0); wireRight(r); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(0); r.feed2(sine(550, 0.05f, 12000), std::vector<float>(12000, 0.0f));   // mid-take
    CHECK(r.lp.undoBytes() == 3 * 4096 * sizeof(float));                    // the left delta's 3 blocks only
    r.lp.pressRec(0);
}
static void fullPoolDuringAStereoOverdubCloses() {    // Review Focus 2: 20 blocks; four stereo passes need about 30
    Rig r(48000.0, 128, 20 * 4096 * sizeof(float)); r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(0); r.feed2(sine(550, 0.05f, 96000), sine(660, 0.05f, 96000)); r.silence(2000);
    CHECK(r.lp.state(0) == ouro::TrackState::Playing);
    const auto lr = r.loopImageLR(); CHECK(r.lp.isStereo(0) == (maxAbsDiff(lr.first, lr.second) > 1e-4f));
}
static void switchClosingAStereoOverdubKeepsStereo() { // Review Focus 3
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(0); r.feed2(sine(550, 0.05f, 6000), sine(660, 0.05f, 6000));
    r.lp.setPart(1); r.feed2(sine(550, 0.05f, 24000), sine(660, 0.05f, 24000)); r.silence(2000);
    CHECK(r.lp.part() == 1 && r.lp.isStereo(0));
    r.lp.setPart(0); r.silence(24000 + 2000); CHECK(r.lp.isStereo(0));
}

// Task 5: the trim's raw take and imported files keep their right side.
static void stereoFirstLoopTrimsBothSides() {
    Rig r; r.lp.setTailMs(0); const auto l = sine(220, 0.1f, 48000), rr = sine(330, 0.1f, 48000);
    r.lp.pressRec(0); r.feed2(l, rr); r.lp.pressRec(0); r.silence(2000);
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(0, 4800); r.silence(48000);           // rested: applied, preview played
    r.lp.restart(); r.silence(1000);
    const auto lr = r.loopImageLR();                     // loop index k = recorded sample 4800 + k
    CHECK(r.lp.isStereo(0) && lr.first.size() == 43200);
    for (uint32_t k = 2400; k < 40000; k += 7) CHECK(std::fabs(lr.second[k] - ouro::kCentre * rr[4800 + k]) < 1e-5f);
}
static void monoFirstLoopTrimsMono() {
    Rig r; r.lp.setTailMs(0); const auto l = sine(220, 0.1f, 48000);
    r.lp.pressRec(0); r.feed2(l, std::vector<float>(48000, 0.0f)); r.lp.pressRec(0); r.silence(2000);
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000); r.lp.moveTrim(0, 4800); r.silence(48000);
    r.lp.restart(); r.silence(1000);
    const auto lr = r.loopImageLR(); CHECK(!r.lp.isStereo(0) && lr.first == lr.second);
}
static void stereoFileImports() {
    Rig a, b; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000);
    for (Rig* r : {&a, &b}) { r->lp.importBegin(); r->lp.importTrack(r->lp.part(), 0, 0, l.data(), 24000);
                              r->lp.importTrack(r->lp.part(), 0, 0, rr.data(), 24000, 1); }
    a.lp.importFileEnd(24000, true); b.lp.importFileEnd(24000, false);
    CHECK(a.lp.isStereo(0) && !b.lp.isStereo(0) && 2 * b.lp.blocksUsed() == a.lp.blocksUsed());
    a.lp.restart(); a.silence(1000);
    const auto lr = a.loopImageLR();
    for (uint32_t i = 2000; i < 22000; i += 7) CHECK(std::fabs(lr.second[i] - ouro::kCentre * rr[i]) < 1e-5f);
}
static void rightOnlyBurstShowsInTheWaveform() {
    Rig r; r.lp.setTailMs(0); std::vector<float> l(24000, 0.0f), rr(24000, 0.0f); for (int k = 12000; k < 12100; ++k) rr[k] = 0.5f;
    l[100] = 0.01f;                                      // something on the left, so the loop is not silent
    r.lp.pressRec(0); r.feed2(l, rr); r.lp.pressRec(0);
    uint8_t cols[64]; r.lp.trimPeaks(cols, 64); CHECK(*std::max_element(cols, cols + 64) >= 127);
}

// Final review findings (each reproduced first).
static uint32_t monoRef(bool withLayer) {            // base + optionally one mono layer, right unwired
    Rig m; m.lp.setTailMs(0); recordBase(m, 24000, 0.1f);
    if (withLayer) { m.lp.pressRec(0); m.feed(sine(550, 0.05f, 24000)); m.lp.pressRec(0); }
    m.silence(24000 + 2000);
    return m.lp.blocksUsed();
}
static void recToDubRightInTheTailKeepsTheBase() {    // #1: the base's right side survives a right sound in its tail
    for (int wired = 0; wired < 2; ++wired) {
        Rig r; r.lp.setRecToDub(true); r.lp.setTailMs(50.0f); if (wired) wireRight(r);
        r.lp.pressRec(0); r.feed(sine(220, 0.1f, 24000)); r.lp.pressRec(0);   // close -> overdub; the tail runs
        std::vector<float> l(24000, 0.0f), rr(24000, 0.0f); rr[200] = 0.01f;
        r.feed2(l, rr); r.lp.pressRec(0); r.silence(24000 + 4000);
        const auto lr = r.loopImageLR();
        CHECK(peak(slice(lr.second, 3000, 20000)) > 0.05f);
    }
}
static void recToDubRightInTheOntoLoopFadeKeepsTheBase() {   // #1, a recording onto the loop
    Rig r; r.lp.setRecToDub(true); r.lp.setTailMs(0.0f);
    recordBase(r, 24000, 0.1f); r.lp.pressRec(0); r.silence(4000);
    r.silence(24000 - (r.lp.position() % 24000));
    r.lp.pressRec(1); r.feed(sine(550, 0.1f, 24000)); r.lp.pressRec(1);
    std::vector<float> l(24000, 0.0f), rr(24000, 0.0f); rr[60] = 0.01f;    // inside the 5 ms fade
    r.feed2(l, rr); r.lp.pressRec(1); r.silence(24000 + 4000);
    r.lp.setVolumeDb(0, -60.0f); r.silence(24000);
    const auto lr = r.loopImageLR();
    CHECK(peak(slice(lr.second, 3000, 20000)) > 0.05f);
}
static void recToDubStereoDubUndoLeavesNoResidue() {  // #2 and #3: the right comes alive 200 samples into the tail
    Rig r; r.lp.setRecToDub(true); r.lp.setTailMs(50.0f);
    r.lp.pressRec(0); r.feed(sine(220, 0.1f, 24000)); r.lp.pressRec(0);
    std::vector<float> rr = sine(660, 0.05f, 24000); for (int k = 0; k < 200; ++k) rr[k] = 0.0f;
    r.feed2(sine(550, 0.05f, 24000), rr); r.lp.pressRec(0); r.silence(4000);
    CHECK(r.lp.isStereo(0));
    r.lp.undo(0); r.silence(24000 + 4000);
    const auto lr = r.loopImageLR();
    CHECK(maxAbsDiff(slice(lr.first, 3000, 20000), slice(lr.second, 3000, 20000)) < 1e-4f && !r.lp.isStereo(0));
}
static void cancelOfAStereoOverdubLeavesTheTrackMono() {   // #3
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(0); r.feed2(sine(550, 0.05f, 12000), sine(660, 0.05f, 12000));
    r.lp.undo(0); r.silence(24000 + 2000);
    CHECK(!r.lp.isStereo(0) && r.lp.blocksUsed() == monoRef(false));
}
static void undoThenANewDubWithinThePassGoesMono() {  // #3
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(0); r.feed2(sine(550, 0.05f, 24000), sine(660, 0.05f, 24000)); r.lp.pressRec(0); r.silence(2000);
    r.lp.undo(0); r.silence(4000);
    r.lp.pressRec(0); r.feed(sine(550, 0.05f, 24000)); r.lp.pressRec(0); r.silence(24000 + 2000);
    CHECK(!r.lp.isStereo(0) && r.lp.blocksUsed() == monoRef(true));
}
static void trimAfterARightBlipInTheTailKeepsTheLoopCentred() {   // #4
    for (int wired = 0; wired < 2; ++wired) {
        Rig r; r.lp.setTailMs(50.0f); if (wired) wireRight(r);
        r.lp.pressRec(0); r.feed2(sine(220, 0.1f, 48000), std::vector<float>(48000, 0.0f)); r.lp.pressRec(0);
        std::vector<float> rr(2400, 0.0f); rr[100] = 0.3f;
        r.feed2(sine(220, 0.1f, 2400), rr); r.silence(2000);
        r.lp.stop(ouro::StopMode::Instant); r.silence(2000); r.lp.moveTrim(0, 4800); r.silence(48000);
        r.lp.restart(); r.silence(1000);
        const auto lr = r.loopImageLR();
        CHECK(peak(slice(lr.second, 2400, 40000)) > 0.05f);
    }
}
static void undoWithinThePunchOutFadeDecides() {       // #5
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(0); r.feed2(sine(550, 0.05f, 24000), sine(660, 0.05f, 24000));
    r.lp.pressRec(0); r.lp.undo(0); r.silence(24000 + 4000);   // the undo within the 5 ms fade
    CHECK(!r.lp.isStereo(0));                                    // decided, then undone: mono (redo keeps both deltas)
    r.lp.redo(0); r.silence(24000 + 4000); CHECK(r.lp.isStereo(0));
    r.lp.undo(0); r.silence(24000 + 4000); CHECK(!r.lp.isStereo(0));
    r.lp.pressRec(0); r.feed(sine(440, 0.05f, 24000)); r.lp.pressRec(0); r.silence(24000 + 2000);
    const auto lr = r.loopImageLR();
    CHECK(maxAbsDiff(lr.first, lr.second) < 1e-4f);              // a mono dub after it plays on both sides
}
static void markStaysDuringAnOverdubOnAStereoTrack() {  // #6
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.pressRec(0); r.feed2(sine(550, 0.05f, 24000), sine(660, 0.05f, 24000)); r.lp.pressRec(0); r.silence(2000);
    r.lp.pressRec(0); r.feed(sine(440, 0.05f, 6000));
    CHECK(r.lp.isStereo(0));
    r.lp.pressRec(0); r.silence(2000);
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
    silentRightRecordsMono();
    sameRightRecordsMono();
    rightBelowTheFloorStaysMono();
    differentRightRecordsStereoFromItsFirstSamples();
    recordingOntoTheLoopDecidesToo();
    abortDropsTheRight();
    theTailIsPartOfTheTake();
    backDatedStartKeepsTheRight();
    monoOverdubOnAMonoTrackStaysMono();
    stereoOverdubMakesStereoAndUndoMakesMonoAgain();
    monoOverdubOnAStereoTrackIsHeardOnBothSidesFromItsSecondPass();
    stereoOverdubOnAMonoTrackIsHeardInStereoDuringTheTake();
    rightComingAliveMidTakeLeavesNoLeftCopy();
    runningRightDeltaDoesNotCountTowardTheBudget();
    fullPoolDuringAStereoOverdubCloses();
    switchClosingAStereoOverdubKeepsStereo();
    stereoFirstLoopTrimsBothSides();
    monoFirstLoopTrimsMono();
    stereoFileImports();
    rightOnlyBurstShowsInTheWaveform();
    recToDubRightInTheTailKeepsTheBase();
    recToDubRightInTheOntoLoopFadeKeepsTheBase();
    recToDubStereoDubUndoLeavesNoResidue();
    cancelOfAStereoOverdubLeavesTheTrackMono();
    undoThenANewDubWithinThePassGoesMono();
    trimAfterARightBlipInTheTailKeepsTheLoopCentred();
    undoWithinThePunchOutFadeDecides();
    markStaysDuringAnOverdubOnAStereoTrack();
    REPORT();
}

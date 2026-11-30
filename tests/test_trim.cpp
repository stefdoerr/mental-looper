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

// A trim move is heard once its knob rests: kTrimRestMs, 7200 samples at 48 kHz.
static void rest(Rig& r) { r.silence(7200); }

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

// Task 2: moving the window. trim() reports the window set; loopLength() what plays (a running change waits for the top).
static void startAndEndMoveTheLoop() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f); r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(1, 4800); CHECK(r.lp.loopLength() == 24000 && r.lp.trim().end == r.lp.trim().defEnd + 4800);
    rest(r); CHECK(r.lp.loopLength() == 28800);                           // stopped: once the knob rests
    r.lp.moveTrim(0, -2400); rest(r);
    CHECK(r.lp.loopLength() == 31200 && r.lp.trim().start == r.lp.trim().defStart - 2400);
}
// Playing, a move is heard once the knob rests (as on the K.O.): Start plays from the new start, End from a second
// before the new end, through the join; the old read crossfades out. While it turns, the loop plays on untouched.
static void runningMovesPlayOnceTheKnobRests() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 96000, 0.1f);                 // a 2 s loop
    r.silence(6000);
    for (int k = 0; k < 10; ++k) { if (k) r.silence(1024); r.lp.moveTrim(0, 240); }   // turning: no restart, no new length
    CHECK(r.lp.loopLength() == 96000 && r.lp.position() == 6000 + 9 * 1024);
    rest(r);
    auto t = r.lp.trim();
    CHECK(r.lp.loopLength() == 96000 - 2400 && r.lp.position() == 0);
    auto o = r.capture(20000);
    float worst = 0.0f;
    for (uint32_t k = 300; k < 20000; ++k) worst = std::max(worst, std::fabs(o[k] - r.lp.trimRaw(t.start + k)));
    CHECK(worst < 1e-5f);
    r.lp.moveTrim(1, 2400); rest(r); t = r.lp.trim();
    CHECK(r.lp.loopLength() == 96000 && r.lp.position() == 96000 - 48000);
    o = r.capture(60000); worst = 0.0f;                                   // the last second, then on into the start
    for (uint32_t k = 300; k < 48000; ++k) worst = std::max(worst, std::fabs(o[k] - r.lp.trimRaw(t.start + 48000 + k)));
    for (uint32_t k = 300; k < 12000; ++k) worst = std::max(worst, std::fabs(o[48000 + k] - r.lp.trimRaw(t.start + k)));
    CHECK(worst < 1e-5f && r.lp.transport() == ouro::Transport::Running);
}
static void startMovedPastThePlayheadFadesTheOldReadOut() {   // the old read is before the new Start: the raw take's
    Rig r; r.lp.setTailMs(0); recordBase(r, 96000, 0.1f);
    r.silence(1000); const float before = r.lp.trimRaw(r.lp.trim().start + 1000 + 7200);
    r.lp.moveTrim(0, 9600); rest(r);
    const auto o = r.capture(400);
    CHECK(std::fabs(o[0] - before) < 0.01f && peak(o) <= 0.11f);      // it goes on from where it was, no jump
}
static void trimmedLoopPlaysTheRawWindow() {        // the window is the input itself, past the old seam's fold
    Rig r; r.lp.setTailMs(0); RampSrc g;
    r.feed(g.next(48000)); r.lp.pressRec(0); r.feed(g.next(24000)); r.lp.pressRec(0); r.feed(g.next(48000));
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(0, -1000); r.lp.moveTrim(1, 500);
    const auto t = r.lp.trim(); r.lp.restart(); r.silence(2000);         // past the restart's fade-in
    const auto img = r.loopImage();                                       // indexed by loop position
    CHECK(img.size() == 25500);
    float worst = 0.0f;                                                   // clear of the seam's crossfade at the top
    for (uint32_t i = 2400; i < 25500; ++i) worst = std::max(worst, std::fabs(img[i] - r.lp.trimRaw(t.start + i)));
    CHECK(worst < 1e-6f);
}
static void trimmedSeamIsClickFree() {               // a sine cut mid-wave both ends: the crossfades hide it
    Rig r; r.lp.setTailMs(20); const auto in = sine(220, 0.2f, 48000 * 4);   // one sine: the post-roll continues it
    r.feed(slice(in, 0, 48000)); r.lp.pressRec(0); r.feed(slice(in, 48000, 72000)); r.lp.pressRec(0);
    r.feed(slice(in, 72000, 48000 * 4));
    r.lp.moveTrim(0, 137); r.lp.moveTrim(1, 311); r.silence(60000);  // at once: from the sound playing
    CHECK(r.lp.loopLength() == 24000 - 137 + 311);
    CHECK(maxStep(wrap(r.loopImage())) < 2.5f * sineStep(220, 0.2f));
    CHECK(maxStep(slice(r.out, r.out.size() - 60000 - 24000, r.out.size())) < 2.5f * sineStep(220, 0.2f));   // the switch too
}
static void trimClampsAtTheRangesAndTheMinimum() {   // Review Focus 5
    Rig r; recordBase(r, 24000, 0.1f); r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(0, -1000000); CHECK(r.lp.trim().start == r.lp.trim().lo);
    r.lp.moveTrim(1, 1000000);  CHECK(r.lp.trim().end == r.lp.trim().hi);
    r.lp.moveTrim(0, 1000000);  rest(r); CHECK(r.lp.loopLength() == ouro::msToSamples(ouro::kMinLoopMs, 48000));
    r.lp.moveTrim(1, -1000000); rest(r); CHECK(r.lp.loopLength() == ouro::msToSamples(ouro::kMinLoopMs, 48000));
}
static void syncKeepsWholeBars() {                   // SyncRig: 120 BPM 4/4, a bar is 96000 (2 s: past the margin)
    SyncRig r; r.lp.setSync(true); r.lp.setTailMs(0); r.toPhase(0);
    r.lp.pressRec(0); r.feedSync(sine(240, 0.1f, 192000)); r.lp.pressRec(0); r.silenceSync(192000);
    CHECK(r.lp.loopLength() == 192000 && r.lp.bars() == 2);
    r.lp.moveTrim(1, -1); CHECK(r.lp.loopLength() == 192000);            // on MOD's grid: at the top, not at once
    r.silenceSync(192000); CHECK(r.lp.loopLength() == 96000 && r.lp.bars() == 1);   // a bar less
    r.lp.moveTrim(1, 1); r.silenceSync(96000); CHECK(r.lp.loopLength() == 192000);   // back: its audio is still there
    const uint32_t s0 = r.lp.trim().start; r.lp.moveTrim(0, 500); r.silenceSync(192000);
    CHECK(r.lp.loopLength() == 192000 && r.lp.trim().start == s0 + 500);     // the window slid, whole bars kept
}
// When the trim closes: on each listed event, and on no other.
static bool openAfter(void (*act)(Rig&)) {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    act(r); r.silence(30000);
    return r.lp.trim().open;
}
static void trimClosesOnTheListedEventsOnly() {
    CHECK(openAfter([](Rig& r) { r.lp.toggleOn(0); }));
    CHECK(openAfter([](Rig& r) { r.lp.setVolumeDb(0, -6.0f); r.lp.setPan(0, 30.0f); }));
    CHECK(openAfter([](Rig& r) { r.lp.stop(ouro::StopMode::Instant); r.silence(2000); r.lp.restart(); }));
    CHECK(openAfter([](Rig& r) { r.lp.setSync(true); r.lp.setSync(false); }));
    CHECK(!openAfter([](Rig& r) { r.lp.pressRec(0); }));                 // an overdub
    CHECK(!openAfter([](Rig& r) { r.lp.pressRec(1); }));                 // a recording onto the loop
    CHECK(!openAfter([](Rig& r) { r.lp.undo(0); }));
    CHECK(!openAfter([](Rig& r) { r.lp.clearTrack(0); }));
    CHECK(!openAfter([](Rig& r) { r.lp.clearAll(); }));
    CHECK(!openAfter([](Rig& r) { r.lp.setPart(1); }));                  // a copy on entry
    CHECK(!openAfter([](Rig& r) { r.lp.newPart(1); }));
    {   // Rec > Dub: the overdub starting as the loop closes closes the trim
        Rig r; r.lp.setTailMs(0); r.lp.setRecToDub(true);
        r.lp.pressRec(0); r.feed(sine(220, 0.1f, 24000)); r.lp.pressRec(0);
        CHECK(!r.lp.trim().open && r.lp.state(0) == ouro::TrackState::Overdubbing);
    }
    {   // opens however the first recording closes: a stop, MOD's stop
        Rig a; a.lp.pressRec(0); a.feed(sine(220, 0.1f, 24000)); a.lp.stop(ouro::StopMode::Instant);
        CHECK(a.lp.loopLength() > 0 && a.lp.trim().open);
        Rig b; b.lp.pressRec(0); b.feed(sine(220, 0.1f, 24000)); b.lp.modStopped(ouro::StopMode::Instant, 3000.0f);
        CHECK(b.lp.loopLength() > 0 && b.lp.trim().open);
    }
    {   // a piece loaded is never trimmable
        Rig r; r.lp.importBegin(); std::vector<float> a = sine(220, 0.1f, 24000);
        r.lp.importTrack(0, 0, 0, a.data(), 24000);
        ouro::PieceMeta m; m.loop = 24000; m.track[0][0].len = 24000; r.lp.importEnd(m);
        CHECK(!r.lp.trim().open);
    }
}
static void aSavedPieceHoldsTheTrimmedLoop() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.moveTrim(1, -2400); r.silence(24000 - r.lp.position() + 2000);
    const auto img = r.loopImage();
    ouro::PieceMeta m; CHECK(r.lp.takeSnapshot(m) && m.loop == 21600 && m.track[0][0].len == 21600);
    std::vector<float> got(21600); r.lp.readSnapshot(0, 0, 0, got.data(), 21600);
    CHECK(maxAbsDiff(got, img) < 1e-6f && r.lp.trim().open);             // saving keeps the trim open
    r.lp.dropSnapshot();
}

// Task 3: the stopped preview. Raw positions outside the seam read the loop as it plays (trimRaw).
static void stoppedStartMovePlaysFromTheStart() {
    Rig r; r.lp.setTailMs(0); const auto base = recordBase(r, 24000, 0.1f);
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(0, 0); rest(r);                          // a zero move previews too
    CHECK(r.lp.previewing() && r.lp.transport() == ouro::Transport::Stopped);
    const auto o = r.capture(24000 + 2000);
    CHECK(maxAbsDiff(slice(o, 200, 23000), slice(base, 200, 23000)) < 1e-5f);   // the loop from its start
    CHECK(peak(slice(o, 24000 + 300, 26000)) < 1e-6f && !r.lp.previewing());     // one pass, then silence
    CHECK(r.lp.transport() == ouro::Transport::Stopped);
}
static void stoppedEndMovePlaysTheSeam() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 96000, 0.1f);                // a 2 s loop
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(1, 0); rest(r);
    const auto t = r.lp.trim(); const uint32_t len = t.end - t.start;
    const auto o = r.capture(48000 + 24000);
    float before = 0.0f, after = 0.0f;                     // the last second before the end, then on into the start
    for (uint32_t k = 300; k < 48000; ++k) before = std::max(before, std::fabs(o[k] - r.lp.trimRaw(t.start + len - 48000 + k)));
    for (uint32_t k = 300; k < 24000; ++k) after = std::max(after, std::fabs(o[48000 + k] - r.lp.trimRaw(t.start + k)));
    CHECK(before < 1e-5f && after < 1e-5f && r.lp.previewing());
}
// The Trim widget's playhead: the raw position heard, while the loop plays or a preview runs; none otherwise.
static void playheadFollowsTheLoopAndThePreview() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 96000, 0.1f);                 // a 2 s loop, playing
    const auto t = r.lp.trim();
    r.silence(1000);
    CHECK(r.lp.trimPlayhead() == t.start + r.lp.trackPosition(0));
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    CHECK(r.lp.trimPlayhead() == UINT32_MAX);                             // stopped: none
    r.lp.moveTrim(0, 0); rest(r); r.silence(4800);
    CHECK(r.lp.trimPlayhead() == t.start + 4800);                         // Start's preview, from the start
    r.lp.moveTrim(1, 0); r.silence(200); CHECK(!r.lp.previewing());     // turning: the preview fades out
    r.silence(7200 - 200); r.silence(4800);                           // the rest of the rest, then 4800
    CHECK(r.lp.trimPlayhead() == t.end - 48000 + 4800);                   // End's, from a second before the end
    r.lp.clearTrack(0); CHECK(r.lp.trimPlayhead() == UINT32_MAX);         // closed
}
static void aPressEndsThePreviewFirst() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(0, 0); rest(r); r.silence(4800); CHECK(r.lp.previewing());
    r.lp.pressRec(0);                                      // stopped, B restarts (as today)
    CHECK(!r.lp.previewing() && r.lp.transport() == ouro::Transport::Running);
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(1, 0); r.lp.clearTrack(0); CHECK(!r.lp.previewing());
}

// Task 5: a file into an empty session. importTrack fills track 1 of the current part; importFileEnd opens the trim.
static void importSine(Rig& r, uint32_t n) {
    r.lp.importBegin(); const auto a = sine(220, 0.1f, n);
    for (uint32_t i = 0; i < n; i += 4096) r.lp.importTrack(r.lp.part(), 0, i, a.data() + i, std::min(4096u, n - i));
    r.lp.importFileEnd(n);
}
static void importedFileBecomesATrimmableLoop() {
    Rig r; CHECK(r.lp.canImport());
    importSine(r, 30000);
    const auto t = r.lp.trim();
    CHECK(t.open && t.file && t.lo == 0 && t.hi == 30000 && r.lp.loopLength() == 30000);
    CHECK(r.lp.transport() == ouro::Transport::Stopped);
    r.lp.restart(); r.silence(2000);
    const auto img = r.loopImage(), want = sine(220, 0.1f, 30000);
    CHECK(maxAbsDiff(slice(img, 300, 29000), slice(want, 300, 29000)) < 1e-6f);   // clear of the seam's fades
    r.lp.moveTrim(0, 1000); r.silence(30000);
    CHECK(r.lp.loopLength() == 29000 && r.lp.trim().start == 1000);
}
static void canImportOnlyWhenEmptyOrAnUntouchedImport() {
    Rig a; CHECK(a.lp.canImport()); importSine(a, 30000); CHECK(a.lp.canImport());   // an import can be replaced
    a.lp.restart(); a.silence(2000); a.lp.pressRec(0); a.silence(6000);             // an overdub on it
    CHECK(!a.lp.canImport());
    Rig b; recordBase(b, 24000, 0.1f); CHECK(!b.lp.canImport());                    // a recording, trim open or not
}
static void importRoundsToTheNearestBar() {          // Sync, a grid of 96000: nearest whole bar, at least one
    SyncRig r; r.lp.setSync(true); r.grid();
    importSine(r, 150000);
    CHECK(r.lp.loopLength() == 192000 && r.lp.trim().hi == 192000);   // 1.56 bars: 2, the rest silence
    r.lp.restart(); r.silenceSync(4000);
    const auto img = r.loopImage();
    CHECK(peak(slice(img, 150000, 192000)) < 1e-6f);
    SyncRig q; q.lp.setSync(true); q.grid(); importSine(q, 140000);
    CHECK(q.lp.loopLength() == 96000);                                   // 1.46 bars: 1
}
static void peaksFollowTheRawTake() {
    Rig r; importSine(r, 30000);
    uint8_t cols[100]; const uint32_t rev = r.lp.trimPeaks(cols, 100);
    CHECK(cols[50] >= 24 && cols[50] <= 27);                                         // 0.1 of full scale: 25.5
    r.lp.moveTrim(1, -1000); rest(r); CHECK(r.lp.trimRevision() != rev);
}

// Final review 1: a cleared buffer keeps no origin; re-recording a track whose trim moved Start far in stays in bounds.
static void reRecordingATrimmedTrackStaysInItsBuffer() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 480000, 0.1f);              // a 10 s first loop
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    for (int k = 0; k < 5; ++k) r.lp.moveTrim(0, 48000);                 // Start 5 s in
    r.lp.restart(); r.silence(2000);
    r.lp.pressRec(1); r.feed(sine(330, 0.1f, 48000)); r.lp.pressRec(1); r.silence(4800);   // locks the trim
    r.lp.undo(0); r.silence(4800);                                       // track 1's base kept for redo
    r.lp.setTriggerLatencyMs(3.0f); r.lp.pressRec(0); r.feed(sine(220, 0.1f, 96000)); r.lp.pressRec(0);
    CHECK(r.lp.state(0) == ouro::TrackState::Playing);                   // ASan: no write past the table
}

int main() {
    marginsKeepASecondEachSide(); untrimmedSoundsExactlyAsBefore(); postRollStopsAtMemoryFull();
    startAndEndMoveTheLoop(); runningMovesPlayOnceTheKnobRests(); startMovedPastThePlayheadFadesTheOldReadOut(); trimmedLoopPlaysTheRawWindow(); trimmedSeamIsClickFree();
    trimClampsAtTheRangesAndTheMinimum(); syncKeepsWholeBars(); trimClosesOnTheListedEventsOnly();
    aSavedPieceHoldsTheTrimmedLoop();
    stoppedStartMovePlaysFromTheStart(); stoppedEndMovePlaysTheSeam(); aPressEndsThePreviewFirst(); playheadFollowsTheLoopAndThePreview();
    importedFileBecomesATrimmableLoop(); canImportOnlyWhenEmptyOrAnUntouchedImport(); importRoundsToTheNearestBar();
    peaksFollowTheRawTake(); reRecordingATrimmedTrackStaysInItsBuffer();
    REPORT();
}

// The engine's waveform bins (Looper::waveBars): what the face draws for each track, kept from the samples the engine
// reads and writes, and rescanned a little per block where the audio changed out of sight (a load).
#include "looper_rig.hpp"

static const uint32_t L = 24000;
static void toPos(Rig& r, uint32_t p) { r.silence((L + p - r.lp.position()) % L); }

static std::vector<uint8_t> bars(Rig& r, int t, uint32_t n = 64, int side = 0) {
    std::vector<uint8_t> b(n);
    const uint32_t len = r.lp.trackLength(t) ? r.lp.trackLength(t) : L;
    CHECK(r.lp.waveBars(t, side, b.data(), n, double(len) / n) == n);
    return b;
}
static uint8_t bar(Rig& r, int t, uint32_t k, uint32_t n = 64) { return bars(r, t, n)[k]; }
static bool allIn(const std::vector<uint8_t>& b, int lo, int hi, size_t from = 0, size_t to = SIZE_MAX) {
    for (size_t k = from; k < std::min(to, b.size()); ++k) if (b[k] < lo || b[k] > hi) return false;
    return true;
}
static ouro::PieceMeta importInto(Rig& a, Rig& b) {   // as tests/test_pieces.cpp does
    ouro::PieceMeta m;
    CHECK(a.lp.takeSnapshot(m));
    b.lp.importBegin();
    std::vector<float> buf(4096);
    for (int p = 0; p < ouro::kParts; ++p)
        for (int t = 0; t < ouro::kTracks; ++t)
            for (uint32_t i = 0, len = m.track[p][t].len; i < len; i += 4096) {
                const uint32_t n = std::min(4096u, len - i);
                a.lp.readSnapshot(p, t, i, buf.data(), n);
                CHECK(b.lp.importTrack(p, t, i, buf.data(), n));
            }
    b.lp.importEnd(m);
    a.lp.dropSnapshot();
    return m;
}

static void playedLoopHasBars() {
    Rig r; recordBase(r, L, 0.5f); r.silence(L);
    CHECK(allIn(bars(r, 0), 120, 135));
}

static void emptyTrackHasNone() {
    Rig r; recordBase(r, L, 0.5f);
    uint8_t b[64];
    CHECK(r.lp.waveBars(3, 0, b, 64, L / 64.0) == 0);
}

static void recordingDrawsBehindTheWriter() {
    Rig r; recordBase(r, L, 0.1f); toPos(r, 0);
    r.lp.pressRec(1); r.feed(sine(220, 0.25f, L / 2));
    const auto b = bars(r, 1);
    CHECK(allIn(b, 56, 70, 0, 32));
    CHECK(allIn(b, 0, 0, 32, 64));
}

static void overdubRaisesBarsAtOnce() {
    Rig r; recordBase(r, L, 0.2f); toPos(r, 0);
    r.lp.pressRec(0); r.feed(sine(220, 0.3f, L / 4));
    const auto b = bars(r, 0);
    CHECK(allIn(b, 120, 255, 0, 16));
    CHECK(allIn(b, 0, 60, 17, 64));                   // ahead of the writer: the base
}

static void dubThenUndo(Rig& r, bool off) {
    recordBase(r, L, 0.2f); toPos(r, 0);
    r.lp.pressRec(0); r.feed(sine(220, 0.5f, L)); r.lp.pressRec(0); r.silence(L);
    CHECK(allIn(bars(r, 0), 160, 255));               // 0.7
    if (off) r.lp.setOn(0, false);
    r.lp.undo(0); r.silence(2 * L);
}
static void undoLowersTheBars() {
    Rig r; dubThenUndo(r, false);
    CHECK(allIn(bars(r, 0), 0, 60));
}
static void offTrackStillFollowsUndo() {
    Rig r; dubThenUndo(r, true);
    CHECK(allIn(bars(r, 0), 0, 60));
}

static void stereoTrackHasTwoSides() {
    Rig r; r.lp.pressRec(0); r.feed2(sine(220, 0.5f, L), sine(220, 0.1f, L)); r.lp.pressRec(0); r.silence(L);
    CHECK(r.lp.isStereo(0));
    CHECK(allIn(bars(r, 0, 64, 0), 120, 135));
    CHECK(allIn(bars(r, 0, 64, 1), 20, 30));
    r.lp.pressRec(1); r.feed(sine(220, 0.3f, L)); r.lp.pressRec(1); r.silence(L);   // a mono track: side 1 is side 0
    CHECK(!r.lp.isStereo(1) && bars(r, 1, 64, 1) == bars(r, 1, 64, 0) && allIn(bars(r, 1), 70, 85));
}

static void longTrackSpansItsLoops() {
    Rig r; recordBase(r, L, 0.1f); toPos(r, 0);
    r.lp.pressRec(1); r.feed(sine(220, 0.1f, 4 * L)); r.lp.pressRec(1); r.silence(5000);
    CHECK(r.lp.trackLength(1) == 4 * L);
    std::vector<uint8_t> b(256);
    CHECK(r.lp.waveBars(1, 0, b.data(), 256, L / 64.0) == 256);
    CHECK(allIn(b, 20, 30));
}

static void clearZeroesBars() {
    Rig r; recordBase(r, L, 0.5f); r.silence(L);
    r.lp.clearTrack(0); r.silence(4096);
    recordBase(r, L, 0.1f);
    CHECK(allIn(bars(r, 0), 0, 30));
}

static void dirtyTrackRescansWhileStopped() {
    Rig a; recordBase(a, L, 0.5f);
    Rig b; importInto(a, b);
    CHECK(b.lp.transport() == ouro::Transport::Stopped);
    CHECK(!allIn(bars(b, 0), 1, 255));                // nothing scanned yet
    for (uint32_t i = 0; i < L / ouro::kWaveScanPerBlock + 2; ++i) b.silence(128);
    CHECK(allIn(bars(b, 0), 120, 135));
}

static void importSine(Rig& r, uint32_t n) {   // as tests/test_trim.cpp does
    r.lp.importBegin(); const auto a = sine(220, 0.1f, n);
    for (uint32_t i = 0; i < n; i += 4096) r.lp.importTrack(r.lp.part(), 0, i, a.data() + i, std::min(4096u, n - i));
    r.lp.importFileEnd(n);
}
static void importedFileHasBars() {
    Rig r; importSine(r, 30000);
    for (uint32_t i = 0; i < 30000 / ouro::kWaveScanPerBlock + 2; ++i) r.silence(128);
    CHECK(r.lp.trackLength(0) == 30000 && allIn(bars(r, 0), 20, 30));
}

static void partSwitchKeepsBarsPerPart() {
    Rig r; recordBase(r, L, 0.5f);
    r.lp.setPart(1); r.silence(L + 2000);             // an empty part starts as a copy of the one left
    CHECK(r.lp.part() == 1 && allIn(bars(r, 0), 120, 135));
    r.lp.clearTrack(0); r.silence(4096);
    recordBaseOn(r, 0, 0.1f, 220.0); r.silence(L);
    CHECK(allIn(bars(r, 0), 20, 30));
    r.lp.setPart(0); r.silence(L + 2000);
    CHECK(r.lp.part() == 0 && allIn(bars(r, 0), 120, 135));
    r.lp.setPart(1); r.silence(L + 2000);
    CHECK(r.lp.part() == 1 && allIn(bars(r, 0), 20, 30));
}

static void hasAudioAcrossParts() {
    Rig r; recordBase(r, L, 0.5f);
    CHECK(r.lp.hasAudio(0, 0) && !r.lp.hasAudio(1, 0) && !r.lp.hasAudio(0, 1));
    r.lp.setPart(1); r.silence(L + 2000);             // filled from A
    CHECK(r.lp.hasAudio(1, 0) && r.lp.hasAudio(0, 0) && !r.lp.hasAudio(2, 0));
    r.lp.clearTrack(0); r.silence(4096);
    CHECK(!r.lp.hasAudio(1, 0) && r.lp.hasAudio(0, 0));
    recordBaseOn(r, 1, 0.1f);
    CHECK(r.lp.hasAudio(1, 1) && !r.lp.hasAudio(0, 1));
}

// A host block as long as the loop: every block ends where it began, and the bins still follow an undo.
static void blockAsLongAsTheLoopFollowsUndo() {
    const uint32_t n = 9600;
    Rig r(48000.0, n);
    recordBase(r, n, 0.2f);
    r.lp.pressRec(0); r.feed(sine(220, 0.6f, n)); r.lp.pressRec(0); r.silence(3 * n);
    std::vector<uint8_t> b(64);
    CHECK(r.lp.waveBars(0, 0, b.data(), 64, n / 64.0) == 64 && allIn(b, 150, 255));
    r.lp.undo(0); r.silence(4 * n);
    r.lp.waveBars(0, 0, b.data(), 64, n / 64.0);
    CHECK(allIn(b, 0, 60));
}

// A recording onto the loop back-dates into the buffer's aside (its end): a clear still zeroes only about its length.
static void asideWritesKeepTheClearSmall() {
    Rig r; recordBase(r, L, 0.5f); toPos(r, 0);
    r.lp.setAdvanceMs(10.0f);
    r.lp.pressRec(1); r.feed(sine(220, 0.3f, L)); r.lp.pressRec(1); r.silence(L);
    CHECK(r.lp.trackLength(1) == L);
    CHECK(r.lp.waveUsed(1) <= L / ouro::kWaveChunk + 2);
}

int main() {
    playedLoopHasBars(); emptyTrackHasNone(); recordingDrawsBehindTheWriter(); overdubRaisesBarsAtOnce();
    undoLowersTheBars(); offTrackStillFollowsUndo(); stereoTrackHasTwoSides(); longTrackSpansItsLoops();
    clearZeroesBars(); dirtyTrackRescansWhileStopped(); importedFileHasBars(); partSwitchKeepsBarsPerPart();
    hasAudioAcrossParts(); blockAsLongAsTheLoopFollowsUndo(); asideWritesKeepTheClearSmall();
    REPORT();
}

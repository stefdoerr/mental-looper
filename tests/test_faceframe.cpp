// The MOD face's waveform frame (hmi/FaceFrame.hpp): the current part's tracks as one Int vector.
#include "looper_rig.hpp"
#include "hmi/FaceFrame.hpp"
#include "hmi/FaceView.hpp"

using namespace ouro;
static const uint32_t L = 24000;
static void toPos(Rig& r, uint32_t p, uint32_t len = L) { r.silence((len + p - r.lp.position()) % len); }

struct Frame { std::vector<int32_t> v; uint32_t n; };
static Frame frame(Rig& r) { Frame f{std::vector<int32_t>(kFaceFrameCap), 0}; f.n = faceFrame(r.lp, f.v.data()); return f; }
static uint32_t block(const Frame& f, int t) {      // track t's block offset
    uint32_t o = 4;
    for (int u = 0; u < t; ++u) o += 6 + uint32_t(f.v[o + 5]) * (f.v[o + 1] ? 2 : 1);
    return o;
}
static bool barsIn(const Frame& f, uint32_t from, uint32_t n, int lo, int hi) {
    for (uint32_t k = 0; k < n; ++k) if (f.v[from + k] < lo || f.v[from + k] > hi) return false;
    return true;
}

static void emptyLooperFrame() {
    Rig r; const Frame f = frame(r);
    CHECK(f.n == 4 + 4 * 6 + 1 && f.v[0] == 1 && f.v[1] == 0 && f.v[2] == 0 && f.v[3] == 0);
    for (uint32_t i = 4; i < f.n; ++i) CHECK(f.v[i] == 0);
}

static void oneLoopTrack() {
    Rig r; recordBase(r, L, 0.5f); r.silence(L);
    const Frame f = frame(r);
    CHECK(f.v[2] == 1 && f.v[3] == 500);
    const uint32_t o = block(f, 0);
    CHECK(f.v[o] == 2 && f.v[o + 1] == 0 && f.v[o + 2] == 1 && f.v[o + 3] == 1 && f.v[o + 4] == 64 && f.v[o + 5] == 64);
    CHECK(barsIn(f, o + 6, 64, 120, 135));
    CHECK(f.n == 4 + 4 * 6 + 64 + 1);
}

static void fourLoopTrack() {
    Rig r; recordBase(r, L, 0.1f); toPos(r, 0);
    r.lp.pressRec(1); r.feed(sine(220, 0.1f, 4 * L)); r.lp.pressRec(1); r.silence(5000);
    const Frame f = frame(r); const uint32_t o = block(f, 1);
    CHECK(f.v[o + 3] == 4 && f.v[o + 4] == 64 && f.v[o + 5] == 256 && barsIn(f, o + 6, 256, 20, 30));
}

static void longTrackCapsBars() {                     // 100 ms loops, a track of 40
    const uint32_t l = 4800;
    Rig r; recordBase(r, l, 0.1f); toPos(r, 0, l);
    r.lp.pressRec(1); r.feed(sine(220, 0.1f, 40 * l)); r.lp.pressRec(1); r.silence(500);
    CHECK(r.lp.trackLength(1) == 40 * l);
    const Frame f = frame(r); const uint32_t o = block(f, 1);
    CHECK(f.v[o + 3] == 40 && f.v[o + 4] == 12 && f.v[o + 5] == 480 && f.n <= kFaceFrameCap);
}

static void veryLongTrackSendsLoopsPerBar() {        // 600 loops of 100 ms: two loops a bar, 300 bars
    const uint32_t l = 4800;
    Rig r; recordBase(r, l, 0.1f); toPos(r, 0, l);
    r.lp.pressRec(1); r.feed(sine(220, 0.1f, 600 * l)); r.lp.pressRec(1); r.silence(500);
    CHECK(r.lp.trackLength(1) == 600 * l);
    const Frame f = frame(r); const uint32_t o = block(f, 1);
    CHECK(f.v[o + 3] == 600 && f.v[o + 4] == -2 && f.v[o + 5] == 300 && barsIn(f, o + 6, 300, 20, 30));
}

static void recordingOntoTheLoop() {
    Rig r; recordBase(r, L, 0.1f); toPos(r, 0);
    r.lp.pressRec(1); r.feed(sine(220, 0.2f, L + L / 2));
    const Frame f = frame(r); const uint32_t o = block(f, 1);
    CHECK(f.v[o] == 1 && f.v[o + 3] == 2 && f.v[o + 4] == 64 && f.v[o + 5] == 96 && barsIn(f, o + 6, 95, 45, 60));
}

static void firstTake() {
    Rig r; r.lp.pressRec(0); r.feed(sine(220, 0.1f, 72000));   // 1.5 s
    const Frame f = frame(r); const uint32_t o = block(f, 0);
    CHECK(f.v[3] == 0 && f.v[2] == 1);
    CHECK(f.v[o] == 1 && f.v[o + 3] == 0 && f.v[o + 4] == 0 && f.v[o + 5] == 15 && barsIn(f, o + 6, 15, 20, 30));
}

static void stereoTrackSendsTwoRows() {
    Rig r; r.lp.pressRec(0); r.feed2(sine(220, 0.5f, L), sine(220, 0.1f, L)); r.lp.pressRec(0); r.silence(L);
    const Frame f = frame(r); const uint32_t o = block(f, 0);
    CHECK(f.v[o + 1] == 1 && f.v[o + 5] == 64);
    CHECK(barsIn(f, o + 6, 64, 120, 135) && barsIn(f, o + 6 + 64, 64, 20, 30));
    CHECK(f.n == 4 + 4 * 6 + 128 + 1);
}

static void maskCoversOtherParts() {
    Rig r; recordBase(r, L, 0.1f);
    r.lp.setPart(1); r.silence(L + 2000);            // B starts as a copy of A
    recordBaseOn(r, 1); r.silence(1000);
    r.lp.setPart(0); r.silence(L + 2000);
    const Frame f = frame(r);
    CHECK(f.v[1] == 0 && f.v[2] == (1 | 1 << 4 | 1 << 5));
}

static void stoppingIsItsOwnState() {
    Rig r; recordBase(r, L, 0.1f); r.silence(1000);
    CHECK(faceView(r.lp, 0).looper == kFacePlaying);
    r.lp.stop(StopMode::EndOfLoop); r.silence(128);
    CHECK(r.lp.transport() == Transport::Stopping && faceView(r.lp, 0).looper == kFaceStopping);
    r.silence(L + 2000);
    CHECK(r.lp.transport() == Transport::Stopped && faceView(r.lp, 0).looper == kFaceStopped);
}

// The frame ends with the song's pass (Looper::songPass): the face fills the playing step's repeat bars from it.
static void songPassEndsTheFrame() {
    Rig r; recordBase(r, L, 0.5f); r.lp.setStep(0, 0, 3); r.lp.setSong(true);
    r.silence(L + 64); CHECK(r.lp.songStep() == 0 && r.lp.songPass() == 0);
    CHECK(frame(r).v[frame(r).n - 1] == 0);
    r.silence(L); CHECK(r.lp.songPass() == 1);
    const Frame f = frame(r);
    CHECK(f.n == block(f, 3) + 6 + uint32_t(f.v[block(f, 3) + 5]) + 1 && f.v[f.n - 1] == 1);
}

int main() {
    emptyLooperFrame(); oneLoopTrack(); fourLoopTrack(); longTrackCapsBars(); veryLongTrackSendsLoopsPerBar();
    recordingOntoTheLoop(); firstTake(); stereoTrackSendsTwoRows(); maskCoversOtherParts(); stoppingIsItsOwnState(); songPassEndsTheFrame();
    REPORT();
}

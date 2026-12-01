# Stereo tracks: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The looper takes a stereo input, and each take is stored in stereo only when its right side carried something
of its own.

**Architecture:** Every track keeps its left audio in `buf`, as today. A second `TrackBuf bufR` holds its right side
whenever `right` is set: during every take, and afterwards on tracks decided stereo. A track without `right` plays
`buf` on both sides, exactly as today. A take writes the right side from its first sample, by the rule "the left input
while the right has stayed silent, the right input from the first sample it rises above the floor". At that first
sample, the right side's copy of the left is taken back out. When the take's last write is done (its tail, or its
punch-out fade), two flags decide the outcome: right silent the whole take, or right the same as the left the whole
take. Either one means mono, and the right side goes back to the pool. Overdubs keep a second delta per layer (`dR`)
for undo. Ops apply each side's delta to its buffer.

Tasks:
1. Stereo input, history and dry.
2. Stereo tracks exist and play: through import, the path pieces use.
3. Recordings (first loop, onto the loop) record and decide.
4. Overdubs, undo and redo.
5. The trim's raw take and file import.
6. Pieces and files on disk.
7. The Dwarf screen's mark.
8. Docs and the final checks.

**Tech Stack:** C++14 (gnu++14), DPF/LV2, header-only engine. Tests are plain `main()` programs under ASan
(`make test` builds and runs every `tests/test_*.cpp`), plus `make test-lv2`, `make test-modgui` and `make manual`.

**Spec:** `docs/superpowers/specs/2026-12-01-stereo-tracks-design.md` (approved). Read it before your task. Read the
comments around the code you change: this engine documents every rule in place.

## Global Constraints

- **The silence floor** is `kSilenceFloor` (5e-4, about −66 dB).
  - Right silent: `|xr| <= kSilenceFloor` on every sample of the take.
  - Right same: `|xr - x| <= kSilenceFloor` on every sample of the take.
  - A take is mono if either holds for the whole take.
  - The flags are tested on the values written (input × envelope), so faded samples count too.
- **"The take" is everything written into the track from its start:**
  - included: its back-dated start from the history ring, its tail (`tailEnd`) and its punch-out fade (`fade`);
  - excluded: the trim's margins (pre-roll before the back-date, post-roll after the close).
- **A take starting on the track while the previous one is still undecided joins it.** The two are decided together
  (Rec→Dub does this every time).
- **A track's right side** is the left input while the take's right has been silent, and the right input from then on.
  The track plays `bufR` on the right whenever `right` is set.
- **Mix:** a stereo track's left buffer goes through `pl`, its right buffer through `pr`, so pan acts as balance on
  the existing constant-power gains. Centred, each side is at `kCentre` (−3 dB).
- **Dry:** left = `in1`. Right = `in1` until the right input has first exceeded the floor; after that it crossfades to
  `in2` over `kRampMs` and stays there until `init()` runs again.
- **Auto-record** fires when `max(|x|, |xr|) >= thr_`.
- **Inputs:** `audio_in_1` (left) and `audio_in_2` (right), both in `kPortGroupStereo`. `lv2_audio_in_1` keeps its
  symbol. `DISTRHO_PLUGIN_NUM_INPUTS 2`.
- **An unwired second input** is zeros. The plugin then behaves exactly as today.
- **Real-time safety:** no allocation, lock or I/O in `process()`, and no walk over a whole take in one block. Freeing
  a buffer's blocks (`TrackBuf::clear`) and walking one delta's block list are allowed: they are table walks of at most
  a few thousand entries.
- **Toolchains:** GCC 4.9 builds for the Duo and Duo X. A struct that is brace-initialised with values gets a
  constructor, not default member initialisers (see `Ramp`).
- **Commits** end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Do not push.

## Review Focus

1. **Both inputs aliased with the outputs.** A host gives `process()` the same buffer for `inL` and `outL`, and for
   `inR` and `outR` (LV2 in-place). The output must equal the run with separate buffers. Test in Task 1:
   `stereoInPlaceMatches`.
2. **The pool runs full during a stereo take.** The take closes as today, the engine stays consistent, and
   `isStereo` matches the audio. Test in Task 4: `fullPoolDuringAStereoOverdubCloses`.
3. **A part switch at the pass end closes a stereo overdub that is still running.** The decision still happens, and
   the part copied on entry is stereo too. Test in Task 4: `switchClosingAStereoOverdubKeepsStereo`.
4. **A piece whose stereo tracks don't fit the pool when counted twice.** The load refuses as too big; it must not run
   the pool full halfway through. Test in Task 6: `stereoPieceBudgetsBothSides`.
5. **A back-dated press, or the history-fed start of an auto-record arm.** Right-side sound in the back-dated samples
   is kept. Test in Task 3: `backDatedStartKeepsTheRight`.

---

### Task 1: Stereo input, history and dry

**Files:**
- Modify: `plugins/MentalLooper/dsp/Looper.hpp`: `process()` (lines 159–264), `init()` (the `hist_` calloc, line 109),
  `release()`, the members near `hist_` (line 1944) and `dry_` (line 1977)
- Modify: `plugins/MentalLooper/DistrhoPluginInfo.h:51`, and `plugins/MentalLooper/MentalLooperPlugin.hpp`:
  `initAudioPort` (line 258), the lent path (lines 480–486), `run()`'s `process` call (line 922), and the header
  comment at line 3
- Modify: `tests/looper_rig.hpp`, `tests/test_record.cpp`, `tests/test_tracks.cpp`, `tests/test_pan.cpp`,
  `tests/test_audiofile.cpp` (each direct `lp.process` call), `tests/test_plugin.cpp` (the harness's `inputs`, and
  line 172), `tests/lv2/test_lv2_hooks.cpp` (lines 95, 294, 350–353, 381), `tests/bench/bench.cpp`
- Create: `tests/test_stereo.cpp`

**Interfaces:**
- Produces: `void Looper::process(const float* inL, const float* inR, float* outL, float* outR, uint32_t n)`. It
  replaces the 4-argument `process`, with no overload kept. Either input may alias either output: read `x = inL[i]`
  and `xr = inR[i]` before any write.
- Produces: `bool Looper::rightInputSeen() const`, true once `|xr| > kSilenceFloor` on any sample since `init()`.
- Produces the private `float* histR_`: the right input's history ring, `ringLen_` long, written with `xr` beside
  `hist_`. Tasks 3 and 5 read it.
- Produces in `Rig`:
  - `void processBlock2(const float* inL, const float* inR, uint32_t n)`. `processBlock(in, n)` becomes
    `processBlock2(in, zeros, n)`, so every existing test sees an unwired second input.
  - `void feed2(const std::vector<float>& l, const std::vector<float>& r)`: block-sized, same length.
  - `SyncRig` gains `feedSync2(l, r)` the same way.

- [ ] **Step 1: Write the failing tests** in `tests/test_stereo.cpp`. Include `looper_rig.hpp`; `main` calls each and
  ends with `REPORT()`.

```cpp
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
```

- [ ] **Step 2: Run** `make test`. Expected: the build fails (`process` takes 5 arguments; `feed2` and
  `rightInputSeen` are unknown).

- [ ] **Step 3: Implement.**
  - **Engine.**
    - The disabled path uses the same dry rule as the enabled one.
    - The dry right input is `(1 - g) * x + g * xr`, with `g` a `Ramp` (`dryR_`) that `next(seen ? 1 : 0, ramp_)`
      moves.
    - Then `yR = dry * that`. `yL` stays `dry * x`.
    - `init()` allocates `histR_` and resets the seen flag.
  - **Plugin.**
    - `NUM_INPUTS 2`.
    - Both inputs get `kPortGroupStereo` and keep DPF's default names and symbols.
    - `run()` passes `inputs[0], inputs[1]`.
    - The lent path writes `kCentre * fDryGain * inputs[0][i]` left, and right the same from
      `fEngine.rightInputSeen() ? inputs[1][i] : inputs[0][i]`. Read both inputs before writing the outputs.
  - **Tests.**
    - Direct `process` calls pass a zero right input.
    - `test_plugin.cpp`'s harness passes `{in, zeros}`, and line 172 expects `NUM_INPUTS == 2`.
    - The LV2 test: every parameter index moves up by one (`5 + k` becomes `6 + k`, the loop at line 95 starts at 6),
      `rec == 6` and `idx == 6`. Update the comment to say two audio inputs.
  - **Bench:** a zero right input.

- [ ] **Step 4: Run** `make test && make test-lv2 && make test-modgui`. Expected: `==> all tests passed`; the LV2 and
  modgui tests pass (the face template loops over the inputs, so the second jack appears by itself).

- [ ] **Step 5: Commit**: `git commit -m "engine, plugin: stereo input; dry goes stereo once the right input sounds"`

---

### Task 2: Stereo tracks exist and play (through import)

**Files:**
- Modify: `plugins/MentalLooper/dsp/Looper.hpp`: `Track`, `init()`, `play()`, `commit()`, `finishOut()`,
  `crossfade()`, `preview()`, `drop()`/`wipe()`, `copy()`, `takeSnapshot()`, `readSnapshot()`, `importTrack()`, and a
  new `isStereo()` next to `isOn()` (line 604)
- Modify: `plugins/MentalLooper/dsp/Piece.hpp` (`PieceTrack`, `blocksFor`)
- Modify: `tests/test_stereo.cpp`

**Interfaces:**
- Consumes: the 5-argument `process`, `Rig::feed2` (Task 1).
- Produces in `Track`:
  - `TrackBuf bufR;`, `init()`ed to `rawCap_` beside `buf` for `parts_` and `snap_`.
  - `bool right = false;`: `bufR` is the track's right side.
- Produces: `bool Looper::isStereo(int t) const`: valid, not Empty, `right`, and not deciding. (`deciding` arrives in
  Task 3; until then, leave it out.)
- Produces: `readSnapshot(int p, int t, uint32_t from, float* dst, uint32_t n, int side = 0) const`.
  - side 1 reads `bufR` (and, from Task 4, the ops' right deltas).
  - side 1 on a mono track reads the left.
- Produces: `bool importTrack(int p, int t, uint32_t from, const float* src, uint32_t n, int side = 0)`. side 1
  writes `bufR` and sets `right`.
- Produces: `PieceTrack` gains `bool stereo` as a 5th constructor argument (default false).
  - `takeSnapshot` fills it from `right`.
  - `blocksFor` counts a stereo track's blocks twice.

- [ ] **Step 1: Write the failing tests.** Add a helper that builds a one-track piece:
  `importBegin`, `importTrack` (side 0, and side 1 if stereo), then `importEnd` with `m.rate = 48000`,
  `m.loop = len`, and `m.track[0][0] = {len, 0.0f, true, 0.0f, stereo}`.

```cpp
static void importPiece(Rig& r, const std::vector<float>& l, const std::vector<float>* rr) { /* as above */ }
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
    r.lp.dropSnapshot();
}
```

- [ ] **Step 2: Run** `make test`. Expected: the build fails (`isStereo`, the `side` arguments and
  `PieceTrack::stereo` are unknown).

- [ ] **Step 3: Implement.**
  - **`play(Track&, float& vr)`** returns the left as today and sets `vr`:
    - a mono track: `vr = v`;
    - with `right`: `g * (bufR.get(pos) + adjR)`.
    - Keep the `right` test one branch per track per sample: the bench in Task 8 checks it.
  - **`commit(tr, float& adjR)`** returns the right hold-back too (0 until Task 4 adds right deltas).
    - Fold ops (`op.fold`) apply to `bufR` as to `buf` when `right`: `bufR[pos] += bufR[pos + len]`.
    - The fold end in `endOp` zeroes `bufR` from `len` as it does `buf`.
  - **`finishOut`, `crossfade` and `preview`** read each side the same way.
  - **`process()`** adds `vr * pr` to `wetR`.
  - **`wipe()`** also clears `bufR` and resets `right`; `drop()` also resets `bufR`'s origin.
  - **`copy()`** shares `bufR` when `s.right` and copies `right`.
  - **`importEnd`** leaves `right` as `importTrack` set it.

- [ ] **Step 4: Run** `make test`. Expected: `==> all tests passed`.

- [ ] **Step 5: Commit**: `git commit -m "engine: tracks with a right side play it; pan acts as balance on them"`

---

### Task 3: Recordings record both sides and decide

Covers the first recording (`startFirst` … `closeFirst`, tail) and the recording onto the loop (`startDub(base)` …
`closeOntoLoop`, punch-out fade). These takes have no delta: none of them is heard before the close.

**Files:**
- Modify: `plugins/MentalLooper/dsp/Looper.hpp`: `Track`; new private helpers; `process()` (the first-recording write,
  around line 227); `startFirst`; `startDub`; `write`; `writeOut`; `closeFirst`; `closeOntoLoop`; `endDub`; `undo`'s
  abort; `clearTrack`
- Modify: `tests/test_stereo.cpp`

**Interfaces:**
- Consumes: `histR_` (Task 1). `Track::bufR`, `right`, `play(tr, vr)`, `isStereo` (Task 2).
- Produces in `Track`:
  - `bool deciding = false, sil = true, same = true;`: a take's writes are not yet decided, and its two flags.
  - `bool wasMono = false;`: `right` was off when the deciding group began.
- Produces these private helpers. The interface is fixed; the bodies are yours.
  - `void beginTake(Track& tr, bool delta)`, called at every take's start:
    - if `deciding` is already set, the take joins the group (from Task 4 this also sets `monoLayer = -1`);
    - else it sets `deciding`, both flags true and `wasMono = !right`;
    - if `!right`, it sets `right` with `bufR` cleared (`delta` false) or shared from `buf` (`delta` true).
  - `float seeIn(Track& tr, Writer* wr, float v, float vr)`: updates the flags and returns the right value to write
    (`sil ? v : vr`, after the update). When `sil` first goes false:
    - with no delta (`wr == nullptr` or `wr->layer < 0`) while the track is still `Recording`, so nothing of the take
      has been heard: `bufR.clear()`. If `tr` is the trim track (`trim_.track` in the current part), `rawBufR_` too,
      once Task 5 adds it.
    - with no delta after the close (a first loop's tail, a recording's punch-out fade, both already playing): keep the
      copy, since clearing a buffer that is playing would click. Mark it with a `ponytail:` comment: the earlier copy
      stays on the right; take it back with an op if that is ever heard.
    - with a delta: Task 4.
  - `void maybeSettle(Track& tr)`: when `deciding && !writing(tr) && !tr.tailEnd && !tr.fade.left`, decides. Mono
    (`sil || same`) and `wasMono`: `bufR.clear()`, `right = false`. Otherwise `right` stays. Either way `deciding`
    clears.
  - `float* sample(Track& tr, TrackBuf& b, uint32_t i)`: today's `sample` on either buffer, with `makeRoom` retrying
    on `b`. The two-argument `sample(tr, i)` stays as the left one.
- **Every write of input into a track** goes through `seeIn` and writes the right side when `right`:
  - `process()`'s first-recording write (into `bufR` at `rec_`);
  - `startFirst`'s back-date from `hist_`/`histR_`;
  - `startDub`'s back-date (through `write`);
  - `writeIn` and the punch-out fade (through `write`);
  - `writeOut`'s tail.
  - `write(tr, wr, v)` becomes `write(tr, wr, v, vr)`. A refused right write sets `wr.full` like a refused left one.
  - The callers pass `x * e` and `xr * e`.
- **Every buffer-internal operation repeats on `bufR` when `right`:**
  - `closeFirst`: the tail fold, the rounded-up fade-out, the lead-in placed before the top, `zeroFrom(L)`;
  - `closeOntoLoop`: the lead-in, `zeroFrom(len)`, the fold op;
  - the undo abort and `clearTrack`'s clear of a recording;
  - `wipe`/`drop` (done in Task 2).
- **`maybeSettle` is called** at the end of `endDub` (every return path), at the end of `closeFirst` (including its
  drop path), and in `writeOut` when the tail or fade ends. The abort paths clear `bufR`, `right` and `deciding`.

- [ ] **Step 1: Write the failing tests.** Every test uses `setTailMs(0)` unless it says otherwise.
  `monoBlocks(l)` is a helper: a fresh `Rig` with `setTailMs(0)` records `l` with `feed` (press, `l`, press,
  `silence(2000)`) and returns its `blocksUsed()`.

```cpp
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
```

- [ ] **Step 2: Run** `make test`. Expected: the new tests fail (the first recording writes no right side, so
  `isStereo` stays false).

- [ ] **Step 3: Implement** as in Interfaces. `isStereo` now also requires `!deciding`. `startDub(base)` calls
  `wipe` first, as today, then `beginTake(tr, false)`. An overdub `startDub` calls `beginTake(tr, true)`; Task 4 makes
  its right side write deltas.

- [ ] **Step 4: Run** `make test`. Expected: `==> all tests passed`, the existing suites included: a mono session's
  output is unchanged.

- [ ] **Step 5: Commit**: `git commit -m "engine: recordings take both sides and stay stereo only when the right had its own sound"`

---

### Task 4: Overdubs, undo and redo in stereo

**Files:**
- Modify: `plugins/MentalLooper/dsp/BlockPool.hpp` (`Kind`), `plugins/MentalLooper/dsp/Delta.hpp`
- Modify: `plugins/MentalLooper/dsp/Looper.hpp`: `Layer`, `Op`, `Writer`, `Track`, `seeIn`, `maybeSettle`, `write`,
  `store`, `endDub`, `commit`, `readSnapshot`, `addOp`, `endOp`, `jump`, `copy`, `dropLayer`, `evict`, `wipe`,
  `undo`/`redo`/`peel`
- Modify: `tests/test_stereo.cpp`

**Interfaces:**
- Produces: `BlockPool::Kind::Pending`. It is an undo block a running take's right side holds; it does not count
  toward the undo budget. A refusal sets `full()` like Audio.
- Produces: `bool Delta::append(BlockPool& p, float v, BlockPool::Kind k = BlockPool::Kind::Undo)` and
  `void Delta::retag(BlockPool& p, BlockPool::Kind k)`, which walks the block list with `setKind`.
- Produces:
  - `Layer` gains `Delta dR; bool madeR = false;`. `madeR` means this overdub turned a mono track stereo.
  - `Writer` gains `uint32_t nR = 0; DeltaCursor cR;`: samples stored in the right delta since it began.
  - `Op` gains `Delta dR; DeltaCursor cR;`.
  - `Track` gains `int32_t monoLayer = -1;`: the layer of the single overdub that began the group on a mono track.
    It becomes -1 for a recording, a stereo track, or a group another take joined.
- **Rules:**
  - The right delta begins with the layer (`dR.begin(dub.w)`). While deciding, it stores `Kind::Pending` blocks.
    `store` gains a right twin, appended on its first pass (`nR < len`) and accumulated after, with the same
    `dropRaw()`/`evict()` retry and the same `lost` handling.
  - `seeIn`, when `sil` first goes false with a delta:
    - hand the layer's current `dR` to a new owning op: `sign -1`, `ramp`, `at = tr.pos`, `len = tr.len`, `d` empty;
    - then `dR.begin(wr->w)` and `nR = 0`, `cR = {}`.
    - No free op slot (`nOps == kOpSlots`): keep the copy (a known limit; mark it with a `ponytail:` comment).
  - `commit` applies `op.d` to `buf` and `op.dR` to `bufR`, each from its own `start()` and `length()`. The right side
    only when `right`. The right hold-back goes to `adjR`.
  - `readSnapshot` side 1 reads `bufR` plus the ops' `dR`.
  - Ownership: everything that retains, releases, tests `shares()` or hands over an op's or a layer's `d` does the
    same for `dR`: `copy`, `endOp`, `dropLayer`, `evict`, `wipe`, `jump` (`A.cR = {}`).
  - `maybeSettle` for a group:
    - **Mono and `wasMono`:** release `dR` of each layer with `seq >= ` the group's first seq (keep that seq in
      `Track` as `groupSeq`), then clear `bufR` and `right`.
    - **Otherwise:** `retag` those layers' `dR` to `Kind::Undo`, and if `wasMono && monoLayer >= 0`, set
      `layers[monoLayer].madeR`.
    - `evict()`'s index fix-up covers `monoLayer`.
  - `endDub(cancel)` and the silent-layer path subtract `dR` from `bufR` the way they subtract `d`.
  - `copy()` carries the pending decision: `deciding`, `sil`, `same`, `wasMono` and `groupSeq`, with `monoLayer = -1`.
    A copy made during a punch-out fade then decides on its own when its echo fade ends, the same way.
  - **Undo of a `madeR` layer:** when its op ends (`endOp`, `sign < 0`, `op.layer >= tr.undoTop`, so it is still
    undone), clear `bufR` and `right`.
  - **Redo of a `madeR` layer on a track without `right`:** `bufR.shareFrom(buf)` and set `right` before adding the op.

- [ ] **Step 1: Write the failing tests.** Overdubs at 48 kHz on a 24000-sample loop. Compare away from the
  punch-in/out fades: skip 1000 samples at each end of a dub.

```cpp
static void monoOverdubOnAMonoTrackStaysMono() {     // blocksUsed() counts the loops and undo, as a mono rig does
    Rig r, m; r.lp.setTailMs(0); m.lp.setTailMs(0); recordBase(r, 24000, 0.1f); recordBase(m, 24000, 0.1f);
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
}
// Pass 2 of a dub is captured while still overdubbing (captureLR feeds zeros, so the dub adds nothing): it plays
// what pass 1 wrote. A dub pressed at position p writes input sample k at position (p + k) % L (Offset 0, latency 0).
static void monoOverdubOnAStereoTrackIsHeardOnBothSidesFromItsSecondPass() {
    Rig r; const auto l = sine(220, 0.1f, 24000), rr = sine(330, 0.1f, 24000), d = sine(550, 0.05f, 24000);
    importPiece(r, l, &rr); r.lp.restart(); r.silence(1000);                // position 1000
    r.lp.pressRec(0); r.feed2(d, std::vector<float>(24000, 0.0f));           // pass 1
    const auto two = r.captureLR(24000);                                     // pass 2, index k = dub sample k
    for (uint32_t k = 1000; k < 23000; k += 7)
        CHECK(std::fabs(two.second[k] - ouro::kCentre * (rr[(1000 + k) % 24000] + d[k])) < 1e-4f);
    r.lp.pressRec(0); r.silence(2000); CHECK(r.lp.isStereo(0));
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
    Rig r; r.lp.setTailMs(0); const auto b = recordBase(r, 24000, 0.1f);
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
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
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
```

- [ ] **Step 2: Run** `make test`. Expected: the build fails (`Kind::Pending`, `Delta::retag`), then the new tests fail.

- [ ] **Step 3: Implement** as in Interfaces.

- [ ] **Step 4: Run** `make test`. Expected: `==> all tests passed`. `test_overdub`, `test_layercount`, `test_memory`
  and `test_budget` must pass unchanged: a mono session keeps today's undo depth.

- [ ] **Step 5: Commit**: `git commit -m "engine: overdubs keep a right delta; undo of the overdub that made a track stereo makes it mono"`

---

### Task 5: The trim's raw take, and file import, in stereo

**Files:**
- Modify: `plugins/MentalLooper/dsp/Looper.hpp`: `init()`, `rawPut`, `postRoll`, `startFirst`, `rawSrc`, `applyTrim`,
  `writeSeam`, `restoreSeam`, `preview`, `lockTrim`, `dropRaw`, `endRaw`, `peak`, `importTrack`, `importFileEnd`,
  `maybeSettle`, `seeIn`
- Modify: `tests/test_stereo.cpp`

**Interfaces:**
- Produces:
  - `TrackBuf rawBufR_` (init `rawCap_`), `TrackBuf& rawSrcR()` (the side buffer, or the track's `bufR` once
    swapped), and a second seam store `seamR_` (`seamCap_`).
  - `rawPut(float x, float xr)` writes the left as today. While the trim track has `right`, it writes the right with
    the take's rule (`sil ? x : xr`).
  - `seeIn`'s no-delta clear covers `rawBufR_`.
  - The pre-roll comes from `hist_`/`histR_`; it is written before the take's flags exist (`sil` is true), so it gets
    the left copy.
- Produces: `importFileEnd(uint32_t len, bool stereo = false)`. Not stereo: `bufR` is cleared and `right` reset.
- **Rules:**
  - `maybeSettle` dropping the first loop's right side also clears `rawBufR_` (not yet swapped).
  - `applyTrim` swaps `rawBufR_` into `bufR` beside `buf` when `right`.
  - `writeSeam`/`restoreSeam`/`lockTrim` do on `bufR` what they do on `buf`, with `seamR_`.
  - `preview` reads `bufR` for the right side.
  - `peak()` takes `max(|x|, |xr|)`.
  - `trimRaw` stays left-only.

- [ ] **Step 1: Write the failing tests.**

```cpp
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
}
static void rightOnlyBurstShowsInTheWaveform() {
    Rig r; r.lp.setTailMs(0); std::vector<float> l(24000, 0.0f), rr(24000, 0.0f); for (int k = 12000; k < 12100; ++k) rr[k] = 0.5f;
    l[100] = 0.01f;                                      // something on the left, so the loop is not silent
    r.lp.pressRec(0); r.feed2(l, rr); r.lp.pressRec(0);
    uint8_t cols[64]; r.lp.trimPeaks(cols, 64); CHECK(*std::max_element(cols, cols + 64) >= 127);
}
```

- [ ] **Step 2: Run** `make test`. Expected: the build fails (`importFileEnd`'s second argument), then
  `stereoFirstLoopTrimsBothSides` fails (the trim swaps in a mono raw take).

- [ ] **Step 3: Implement** as in Interfaces.

- [ ] **Step 4: Run** `make test`. Expected: `==> all tests passed`, `test_trim` unchanged.

- [ ] **Step 5: Commit**: `git commit -m "engine: the trim's raw take and imported files keep their right side"`

---

### Task 6: Pieces and files on disk

**Files:**
- Modify: `plugins/MentalLooper/pieces/PieceFile.hpp` (`WavWriter`, `WavReader`, the header comment)
- Modify: `plugins/MentalLooper/pieces/AudioFile.hpp` (`WavDecoder`, the header comment)
- Modify: `plugins/MentalLooper/pieces/PieceWorker.hpp` (`writeSlot`, `load`, `loadFile`, a second `float` chunk
  buffer `bufR_[kChunk]`)
- Modify: `tests/test_piecefile.cpp`, `tests/test_worker.cpp`, `tests/test_audiofile.cpp`

**Interfaces:**
- Consumes: `readSnapshot(..., side)`, `importTrack(..., side)`, `importFileEnd(len, stereo)`, `PieceTrack::stereo`,
  `blocksFor` (Tasks 2 and 5).
- Produces:
  - `bool WavWriter::open(const std::string& path, uint32_t rate, uint16_t channels = 1)`, and
    `Err WavWriter::write(const float* interleaved, uint32_t frames)`. The header has channels, block align
    `4 * channels` and byte rate.
  - `uint16_t WavReader::channels() const`. `open` accepts 1 or 2 channels (still IEEE float 32-bit); `frames()`
    counts frames; `read(float* interleaved, uint32_t frames)`.
  - `uint32_t WavDecoder::read2(float* l, float* r, uint32_t n)`: 1 channel gives `r = l`, 2 channels separate, more
    channels give both the average (as `read`).
- **Rules:**
  - Save writes a stereo track (`job_.track[p][t].stereo`) as 2-channel interleaved, from `readSnapshot` side 0 and 1.
  - Load sets `m.track[p][t].stereo` from each WAV's `channels() == 2` before `blocksFor`. It de-interleaves into
    `buf_`/`bufR_` and imports side 0, and side 1 for stereo.
  - `piece.txt` is unchanged.
  - `loadFile` uses `read2`, one `Resampler` per side, and imports both sides. It keeps the two flags over every
    resampled frame (as `seeIn` does) and calls `importFileEnd(at, !(sil || same))`.

- [ ] **Step 1: Write the failing tests.**
  - `test_piecefile.cpp`: `stereoWavRoundTrips`. Write 2 channels × 5000 frames of distinct ramps; reopen; check
    `channels() == 2`, `frames() == 5000`, and the samples are equal. Also `monoWavStillOneChannel`.
  - `test_worker.cpp`:
    - `stereoTrackSavesAndLoads`: a stereo track imported as in Task 2. Save to a slot, load into a fresh rig, then
      `isStereo(0)`, and `readSnapshot` side 1 equals the right input exactly.
    - `stereoPieceBudgetsBothSides` (Review Focus 4): a piece with two stereo tracks of 40 blocks each, loaded into a
      rig whose pool holds 120 blocks. The result is `TooBig`, and the engine stays empty.
  - `test_audiofile.cpp`:
    - `read2SplitsTheChannels`: a 2-channel 16-bit file gives distinct `l` and `r`; a 1-channel file gives `r == l`;
      a 4-channel file gives both as the average.
    - `fileWithIdenticalChannelsLoadsMono`, through the worker: `!isStereo(0)`. A distinct-channels file:
      `isStereo(0)`.

- [ ] **Step 2: Run** `make test`. Expected: the build fails (`channels()`, `read2`, the `open` arguments).

- [ ] **Step 3: Implement** as in Interfaces.

- [ ] **Step 4: Run** `make test`. Expected: `==> all tests passed`. The existing piece tests (old mono slots) pass
  unchanged.

- [ ] **Step 5: Commit**: `git commit -m "pieces, files: stereo tracks save and load as 2-channel WAVs; stereo files load in stereo"`

---

### Task 7: The Dwarf screen marks stereo tracks

**Files:**
- Modify: `plugins/MentalLooper/hmi/LoopWidget.hpp` (`WidgetView`, `renderLoopWidget`)
- Modify: `plugins/MentalLooper/MentalLooperPlugin.hpp` (the view fill, line 1124)
- Modify: `tests/test_widget.cpp`

**Interfaces:**
- Consumes: `Looper::isStereo(int)` (Task 3).
- Produces: `bool stereo[kTracks]` in `WidgetView`, filled from `isStereo(t)`. The plugin's bitmap compare redraws
  when it changes.
- **The mark:** your call. It must:
  - show in the tall layout only (`h >= 27`);
  - stay inside the track's cell;
  - leave every pixel of a view with no stereo track exactly as today;
  - read at a glance.
  - A suggestion: a 3-pixel line under the selection frame, where nothing is drawn in the 37-row layout. Check the
    layer counts' rows first.

- [ ] **Step 1: Write the failing tests** in `test_widget.cpp`:
  - `monoViewRendersAsBefore`: render `view()` with `stereo` all false, then the same view built without touching
    `stereo` (zero-initialised). The bytes are equal.
  - `stereoMarkStaysInItsCell`: track 2 stereo, playing, in a 40×37 render. Some pixel in columns `[20, 30)` differs
    from the mono render, and none outside them.

- [ ] **Step 2: Run** `make test`. Expected: the build fails (`WidgetView::stereo`).

- [ ] **Step 3: Implement.** Then write a 40×37 render of a view with tracks 1 and 3 stereo as a PBM to the scratchpad
  (a throwaway snippet, not committed), and put its path in your report so the user can look at it.

- [ ] **Step 4: Run** `make test`. Expected: `==> all tests passed`.

- [ ] **Step 5: Commit**: `git commit -m "hmi: the loop widget marks stereo tracks"`

---

### Task 8: Docs and the final checks

**Files:**
- Modify: `README.md` ("mono in and stereo out" → stereo in and out; the stereo rule in one bullet), `docs/manual/`
  (the HTML source of the manual: inputs, the mono/stereo rule, pan as balance on stereo tracks, the screen mark,
  memory), `plugins/MentalLooper/modgui/screenshot-mental-looper.png` and the thumbnail via
  `plugins/MentalLooper/modgui/render_screenshot.py` if the jacks show in it

- [ ] **Step 1: Update the docs.** The manual's wording matches the spec's Behaviour. `make manual` keeps the PDF's
  page count (check `pdfinfo docs/manual/mental-looper-manual.pdf` before and after).

- [ ] **Step 2: Run everything:** `make test && make test-lv2 && make test-modgui && make manual`. Expected: all pass.

- [ ] **Step 3: Bench locally**, against `main`, at the commit before Task 1: build `tests/bench/bench.cpp` both ways
  and run each 3 times. Expected: the mono session within 3% of `main`.

- [ ] **Step 4: Bench on the Dwarf, with the user.**
  - Cross-build the bench as `DEVELOPERS.md` describes and run it on the unit: the mono session, and a stereo variant
    (a `-DSTEREO=1` that feeds a distinct right input: add it to `bench.cpp`).
  - Expected: mono within noise of `main`; stereo well under 100% of real time with headroom; no xruns on a
    pedalboard with 4 stereo tracks and a part crossfade.
  - Report the numbers.

- [ ] **Step 5: Commit**: `git commit -m "docs: stereo input and stereo tracks; bench with a stereo session"`

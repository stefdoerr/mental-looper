# Studio Face Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the Mental Looper's MOD face with a studio view: four live waveform lanes with playheads, a parts
bar with + NEW, a SONG arranger, fed by a new waveform message from the plugin.

**Architecture:** The engine keeps a peak byte per 256 samples per track side, updated from the samples it already
reads (play) and writes (record, overdub, tail), plus a slow rescan for tracks whose audio changed out of sight.
The plugin packs the current part into an Int vector ("face frame") and sends it as `patch:Set` on a new atom output
port (a new hook in `patches/dpf-lv2-hooks.patch`), at most 10 Hz while something changes and every 1 s regardless.
Per-track playheads are four new hidden output ports. The face (HTML/CSS/JS modgui) draws lanes on canvases.

**Tech Stack:** C++14 (GCC 4.9-safe), DPF (patched), LV2 atom/patch, mod-ui modgui (Mustache HTML, CSS, ES5-style JS),
Python + Playwright tests, plain `main()` C++ tests under ASan (`make test`).

**Spec:** `docs/superpowers/specs/2026-12-02-studio-face-design.md` and its mockup
`docs/superpowers/specs/2026-12-02-studio-face-mockup.html` (the mockup wins on look values).

## Global Constraints

- Nothing in `run()` allocates, locks or scans a whole track; the rescan does at most `kWaveScanPerBlock` = 4096
  samples per `process()` call; the frame is built into a member buffer.
- New ports go at the end of `ParamIndex` (after `kParamSnap`); existing symbols never change (pedalboards save ports
  by symbol).
- Duo/Duo X build: `make test` runs a `-std=gnu++11 -fsyntax-only` check; no brace-init of structs with member defaults.
- Face rules (stylesheet header): `{{{cns}}}` on every selector and keyframe, fonts `!important`, animate only
  transform and opacity, no `id=` attributes, state kept on the face's root element (two faces on one page).
- Keys keep today's momentary logic and its 90 ms minimum hold (`MIN_HOLD`); REC/DUB writes `rec` as a fixed 90 ms
  press.
- Face size: 760 × 551 px in both views.
- Message: `patch:Set`, property `DISTRHO_PLUGIN_URI "#face"`, value `atom:Vector` of `atom:Int`; ≤ 10 sends/s while
  changing, ≥ 1 send/s always.
- Bars: 64 per loop, at most 512 per track side.

## Review Focus

1. Undo of a loud layer: the lane must shrink within one pass after the undo is heard — test in Task 2
   (`undoLowersTheBars`).
2. A track switched off (ON off) and then undone still updates (play() skips reading at gain 0) — Task 2
   (`offTrackStillFollowsUndo`).
3. Piece load or file import while stopped: waveforms appear without pressing play — Task 2
   (`dirtyTrackRescansWhileStopped`) and Task 3 (`loadedPieceSendsBars`).
4. Very long track with short loops (e.g. 100 ms loops, 60 s track): bars capped at 512 and the frame fits
   `kFaceFrameCap` — Task 3 (`longTrackCapsBars`).
5. A browser tab that missed messages: a frame still comes every second with nothing changing — Task 3
   (`frameRepeatsEverySecond`).

---

### Task 1: DPF hook — patch messages out of the plugin

**Files:**
- Modify (dpf working tree, then regenerate the patch): `dpf/distrho/src/DistrhoPluginChecks.h`,
  `dpf/distrho/DistrhoPlugin.hpp`, `dpf/distrho/src/DistrhoPluginLV2.cpp`, `dpf/distrho/src/DistrhoPluginLV2export.cpp`
- Modify: `patches/dpf-lv2-hooks.patch` (regenerated), `Makefile` (dpf-patch guard), `DEVELOPERS.md` (hook list)
- Modify: `plugins/MentalLooper/DistrhoPluginInfo.h`, `plugins/MentalLooper/MentalLooperPlugin.hpp:60`
  (`kLv2FirstParam`), `plugins/MentalLooper/MentalLooperPlugin.cpp` (stub hook), `plugins/MentalLooper/hmi.ttl.in`
- Test: `tests/lv2/test_lv2_hooks.cpp`

**Interfaces:**
- Produces (DPF, under `#if DISTRHO_PLUGIN_WANT_LV2_PATCH_OUTPUT`, default 0 in `DistrhoPluginChecks.h`):
  `extern uint32_t d_lv2PluginWriteEvents(void* plugin, void* buf, uint32_t space);` — called once per LV2 `run()`
  after `Plugin::run()` with `plugin` = `getInstancePointer()`, `buf` = the events-out sequence's free space; the
  plugin writes whole `LV2_Atom_Event`s (each padded with `lv2_atom_pad_size`) and returns the bytes written, which
  DPF adds with `growBy`. DPF calls `initIfNeeded` every run so the sequence is valid when nothing is written.
- `DISTRHO_LV2_USE_EVENTS_OUT` (both .cpp files) also turns on for this macro; the exported `lv2_events_out` port
  gets `atom:supports <http://lv2plug.in/ns/ext/patch#Message>`.
- Plugin: `#define DISTRHO_PLUGIN_WANT_LV2_PATCH_OUTPUT 1`, `#define DISTRHO_PLUGIN_MINIMUM_BUFFER_SIZE 131072`
  (mod-host sizes its patch ring from `rsz:minimumSize`). `kLv2FirstParam` gains `+ DISTRHO_PLUGIN_WANT_LV2_PATCH_OUTPUT`
  (events-out sits right after events-in, before the parameters).
- `hmi.ttl.in` appends (prefixes `patch:`, `atom:`, `rdfs:` added at its top):
  `<@PLUGIN_URI@> patch:readable <@PLUGIN_URI@#face> .` and
  `<@PLUGIN_URI@#face> a lv2:Parameter ; rdfs:label "Face" ; rdfs:range atom:Vector .`
- This task's plugin hook returns 0 (Task 3 fills it).

- [ ] **Step 1: Write the failing tests** in `tests/lv2/test_lv2_hooks.cpp`: `connectAll` connects port 6 to a new
  `gEventsOut` sequence buffer (capacity 131072) and parameters from port 7; new tests:

```cpp
static void eventsOutPortDeclared(const std::string& ttlPath) {
    const std::string ttl = readFile(ttlPath);
    CHECK(ttl.find("lv2:symbol \"lv2_events_out\"") != std::string::npos);
    CHECK(ttl.find("patch#Message") != std::string::npos);
    CHECK(ttl.find("rsz:minimumSize 131072") != std::string::npos);
    CHECK(ttl.find("patch:readable") != std::string::npos && ttl.find("#face>") != std::string::npos);
}
static void emptyRunLeavesAValidSequence(const LV2_Descriptor* d) {
    // after run(128): gEventsOut.atom.type == urid(LV2_ATOM__Sequence), atom.size == sizeof(LV2_Atom_Sequence_Body)
}
```

- [ ] **Step 2: Run** `make test-lv2` — Expected: FAIL (no port 6 events out; ttl lacks the strings).
- [ ] **Step 3: Implement** the DPF changes in `dpf/`, then regenerate:
  `git -C dpf diff > patches/dpf-lv2-hooks.patch`. Make `dpf-patch` re-apply when the hook is missing: guard on
  `grep -q d_lv2PluginWriteEvents dpf/distrho/DistrhoPlugin.hpp`, and if `d_nextLv2Features` is present but the new
  hook is not, `git -C dpf checkout -- . && git -C dpf apply ../patches/dpf-lv2-hooks.patch` (an old patched tree must
  not silently keep the old patch). Plugin side: macros, `kLv2FirstParam`, stub `d_lv2PluginWriteEvents` returning 0
  in `MentalLooperPlugin.cpp`, `hmi.ttl.in`. Update `DEVELOPERS.md`'s description of the patch.
- [ ] **Step 4: Run** `make test test-lv2` — Expected: all pass (HMI tests too: port indices moved by one).
- [ ] **Step 5: Commit** — `git commit -m "dpf: an events-out port the plugin writes patch messages to"`

### Task 2: Engine — per-track waveform bins

**Files:**
- Modify: `plugins/MentalLooper/dsp/Constants.hpp`, `plugins/MentalLooper/dsp/Looper.hpp`
- Test: `tests/test_wave.cpp` (new; picked up by `make test`'s `tests/test_*.cpp` glob)

**Interfaces:**
- Constants: `kWaveChunk = 256` (samples per bin), `kWaveScanPerBlock = 4096`.
- `Looper` public:
  - `uint32_t waveBars(int t, int side, uint8_t* out, uint32_t n, double samplesPerBar) const` — current part's
    track t; bar k = the largest bin over track time [k·spb, (k+1)·spb) (track time as `trackPosition()` counts it:
    index = (τ − phase) mod len while playing or overdubbing, τ − phase while recording onto the loop, nothing before
    phase); side 1 on a track without a right side reads side 0; 0..255 (|x|·255, clamped). Returns n (0 for an
    empty track). First take (L = 0): track time 0..`recordedSamples()`.
  - `bool hasAudio(int p, int t) const` — part p's track t is not Empty (any part).
- `Looper` private: `Track` gains `uint8_t* wave[2]` (`rawCap_ / kWaveChunk + 1` bytes each, calloc'd in `init()`
  next to `peaks_`, freed in `release()`; not for `snap_`), `uint8_t waveRun[2]`, `uint32_t waveAt` (the bin the
  play head is filling), `bool waveDirty`.
- Update rules (where in `Looper.hpp`):
  - `play()`: every sample of a non-Empty track, including the `g == 0` branch (an off or muted track), take
    |buf.get(pos)| (and bufR) into `waveRun`; when `pos / kWaveChunk` changes, store `waveRun` into the bin just left
    (replace, so bins go down after an undo) and restart it.
  - `write()` and the tail in `writeOut()`: after `*s += v`, raise the bin of the written index to |*s| (max), each
    side.
  - Every place a track's buffer is emptied (`drop()`, `wipe()`, `abortTake()`): zero both sides' bins
    (`memset` of `len / kWaveChunk + 1`, or the full table when len is 0 or cap_).
  - `copy()`: copy the source's bins (used range only) and its `waveDirty`.
  - Mark `waveDirty` on every track of a part in `freeze()` and of every part at the end of `importEnd()`,
    `importFileEnd()` and when the trim changes a track's origin (`applyTrim()` / `lockTrim()`).
  - Rescan: at the end of `process()`, up to `kWaveScanPerBlock` samples of the first dirty track in the current
    part: recompute bins from the buffer in index order over [0, len), clear `waveDirty` when done. Also while
    stopped (process() still runs).

- [ ] **Step 1: Write the failing tests** (`#include "looper_rig.hpp"`, `L = 24000`, helpers `recordBase`, `sine`,
  `silence`, `feed`):

```cpp
static uint8_t bar(Rig& r, int t, uint32_t k, uint32_t n = 64) {
    std::vector<uint8_t> b(n); r.lp.waveBars(t, 0, b.data(), n, double(r.lp.trackLength(t) ? r.lp.trackLength(t) : L) / n);
    return b[k];
}
static void playedLoopHasBars();        // recordBase(r, L, 0.5f); silence(L): every bar in 120..135 (0.5·255 ±8)
static void emptyTrackHasNone();        // waveBars on track 3 returns 0
static void recordingDrawsBehindTheWriter(); // pressRec(1) on the loop, feed 0.25 amp for L/2: bars 0..31 ≈ 64, 32..63 == 0
static void overdubRaisesBarsAtOnce();  // base 0.2, overdub +0.3 for L/4 starting at phase 0: bars 0..15 ≥ 120 before the next pass
static void undoLowersTheBars();        // base 0.2, overdub 0.5, close, undo(0), silence(2 L): every bar ≤ 60
static void offTrackStillFollowsUndo(); // as above with setOn(0, false) before the undo: every bar ≤ 60
static void stereoTrackHasTwoSides();   // feed2 left 0.5 right 0.1: side 0 bars ≈ 127, side 1 ≈ 25; mono track: side 1 == side 0
static void longTrackSpansItsLoops();   // track 1 of 4 L (fourLoopTrack in test_face.cpp): n = 256, spb = L/64 fills all 256
static void clearZeroesBars();          // clearTrack(0) then recordBase again quieter: no bar keeps the old level
static void dirtyTrackRescansWhileStopped(); // importInto(a, b) as tests/test_pieces.cpp does (a: base 0.5 on track 0),
                                             // b stays stopped: after ≤ L / kWaveScanPerBlock + 2 process() calls of silence,
                                             // b's bars ≈ 127; before them, at least one bar still 0
static void importedFileHasBars();          // importSine(r, 30000) as tests/test_trim.cpp does: bars ≈ 25 (0.1 amp) after the rescan
static void partSwitchKeepsBarsPerPart(); // A has 0.5 on track 0; setPart(1), record 0.1 on track 0; setPart(0): bars ≈ 127 again
static void hasAudioAcrossParts();      // hasAudio(0, 0) true, hasAudio(1, 0) false until recorded there
```

- [ ] **Step 2: Run** `make test` — Expected: test_wave fails to compile (`waveBars` undefined).
- [ ] **Step 3: Implement** the interfaces above in `Looper.hpp`.
- [ ] **Step 4: Run** `make test` — Expected: all tests pass, ASan clean; `tests/bench` (if it has a make target or
  build line in its header) shows no more than ~5% more CPU than before.
- [ ] **Step 5: Commit** — `git commit -m "engine: waveform bins per track, refreshed as it plays and writes"`

### Task 3: Plugin — face frame, playhead outputs, + NEW port, sending

**Files:**
- Create: `plugins/MentalLooper/hmi/FaceFrame.hpp`
- Modify: `plugins/MentalLooper/MentalLooperPlugin.hpp`, `plugins/MentalLooper/MentalLooperPlugin.cpp`,
  `plugins/MentalLooper/modgui.ttl`
- Test: `tests/test_faceframe.cpp` (new), `tests/test_plugin.cpp`, `tests/lv2/test_lv2_hooks.cpp`

**Interfaces:**
- `FaceFrame.hpp` (namespace `ouro`):
  - `constexpr uint32_t kFaceFrameVersion = 1, kFaceBarsPerLoop = 64, kFaceMaxBars = 512, kFaceFirstTakeBarsPerSec = 10;`
  - `constexpr uint32_t kFaceFrameCap = 4 + kTracks * (6 + 2 * kFaceMaxBars);`
  - `uint32_t faceFrame(const Looper& e, int32_t* out)` — writes ≤ `kFaceFrameCap` ints, returns the count. Layout:
    header `[1, part, mask (bit p·4+t = hasAudio(p,t)), loop ms (round(L/sr·1000), 0 before the first loop)]`, then
    per track `[state (int(TrackState): 0 empty, 1 recording, 2 playing, 3 overdubbing), stereo (isStereo), layers
    (layerCount), loops, bpl, n]` then n left bars and, if stereo, n right bars (`waveBars`, spb = L/bpl).
    - Playing / overdubbing: loops = trackLength/L, bpl = min(64, max(1, 512 / loops)), n = loops·bpl.
    - Recording onto the loop: loops = ceil(trackPosition/L) (≥ 1), bpl as above, n = ceil(trackPosition·bpl/L).
    - First take (L = 0, recording): loops = 0, bpl = 0, n = min(512, ceil(recordedSamples·10/sr)), spread evenly
      over 0..recordedSamples.
    - Empty: `[0, 0, 0, 0, 0, 0]`.
- Plugin params appended after `kParamSnap`: `kParamNewPart` (`new_part`, "New Part", trigger, hidden,
  `kParameterIsAutomatable | kParameterIsBoolean | kParameterIsTrigger | kParameterIsHidden` as `undo` minus
  visibility), `kParamPos1..kParamPos4` (`pos_1`..`pos_4`, "Position 1".., output, hidden, 0..4096): the track's
  position in loops (`trackPosition/L`), first take: the recording track's seconds (`recordedSamples/sr`), empty 0.
  Updated at the existing 30 Hz cap in `updateFace()`.
- `new_part` rising edge (own `fNewPartPrev`, since `fPrev` stops at `kParamBypass`) calls `fEngine.newPart(fSel)`;
  dropped during a load like the other presses.
- Sending: `MentalLooperPlugin` maps URIDs in its constructor from `d_nextLv2Features` (`urid:map`: atom Vector, Int,
  Object, patch Set/property/value, and `DISTRHO_PLUGIN_URI "#face"`); `uint32_t writeFaceEvents(void* buf, uint32_t
  space)` forges `patch:Set {property: #face, value: Vector<Int>}` from `fFrame[kFaceFrameCap]` at frame time 0 when
  due: ≥ 100 ms since the last send and (any track writing, `pendingOps` on any track, or `changes()` moved, or the
  part changed), or ≥ 1 s since the last send. Returns 0 without a URID map (VST3/CLAP) or when space is short.
  `d_lv2PluginWriteEvents` calls it.
- `modgui.ttl`: port `new_part`; monitored outputs `pos_1`..`pos_4` added.
- `hmi/FaceView.hpp`: new `kFaceStopping = 6` (transport Stopping and nothing writing or waiting; it used to count as
  playing), `looper` output max 6. The head treats 6 as playing.

- [ ] **Step 1: Write the failing tests.**

`tests/test_faceframe.cpp`:
```cpp
static void emptyLooperFrame();     // n == 4 + 4*6; out[0] == 1, out[2] == 0, out[3] == 0, every track block zeros
static void oneLoopTrack();         // recordBase 0.5: track 0 block [2, 0, 1, 1, 64, 64], its 64 bars ≈ 127; mask bit 0
static void fourLoopTrack();        // track 1 of 4 L: loops 4, bpl 64, n 256
static void longTrackCapsBars();    // L = 4800 (100 ms), track of 40 L: bpl == 12 (512/40), n == 480, total n ≤ kFaceFrameCap
static void recordingOntoTheLoop(); // pressRec(1), feed 1.5 L: state 1, loops 2, n == 96
static void firstTake();            // pressRec(0), feed 72000 (1.5 s): state 1, loops 0, bpl 0, n == 15; header loop ms 0
static void stereoTrackSendsTwoRows(); // feed2: stereo 1, block followed by 2n bars
static void maskCoversOtherParts(); // track in part B only: bit 4 set while part A is current
static void stoppingIsItsOwnState(); // test_face.cpp: recordBase, stop(EndOfLoop): faceView(...).looper == kFaceStopping until stopped
```
`tests/test_plugin.cpp`: `newPartPortStartsANewPart` (record a loop, select track 2, set `kParamNewPart` 1 for a block:
`eng().queuedPart() == 1` and `newPartTrack() == 1`), `posOutputsFollowTracks` (pos_1 ≈ trackPosition(0)/L after
running 1.25 L of a 1-loop track), `frameRepeatsEverySecond` and `frameAtMostTenTimesASecond` via a test-only counter
`uint32_t faceSends() const` (run 3 s idle: 3 ± 1 sends; run 1 s of recording: 10 ± 1).
`tests/lv2/test_lv2_hooks.cpp`: `faceFrameReachesTheHost` — map URIDs with the fake host's map, run 1 s, walk
`gEventsOut`: at least one `patch:Set` whose property is `<uri>#face` and whose value is an `atom:Vector` of
`atom:Int` with element 0 == 1; `loadedPieceSendsBars` if the fake host can load a piece, else covered by Task 2.

- [ ] **Step 2: Run** `make test test-lv2` — Expected: FAIL (FaceFrame.hpp missing, ports missing).
- [ ] **Step 3: Implement** `FaceFrame.hpp`, the ports, `writeFaceEvents`, the hook, `modgui.ttl`.
- [ ] **Step 4: Run** `make test test-lv2` — Expected: all pass.
- [ ] **Step 5: Commit** — `git commit -m "plugin: the face frame (waveforms) as a patch message, playhead outputs, new_part"`

### Task 4: Face template and stylesheet (static)

**Files:**
- Rewrite: `plugins/MentalLooper/modgui/icon-mental-looper.html`, `plugins/MentalLooper/modgui/stylesheet-mental-looper.css`
- Modify: `plugins/MentalLooper/modgui/generate_face.py` (head stays baked between the `ml-head` markers; only its
  placement changes), `plugins/MentalLooper/modgui/render_screenshot.py` (`WIDTH, HEIGHT = 760, 551`)
- Test: `tests/test_modgui_hooks.py`

**Interfaces (class names the script and tests use):**
- Root `.ml-pedal{{{cns}}}` with `data-view="tracks"` and state classes as today (`ml-st-0..5`, `ml-off`, `ml-rec-on`).
- Header: `.mod-light`/`.mod-footswitch` badge (as today), `.ml-brand`, `.ml-title`, `.ml-tabs` with
  `button[data-view="tracks"|"song"]`, `.ml-head` (74 px), `.ml-readout` with `.ml-ro-time`, `.ml-ro-pass`.
- Keys: `.ml-key[data-port=stop_play|undo|redo|clear_track|clear_all]`, `.ml-rec` (REC/DUB, writes `rec`),
  `.ml-key-label` inside STOP/PLAY.
- Parts bar: `.ml-parts`, `.ml-pt[data-part=0..3]` each with `.ml-marks > s` ×4, `.ml-new` (+ NEW), `.ml-pstate`,
  `.ml-song`.
- Lanes: `.ml-lane[data-track=1..4]` each with `.ml-tn`, `.ml-tstate`, `.ml-stereo`, `.ml-wv > canvas` plus
  `.ml-stamp`, `.ml-meta`, `.ml-empty`; `.ml-on`; `.ml-vol` and `.ml-pan` strips with `.ml-fill` and `.ml-val`.
- Song view: `.ml-grid > .ml-cell[data-step=1..16]`, `.ml-panel` with `.ml-songsw`, `.ml-ed-title`,
  `.ml-seg button[data-part=0..5]`, `.ml-rep-minus`, `.ml-rep-val`, `.ml-rep-plus`, `.ml-ins`, `.ml-del`; `.ml-foot`.
- Both views stacked in one grid cell (`.ml-views`), the hidden one `visibility: hidden` (stable height).
- Values from the mockup (colours `#f3e813`, `#ff3d8b`, `#111`; Anton/Archivo as today's `MentalLooperAnton` /
  `MentalLooperArchivo`; sizes as in the mockup).

- [ ] **Step 1: Update `tests/test_modgui_hooks.py`** to the new markup: KEY_PORTS = `["stop_play", "undo", "redo",
  "clear_track", "clear_all"]`; OUTPUTS adds `pos_1..pos_4`; new checks `test_lanes_and_parts` (four `.ml-lane` with
  data-track 1–4, four `.ml-pt` with data-part 0–3, one `.ml-new`), `test_views_share_height` (CSS has
  `.ml-views` grid with both views in `grid-area: 1 / 1`), `test_size` (root width 760px, height 551px); keep the
  scope, font, z-index and head checks; drop the mouth, track-button, progress-bar and step-strip checks.
- [ ] **Step 2: Run** `python3 tests/test_modgui_hooks.py` — Expected: FAIL.
- [ ] **Step 3: Write** the template and stylesheet from the mockup (all lanes empty, part A, TRACKS view, song
  default steps as the static pose); move the head; `render_screenshot.py` size.
- [ ] **Step 4: Run** `python3 tests/test_modgui_hooks.py` — Expected: PASS.
- [ ] **Step 5: Commit** — `git commit -m "face: the studio layout (template and stylesheet)"`

### Task 5: Face script — ports, keys, parts bar, lanes' controls, head

**Files:**
- Rewrite: `plugins/MentalLooper/modgui/script-mental-looper.js` (keeps the `function (event, funcs)` shape and the
  wheel router only if the song view uses the wheel — it does not: remove it)
- Test: `tests/test_modgui_face.py`

**Interfaces:**
- State on `root._ml`: `{funcs, port: {}, held: {}, steps: [[part, reps]×16], looper, progress, loops, songStep,
  part, queued, sel, on: [4], vol: [4], pan: [4], pos: [4], frame: null, dubFrom: [4], view, edit}`.
- `apply(st, sym, v)` handles every port and output as today plus `pos_n`, `volume_n`, `pan_n`, `on_n`, `new_part`;
  `event.uri` ending in `#face` → `st.frame = parseFrame(event.value)` then redraw lanes and marks.
- `parseFrame(v) -> {part, mask, loopMs, tracks: [{state, stereo, layers, loops, bpl, L: [], R: [] | null}]}`.
- Writes: keys as today (`MIN_HOLD` 90); `.ml-rec` fixed 90 ms `rec` press; lane click → `track`; ON → `on_n`
  (toggle); VOL/PAN strips: pointer drag, 1 px = 0.5 dB / 1 pan unit, writes `volume_n` (−60..6, 0.5 steps) /
  `pan_n` (−100..100, integers), double-click resets to 0; part tile → `part`; `.ml-new` → `new_part` press (90 ms);
  SONG → `song`.
- Displays: STOP/PLAY label "■ STOP" while `looper` is 2–6, "▶ PLAY" while 0 or 1; class `ml-stopping` (blink)
  while `looper` is 6 (Task 3's new Stopping value).
  REC/DUB label "REC / DUB · n", class `live` while `looper` is 3 or 4. Parts bar: tiles hidden for parts whose mask
  bits are 0 unless current or queued; `.ml-new` shown when the next part's 4 bits are 0 and the current part's are
  not, label "+ NEW X · KEEP a–b · REC n" (KEEP part dropped when no track below the selected one has audio).
  Queued part = `part` port differs from the frame's part → blink.
- Head: as today (eyes from progress × progress_loops, states from `looper`), scaled.

- [ ] **Step 1: Rewrite `tests/test_modgui_face.py`** around the new classes, keeping its harness (`face()`, `chg`,
  `writes`, `click`). Tests (names and assertions):
  - `test_keys_hold_at_least_90ms` — a tap on `.ml-key[data-port=undo]` writes `undo` 1 then 0 ≥ 90 ms later.
  - `test_rec_is_a_fixed_press` — pointer down 500 ms on `.ml-rec`: `rec` 1 then 0 at ~90 ms.
  - `test_stop_play_names_its_action` — `looper` 2 → label "■ STOP"; `looper` 1 → "▶ PLAY".
  - `test_lane_click_selects` — click lane 3 → `track` 3; `.ml-lane[data-track="3"]` has `sel`.
  - `test_on_toggles` — click `.ml-on` of lane 2 → `on_2` 0.
  - `test_volume_strip_drags` — drag lane 1's `.ml-vol` 20 px right from 0 dB → last `volume_1` write 6; double-click → 0.
  - `test_pan_strip_drags` — drag 30 px left → `pan_1` −30; `.ml-val` text "L30".
  - `test_empty_parts_hidden` — frame mask with only part A → `.ml-pt[data-part="1"]` not shown, `.ml-new` shown with
    text "+ NEW B · KEEP 1–2 · REC 3" for sel 3 and tracks 1–2 audible; sel 1 → "+ NEW B · REC 1".
  - `test_new_part_press` — click `.ml-new` → `new_part` 1 then 0.
  - `test_part_tile_writes_part` — mask A and B, click B → `part` 1; B tile has `queued` until a frame with part 1.
  - `test_two_faces_independent` — two hosts on one page, a change on one leaves the other's lanes untouched.
- [ ] **Step 2: Run** `make test-modgui` — Expected: FAIL.
- [ ] **Step 3: Implement** the script for these behaviours (lanes draw in Task 6: leave `drawLane(st, t)` as a stub
  that only sets `.ml-tstate`, `.ml-meta`, empty/off classes from the frame).
- [ ] **Step 4: Run** `make test-modgui` — Expected: PASS.
- [ ] **Step 5: Commit** — `git commit -m "face: script for keys, parts bar, track controls and the head"`

### Task 6: Face script — waveforms and playheads

**Files:**
- Modify: `plugins/MentalLooper/modgui/script-mental-looper.js`
- Test: `tests/test_modgui_face.py`

**Interfaces:**
- `drawLane(st, t)` draws lane t's canvas from `st.frame.tracks[t]` and `st.pos[t]`; called on a frame, on `pos_n`,
  `on_n`, `:bypass`, and on resize of the canvas (devicePixelRatio aware). No animation loop.
- Lane span (loops): playing/dub = `loops`; recording onto the loop = `ceil(pos)` (≥ 1); first take
  (`bpl` 0) = the take so far, bars spread evenly over the full width.
- Bars: n bars over `n / bpl` loops of the span, each bar max of the bars under a pixel column when n > width.
  Mono mirrored; stereo L above, R below, with `.lr` marks. Pink (`#ff3d8b`) for track time before the playhead
  within the current pass, black ahead. Thin rgba(0,0,0,.25) line per loop boundary inside the span. Playhead: 3 px
  black line + pink triangle marker.
- Recording: lane class `rec` (pink box, REC stamp), only bars up to the playhead. Overdub: class `dub`, stamp
  "DUB · LAYER n+1"; when a track's state turns 3, keep `st.dubFrom[t]` = its last bars and draw a 2 px black tick at
  each old bar's height where the new bar (behind the playhead) differs.
- Meta: "6.0 s · ×2 · 1 LAYER" (loopMs·loops), recording "RECORDING · 1.4 LOOPS" (pos), first take "RECORDING · 7.2 S".
- Header readout: m:ss.s of `pos` of the selected track within its loop × loopMs; "PASS n" from the floor of pos+1.

- [ ] **Step 1: Write the failing tests** in `tests/test_modgui_face.py` (feed frames as `ev({type:'change', uri:
  '<uri>#face', value: [...]})`; read pixels with `canvas.getContext('2d').getImageData`):
  - `test_played_audio_is_pink` — one-loop track of 64 bars at 200, `pos_1` 0.5: a column at 25 % width has pink
    pixels, at 75 % black ones.
  - `test_stereo_draws_two_sides` — stereo track L 255, R 25: the top half's bar is taller than the bottom half's.
  - `test_recording_draws_behind_playhead` — state 1, pos 0.4 of loops 1: no ink right of 45 % width; lane has `rec`.
  - `test_long_take_squeezes_at_loop_end` — state 1, `pos_1` 1.2 → span 2: the loop boundary line at 50 % width.
  - `test_overdub_ticks` — frame state 2 bars 100, then state 3 bars 200: lane has `dub`, black tick pixels at the
    old height behind the playhead.
  - `test_first_take_fills_lane` — state 1, bpl 0, n 15: ink spans the full width.
  - `test_meta_text` — loopMs 3000, loops 2, layers 1 → ".ml-meta" text "6.0 s · ×2 · 1 LAYER".
- [ ] **Step 2: Run** `make test-modgui` — Expected: FAIL.
- [ ] **Step 3: Implement** `drawLane` and the readout.
- [ ] **Step 4: Run** `make test-modgui` — Expected: PASS.
- [ ] **Step 5: Commit** — `git commit -m "face: waveforms and playheads"`

### Task 7: Face script — SONG view

**Files:**
- Modify: `plugins/MentalLooper/modgui/script-mental-looper.js`
- Test: `tests/test_modgui_face.py`

**Interfaces:**
- Tabs switch `root.dataset.view`; the face's own `st.edit` (0–15) is the edited step.
- Cells from `st.steps` and the frame mask (marks), playing step = `song_step` − 1 while `song` on; repeat bars:
  done full, current filling with the pass fraction (`pos` of the selected track mod 1), later empty; Loop/Stop cells
  black; after the end blank dashed.
- Panel writes: part buttons → `stepN_part`; − / + → `stepN_repeats` (1..16, not on Loop/Stop); INSERT → rewrite
  steps edit..15 shifted down (new step: the edited step's part if a part else A, ×1; the last step falls off);
  DELETE → steps edit+1..15 move up, step 16 becomes Loop. While the song plays (`song` on and `looper` 2–5), INSERT
  and DELETE are disabled for steps ≤ the playing step. SONG MODE switch writes `song`.
- Footer: "PLAYING STEP s · PART X · PASS r OF n" (song off: "SONG MODE OFF · PARTS SWITCH BY HAND") and
  "SONG: N PASSES ≈ T S · THEN LOOPS|STOPS" (passes summed to the end step; T uses the frame's loopMs × each part's
  longest track in loops, from a per-part loops cache the face keeps from frames of that part, 1 loop if unknown).

- [ ] **Step 1: Write the failing tests:**
  - `test_tabs_keep_height` — root height equal in both views (`getBoundingClientRect().height`).
  - `test_step_part_and_repeats` — click cell 2, part C, + twice → writes `step2_part` 2, `step2_repeats` 3.
  - `test_insert_shifts_steps` — steps A×4,B×2,Loop; edit 2, INSERT → writes leave A×4,B×1,B×2,Loop.
  - `test_delete_fills_with_loop` — DELETE on step 1 of A,B,Loop → B,Loop,…; step 16 Loop.
  - `test_insert_locked_before_playing_step` — song on, `song_step` 3, `looper` 2: INSERT disabled on step 2,
    enabled on step 4.
  - `test_repeat_bars_fill` — step 1 A×4 playing, pass 2: two `done` bars, one `cur`.
- [ ] **Step 2: Run** `make test-modgui` — Expected: FAIL.
- [ ] **Step 3: Implement** the song view.
- [ ] **Step 4: Run** `make test-modgui` — Expected: PASS.
- [ ] **Step 5: Commit** — `git commit -m "face: the song arranger"`

### Task 8: Screenshot, manual, docs, end-to-end check

**Files:**
- Modify: `plugins/MentalLooper/modgui/render_screenshot.py` (pose: part A with three tracks, track 3 recording; a
  synthetic frame), `plugins/MentalLooper/modgui/screenshot-mental-looper.png`, `thumbnail-mental-looper.png`,
  `docs/manual/mental-looper-manual.html` + `.pdf` (the web pedal section), `README.md` (screenshot caption if any),
  `docs/superpowers/specs/2026-11-25-mental-looper-face-design.md` (a line at the top: superseded by the studio face)

- [ ] **Step 1:** `make screenshot` and look at the PNG: matches the mockup's TRACKS view.
- [ ] **Step 2:** Rewrite the manual's web-pedal paragraph (views, lanes, + NEW, song arranger, STOP/PLAY); `make manual`.
- [ ] **Step 3:** `make && ./install.sh`, open MOD Desktop, load the plugin: record a loop, overdub, undo, record a
  stereo track (if a stereo source is available), + NEW, switch parts, edit the song; the face follows within a
  second of each. Background the tab for 30 s and come back: the picture is current within a second.
- [ ] **Step 4:** `make test test-lv2 test-modgui` — Expected: all pass.
- [ ] **Step 5: Commit** — `git commit -m "docs, screenshot: the studio face"`

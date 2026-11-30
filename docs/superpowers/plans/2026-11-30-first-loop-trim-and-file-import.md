# Trimming the first loop, and starting a session from a file: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The first loop can be trimmed with two speed-sensitive knobs (Start, End), up to 1 s past either press, and a
WAV chosen with a File knob can start a session, all on the Dwarf with a waveform on screen.

**Architecture:**
- **The engine keeps the take's raw audio around the loop.** The input history grows to a 1 s ring, and a post-roll
  writer keeps 1 s after the close. That raw audio stays until the trim locks.
- **A trim is an origin.** `TrackBuf` gains an origin, and every `get`, `at` and `zero` adds it, so a trim is an origin
  plus a length: playback, overdubs, undo, copies and saving don't change. Today's close and seam stay byte-for-byte;
  a trim rewrites only the seam region, which it saves aside first.
- **Files go through the worker.** `PieceWorker` gains a file list and a load-file job; a new WAV decoder and resampler
  convert any common WAV to mono at the session's rate.
- **The plugin side.** The plugin adds three ports (File, Trim Start, Trim End), decodes the trim knobs' direction and
  speed, writes their value text through the HMI bridge, and draws a Trim widget.

**Tech Stack:** C++14 (gnu++14), DPF/LV2, header-only engine. Tests are plain `main()` programs under ASan
(`make test`, which also checks the plugin compiles as C++11), `make test-lv2`, `make test-modgui`.

**Spec:** `docs/superpowers/specs/2026-11-30-first-loop-trim-and-file-import-design.md` (approved). Read it before your
task: its Behaviour section is binding.

## Global Constraints

- **Margins:** 1 s of raw audio before the first press and after the closing press (`kTrimMarginMs = 1000`). Loop length
  stays within [100 ms (`kMinLoopMs`), 5 min (`maxTrackLength()`)].
- **When the trim opens:** when the first loop closes, however it closes (B, Length, max length, memory full,
  Stop/Play, C's double-tap, MOD's stop), and when a file loads into an empty session.
- **When it closes for good:** at any `startDub` (an overdub, a recording onto the loop, Rec > Dub, a handover, an arm
  firing), at undo/redo/peel, `clearTrack` of that track, `clearAll`/`reset`, `switchPart` that fills an empty part,
  `newPart`, or `importBegin` (a piece load). Nothing else closes it.
- **When a change is heard:** while running, a trim change applies at the next pass top (`pos_` wraps to 0). While
  stopped, it applies at once and starts a preview: Start plays from the start; End plays from max(start, end − 1 s)
  through the seam. The preview loops once and stops, with 3 ms fades (`kFadeInMs`).
- **Sync = Bars with a grid:** the length stays a whole number of MOD bars, at least 1. Start slides the window (End
  follows); End moves one bar per click. An imported file's length rounds to the nearest bar.
- **The seam:** a linear crossfade of T = min(max(Tail, kFadeInMs), len/2) samples between the audio past End and the
  audio at Start. Missing audio past End counts as silence, and the last kFadeInMs before End fades out.
- **Files:** `.wav` (any case) under `<user files>/Audio Loops` and its subfolders, minus `piecesDir()`, sorted by path,
  at most 999. The list is rebuilt when File turns and it's older than 3 s.
  - Formats: PCM 8/16/24/32, float 32/64, WAVE_FORMAT_EXTENSIBLE with those; any channel count, averaged to mono; any
    rate, resampled.
  - Length: the first 5 min.
  - File acts after 0.5 s at rest, only while `canImport()`.
- **Knobs:** File, Trim Start and Trim End are integer ports before Bypass, in the Pieces group.
  - Range: File 0–999, default 0. Start/End −1048576 to 1048576, default 0.
  - Saved values do nothing at load.
  - Value text: `-` while closed. A recording shows the offset from its press, `%+.3f s`; a file shows the time from its
    start, `%.3f s`.
- **Real time:** no allocation, I/O, lock or scan of a whole take in `run()`. The CPU rule: within noise of `main` on the
  bench for a player who never trims.
- **Commits** end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Work on a branch; don't push.

## Review Focus

1. **A WAV from the wild:** chunks before `fmt ` (LIST, bext), odd chunk sizes, or a `data` size of 0 or 0xFFFFFFFF
   (streamed files). It reads to the end of the file or is refused cleanly. Test in Task 4:
   `streamedDataSizeReadsToEof`.
2. **Memory full during the post-roll or an import:** the trim range is just shorter, an import fails as an error, and
   nothing crashes. Tests in Task 1 (`postRollStopsAtMemoryFull`) and Task 5 (`importFailsCleanlyWhenThePoolRefuses`).
3. **Reactivating (sample-rate change) with the trim open or a file loading:** both end, and nothing points at freed
   raw audio. Test in Task 6: `activateEndsTrimAndFileLoad`.
4. **File clicked quickly through many files while a load runs:** only the file under the knob once it rests loads, in
   the end. Test in Task 6: `fileFlurryLoadsOnlyTheLastAfterRest`.
5. **Start/End turned fast past their ranges or past each other:** they clamp, the length never drops below 100 ms, and
   nothing crashes. Test in Task 2: `trimClampsAtTheRangesAndTheMinimum`.

---

### Task 1: Raw margins and the buffer origin (no change in sound)

**Files:**
- Modify: `plugins/MentalLooper/dsp/TrackBuf.hpp`, `plugins/MentalLooper/dsp/Constants.hpp`,
  `plugins/MentalLooper/dsp/Looper.hpp` (`init`, `process`, `startFirst`, `closeFirst`, `drop`)
- Create: `tests/test_trim.cpp`

**Interfaces:**
- **`TrackBuf` origin:**
  - `void setOrigin(uint32_t o)` and `uint32_t origin() const`.
  - `get`, `at` and `zero` add the origin. `shareFrom` copies it.
  - `float raw(const BlockPool&, uint32_t r) const` and `float* rawAt(BlockPool&, uint32_t r)` take positions without
    the origin.
  - `init(cap)` now takes the raw capacity: `cap_ + 2 · margin`.
- **`Looper`, new public:**
  - `struct TrimInfo { bool open, file; uint32_t lo, hi, start, end, defStart, defEnd; };`, all raw positions in the
    first loop's buffer.
  - `TrimInfo trim() const` (`open` false when closed).
  - `int trimTrack() const` (−1: none).
- **Constants:** `kTrimMarginMs = 1000.0f`. The history ring grows to `kTrimMarginMs`, but every existing limit that
  used `histLen_` (back-dates, shares, the trigger latency) keeps 250 ms: rename the ring's size `ringLen_` and keep
  `histLen_` as the 250 ms limit.

- [ ] **Step 1: Write the failing tests** in `tests/test_trim.cpp` (`looper_rig.hpp`; `main` ends with `REPORT()`).

```cpp
static void marginsKeepASecondEachSide() {          // input is a ramp, so raw positions are checkable
    Rig r; r.lp.setTailMs(0); r.feed(ramp(48000 * 2));                     // 2 s of history first
    r.lp.pressRec(0); r.feed(ramp(48000, 2.0f)); r.lp.pressRec(0); r.feed(ramp(48000 * 2, 3.0f));
    const auto t = r.lp.trim();
    CHECK(t.open && !t.file && r.lp.trimTrack() == 0);
    CHECK(t.defStart - t.lo == 48000 && t.hi - t.defEnd == 48000);         // a second before and after
    CHECK(t.start == t.defStart && t.end == t.defEnd && t.end - t.start == r.lp.loopLength());
}
static void untrimmedSoundsExactlyAsBefore() {      // the existing record tests already pin it; one direct check
    Rig a; a.lp.setTailMs(50); const auto img = recordBase(a, 24000, 0.1f);
    CHECK(maxAbsDiff(slice(img, 0, 24000), referenceImageWithoutMargins()) < 1e-7f);   // see Step 3
}
static void postRollStopsAtMemoryFull() {           // Review Focus 2
    Rig r(48000.0, 128, size_t(48000) * 4 * 2);     // a pool for about two seconds of audio
    r.lp.pressRec(0); r.feed(sine(220, 0.1f, 36000)); r.lp.pressRec(0); r.silence(96000);
    const auto t = r.lp.trim();
    CHECK(r.lp.loopLength() > 0 && t.hi >= t.defEnd && t.hi - t.defEnd < 48000);   // shorter, no crash
}
```

`ramp(n, from)` is a test helper: `n` samples rising from `from` in steps of 1e-6. `referenceImageWithoutMargins()` is
the image `recordBase(.., 24000, 0.1f)` gives with tail 50 at `main`. Generate it once, with a small program built
against `main`'s engine, into `tests/data/record24000.f32`, and load it in the test. Commit the file.

- [ ] **Step 2: Run** `make test`. Expected: `test_trim` fails to build (`trim()` and `TrimInfo` unknown).

- [ ] **Step 3: Implement.**
  - **`startFirst` keeps a pre-roll.** It sets the recording track's origin to `margin` and copies the history before
    the back-dated start (up to `margin` samples) into raw positions just below the origin. The lead-in samples also
    go into that pre-roll, so the raw timeline is linear.
  - **A post-roll writer.** After the close, for `margin` samples or until `cap_ − lead`, the input goes raw at index
    `rec_ + k`. It's unheard, and stops at the first refused write.
  - **`closeFirst` is unchanged** except for its `zero(L, cap_)`, which waits for the trim to close (Task 2). Before
    the tail fold, it saves the raw `[0, T)` and `[L − lead, L)` into a preallocated seam-aside buffer, sized at `init`
    for 500 ms + kPreRollMs at the session's rate.
  - **`drop()`** resets the origin to 0.
  - **Per-sample cost:** one flag test outside the first second after a close.

- [ ] **Step 4: Run** `make test && make test-lv2`. Expected: `==> all tests passed`, every existing test unchanged.
  Then the x86 bench against `main` (as in the pan plan): within noise. Note both numbers in the ledger.

- [ ] **Step 5: Commit**: "engine: keep a second of raw audio either side of the first loop (no change in sound)"

---

### Task 2: Moving the trim, the seam, and when the trim closes

**Files:** Modify `plugins/MentalLooper/dsp/Looper.hpp`; Test `tests/test_trim.cpp`

**Interfaces:**
- Consumes Task 1's `TrimInfo`, `trim()`, origin and raw accessors.
- **`void moveTrim(int edge, int32_t samples)`.** `edge` 0 is Start, 1 is End.
  - The result clamps to [lo, hi], with length in [`minLoop_`, `maxRec_`].
  - Sync: whole bars, per Global Constraints.
  - While running, it's stored as pending and applied at the next pass top. While stopped, it's applied at once
    (preview: Task 3).
  - It does nothing while closed.
- **`void lockTrim()`** (private): zeroes the raw audio outside the window, drops the seam aside, and sets `open`
  false. It's called from every place listed in Global Constraints.
- **Applying a window:**
  - Restore the saved seam region, set the origin to `start` and the length to `end − start`.
  - Set `L_`, `tr.len`, `pos_ = tr.pos = 0`, `phase = 0`, and `bars_` (Sync: the bar count, else 1).
  - Save the new seam region aside, then write the crossfade.

- [ ] **Step 1: Write the failing tests:**

```cpp
static void startAndEndMoveTheLoop() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f); r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(1, 4800); CHECK(r.lp.loopLength() == 28800);           // stopped: at once
    r.lp.moveTrim(0, -2400); CHECK(r.lp.loopLength() == 31200 && r.lp.trim().start == r.lp.trim().defStart - 2400);
}
static void runningChangesWaitForThePassTop() {
    Rig r; r.lp.setTailMs(0); recordBase(r, 24000, 0.1f);
    r.silence(6000); r.lp.moveTrim(1, 2400); CHECK(r.lp.loopLength() == 24000);
    r.silence(24000 - r.lp.position()); CHECK(r.lp.loopLength() == 26400);
}
static void trimmedSeamIsClickFree() {               // a sine cut mid-wave both ends: the crossfade hides it
    Rig r; r.lp.setTailMs(20); recordBase(r, 24000, 0.2f);
    r.lp.moveTrim(0, 137); r.lp.moveTrim(1, 311); r.silence(30000);
    CHECK(maxStep(wrap(r.loopImage())) < 2.5f * sineStep(220, 0.2f));
}
static void trimClampsAtTheRangesAndTheMinimum() {   // Review Focus 5
    Rig r; recordBase(r, 24000, 0.1f); r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(0, -1000000); CHECK(r.lp.trim().start == r.lp.trim().lo);
    r.lp.moveTrim(1, 1000000);  CHECK(r.lp.trim().end == r.lp.trim().hi);
    r.lp.moveTrim(0, 1000000);  CHECK(r.lp.loopLength() == ouro::msToSamples(ouro::kMinLoopMs, 48000));
}
static void syncKeepsWholeBars() {                   // SyncRig: 120 BPM 4/4, a bar is 96000 (2 s: past the margin)
    SyncRig r; r.lp.setSync(true); r.lp.setTailMs(0); r.toPhase(0);
    r.lp.pressRec(0); r.feedSync(sine(240, 0.1f, 192000)); r.lp.pressRec(0); r.silenceSync(192000);
    r.lp.moveTrim(1, -1); r.silenceSync(192000); CHECK(r.lp.loopLength() == 96000 && r.lp.bars() == 1);   // a bar less
    r.lp.moveTrim(1, 1); r.silenceSync(96000); CHECK(r.lp.loopLength() == 192000);   // back: its audio is still there
    const uint32_t s0 = r.lp.trim().start; r.lp.moveTrim(0, 500); r.silenceSync(192000);
    CHECK(r.lp.loopLength() == 192000 && r.lp.trim().start == s0 + 500);     // the window slid, whole bars kept
}
static void trimClosesOnTheListedEventsOnly() {
    // Each event on a fresh rig after recordBase(r, 24000, 0.1f): open stays true after toggleOn, setVolumeDb, setPan,
    // stop+restart, setSync; it is false after pressRec(0) (an overdub), pressRec(1) (handover/onto loop), undo(0),
    // clearTrack(0), clearAll(), setPart(1) + a pass, newPart(1) + a pass. With setRecToDub(true), it is false right
    // after the first loop closes. It opens when the first recording is closed by stop(Instant) and by modStopped, as
    // by pressRec. After importBegin + importTrack + importEnd (a piece), trim().open is false.
}
static void aSavedPieceHoldsTheTrimmedLoop() {
    // After moveTrim(1, -2400) applied: takeSnapshot(m) gives m.loop == 21600, and readSnapshot(part, 0, 0, ..) equals
    // the loop image (the window, the new seam included).
}
```

- [ ] **Step 2: Run** `make test`. Expected: build fails (`moveTrim` unknown).
- [ ] **Step 3: Implement** per the Interfaces. The pass-top check sits next to the `pos_` wrap, as one flag test.
- [ ] **Step 4: Run** `make test`. Expected: all pass.
- [ ] **Step 5: Commit**: "engine: move the first loop's start and end; the trim closes when anything depends on it"

---

### Task 3: The stopped preview

**Files:** Modify `plugins/MentalLooper/dsp/Looper.hpp`; Test `tests/test_trim.cpp`

**Interfaces:**
- **`bool previewing() const`.**
- **Starting a preview:** `moveTrim` while stopped starts one, at the start (edge 0) or at max(start, end − 1 s)
  (edge 1).
- **What it plays:** the window to its end, wrapping into the start, for one full pass from where it began. It goes
  through the track's volume and pan, and `kCentre`, with `kFadeInMs` fades.
- **What ends it:** `pressRec`, `restart`, `modStarted`, `setPart`, `clearTrack`, `clearAll`, `lockTrim`, and the next
  `moveTrim` restarts it. `transport()` stays `Stopped` throughout.

- [ ] **Step 1: Write the failing tests:**

```cpp
static void stoppedStartMovePlaysFromTheStart() {
    Rig r; r.lp.setTailMs(0); const auto base = recordBase(r, 24000, 0.1f);
    r.lp.stop(ouro::StopMode::Instant); r.silence(2000);
    r.lp.moveTrim(0, 0);                                   // a zero move previews too
    CHECK(r.lp.previewing() && r.lp.transport() == ouro::Transport::Stopped);
    const auto o = r.capture(24000 + 2000);
    CHECK(maxAbsDiff(slice(o, 200, 23000), slice(base, 200, 23000)) < 1e-5f);   // the loop from its start
    CHECK(peak(slice(o, 24000 + 300, 26000)) < 1e-6f && !r.lp.previewing());     // one pass, then silence
}
static void stoppedEndMovePlaysTheSeam() {
    // moveTrim(1, 0) on a 2 s loop: the first sample out is loop position len − 48000 (± fade), and position 0
    // follows at sample 48000 of the capture.
}
static void aPressEndsThePreviewFirst() {
    // During a preview, pressRec(1) starts a recording onto the loop as from stopped today (state Recording after the
    // start), and previewing() is false.
}
```

- [ ] **Step 2: Run, watch it fail. Step 3: Implement** (a branch in `process()`'s stopped path, only while
  `previewing()`). **Step 4: Run** `make test`: all pass.
- [ ] **Step 5: Commit**: "engine: a stopped trim plays a preview (start, or the seam), once"

---

### Task 4: Reading any WAV, resampling, and the file list

**Files:**
- Create: `plugins/MentalLooper/pieces/AudioFile.hpp` (decoder and resampler), `plugins/MentalLooper/pieces/FileList.hpp`
- Test: `tests/test_audiofile.cpp`

**Interfaces:**
- **`class WavDecoder`:** `bool open(const std::string&)`, `uint32_t rate()`, `uint32_t channels()`,
  `uint64_t frames()` (0 while unknown: streamed), and `uint32_t read(float* mono, uint32_t n)` (frames read; 0 at the
  end).
- **`class Resampler`:** `void reset(uint32_t inRate, uint32_t outRate)`, plus `uint32_t process(const float* in,
  uint32_t n, float* out, uint32_t cap)`, which consumes all `n` and returns the frames written. Then `uint32_t
  flush(float* out, uint32_t cap)`. Use a windowed sinc of 32 taps or more; equal rates copy.
- **`std::vector<std::string> scanAudioFiles(const std::string& root, const std::string& skip)`:** the sorted paths
  (case-insensitive by path), at most 999. Plus `std::string audioFilesDir()`, the parent of `piecesDir()`.

- [ ] **Step 1: Write the failing tests:**

```cpp
static void readsEveryFormatToTheSameSamples() {
    // writeTestWav(path, fmtTag, bits, channels, rate, samples) writes a file; for each of (PCM, 8), (PCM, 16),
    // (PCM, 24), (PCM, 32), (FLOAT, 32), (FLOAT, 64), and EXTENSIBLE with PCM 24 and FLOAT 32: a 0.5 amplitude 1 kHz
    // sine reads back within its quantisation (8-bit: 1/128, 16: 1/32768, ...). Stereo with L = s, R = -s reads 0;
    // L = R = s reads s.
}
static void streamedDataSizeReadsToEof() {            // Review Focus 1
    // data size 0xFFFFFFFF, and 0, with 1000 frames after it: read() returns 1000 frames in total; a LIST chunk of
    // odd size before fmt is skipped.
}
static void junkAndTruncatedFilesFailCleanly() {
    // not RIFF, RIFF without fmt, fmt with tag 2 (ADPCM): open() is false; a data chunk cut short reads what is there.
}
static void resamples44100To48000Cleanly() {
    // a 1 kHz sine at 44.1 kHz, 2 s: the output has 96000 ± 64 frames; its middle second matches a 48 kHz sine of
    // the same phase within 1e-3 and its RMS within 0.1 dB.
}
static void listSkipsTheSlotsAndSorts() {
    // a temp root with a.WAV, B/c.wav, b.txt, "Mental Looper"/01/A1.wav: scan returns {a.WAV, B/c.wav} as full paths.
}
```

- [ ] **Step 2: Run, watch it fail. Step 3: Implement.** No `exit()` or exceptions out of `read`. `_WIN32`: `open`
  fails, and `scan` returns empty, as `PieceFile` does. **Step 4: Run** `make test`: all pass.
- [ ] **Step 5: Commit**: "pieces: read any common WAV as mono, resample it, list the user's audio files"

---

### Task 5: Loading a file into an empty session (engine and worker)

**Files:** Modify `plugins/MentalLooper/dsp/Looper.hpp` and `plugins/MentalLooper/pieces/PieceWorker.hpp`; Test
`tests/test_trim.cpp` and `tests/test_worker.cpp`

**Interfaces:**
- **Engine:**
  - `bool canImport() const`: true when every track is empty, or when the only recording is an open file trim.
  - `void importFileEnd(uint32_t len)`: lent, after `importBegin` and `importTrack(part(), 0, ..)`. The trim opens with
    `file` true, lo 0, hi `len`, the window [0, min(len, maxRec_)] rounded to whole bars as in Global Constraints. The
    track plays from its start once restarted.
- **Peaks:** `uint32_t trimPeaks(uint8_t* cols, uint32_t n) const` returns the revision. It fills max-abs per column
  over [lo, hi), from a per-1024-sample summary kept as raw audio is written (recording, pre/post-roll,
  `importTrack`). `uint32_t trimRevision() const` changes whenever the summary or the window does.
- **Worker:**
  - `void startFileLoad(uint32_t gen, int index)`. Results: `Result::FileLoaded`, `Result::NotAudio`,
    `Result::ListChanged`.
  - `uint32_t listGeneration() const`, `int listCount() const`, `const char* listName(int i) const`: names relative to
    `audioFilesDir()`, from a double-buffered `char[999][64]` published by generation.
  - `void requestRescan()`.
  - `float progress()` covers file loads too.
  - The job converts in chunks (decoder → resampler → `importTrack`) and checks `halt_` between chunks.

- [ ] **Step 1: Write the failing tests.**
  - `test_trim.cpp`, `importedFileBecomesATrimmableLoop`: `importBegin`; `importTrack` of 30000 samples;
    `importFileEnd(30000)`, `restart()`, a pass. Then `trim().file`, `lo == 0`, `hi == 30000`, `loopLength() == 30000`,
    and the image equals the samples. `moveTrim(0, 1000)` works as in Task 2.
  - `test_trim.cpp`, `canImportOnlyWhenEmptyOrAnUntouchedImport`: true on a fresh rig and after an import; false after
    a recording, and after an overdub on the import.
  - `test_worker.cpp`, `fileLoadsThroughTheWorker`: a temp `MOD_USER_FILES_DIR` with `Audio Loops/x.wav` (16-bit
    stereo, 44.1 kHz, 1 s). The worker lists 1 entry, `x.wav`. After `startFileLoad(gen, 1)`, lending the engine and
    polling: `FileLoaded`, and `loopLength()` is 48000 ± 64.
  - `test_worker.cpp`, `importFailsCleanlyWhenThePoolRefuses` (Review Focus 2): a pool of 1 s and a 3 s file give
    `Result::LoadError`, and the engine is empty.
  - `test_worker.cpp`, `longFileLoadsItsFirstFiveMinutes`: at a session rate of 1000 Hz (5 min = 300000 samples), a
    301000-frame WAV at 1000 Hz loads with `loopLength() == 300000` and `trim().hi == 300000`.
  - `test_trim.cpp`, `importRoundsToTheNearestBar`: with Sync on and a grid of 96000, `importFileEnd(150000)` gives
    `loopLength() == 192000` (1.56 bars rounds to 2), with `trim().hi == 192000`: the window may run past the file's end
    into silence when the rounding goes up. `importFileEnd(140000)` gives 96000 (1.46 rounds to 1). The image's
    samples 150000–192000 read 0.
- [ ] **Step 2: Run, watch it fail. Step 3: Implement. Step 4: Run** `make test`: all pass.
- [ ] **Step 5: Commit**: "engine, pieces: load a WAV into an empty session as a trimmable first loop"

---

### Task 6: The ports, the knobs, File, the value text and the Trim widget

**Files:**
- Modify: `plugins/MentalLooper/MentalLooperPlugin.hpp`, `plugins/MentalLooper/hmi/HmiBridge.hpp`,
  `plugins/MentalLooper/hmi.ttl.in`
- Create: `plugins/MentalLooper/hmi/TrimWidget.hpp`
- Test: `tests/test_plugin.cpp`, `tests/test_hmi.cpp`, `tests/test_widget.cpp`, `tests/lv2/test_lv2_hooks.cpp`

**Interfaces:**
- **Ports:** `kParamFile`, `kParamTrimStart`, `kParamTrimEnd` come right after `kParamPiece`, with symbols `file`,
  `trim_start`, `trim_end` and names `File`, `Trim Start`, `Trim End`. Ranges as in Global Constraints. Every later
  index moves by 3.
- **Knob decoding:**
  - Each block, `d = value − previous` for Start and End. Each unit of |d| is one click; a block counts at most 16.
  - The step per click is `kTrimStepMs · accel`. `accel` doubles for each `kTrimFastClicks` clicks within the last
    `kTrimWindowMs`, up to `kTrimMaxAccel`. These four constants sit together at the top of the plugin class, as
    `1.0 ms`, `4`, `120 ms` and `512`, to be tuned on the Dwarf.
  - Then `moveTrim(edge, ±samples)`. During a load, Start and End changes are dropped. At the first run, they're only
    taken as the baseline.
- **File:**
  - Samples since the last change, `fFileRest`. When that passes 0.5 s, File > 0, the file wasn't already loaded at
    this value, `canImport()` holds and the worker is idle: `startFileLoad(gen, File)`. The engine is lent the way a
    piece load lends it.
  - On `FileLoaded`: restart (with Sync, on MOD's next bar line, as a press while stopped does).
  - Turning File asks for a rescan when the list is older than 3 s.
  - When `canImport()` is false, File shows `CLEAR FIRST` on the widget's status line for 2 s. A failed load shows
    `NOT A WAV` (`NotAudio`) or `LOAD ERROR` until File moves; `ListChanged` retries silently after the next rest.
- **HMI:**
  - `HmiPort` gains `kHmiFile`, `kHmiTrimStart`, `kHmiTrimEnd`, and `HmiView` gains `trimOpen`, `trimFile`,
    `startUs` and `endUs` (int, microseconds offset or time).
  - Labels: `File`, `Start`, `End`. Value text per Global Constraints. The fingerprint changes with each.
- **Widget:**
  - Symbol `trim`, kind 3: 96–128 × 16–37, natural 128 × 37, Mono1.
  - `TrimView { bool open, loading; const uint8_t* cols; int startCol, endCol; const char* line; }` and
    `size_t renderTrimWidget(const TrimView&, uint16_t w, uint16_t h, uint8_t* bits)`.
  - Waveform rows 0–27 as a symmetric envelope, the window bright and the outside dotted, one-pixel marks at the
    edges. The line at rows 30–36 shows the name or `TAKE` and the length, or the status.
  - The plugin caches columns by `trimRevision()`.

- [ ] **Step 1: Write the failing tests.**
  - `test_plugin.cpp`:
    - `layout()`: the new symbols and ranges, the shifted indices, and the count.
    - `trimKnobsDecodeDirectionAndSpeed`: one click every 200 ms moves 1 ms each. 16 clicks in one block move more than
      16 ms. A decreasing value moves the other way.
    - `fileLoadsAfterRestOnlyWhenEmpty`: with a recorded loop, File does nothing and the status is `CLEAR FIRST`.
    - `fileFlurryLoadsOnlyTheLastAfterRest` (Review Focus 4): File 1 → 2 → 3 within 0.3 s, during a load; only file 3
      loads in the end.
    - `activateEndsTrimAndFileLoad` (Review Focus 3).
    - `savedTrimValuesDoNothingAtLoad`.
  - `test_hmi.cpp`, `trimValueText`: `-` while closed, `+0.012 s` after a recording's move of 576 samples at 48 kHz,
    `1.482 s` for a file.
  - `test_widget.cpp`, `trimWidgetDraws`: an all-zero `cols` with marks at columns 10 and 100 lights exactly those
    columns in rows 0–27, and the line text appears.
  - `test_lv2_hooks.cpp`: the port indices move by 3; the TTL declares widget `trim`.
- [ ] **Step 2: Run, watch it fail. Step 3: Implement. Step 4: Run** `make test && make test-lv2 && make test-modgui`:
  all pass.
- [ ] **Step 5: Commit**: "plugin: File, Trim Start and Trim End, their value text, and the Trim widget"

---

### Task 7: Docs, the whole suite and the Dwarf

- [ ] **Step 1: The manual.** Add a "Trimming the first loop, and starting from a file" section, written for a musician:
  - the controls (page 2, second set of knobs) and the widget;
  - when the trim opens and closes, and that Rec > Dub closes it;
  - the formats accepted.

  Also mention the feature in the README's features list. Run `make manual`; the PDF may grow by a page.
- [ ] **Step 2:** Run `make test && make test-lv2 && make test-modgui && make dwarf-build`. All pass.
- [ ] **Step 3: The Dwarf bench** against `main` (as in the pan plan), both Sync modes. Expected: within noise. If the
  Dwarf is unreachable, record that the bench is still owed.
- [ ] **Step 4: Tuning with the user on the Dwarf.** This needs them: the speed constants, the widget, a 44.1 kHz stereo
  WAV, fixing a loop closed late. Note what changed.
- [ ] **Step 5: Commit**: "docs: trimming the first loop, and starting a session from a file"

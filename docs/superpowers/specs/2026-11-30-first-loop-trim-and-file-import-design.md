# Trimming the first loop, and starting a session from a file (design)

Agreed in conversation on 2026-11-30. Follows the user's question of 2026-11-24 about "importing a user-provided wav file
into a track instead of recording it to kick-start a looping session". Saved pieces listed it under Later.

## Why

Two things, one tool:

- **Start a session from a prepared sound.** A loop made at home (a drum pattern, a chord bed) goes into the first track
  instead of a live recording, and the session builds on it.
- **Fix the loop point.** A first loop closed a little early or late doesn't loop cleanly. Moving its start and end by
  milliseconds, and hearing the result, fixes it without recording again.

The model is the Teenage Engineering K.O. sampler: one knob moves the start, another the end, and every move plays what
you'd keep. On the Dwarf, the screen shows the waveform while you trim.

## Goals

- **Trim the first loop** with two knobs, Start and End, on the Dwarf alone, by ear and with the waveform on screen.
- **Extend in both directions:** the start can move up to 1 s before the first press, the end up to 1 s after the
  closing press.
- **Load a WAV into an empty session** by turning a File knob, on the Dwarf alone, with the file names on screen. The file
  plays at once and can be trimmed like a recording.
- **The usual playing procedure is untouched.** A player who never touches the new knobs sees no difference.

## Non-goals (later, in this order)

- **Stereo tracks.** Every track stays mono; a stereo file is mixed to mono on load, so it can still be panned. Stereo
  tracks are the next design: they touch recording, overdubbing, undo, saving pieces and memory.
- **MP3 files.** One small public-domain decoder (minimp3) would do it; it can come any time after.
- **Editing any track at any time.** Only the first loop, while it is the only recording (see "When the trim is open").
- **Importing into a session that already has loops** (fitting a sample to an existing loop length).
- **Undo of a trim.** Trimming is previewed as you go; there is nothing to confirm or undo.
- **Choosing files in MOD's web interface.** The web interface shows the File knob as a number only.

## Anti-goals

- **A different first-loop workflow** for someone who doesn't trim: B and C, recording, closing and the loop's sound
  stay as they are.
- **A bumped knob destroying a take:** the File knob never replaces a recorded loop.
- **Clicks at the loop point** after a trim, or while trimming.
- **Audio glitches or CPU growth:** no file I/O, allocation or long scans on the audio thread; no per-sample cost for a
  player who doesn't trim, beyond what the bench shows to be noise (the CPU rule).

## Constraints

- **Real-time safety, as saved pieces:** all file reading runs on the plugin's background thread (`PieceWorker`'s
  thread); the audio thread only hands off and takes results.
- **The Dwarf's controls** (from its firmware, see the looper design): each knob has one control per set of knobs
  (subpage); a knob bound to a turning control ignores presses; footswitches are per page, not per subpage. Page 1 is
  full. Page 2 (pieces) has its first set of knobs taken (Slot, Save, Load) and its footswitches free.
- **No LV2 state**, as for saved pieces: the plugin finds and reads files itself.
- **Memory:** about 575 MB free on the Dwarf with a pedalboard; the extra seconds and the waveform summary must be small.
- **Backward compatibility is not a goal** (beta): port indices may change; existing port symbols stay.

## Approaches considered

**How the trim knobs reach both big moves and millisecond moves** (the main choice):

1. **Coarse/fine switched by pressing the knob.** Not possible: a Dwarf knob bound to a turning control ignores presses,
   and putting the switch on a footswitch needs a new page (footswitches are per page). Dropped.
2. **Speed-sensitive knobs (picked by the user).** The plugin reads each change of the knob's value only for its
   direction and speed: slow turning moves 1 ms per click, fast turning moves in growing jumps. The port has a huge
   range, so the knob never reaches an end, and the plugin never sets the knob back, so nothing depends on how the Dwarf
   shows plugin-set values. The speed curve needs tuning on the hardware.
3. **Fixed steps** (for example 10 ms across the whole file): either crossing a long file takes too long or the steps are
   too coarse for a clean seam. Dropped.

**How to pick a file:** MOD's web file chooser (needs LV2 state and works only with the web interface open), or the
plugin listing the files itself, chosen with a knob on the Dwarf. The user chose **the Dwarf alone**.

**How to load the chosen file:** a press would need a free knob or footswitch on that page. The user chose **loading by
turning File**: the file loads once the knob rests, like browsing samples on the K.O.

**What can be edited:** any track at any time, or only the first loop while nothing depends on its length. The user chose
**the first loop only**, and only on a loop nothing else has been recorded against.

## Behaviour

### When the trim is open

- **It opens** when the first loop closes, however it closes (B, Length, max length, memory full, Stop/Play, C's
  double-tap, MOD's transport stopping), and when a file loads into an empty session.
- **It stays open** while that loop is the only recording in every part and has a single layer.
- **It closes for good** at the first of: an overdub on it, a recording on any other track, an undo or redo on it,
  clearing it, a switch to an empty part (its copy is a second recording), B's double-tap (new part), or loading a
  piece. A one-press handover (B with another track selected, closing the first loop and starting that track) closes it
  at once: the new track depends on the loop's length. With After Rec = Rec > Dub, the overdub that starts as the loop
  closes closes the trim too, so only imported files can be trimmed with that setting (the user's choice: keeping the
  trim through that overdub would mean overdub layers recorded against a window that can still move). Muting, volume, pan, Stop/Play and Sync do not close it.
- **A piece loaded from a slot is never trimmable.** *My call: the slot holds no extra audio around its loops.*
- **While closed, Start and End do nothing** and their value text shows `-`.

### What the trim moves

- **A recording:** the looper keeps the second before the first press (from the input history, grown from 250 ms to 1 s)
  and keeps recording, unheard, for 1 s after the closing press. Start moves within [first press − 1 s, End − 100 ms];
  End within [Start + 100 ms, closing press + 1 s]. The 100 ms is the existing minimum loop.
- **A file:** Start and End move within the file, from 0 to its length.
- **The loop length** is End − Start, at most the maximum loop length (5 min).
- **With Sync = Bars and a tempo from MOD** (playing or not), End keeps the loop a whole number of MOD's bars, at
  least one: End moves bar by bar, Start moves freely. With Sync off or no tempo, End moves freely. Turning Sync on
  while the trim is open changes nothing until End next moves. *My call: Sync promises loops of whole bars; nothing
  should jump under the player.*
- **The seam stays click-free** as today's loop point is: the loop's end blends into its start, using the audio past End
  where there is some (the extra second, or the rest of the file), else a short fade.

### What you hear while trimming

- **While the loop plays:** the loop itself changes. A new Start or End takes effect at the top of the next pass, so the
  pass plays through and the next one plays the new seam. *My call: a jump mid-pass would break time with MOD's grid.*
- **While stopped:** each move plays a preview of the loop on its own. The preview is a separate audition: the looper
  stays stopped, and B, C, Stop/Play, MOD's transport, the click, the LEDs and the face behave as when stopped; any of
  them ends the preview first. *My call: the usual procedure is untouched.* The preview:
  - moving Start plays from the new start;
  - moving End plays the last second before the new end and runs on into the start, so the seam itself is heard;
  - after either, the trimmed loop keeps looping until a trim knob moves again or after one pass. *My call: the
    preview stops by itself, so a stopped looper doesn't start playing for good from a knob.*
- **Stop/Play while stopped starts the trimmed loop** as it does today.

### The knobs

- **Start and End are speed-sensitive** (Approaches, option 2): integer ports with a range so large the knob never reaches
  an end; the plugin acts on each change: its direction, and a step that grows with how fast the clicks come (1 ms per
  click when slow). The speed curve is a few constants in one place, tuned on the Dwarf.
- **Their value text on the Dwarf** shows where the point is: for a recording, the offset from the press, e.g.
  `-0.012 s` (0 = where you pressed); for a file, the time from its start, e.g. `1.482 s`. *My call: for fixing a loop
  point, "how far from my press" is the useful number.*
- **File** is an integer, 0 (none) to 999, stepping through the file list. Its value text shows the number; the screen
  shows the name.
- **Ports** go before Bypass (change tracking), in the Pieces group. Their saved values mean nothing: when a pedalboard
  loads, File loads nothing (the pedalboard's piece loads as today) and Start/End take their values as the baseline.

### Loading a file

- **The list:** WAV files (`.wav`, any case) in `/data/user-files/Audio Loops` and its subfolders, except Mental Looper's
  own slot folders (`Audio Loops/Mental Looper`), sorted by path, up to 999. The background thread builds it; it is
  rebuilt when File is turned and the list is more than a few seconds old, so files uploaded with MOD's file manager
  appear without reloading the pedalboard. *My call: the folder MOD keeps for loops.*
- **When File acts:** after the knob has rested for about half a second, only while the session is empty, or while its
  only track is a file loaded since and still trimmable (it is replaced). Otherwise File does nothing and the screen says
  why (`CLEAR FIRST`). File 0 loads nothing.
- **Formats:** WAV with PCM 8, 16, 24 or 32 bit, or float 32 or 64 bit, including WAVE_FORMAT_EXTENSIBLE. Any number of
  channels, mixed to mono by averaging. Any sample rate, converted to the session's on load, without audible aliasing or
  dulling for 44.1 to 48 kHz. *My call: the formats a DAW or a phone exports.*
- **Length:** a file longer than the maximum loop length loads its first 5 minutes; the screen says so.
- **What happens:** the looper stops (Instant), the background thread reads and converts the file into track 1 of the
  current part, then the loop plays from its start, the whole file as the loop (Start 0, End its length), with the trim
  open. With Sync = Bars and a tempo from MOD, End snaps to the nearest whole number of bars (at least one); with MOD
  playing, the loop starts on the next bar line. *My call: nearest, so a four-bar file a sample short after
  converting stays four bars.* While it loads,
  the dry signal passes as during a piece load.
- **Errors** (not a WAV, a format above it can't read, a read error) leave the session empty and show on the screen.

### The screen

- **A Trim widget** (a new aLabs widget, placed above the knobs of page 2's second set): the waveform of the whole take or
  file, the trimmed region bright and the rest dim, marks at Start and End; a line with the file name or `TAKE`, and the
  loop length. While loading: the file name and progress; on an error: the reason. With the trim closed: the file list
  entry under File, or `-`.
- **Its waveform** comes from a small summary (a min/max per screen column) computed when the take closes or the file
  loads, never by scanning the audio on the audio thread.

### Saving

- **A piece saved while the trim is open** holds the loop as trimmed at that moment; saving does not close the trim.

## Left to the builder

- How the take's extra seconds and the trim window are stored (an offset into the track's buffer, or the window made the
  track when the trim closes), within: no allocation or long copy on the audio thread, and the closing must not glitch.
- How the buffer makes room for 1 s before and after a take of the maximum length (the slack is 1 s today).
- The seam blend's length and shape (today's Tail setting is the obvious one).
- The resampler (a short windowed sinc is enough), the WAV reader's structure, and the file scan.
- The speed curve's constants, then tuned on the Dwarf with the user.
- The Trim widget's exact layout within the sketch below.

```
 [ Trim widget: waveform, | start / end | marks, file name or TAKE, length ]
  knob 1: File (loads after a pause)   knob 2: Start   knob 3: End        (page 2, second set of knobs)
```

## Checks

- Engine: the 1 s before and after a take are kept; Start/End move within their ranges and set the loop length; the trim
  closes on each event listed and not on the others; Sync keeps whole bars; the seam is click-free (max step test) for a
  recording and a file; a stopped preview plays the start, then the seam, and stops after a pass.
- Files: each format above reads to the right samples (16/24/32-bit int, float 32/64, extensible, stereo mixed to mono);
  44.1 kHz converts to 48 kHz with the sine test's error and level within bounds; a file over 5 min loads its first 5;
  junk and truncated files fail cleanly; the list skips the slot folders and sorts by path.
- Plugin: the knobs' direction and speed decoding; File acts only after the rest and only on an empty session or an
  untouched import; the ports' saved values do nothing at load; the value text shows `-` while closed.
- CPU: the bench, x86 and the Dwarf, against main: within noise for a player who doesn't trim.
- The Dwarf, with the user: the speed curve, the widget, a 44.1 kHz stereo WAV, fixing a loop recorded late.
- Manual: the Trim section (page 2's second set of knobs, the widget) and README.

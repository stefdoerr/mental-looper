# Stereo tracks (design)

Agreed in conversation on 2026-12-01. The trim design (2026-11-30) listed stereo tracks as the next design. Still in
beta: backward compatibility is not a goal, but existing port symbols stay.

## Why

To loop stereo sources in stereo: a stereo synth, or a stereo reverb, chorus or ping-pong delay ahead of the looper.
Today the input is mono and the width of such a source is lost. A guitar going straight in should cost what it costs
today: stereo only where there is a second signal.

## Goals

- **A stereo input.** The looper takes two inputs, left and right.
- **Each take is stereo only if it needs to be.** Every take records both sides. When it ends, a right side that was
  silent or the same as the left is dropped and the track is mono; otherwise the track is stereo.
- **Nothing at the start of a take is lost** by that decision: the take is recorded in stereo and decided afterwards
  (the user's choice over switching to stereo during the take).
- **A mono session costs what it costs today,** in memory and CPU.
- **An existing pedalboard** (only the first input wired) behaves exactly as today.

## Non-goals

- More than two input channels.
- A manual mono/stereo switch per track. Detection is automatic; the screen mark (below) makes it visible.
- Per-track input select (two instruments on two inputs), parked in the footswitches design. Unchanged.
- Width control, or a pan knob for dry or the click.

## Anti-goals

- **Xruns on the Dwarf.** Stereo tracks read and mix a second buffer. Run the bench on the Dwarf before and after with
  4 mono tracks (must be within noise of today) and 4 stereo tracks with a part crossfade (must not xrun).
- **Long scans on the audio thread** at the end of a take: no walking a whole take or delta in one block.
- **A guitar that suddenly plays in one speaker.** A mono source on the first input alone, the second input empty, must
  stay centred in the tracks and in dry.

## Constraints

- Real-time safety as everywhere: no allocation, locks or I/O in `process()`.
- About 575 MB free on the Dwarf with a pedalboard (trim design). The pool's size stays as it is (see Memory).
- GCC 4.9 for the Duo and Duo X toolchains (no default member initialisers in brace-initialised structs).

## Approaches considered

- **Record both sides, decide when the take ends (picked by the user).** Nothing at the take's start is lost; the
  cost is that a take holds both sides in memory while it runs. Memory stays doubled only for tracks that end up stereo.
- **Start mono, switch to stereo during the take** when the right side first differs. Uses no extra memory while
  recording, but a right side that was silent while the left played and then came alive (a ping-pong delay's first
  echo) needs special cases to rebuild what came before. Dropped for that.
- **Every track always stereo.** Simplest, but doubles memory for every session, including mono ones. Dropped: a
  guitar-only session should cost what it does today.
- **A manual mono/stereo switch per track.** One more control on a full Dwarf page, and a forgotten switch loses the
  width. Dropped.

## Behaviour

### What counts as "mono"

Over a take (a recording, or one overdub layer), with `in1` and `in2` the two inputs and `floor` = `kSilenceFloor`
(about −66 dB, the auto-record silence floor):

- **Right silent:** `|in2| <= floor` for every sample of the take.
- **Right same:** `|in2 - in1| <= floor` for every sample of the take.
- The take is **mono** if either holds for the whole take, else **stereo**.

Two flags per take, two compares per sample while writing; no scan afterwards. *My call: the floor.* A noisy second
input above the floor makes takes stereo; the screen mark shows it.

A mono take's sound is `in1` (the left input): with the right silent that is the source; with the right the same,
either side is. A take with only the right input sounding (left silent) is stereo and plays right-only. *My call: MOD's
convention is that a mono source goes into the first input.*

"The end of a take" is after its last write: the first loop's tail (`tailEnd`), a punch-out fade, a close for max
length or full memory, a stop, a clear (nothing to decide).

### Tracks

**The right buffer always holds what the right side should sound like.** Takes and overdubs often run longer than one
pass, and the playhead then plays what the same take wrote a pass earlier, before the end-of-take decision. So during a
take the right side is written as the decision would come out *so far*:

- **While the right input has stayed silent in this take,** the right buffer gets `in1` (a mono take goes to both
  sides).
- **From the first sample the right input rises above the floor,** the right buffer gets `in2`. What it got before
  (the copy of `in1` while the right was silent) is taken back out. For an overdub that is a pending op, applied as the
  playhead passes, the way an undo is applied, never in one block (anti-goal). For a recording (the first loop, or onto
  the loop) none of the take has been heard yet, so its right side simply starts again empty. The right input below the floor before that point is
  lost, which is inaudible.
- **A track plays its right buffer whenever it has one,** including during a take. The right buffer holds the
  correct right side at every moment, so a track switching from mono to stereo mid-take sounds seamless: no crossfade,
  no wait for the take's end. *My call, from the reviewer's question; settles what is heard during a long overdub.*

Then, per kind of take:

- **A recording** (first loop, or onto the loop) writes `in1` to the left buffer and the right side as above. At its
  end: mono → the right buffer's blocks go back to the pool and the track is mono (the right buffer differed from the
  left by at most the floor, so dropping it is inaudible); stereo → the track is stereo.
- **An overdub on a mono track** starts the right buffer as a copy of the left (shared blocks: no memory until written)
  and writes the right side into it as above, with its own undo delta. At the layer's end: mono → the right buffer and
  its delta go back, the track stays mono; stereo → the track is stereo.
- **An overdub on a stereo track** writes `in1` left and the right side as above. A mono overdub (right silent) so
  reaches both sides as it is recorded. At the layer's end, right silent or right same: the right delta equals the left
  delta and may be dropped (undo subtracts the left delta from both sides). *Builder's call whether to do this; it only
  saves undo memory.*
- **Undo of the overdub that made a track stereo** makes it mono again once its pending op has applied (the right
  buffer goes back to the pool). **Redo** makes it stereo again (right buffer shared from the left, then the right
  delta applied).
- **Clear** empties both sides; the track is mono.
- **Everything that copies or moves a track carries both sides and the flag:** copy on entering an empty part, B's
  double-tap (new part), the save snapshot, part switches, evicting undo layers into the base (`baked`), fold ops.
- **Back-dating and the trim's raw take** keep both sides: the input history ring and the raw first-loop buffer get a
  right side. The trim widget's waveform shows the louder side per chunk.
- **The first loop is decided once, over the take itself** (its back-dated start and its tail included, not the trim's
  margins: right-side sound only in a margin would turn a guitar-only take stereo with a silent right). An imported file
  is decided over the whole file. A trim never re-decides: a mono first loop frees the raw take's right side when it is
  decided; a stereo one stays stereo whatever the window. The raw take's right side follows the same rule as the
  track's (the left copy while the right is silent, cleared when it comes alive), so trimming into a margin gives the
  right side what the track would have. *My call: a re-check after each trim move would have to be spread over many
  blocks for a gain of some memory at most.*

### The mix

- **A mono track** plays as today: its buffer through the pan gains, left and right.
- **A stereo track** plays its left buffer through the left pan gain and its right buffer through the right pan gain.
  The pan knob then acts as balance on the same constant-power curve: centred, each side at −3 dB (`kCentre`), the
  same level as a mono track of the same source; hard right, the right side at 0 dB and the left silent. *My call: it
  reuses the existing gains, and a near-mono stereo take sounds as loud as its mono version.*
- **Crossfades** (part switch, retrigger) and the soft clip keep the sides apart, as today.
- **Dry:** left from `in1`, right from `in2`, both at −3 dB, once the second input has ever been above the floor;
  until then `in1` on both sides, as today. The change crossfades over the ramp time and is sticky until the plugin is
  reloaded. *My call: an existing pedalboard with the second input unwired keeps today's dry. Known limit: unplugging the
  second input mid-session leaves dry left-only until a reload.*
- **Auto-record** fires when either input crosses the threshold.

### Memory

- **The pool keeps its size** (kTracks full-length tracks plus the undo budget, halving on failure). A stereo track
  uses twice the blocks; a stereo first take reaches "memory full" sooner on a small pool. *My call: reserving twice
  as much does not fit the Dwarf's free memory.*
- **A take holds both sides while it runs** (agreed with the user). The right side's blocks go back at its end when it
  is mono. On a pool that was halved at init, a first take reaches "memory full" at about half today's length.
- **Undo budget:** a running take's right-side undo blocks do not count against the undo budget; they start counting
  when the take ends stereo (they are dropped when it ends mono). So a long overdub in a mono session evicts old undo
  layers no earlier than today. *My call, from the reviewer's question.* Once kept, both sides' undo blocks count.
  A refused right-side block is handled like a refused left-side one (the layer is lost, as today's `dub.lost`).
- **Loading a piece** budgets both sides of stereo tracks.

### Ports and the pedal

- **Inputs: `audio_in_1` (left) and `audio_in_2` (right)** in a stereo port group. `lv2_audio_in_1`'s symbol stays.
  VST3/CLAP get the same layout. `DISTRHO_PLUGIN_NUM_INPUTS` becomes 2.
- **The modgui face** needs no change: its template lists every input, so a second jack appears. Regenerate the
  screenshot.

### Pieces and files

- **Pieces:** a stereo track saves as a 2-channel float32 WAV, a mono track as today's 1-channel WAV. The loader takes
  the channel count from each WAV's header. Old pieces load as mono. *My call: no piece.txt change; the WAV says it.*
- **File import:** a stereo file loads as a stereo track, unless its channels are silent/same by the rule above, then
  mono. Files with more than two channels are averaged to mono, as today. *My call.*

### The Dwarf screen

- **Each stereo track shows a mark** in the loop widget, visible at a glance, without moving the existing elements.
  Where and what is the builder's call; render it in the widget test and show the user before shipping.
- Nothing else on the screen changes.

## Left to the builder

- Data layout: a second `TrackBuf` per track and a second `Delta` per layer, or another shape, as long as a mono track
  costs no extra memory and no measurable CPU (bench).
- How a mono track reads in the mix without a per-sample cost (a branch, or a right-side pointer set on state changes).
- The stereo mark's look and place.
- Port indices (only symbols matter).

## Checks

- **Engine:** a take with the right silent ends mono and frees the right blocks; with the right the same, mono; with
  a different right, stereo, its first samples included. During a multi-pass overdub, a mono overdub on a stereo
  track is heard on both sides from its second pass, and a stereo overdub on a mono track is heard in stereo; a right
  input that comes alive mid-take leaves no copy of the left before that point. A long overdub in a mono session
  evicts no more undo layers than today. An overdub on a mono track: mono stays mono, stereo makes it
  stereo; undo makes it mono again, redo stereo again. An overdub with the right silent on a stereo track reaches both
  sides. Copy on entry, new part, snapshot and part switches carry stereo. A stereo track centred gives each side at
  −3 dB; hard right gives the right at 0 dB and the left silent. Dry stays centred until the second input sounds, then
  goes stereo with a ramp. Auto-record fires on either input. Back-dating and the trim's raw take keep both sides.
- **Memory:** a mono session uses the same blocks as before; a stereo track twice.
- **Pieces:** stereo and mono tracks round-trip; an old piece loads mono.
- **Files:** a stereo file loads stereo; a file with identical channels loads mono.
- **Plugin:** two inputs with the right symbols and group (unit test and LV2 test). An unwired second input behaves as
  today.
- **Bench on the Dwarf, with the user:** 4 mono tracks vs today (noise); 4 stereo tracks with a part crossfade (no xrun).
- **Manual and README:** "mono in" becomes stereo in, the stereo rule, the screen mark. The PDF keeps its page count.

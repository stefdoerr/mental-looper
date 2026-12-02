# Design: the studio face (waveforms on MOD's pedalboard)

Mockup: `2026-12-02-studio-face-mockup.html`, next to this file. Open it in a browser (it loads the face's fonts and
title from `plugins/MentalLooper/modgui/`). It is animated: track 3 records a three-loop take, overdubs it once, then
plays; track 2 is stereo and two loops long. **The mockup wins on any look value** (sizes, colours, spacing) that this
text doesn't state. The two buttons under the pedal compare long-take scales: **A is chosen**, B is kept for reference.

## Why

Today's face (`docs/superpowers/specs/2026-11-25-mental-looper-face-design.md`) is fun but not useful while playing: it
shows one progress bar for the selected track and a head. The user wants a looper view like the "Loop Studio" modgui
they showed (a reference, not something to copy): all four tracks of the current part on screen as **live waveforms
with playheads**, the recording visible as it happens, and **pages** to move between the parts. It should keep the
Mental Looper look (acid yellow, pink halftone, cut-out title, black keys in Anton, the Mohawk head).

The user is the person playing on MOD (MOD Desktop or the Dwarf's web UI). Success: a glance at the face tells them
what is on every track, where each is in its loop, what is being written right now, and which part plays next.

## Goals

- A new face, replacing today's, with two views switched in the header: **TRACKS** (performance) and **SONG**
  (arranging). The face is the same size in both (about 760 × 551 px).
- TRACKS: four lanes (tracks 1–4 of the current part), each with a waveform, a playhead, its state, ON/OFF, and
  volume and pan.
- Waveforms update live while recording and overdubbing, show stereo tracks as stereo, and show the combined sound
  after an overdub.
- SONG: the 16 song steps as a 4 × 4 grid with an editor that gives more control than today's strip (part, repeats,
  insert, delete, song on/off).
- The head stays, small, in the header, behaving as today.
- A new data channel from the plugin to the face carrying waveform peaks (approach 1 below).

## Non-goals

- A native UI for desktop DAWs (VST3/CLAP/LV2 outside MOD). They keep having no UI.
- Viewing a part's waveforms without switching to it. The pages are the parts, and flipping a page asks the engine to
  switch part (queued as today).
- Changes to the engine's behaviour, the Dwarf display (HMI), the LEDs or the footswitch logic. The new output only
  reports what the engine has.
- Settings, saved pieces, Sync, Click and the trim on the face. They stay in MOD's settings panel and on the Dwarf.
- Keeping today's face as an option. It is replaced (the user chose this over a toggle).

## Anti-goals (failure even if it works)

- **Dropouts.** Nothing in `run()` may allocate, lock or scan whole tracks. Peak work on the audio thread is a few
  operations per sample per track at most, and the outgoing message is forged into memory taken before `run()`.
- **A sluggish pedalboard.** The face redraws only what moves; with several Mental Loopers on one board, MOD's UI must
  stay responsive. Messages to the face are capped in rate.
- **Waveforms that lie.** After an undo, redo, clear, part switch, piece load or file load, a waveform must not keep
  showing audio that is no longer there (a short catch-up is fine, a stale lane is not).
- Keys that stick or presses lost to a short tap: keep today's momentary logic and its 90 ms minimum hold.
- A stable and a beta copy on one page restyling each other: every selector keeps `{{{cns}}}`, as today.

## Constraints

- MOD's face is HTML/CSS/JS in mod-ui (`modgui/`), with the plugin reachable only through ports and LV2 patch
  messages. Checked in mod-host and mod-ui: mod-host forwards a plugin's `patch:Set` whose value is an `atom:Vector`
  (also Bool/Int/Float/String/…), and mod-ui hands a *readable* parameter's value to the face script as
  `{type: 'change', uri, value}` with the vector decoded to an array of numbers. mod-host drops strings over about
  500 bytes, so strings are not a usable carrier.
- Undo and redo are applied as the playhead passes over the audio, so bars updated from the samples the engine reads
  follow what is heard.
- The plugin is built with DPF and has no atom output port today (`DISTRHO_PLUGIN_WANT_STATE 0`, no MIDI out). DPF
  cannot send a vector by itself. The repo already carries `patches/dpf-lv2-hooks.patch`; the new output goes through
  an extension of that patch.
- RT rules of the engine (`dsp/`): per-sample code, the block pool, no allocation in `run()`. The Duo and Duo X build
  with GCC 4.9 (C++14 without member defaults in brace-initialised structs).
- The face rules in `stylesheet-mental-looper.css`'s header still hold: `{{{cns}}}` on every selector, fonts
  `!important`, animate only transform and opacity, no `id=` attributes.

## Approaches

**Getting waveform data out (the user picked 1):**

1. **Chosen: a peaks message.** The plugin keeps a small peak summary per track, updated from the samples the engine
   already touches, and sends the current part's peaks to the face as one `patch:Set` with an `atom:Vector` of floats
   on a new atom output port, a few times a second while anything changes. Detailed, no extra ports. Costs one more
   hunk in the DPF patch.
2. DPF's host-readable string state. Rejected: DPF builds strings with allocation on the audio thread, and mod-host
   drops strings over ~500 bytes (about 30 bars per track).
3. Many output control ports (e.g. 24 peaks × 4 tracks). Rejected: clutters MOD's parameter lists and the Dwarf's
   assignment menus, and the waveforms stay coarse.

**The head (the user picked keep it, small):** a 74 px head in the header. They may drop it later if it costs too
much room; the layout must not depend on it (without it, the header just closes up).

**Long takes (the user picked A):**

- **A, chosen: each lane at its own track's length.** A lane always shows its whole track. A take that runs past the
  loop end squeezes its lane once at each loop boundary (1 → 2 → 3 loops). Playheads move at different speeds on
  tracks of different lengths.
- B: one shared timeline spanning the longest track, shorter tracks repeated. Rejected: one long take squeezes every
  lane, and mixed lengths (2 and 3 loops) get hard to read.

## The face (decided)

Look as in the mockup: the box keeps today's yellow `#f3e813`, pink `#ff3d8b`, ink `#111`, the halftone edges, Anton
for keys and labels, Archivo for small text, the baked title SVG and the badge on/off light.

### Header

- Badge (bypass light, as today), the title, the **TRACKS | SONG** switch, the head, and a readout: "LOOP", the
  position in the loop as m:ss.s, and "PASS n".
- "STEFAN" sits inside the box at the top (it was cut off at the edge in an early mockup).

### Keys row (both views)

**■ STOP / ▶ PLAY** (one key that names its action: ■ STOP while playing, ▶ PLAY while stopped, blinking while an End of loop or Fade stop runs; it writes `stop_play`, which stops with the Stop Mode or starts everything again from the top; *my call*, after the user asked how to stop and play all from the face), **REC / DUB · n** (n = the selected track; pink, and blinking while any track records or overdubs),
UNDO, REDO, then on the right CLEAR and CLEAR ALL. UNDO, REDO and CLEAR act on the selected track, as today's keys do.
REC/DUB writes `rec` as a fixed 90 ms press (as today's mouth: a hold on B undoes, a click here must not).

### TRACKS view

- **Parts bar:** a small vertical **PARTS** label, then a tile per part **that has audio**, plus the current part and a
  queued one even when empty (the user asked why empty parts were shown: an empty tile only switches to silence, and
  + NEW covers starting a part). No ‹ › arrows. The current part is pink. Each tile shows four small marks, one per
  track, filled where that track has audio. Clicking a tile writes `part`; while the switch waits for the loop end,
  the queued tile blinks and the status (right-aligned) reads "PLAYING A → B AT LOOP END". A SONG key on the right
  turns song mode on and off (dot lit while on).
- **+ NEW B · KEEP 1–2 · REC 3** (the user wants it, provided it is clear what it does): footswitch B's double-tap from
  the face (`Looper::newPart` on the selected track). The label spells out the result and follows the selected track
  and the current part: the next part's letter, the tracks below the selected one that hold audio ("KEEP 1–2", left
  out when there are none) and the track that will record. A dashed white tile right after the part tiles, standing
  in for the next empty part; it shows only while the next part is empty and the current one has audio (otherwise
  `newPart` is a plain switch, which the tiles already do). With track 1 selected it starts a part from scratch
  ("+ NEW B · REC 1"). Clicked,
  it turns pink and blinks, the next part's tile blinks, and that tile's marks preview the new part (dashed: copied,
  pink: will record); the status reads "PLAYING A → B AT LOOP END". Clicking it again, or a tile, cancels it. The
  tooltip says "Same as double-tapping footswitch B".
  - It needs a new momentary input port (like `undo`), listed in `modgui.ttl`. Pedalboards save ports by symbol, so
    it is permanent once released; name it accordingly (`new_part`).
  - The face's REC/DUB key keeps today's logic: two quick clicks reach the plugin as B's double-tap, as two quick
    clicks on today's mouth do (*my call*: no new rec path for the face).
- **Lanes, one per track,** in a row: the track number disc and its state word (PLAYING, RECORDING, OVERDUB, EMPTY,
  OFF, plus a STEREO tag for stereo tracks), the waveform box, an ON button, and two thin strips: **VOL** (fill from
  the left, dB value) and **PAN** (fill from the centre line, C / L20 / R35). Dragging a strip sideways sets
  `volume_n` / `pan_n`; ON writes `on_n`. Clicking a lane selects that track (`track`); the selected lane has a black
  outline and a pink offset shadow.
- **Waveform box:** white, black outline, hard shadow. Bars, one per peak, mirrored around a centre line for a mono
  track; for a **stereo** track the left channel is drawn above the line and the right below, with small L and R
  marks. Audio the playhead has passed this pass is **pink**, audio ahead is **black**. The playhead is a black line
  with a small pink marker on top. A thin line marks each loop boundary inside a track longer than one loop. Bottom
  right: "6.0 s · ×2 · 1 LAYER" (length, loops, layers).
- **Recording** (a new take on an existing loop): the box turns light pink with a blinking REC stamp; bars appear
  behind the playhead only. Meta reads "RECORDING · 1.4 LOOPS". When the take passes the loop end, the lane squeezes
  to the next whole number of loops (approach A).
- **Overdubbing:** light pink box, stamp "DUB · LAYER n". Behind the playhead the bars are the combined sound as
  written; a small black tick on each bar marks where the previous layer's peak was. The face keeps its own copy of
  the last peaks it was sent to draw those ticks; the plugin sends nothing extra for them.
- **First take of a session** (no loop yet): the lane grows with the take, squeezing smoothly (no loop boundaries to
  snap to). The header readout shows the take's elapsed time.
- **Empty:** a hatched box reading "EMPTY · SELECT + REC"; ON is faded.
- **Off:** waveform greyed with an "OFF" label across it, still moving.
- **Bypassed:** as today the head shows X X eyes; the lanes fade.

### SONG view

- A 4 × 4 grid of the 16 steps, read like a page. A step shows its number, the part letter large, "×n", and four
  small marks for which tracks that part has. The playing step is pink, with one bar per repeat underneath: done
  repeats full, the current one filling left to right with the pass, later ones empty. A Loop or Stop step is black
  ("LOOP TO 1" / "STOP"); steps after the end are blank dashed outlines.
- An editor panel for the selected step (dashed outline in the grid): SONG MODE switch, "STEP n", part buttons
  A B C D ↺ LOOP ■ STOP, repeats − ×n +, INSERT and DELETE. Insert and delete shift the following steps by rewriting
  the `stepN_part` / `stepN_repeats` ports from the face (16 steps fixed; delete fills the end with Loop).
  - **While the song plays** (*my call*), INSERT and DELETE work only on steps after the playing step (greyed
    otherwise), so the song never jumps under you: the face's rewrite reaches the engine over several blocks and the
    engine keeps its playing-step index (rewriting step 1 also calls `songHome()`). Part and repeats edits work on
    any step, as today's strip allows. Song off or stopped: everything works.
  - The step being edited is the face's own selection, not the `step` port (*my call*).
- Footer: "PLAYING STEP 1 · PART A · PASS 1 OF 8" and "SONG: 20 PASSES ≈ 60 S · THEN LOOPS".
- Both views take the same height; the grid stretches to fill it.

### The head

Today's head, scaled to 74 px, with today's states (screams while any track writes, waits, X X when bypassed, eyes
turning once per loop from `progress` × `progress_loops`).

## What the plugin sends (decided in outline)

- **Peaks per loop, not per track:** a fixed number of bars per loop (the mockup uses 64), so a three-loop track has
  three times the bars, and the face fits them to its lane width. Values 0..1 (|sample| max over the bar).
- **Stereo tracks carry a second row** (the right side). The engine already knows (`isStereo(t)`).
- **Per track, alongside the peaks:** state (empty, recording, playing, overdubbing), length in loops, stereo flag,
  layer count, on/off. **Per part:** which tracks have audio (the pager and song marks), for all four parts.
- **Bins can go down.** A bar's value is the peak of what the track holds there now, so an undo that removes a loud
  layer lowers it. Updating a bar from the samples the engine reads or writes as the playhead passes it gives this
  for free while playing; a change while stopped, a part switch, a piece or file load needs a rebuild of the affected
  tracks off the audio thread or spread over blocks (never a whole-track scan in one `run()`).
- **Rate:** at most about 10 messages a second while something changes, **plus a full re-send every 1–2 s even when
  nothing did** (*my call*). It must work on stock MOD firmware and the released MOD Desktop, not only the user's
  patched mod-ui: stock mod-host keeps a plugin's `patch:Set` messages in a fixed ring buffer that drops the newest
  when full and is emptied only when mod-ui re-arms it, which stock mod-ui does only after the browser answers
  `data_ready` (slow or never in a background tab). Change-only messages could leave a resumed tab with a stale
  picture. Keep each message small enough that several fit in that buffer. A face that starts waits for the next
  full re-send (at most 1 s; *my call*: answering mod-ui's `patch_get` would need DPF to parse incoming patch
  messages, for no visible gain).
- **Playheads:** from small control outputs at the existing 30 Hz cap, so they move smoothly between peak messages.

## Left to the builder

- The exact message layout (one vector with a header, or a few parameters), the parameter URIs, and how the DPF hook
  exposes an atom output to the plugin.
- Where peaks live in the engine and how the rebuild after undo/redo/load/part switch is scheduled, within the
  anti-goals above. The engine already keeps per-chunk peaks for the trim (`peak()`, `trimPeaks()`); reuse what fits.
- How the playheads are reported: per-track position outputs, or the loop position plus a loop counter from which the
  face derives each track's position. Either is fine if the face's playheads match what is heard.
- The bars-per-loop number and the message cap, if 64 and 10 Hz cost too much on the Dwarf.
- Drag sensitivity of the VOL/PAN strips and whether a double-click resets them.
- A cap on bars per track for very long tracks with short loops, binning of the first take before a loop exists, and
  the rebuild after a trim.
- Per-part lengths for the song footer's time estimate, and lane words for armed, waiting and stopped tracks.
- Updating the tests that drive the face (`tests/test_modgui_face.py`, `tests/test_face.cpp`), the screenshot and
  thumbnail (`render_screenshot.py`'s WIDTH/HEIGHT), `modgui.ttl` (ports and monitored outputs) and the manual.

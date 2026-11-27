# Per-track pan (short design)

A small change on top of v0.2.0. Still in beta: backward compatibility is not a goal (the user, 2026-11-27).

## Why

To spread the loops across a stereo PA or headphones. Today the looper's loop output is mono.

## Approaches

- **Constant power (picked).** A track sounds equally loud wherever it sits: left = cos θ, right = sin θ,
  θ = (pan + 1) · π/4. Centre is −3 dB on each side, hard left is 0 dB left and silence right. Picked by the user
  over balance: nobody has to fix a track's volume after panning it.
- Balance (dropped). Centre is 0 dB both sides, and turning right only lowers the left. Its only advantages were
  that a centred mix sounds exactly like v0.2.0 and that the levels you've set stay put, both backward-compatibility
  arguments. The cost was a hard-panned track sounding about 3 dB quieter, which you'd fix with its volume.
- Constant power with +3 dB make-up (dropped). Centre would match v0.2.0, but a hard-panned track gets +3 dB on
  one side. With Volume up to +6 dB, that pushes into the soft clip.
- A separate stereo version of the plugin (dropped). It existed only to keep the mono plugin's ports unchanged.

## Decisions

- **Outputs: Left, Right, then Click.** The loop output becomes a stereo pair (`audio_out_1`, `audio_out_2`) in a
  stereo port group. Click stays its own mono output. The input stays mono. VST3/CLAP get the same layout.
- **Pan per track, per part, like volume.** Every track of every part has a pan value from −100 (left) to +100
  (right), default 0 (centre), in whole steps. *My call: the range and the steps.* Pan does what volume does: it is
  stored with the track in its part, copied when you enter an empty part, taken by a new part (the B double-tap),
  saved with pieces, and kept or reset in the same places as volume.
- **Moves ramp.** A pan change glides over the same ramp time as a volume change: no clicks or zipper noise.
- **Dry is a centred source.** Dry goes to both sides at −3 dB, the same as a centred track, so the loops and dry
  keep today's balance. *My call.* The whole output comes out 3 dB lower than v0.2.0, a one-time turn-up at the amp.
- **Every mix keeps the sides apart.** That covers the normal mix, a part switch's crossfade and a restart's 3 ms
  crossfade. The soft clip runs on each side separately.
- **Ports: Pan 1–4** (Tracks group, next to Volume 1–4) **and Pan** (the selected track's, Perform group). Pan works
  like the Volume proxy: it follows the selected track and part switches, and a value written to it goes to that
  track. During a piece load, all five are ignored like the volume ports, then show the piece's values. They go
  before Bypass, so change tracking covers them. The exact indices are the builder's call.
- **Pieces:** the track line gains a pan value. A line without one loads centred, so pieces already saved keep
  loading. *My call: it costs one optional field.*
- **Dwarf:** the manual suggests Pan (selected track) on knob subpage 2, knob 3, the free one next to Part and Song.
  The screen widgets don't show pan.
- **Pedal face:** unchanged. Pan lives in MOD's settings view. *My call.*

## Not doing

- Stereo input or stereo recording (doubles memory, a different feature).
- A pan control for dry, or for the click.
- A pan knob on the pedal face, or pan on the Dwarf screen.

## Anti-goal

- Xruns on the Dwarf. Each track now feeds two sums per sample. Run the bench on the Dwarf before and after, with 4
  tracks and a part crossfade.

## Checks

- Engine: a centred track gives 0.7071 of its signal on both sides. Hard left gives the full signal left and
  silence right. A pan change ramps instead of stepping. Copy on entry and a new part keep pan. A part switch and
  a retrigger crossfade keep the sides. Dry goes to both sides at −3 dB.
- Pieces: pan round-trips, and an old track line loads centred.
- Plugin: the Pan proxy follows the selected track and part switches and writes to the selected track. Pan ports
  are ignored during a load and show the piece's values after it. Port symbols and groups (unit test and LV2 test).
- Manual (controls, parts, pieces, the subpage table) and README. The PDF keeps its page count.

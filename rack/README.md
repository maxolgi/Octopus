# Octopus — VCV Rack plugin

Hosts the Octopus firmware engine in-process inside VCV Rack (v2) and
exposes the full control surface (matrix, circle, mix strip, rotaries)
plus CV/Gate outputs derived from the engine's MIDI stream.

The plugin links the C engine (`build/liboctopus.a`, built by the repo
root Makefile) and uses the hosted engine API: OSC input via
`oct_send_osc()`, MIR frames via the frame callback, note events via the
MIDI tap (`oct_set_midi_callback`).

## Build

Linux, against the vendored Rack SDK 2.6.6 (`rack/vendor/Rack-SDK`,
gitignored — download with:

```sh
cd rack/vendor
curl -sL -o sdk.zip https://vcvrack.com/downloads/Rack-SDK-latest-lin-x64.zip
unzip -qo sdk.zip && rm sdk.zip
```

Then:

```sh
cd rack
make          # builds ../build/liboctopus.a (if needed) + plugin.so
make dltest   # smoke test: resolve plugin.so against libRack
make install  # install into ~/.local/share/Rack2/plugins-...
```

To build against another SDK copy: `make RACK_DIR=/path/to/Rack-SDK`.

## Module

One **Octopus** module = the whole instrument (56 HP panel):

- **Panel** — the control surface as on the web GUI: per-track rows
  (MIX rotary, attribute button, 16 step pads, mutator button, attribute
  rotary), mix strip, the circle (zoom/transport/scale/chords/BigKnob),
  TPO rotary. LEDs render the MIR 1:1 with the web GUI.
  Click pads to toggle steps; drag across pads to paint; drag knobs
  vertically or scroll the mouse wheel like the web GUI rotaries.
- **Per-track outputs** — GATE / PITCH / VEL port triplets for each of
  the 10 tracks (columns right of the matrix, aligned with the track
  rows). Notes are routed to tracks by the track's MCH channel; on a
  fresh engine the plugin assigns channels 1-10 automatically. Tracks
  sharing a channel produce identical CV (mirroring what a MIDI receiver
  on that channel would hear) — assign unique MCH for one voice per
  track.
- **Clock** — `CLK OUT` emits a 1 ms trigger per outgoing MIDI clock
  byte (24 PPQN). `CLK IN` accepts a clock/gate signal; set *Clock
  source: External* in the module's context menu first — then the
  sequencer follows the input pulses (tempo re-measured), like MIDI
  sync on the hardware. Pulses are sampled per audio block, so keep
  trigger widths above one block.
- **Right-click menu** — clock source, save engine state.
- **Patch save persists the engine state**: saving the Rack patch (and
  Rack's autosave on clean exit) writes `octopus_state.bin`, so
  sequences survive without the context menu. The firmware's own
  GRID+PGM gesture also saves.

## Semantics and limitations

- **One engine per Rack process** (the engine is one-shot): the first
  module instance starts it and owns the CV outputs; further instances
  act as extra control surfaces for the same sequencer.
- The sequencer **free-runs on its own clock** (tempo via TPO rotary /
  OSC) or follows `CLK IN` in External clock-source mode; it is never
  slaved to the Rack audio engine's transport.
- CV events are delivered at block granularity — jitter up to one audio
  buffer (a few ms). The `CLK OUT` train inherits this plus the engine
  sequencer thread's own jitter: without `SCHED_FIFO` (usually denied
  to desktop apps) the engine's clock bytes are best-effort, and two
  clocks landing in the same audio block merge into one output pulse.
- **Patch save/load does not capture engine state per patch** (engine
  state lives in `<Rack user dir>/octopus_state.bin`, auto-loaded at
  engine start, written when you save the Rack patch — see above).
  Two Rack patches therefore share the same sequencer state.
- OSC UDP port **8000** still listens in-process: external control
  surfaces and `tests/test_osc.py` work against a running Rack instance.
- **A/B channel mute of engine state**: deleting the module does not
  stop the engine (deliberately — stop is final); restart Rack for a
  fresh engine.

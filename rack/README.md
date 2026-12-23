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
  TPO rotary, SAVE key. LEDs render the MIR 1:1 with the web GUI.
  Click pads to toggle steps; drag across pads to paint; drag knobs
  vertically like the web GUI rotaries.
- **Outputs** — `PITCH` (1V/oct, poly = MIDI channel 1-16), `GATE`
  (10V), `VEL` (10V), `CLK` (trigger per outgoing MIDI clock byte).
  Notes on out_B channels (17-32, 49-64) do not appear on CV (v1).
- **Right-click menu** — save engine state.

## Semantics and limitations

- **One engine per Rack process** (the engine is one-shot): the first
  module instance starts it and owns the CV outputs; further instances
  act as extra control surfaces for the same sequencer.
- The sequencer **free-runs on its own clock** (tempo via TPO rotary /
  OSC); it is not slaved to the Rack audio engine.
- CV events are delivered at block granularity — jitter up to one audio
  buffer (a few ms).
- **Patch save/load does not capture engine state** (engine state lives
  in `<Rack user dir>/octopus_state.bin`, auto-loaded at engine start).
  Use SAVE / the context menu to persist.
- OSC UDP port **8000** still listens in-process: external control
  surfaces and `tests/test_osc.py` work against a running Rack instance.
- **A/B channel mute of engine state**: deleting the module does not
  stop the engine (deliberately — stop is final); restart Rack for a
  fresh engine.

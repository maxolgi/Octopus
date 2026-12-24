# Octopus — VCV Rack plugin

Hosts the Octopus firmware engine in-process inside VCV Rack (v2) and
exposes the full control surface (matrix, circle, mix strip, rotaries)
plus CV/Gate outputs derived from the engine's MIDI stream.

The plugin hosts the C engine in-process: each Octopus module owns an
engine instance, a `dlopen`'d copy of the engine DSO
(`engines/engineN.so`, linked from `build/liboctopus.a`). Each acquisition
loads a newly copied DSO inode with ordinary `dlopen`; no alternate loader
namespace or DSO unloading is used. This gives every instance its own copy
of the firmware's globals — up to 4 fully independent sequencers per Rack
process. The hosted engine API is called through a dlsym'd table:
OSC input via `oct_send_osc()`, MIR frames via the frame callback, note
events via the MIDI tap (`oct_set_midi_callback`).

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
make          # ../build/liboctopus.a (if needed) + plugin.so + engines/*.so
make multi-test   # two instances must be independent (notes on A, none on B)
make dltest   # smoke test: resolve plugin.so against libRack
make install  # install into ~/.local/share/Rack2/plugins-...
```

To build against another SDK copy: `make RACK_DIR=/path/to/Rack-SDK`.

## Module

One **Octopus** module = the whole instrument (56 HP panel). **Up to 4
active independent instances per patch** — each module gets its own engine
with independent globals, threads and state, so several Octopuses play
separate patterns side by side. Deleting a module stops its engine and
releases the slot; adding another module loads a fresh DSO copy. A 5th
active module shows *no free engine slot* until one is deleted.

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
  Rack's autosave on clean exit) writes each instance's state file, so
  sequences survive without the context menu. The firmware's own
  GRID+PGM gesture also saves.

## Semantics and limitations

- **Engine state is per instance**: slot 1 keeps the historical
  `<Rack user dir>/octopus_state.bin`; slots 2-4 write
  `octopus_state_2.bin` … `octopus_state_4.bin`. Each loads its own file
  at engine start.
- The sequencer **free-runs on its own clock** (tempo via TPO rotary /
  OSC) or follows `CLK IN` in External clock-source mode; it is never
  slaved to the Rack audio engine's transport.
- CV events are delivered at block granularity — jitter up to one audio
  buffer (a few ms). The `CLK OUT` train inherits this plus the engine
  sequencer thread's own jitter: without `SCHED_FIFO` (usually denied
  to desktop apps) the engine's clock bytes are best-effort, and two
  clocks landing in the same audio block merge into one output pulse.
- **Patch save/load does not capture engine state per patch**: every
  running instance saves its state file when you save the Rack patch,
  so two Rack patches using the same slots share sequencer state
  (whichever patch was saved last wins on reload).
- OSC UDP port **8000** listens only for the first instance (slot 1):
  external control surfaces and `tests/test_osc.py` drive instance 1.
  Later slots have no UDP listener.
- **Module deletion stops the engine and releases its slot**. Each new
  engine uses a fresh DSO inode; retired DSOs remain mapped for the
  process lifetime. Temporary DSO copies are unlinked after `dlopen`.

/*
 * engine_api.h — Public API for the Octopus engine.
 *
 * Used by the standalone binary (engine_main.c) and by the hosted Rust
 * GUI/CLI binaries via FFI.
 */

#ifndef ENGINE_API_H
#define ENGINE_API_H

#ifdef __cplusplus
extern "C" {
#endif

/* Engine startup options. Zero/default fields get sensible defaults. */
typedef struct {
    int osc_udp_port;   /* UDP OSC input port (0 = disable; host injects via oct_send_osc) */
    int out_a;          /* MIDI output A device id (-1 = none/default) */
    int out_b;          /* MIDI output B device id (-1 = none/default) */
    int midi_in;        /* MIDI input device id (-1 = none/default) */
    const char *state_file; /* State file path (NULL = "octopus_state.bin" in cwd) */
    int hosted;         /* 1 = running inside another process: /quit won't signal, no UDP render */
} oct_engine_opts_t;

/* Start the engine (init firmware, load state, spawn threads).
 * Returns 0 on success, -1 if already started or a thread cannot be created.
 * One start per process, including failed starts. */
int  oct_engine_start(const oct_engine_opts_t *opts);

/* Stop all engine threads and close MIDI devices. Final — the engine
 * cannot be restarted in the same process. */
void oct_engine_stop(void);

int  oct_engine_running(void);
int  oct_engine_wants_quit(void); /* main_running == 0 (set by /quit) */

/* Inject a raw OSC packet into the dispatcher (same path as the UDP
 * server). Thread-safe: takes the scheduler lock. */
void oct_send_osc(const unsigned char *buf, int len);

/* Save engine state (NULL = default path) */
void oct_save_state(const char *filepath);

/* MIDI device enumeration: iterate idx = 0,1,2,... until -1.
 * Returns the device id and fills name; -1 when idx is out of range. */
int  midi_enum_devices(int is_input, int idx, char *name, int name_len);

/* Frame callback mode (hosted): register BEFORE oct_engine_start to
 * receive packed OSC output frames (MIR blobs, /transport) instead of
 * them being sent over UDP to port 9000. */
typedef void (*oct_frame_cb_t)(const unsigned char *buf, int len);
void oct_set_frame_callback(oct_frame_cb_t cb);

/* MIDI tap (hosted): observe every event the firmware hands to the MIDI
 * backend (same arguments as midi_send_event). Fires on the sequencer
 * thread, possibly under the scheduler lock — must not block. Independent
 * of the ALSA/winmm device state. Types: 0=note, 1=pgmch, 2=cc, 3=clock,
 * 4=bender, 6=pressure. For notes, val0 is the encoded channel (1-16
 * out_A, 17-32 out_B, 33-48 out_A, 49-64 out_B), val1 pitch, val2
 * velocity (0 = note-off). */
typedef void (*oct_midi_cb_t)(int type, int val0, int val1, int val2);
void oct_set_midi_callback(oct_midi_cb_t cb);

/* Per-track MIDI channel (the MCH attribute, in the same val0 encoding
 * as above). Used to attribute tap note events to tracks — the mapping
 * is only unique if tracks are assigned distinct channels (the firmware
 * default is channel 1 for all tracks). Thread-safe: scheduler lock. */
int  oct_track_midi_channel(int track);   /* track 0-9; -1 out of range */
void oct_set_track_midi_channel(int track, int channel);

/* 1 when a state file was loaded at engine start (vs. fresh defaults) */
int  oct_state_was_loaded(void);

/* Current clock source: 0=OFF, 1=INT, 2=EXT */
int  oct_clock_source(void);

/* Inject a MIDI realtime byte (0xF8 clock, 0xFA start, 0xFB continue,
 * 0xFC stop) — the same interpretation path as MIDI-in. In EXT clock
 * mode clock pulses drive the sequencer (2 internal ticks per pulse)
 * and the tempo is re-measured; in INT mode pulses are ignored. Echoes
 * to the MIDI tap when passthrough is enabled. Thread-safe: takes the
 * scheduler lock — do not call from a realtime audio thread. */
void oct_send_midi_realtime(unsigned char byte);

/* Feed a channel-encoded virtual MIDI event directly to firmware input.
 * Channels 33-48 use UART0 and 49-64 use UART1. */
void oct_send_midi_virtual(int type, int val0, int val1, int val2);

#ifdef __cplusplus
}
#endif

#endif /* ENGINE_API_H */

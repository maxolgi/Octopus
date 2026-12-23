#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include "engine_api.h"

namespace octopus {

// Raw MIDI event as passed to midi_send_event (see engine_api.h).
struct RawMidiEvent {
	uint8_t type;  // 0 note, 1 pgmch, 2 cc, 3 clock, 4 bender, 6 pressure
	uint8_t val0;
	uint8_t val1;
	uint8_t val2;
};

static const int NUM_TRACKS = 10;

// One firmware engine per Rack process (the engine is one-shot). The first
// start() caller is the owner: its Module::process() drains the MIDI queue.
// Every module instance displays the MIR and can send OSC — they all drive
// the same sequencer.
class Engine {
public:
	// Returns true if this caller started the engine (owner).
	bool start();
	bool started() const { return started_.load(); }

	uint64_t mirVersion();
	void copyMir(uint8_t out[170]);
	int runBit() const { return runBit_.load(); }

	// Called by the owner module in process().
	int drainMidi(RawMidiEvent* out, int max);

	// Track -> MIDI channel (val0 encoding). Updated by the injector
	// thread; read from process() — stale by up to ~500 ms.
	void trackChannels(int out[NUM_TRACKS]);

	// Queue a clock pulse from the CLOCK input. Injected into the engine
	// by the injector thread (oct_send_midi_realtime takes the scheduler
	// lock, which the audio thread must not block on).
	void queueClockPulse();

	// Idempotent: joins the injector thread and stops the engine threads
	// (oct_engine_stop) so nothing touches Engine state after teardown.
	// Called from the plugin's destroy() and the Engine destructor — a
	// joinable std::thread destroyed at exit would call std::terminate(),
	// which Rack's startup would report as a crash.
	void shutdown();

	// Engine callbacks — sequencer/render threads, must not block.
	void onFrame(const uint8_t* buf, int len);
	void onMidi(int type, int val0, int val1, int val2);

	~Engine();

private:
	void injectorLoop();

	std::atomic<bool> started_{false};
	std::mutex midiMutex_;
	RawMidiEvent midi_[256];
	int midiCount_ = 0;
	std::mutex mirMutex_;
	uint8_t mir_[170];
	uint64_t mirVersion_ = 0;
	std::atomic<int> runBit_{0};

	std::atomic<int> trackCh_[NUM_TRACKS];

	std::atomic<bool> stopping_{false};
	std::atomic<bool> shutDown_{false};

	// Clock pulse queue: injector thread drains, process() produces.
	std::atomic<int> clockPulses_{0};
	std::mutex injectorMutex_;
	std::condition_variable injectorCv_;
	std::thread injectorThread_;
};

Engine& engine();

// OSC packet builders — same wire format as tests/test_osc.py. Returns
// the packet length.
int oscKey(uint8_t* buf, int keyIndex, int press);
int oscRotary(uint8_t* buf, int rotIndex, int dir);  // dir: 1 dec, 2 inc
int oscTransport(uint8_t* buf, const char* cmd);
int oscClockSource(uint8_t* buf, int source);
int oscSave(uint8_t* buf);
void oscSend(const uint8_t* buf, int len);

} // namespace octopus

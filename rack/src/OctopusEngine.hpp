#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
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

// Independent sequencer instances. Each starts from a newly copied DSO
// inode, so reusing a slot never reuses firmware globals. Engine objects
// are shared with their owners; DSOs remain loaded for the process lifetime.
static const int MAX_ENGINE_SLOTS = 4;

class EngineInstance {
public:
	// Load a fresh DSO copy, register callbacks, and start the engine.
	// Returns false on failure; the slot stays free.
	bool start(int slot);

	bool started() const { return started_.load(); }
	int slot() const { return slot_; }
	const std::string& statePath() const { return statePath_; }

	uint64_t mirVersion();
	void copyMir(uint8_t out[170]);
	int runBit() const { return runBit_.load(); }

	// Called by the owning module in process().
	int drainMidi(RawMidiEvent* out, int max);

	// Track -> MIDI channel (val0 encoding). Updated by the injector
	// thread; read from process() — stale by up to ~500 ms.
	void trackChannels(int out[NUM_TRACKS]);

	// Queue a clock pulse from the CLOCK input. Injected into the engine
	// by the injector thread (oct_send_midi_realtime takes the scheduler
	// lock, which the audio thread must not block on).
	void queueClockPulse();

	int clockSource() const { return started_.load() ? api_.clock_source() : 0; }
	void saveState() {
		if (started_.load()) api_.save_state(NULL);
	}

	// Inject a raw OSC packet (same path as the UDP server).
	void send(const uint8_t* buf, int len) {
		if (started_.load()) api_.send_osc(buf, len);
	}

	// Idempotent: joins the injector thread and stops this engine's
	// threads so no frame or MIDI callback fires after teardown.
	void shutdown();

	// Engine callbacks — sequencer/render threads, must not block.
	void onFrame(const uint8_t* buf, int len);
	void onMidi(int type, int val0, int val1, int val2);

	~EngineInstance();

private:
	void injectorLoop();
	bool loadApi();

	// dlsym'd API table (signatures per engine_api.h)
	struct Api {
		int (*engine_start)(const oct_engine_opts_t*);
		void (*engine_stop)();
		void (*send_osc)(const unsigned char*, int);
		void (*save_state)(const char*);
		void (*set_frame_callback)(oct_frame_cb_t);
		void (*set_midi_callback)(oct_midi_cb_t);
		int (*track_midi_channel)(int);
		void (*set_track_midi_channel)(int, int);
		int (*state_was_loaded)();
		int (*clock_source)();
		void (*send_midi_realtime)(unsigned char);
	};

	int slot_ = 0;
	void* dlh_ = NULL;
	std::string statePath_;
	Api api_ = {};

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
	std::mutex shutdownMutex_;
	bool shutDown_ = false;

	// Clock pulse queue: injector thread drains, process() produces.
	std::atomic<int> clockPulses_{0};
	std::mutex injectorMutex_;
	std::condition_variable injectorCv_;
	std::thread injectorThread_;
};

// Returns a free engine instance (slot 1..MAX_ENGINE_SLOTS), or an empty
// pointer when all slots are taken or the DSOs are missing.
std::shared_ptr<EngineInstance> acquireEngine();

// Stop an instance and release its slot after shutdown. The caller keeps
// a shared reference until module and widget teardown are complete.
void releaseEngine(std::shared_ptr<EngineInstance> instance);

// Stops every engine instance. Called from the plugin's destroy() —
// joinable std::threads destroyed at exit would call std::terminate(),
// which Rack's next start would report as a crash.
void shutdownAllEngines();

// OSC packet builders — same wire format as tests/test_osc.py. Returns
// the packet length.
int oscKey(uint8_t* buf, int keyIndex, int press);
int oscRotary(uint8_t* buf, int rotIndex, int dir);  // dir: 1 dec, 2 inc
int oscTransport(uint8_t* buf, const char* cmd);
int oscClockSource(uint8_t* buf, int source);

} // namespace octopus

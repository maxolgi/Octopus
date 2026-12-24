#include "OctopusEngine.hpp"
#include "plugin.hpp"
#include <dlfcn.h>
#include <stdlib.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include <rack.hpp>


namespace octopus {

// Slot registry — also drives the per-slot callback trampolines below.
static std::mutex g_slotsMutex;
static std::shared_ptr<EngineInstance> g_slots[MAX_ENGINE_SLOTS];

// The engine callbacks take no user data, so each slot gets its own
// trampoline that dispatches through the registry. Holding a reference
// keeps the wrapper alive until an in-flight callback returns.
template <int Slot>
static void frameTramp(const unsigned char* buf, int len) {
	std::shared_ptr<EngineInstance> instance;
	{
		std::lock_guard<std::mutex> lock(g_slotsMutex);
		instance = g_slots[Slot - 1];
	}
	if (instance)
		instance->onFrame(buf, len);
}

template <int Slot>
static void midiTramp(int type, int val0, int val1, int val2) {
	std::shared_ptr<EngineInstance> instance;
	{
		std::lock_guard<std::mutex> lock(g_slotsMutex);
		instance = g_slots[Slot - 1];
	}
	if (instance)
		instance->onMidi(type, val0, val1, val2);
}

static const oct_frame_cb_t FRAME_TRAMPS[MAX_ENGINE_SLOTS] = {
	&frameTramp<1>, &frameTramp<2>, &frameTramp<3>, &frameTramp<4>,
};
static const oct_midi_cb_t MIDI_TRAMPS[MAX_ENGINE_SLOTS] = {
	&midiTramp<1>, &midiTramp<2>, &midiTramp<3>, &midiTramp<4>,
};

// dlopen() can reuse a handle for another path naming the same inode.
// mkstemp() gives every acquisition a distinct inode and avoids collisions
// after plugin reloads.
static bool copyEngineDso(int slot, std::string* path) {
	std::string source = pluginInstance->path + "/engines/engine" +
		std::to_string(slot) + ".so";
	std::string dir = rack::asset::userDir + "/octopus_engines";
	if (!rack::system::isDirectory(dir)) {
		rack::system::createDirectories(dir);
		if (!rack::system::isDirectory(dir))
			return false;
	}

	std::string pattern = dir + "/engine" + std::to_string(slot) + "-XXXXXX";
	std::vector<char> name(pattern.begin(), pattern.end());
	name.push_back('\0');
	int fd = mkstemp(name.data());
	if (fd < 0)
		return false;
	close(fd);
	*path = name.data();
	if (!rack::system::copy(source, *path)) {
		unlink(path->c_str());
		return false;
	}
	return true;
}

std::shared_ptr<EngineInstance> acquireEngine() {
	for (int slot = 1; slot <= MAX_ENGINE_SLOTS; slot++) {
		std::shared_ptr<EngineInstance> e(new EngineInstance());
		{
			std::lock_guard<std::mutex> lock(g_slotsMutex);
			if (g_slots[slot - 1])
				continue;
			// Reserve the slot before starting so another module cannot take it.
			g_slots[slot - 1] = e;
		}
		if (e->start(slot))
			return e;
		{
			std::lock_guard<std::mutex> lock(g_slotsMutex);
			if (g_slots[slot - 1] == e)
				g_slots[slot - 1].reset();
		}
	}
	return std::shared_ptr<EngineInstance>();
}

void releaseEngine(std::shared_ptr<EngineInstance> instance) {
	if (!instance) return;
	// Keep the slot reserved until all engine threads have stopped.
	instance->shutdown();
	int slot = instance->slot();
	std::lock_guard<std::mutex> lock(g_slotsMutex);
	if (slot >= 1 && slot <= MAX_ENGINE_SLOTS && g_slots[slot - 1] == instance)
		g_slots[slot - 1].reset();
}

void shutdownAllEngines() {
	std::vector<std::shared_ptr<EngineInstance>> instances;
	{
		std::lock_guard<std::mutex> lock(g_slotsMutex);
		for (int i = 0; i < MAX_ENGINE_SLOTS; i++) {
			if (g_slots[i])
				instances.push_back(g_slots[i]);
		}
	}
	for (auto& instance : instances)
		releaseEngine(instance);
}

// *(void**)&fn = dlsym(...) is the POSIX-blessed idiom for function
// pointer lookup; the strict-aliasing technicality is universally fine.
bool EngineInstance::loadApi() {
#define SYM(var, name) do { \
	*(void**)&api_.var = dlsym(dlh_, name); \
	if (!api_.var) { \
		fprintf(stderr, "octopus: dlsym %s: %s\n", name, dlerror()); \
		return false; \
	} \
} while (0)
	SYM(engine_start, "oct_engine_start");
	SYM(engine_stop, "oct_engine_stop");
	SYM(send_osc, "oct_send_osc");
	SYM(save_state, "oct_save_state");
	SYM(set_frame_callback, "oct_set_frame_callback");
	SYM(set_midi_callback, "oct_set_midi_callback");
	SYM(track_midi_channel, "oct_track_midi_channel");
	SYM(set_track_midi_channel, "oct_set_track_midi_channel");
	SYM(state_was_loaded, "oct_state_was_loaded");
	SYM(clock_source, "oct_clock_source");
	SYM(send_midi_realtime, "oct_send_midi_realtime");
#undef SYM
	return true;
}

bool EngineInstance::start(int slot) {
	std::lock_guard<std::mutex> lock(shutdownMutex_);
	if (shutDown_)
		return false;
	slot_ = slot;

	std::string path;
	if (!copyEngineDso(slot, &path)) {
		fprintf(stderr, "octopus: cannot create a per-instance engine DSO\n");
		return false;
	}
	dlh_ = dlopen(path.c_str(), RTLD_LOCAL | RTLD_NOW);
	// The loaded object remains mapped after unlink; no DSO copy accumulates
	// on disk when modules are recreated.
	unlink(path.c_str());
	if (!dlh_) {
		fprintf(stderr, "octopus: dlopen %s: %s\n", path.c_str(), dlerror());
		return false;
	}
	if (!loadApi())
		return false;

	// State file: slot 1 keeps the historical path; later slots get
	// their own so several instances stay independent.
	if (slot == 1)
		statePath_ = rack::asset::userDir + "/octopus_state.bin";
	else
		statePath_ = rack::asset::userDir + "/octopus_state_" + std::to_string(slot) + ".bin";

	oct_engine_opts_t opts = {};
	opts.hosted = 1;
	// Slot 1 keeps the OSC UDP port for external control surfaces and
	// the test scripts; later slots have no listener.
	opts.osc_udp_port = (slot == 1) ? 8000 : 0;
	// CV comes from the MIDI tap; no ALSA/winmm auto-connections.
	opts.out_a = -1;
	opts.out_b = -1;
	opts.midi_in = -1;
	opts.state_file = statePath_.c_str();

	api_.set_frame_callback(FRAME_TRAMPS[slot - 1]);
	api_.set_midi_callback(MIDI_TRAMPS[slot - 1]);

	if (api_.engine_start(&opts) != 0) {
		fprintf(stderr, "octopus: engine slot %d failed to start\n", slot);
		api_.engine_stop();
		return false;
	}

	// Fresh engine: all tracks default to MIDI channel 1, which merges
	// every track onto one CV voice. Assign unique channels so the
	// per-track outputs work out of the box (users can re-edit MCH).
	if (!api_.state_was_loaded()) {
		for (int i = 0; i < NUM_TRACKS; i++)
			api_.set_track_midi_channel(i, i + 1);
	}
	for (int i = 0; i < NUM_TRACKS; i++)
		trackCh_[i].store(api_.track_midi_channel(i));

	started_.store(true);
	injectorThread_ = std::thread(&EngineInstance::injectorLoop, this);
	return true;
}

void EngineInstance::trackChannels(int out[NUM_TRACKS]) {
	for (int i = 0; i < NUM_TRACKS; i++)
		out[i] = trackCh_[i].load();
}

void EngineInstance::queueClockPulse() {
	int pulses = clockPulses_.fetch_add(1) + 1;
	// Bound the backlog: at 24 PPQN only ~1 pulse per 10 ms is real.
	if (pulses > 64)
		clockPulses_.store(64);
	injectorCv_.notify_all();
}

// Injects queued clock pulses into the engine and refreshes the track
// channel map. Runs on its own thread: oct_send_midi_realtime() takes
// the firmware scheduler lock, which neither the audio nor the render
// thread may block on.
void EngineInstance::injectorLoop() {
	auto lastMap = std::chrono::steady_clock::now() - std::chrono::seconds(1);
	while (!stopping_.load()) {
		std::unique_lock<std::mutex> lock(injectorMutex_);
		injectorCv_.wait_for(lock, std::chrono::milliseconds(250));
		int pulses = clockPulses_.exchange(0);
		lock.unlock();
		for (int i = 0; i < pulses; i++)
			api_.send_midi_realtime(0xF8);

		auto now = std::chrono::steady_clock::now();
		if (now - lastMap > std::chrono::milliseconds(500)) {
			lastMap = now;
			for (int t = 0; t < NUM_TRACKS; t++)
				trackCh_[t].store(api_.track_midi_channel(t));
		}
	}
}

void EngineInstance::shutdown() {
	std::lock_guard<std::mutex> lock(shutdownMutex_);
	if (shutDown_)
		return;
	shutDown_ = true;
	if (!started_.load())
		return;
	started_.store(false);
	stopping_ = true;
	injectorCv_.notify_all();
	if (injectorThread_.joinable())
		injectorThread_.join();
	// Joins this engine's sequencer/render/OSC threads so no frame or
	// MIDI callback fires after teardown.
	api_.engine_stop();
}

EngineInstance::~EngineInstance() {
	// The DSO stays loaded; only the C++ wrapper is released here.
	shutdown();
}

uint64_t EngineInstance::mirVersion() {
	std::lock_guard<std::mutex> lock(mirMutex_);
	return mirVersion_;
}

void EngineInstance::copyMir(uint8_t out[170]) {
	std::lock_guard<std::mutex> lock(mirMutex_);
	std::memcpy(out, mir_, 170);
}

int EngineInstance::drainMidi(RawMidiEvent* out, int max) {
	// Never block the audio thread behind a sequencer callback.
	if (!midiMutex_.try_lock()) return 0;
	int n = midiCount_ < max ? midiCount_ : max;
	std::memcpy(out, midi_, n * sizeof(RawMidiEvent));
	midiCount_ -= n;
	if (midiCount_ > 0)
		std::memmove(midi_, midi_ + n, midiCount_ * sizeof(RawMidiEvent));
	midiMutex_.unlock();
	return n;
}

void EngineInstance::onFrame(const uint8_t* buf, int len) {
	if (len >= 20 && std::memcmp(buf, "/transport", 10) == 0) {
		// "/transport" (11 bytes, padded to 12) + ",i" tag (4) + int32
		const uint8_t* p = buf + 16;
		int v = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
		runBit_.store(v);
		return;
	}
	if (len < 186 || std::memcmp(buf, "/mir", 4) != 0)
		return;

	// "/mir" (8) + ",b" tag (4) + blob size (4) + 170 bytes
	const uint8_t* p = buf + 12;
	int blen = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
	p += 4;
	if (blen != 170 || p + 170 > buf + len)
		return;

	std::lock_guard<std::mutex> lock(mirMutex_);
	std::memcpy(mir_, p, 170);
	mirVersion_++;
}

void EngineInstance::onMidi(int type, int val0, int val1, int val2) {
	std::lock_guard<std::mutex> lock(midiMutex_);
	if (midiCount_ < 256) {
		midi_[midiCount_].type = (uint8_t)type;
		midi_[midiCount_].val0 = (uint8_t)val0;
		midi_[midiCount_].val1 = (uint8_t)val1;
		midi_[midiCount_].val2 = (uint8_t)val2;
		midiCount_++;
	}
}

// --- OSC packet builders (big-endian, 4-byte aligned) ---

static int pad4(int n) {
	return (n + 3) & ~3;
}

static void putI32(uint8_t* p, int v) {
	p[0] = (v >> 24) & 0xFF;
	p[1] = (v >> 16) & 0xFF;
	p[2] = (v >> 8) & 0xFF;
	p[3] = v & 0xFF;
}

static int packAddress(uint8_t* buf, const char* addr, const char* tag) {
	int pos = 0;
	int alen = (int)std::strlen(addr);
	std::memcpy(buf + pos, addr, alen + 1);
	pos = pad4(pos + alen + 1);
	int tlen = (int)std::strlen(tag);
	std::memcpy(buf + pos, tag, tlen + 1);
	pos = pad4(pos + tlen + 1);
	return pos;
}

int oscKey(uint8_t* buf, int keyIndex, int press) {
	int pos = packAddress(buf, "/key", ",ii");
	putI32(buf + pos, keyIndex);
	pos += 4;
	putI32(buf + pos, press);
	pos += 4;
	return pos;
}

int oscRotary(uint8_t* buf, int rotIndex, int dir) {
	int pos = packAddress(buf, "/rotary", ",ii");
	putI32(buf + pos, rotIndex);
	pos += 4;
	putI32(buf + pos, dir);
	pos += 4;
	return pos;
}

int oscTransport(uint8_t* buf, const char* cmd) {
	int pos = packAddress(buf, "/transport", ",s");
	int clen = (int)std::strlen(cmd);
	std::memcpy(buf + pos, cmd, clen + 1);
	pos = pad4(pos + clen + 1);
	return pos;
}

int oscClockSource(uint8_t* buf, int source) {
	int pos = packAddress(buf, "/clocksource", ",i");
	putI32(buf + pos, source);
	pos += 4;
	return pos;
}

} // namespace octopus

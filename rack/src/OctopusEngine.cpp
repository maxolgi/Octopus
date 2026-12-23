#include "OctopusEngine.hpp"
#include <chrono>
#include <cstring>
#include <string>

#include <rack.hpp>


namespace octopus {

static void engineFrameCb(const unsigned char* buf, int len) {
	engine().onFrame(buf, len);
}

static void engineMidiCb(int type, int val0, int val1, int val2) {
	engine().onMidi(type, val0, val1, val2);
}

Engine& engine() {
	static Engine instance;
	return instance;
}

bool Engine::start() {
	bool expected = false;
	if (!started_.compare_exchange_strong(expected, true))
		return false;

	// State lives in the Rack user dir; the engine copies the string.
	static std::string statePath = rack::asset::userDir + "/octopus_state.bin";

	oct_engine_opts_t opts = {};
	opts.hosted = 1;
	// External OSC control surfaces (and tests/test_osc.py) keep working.
	opts.osc_udp_port = 8000;
	// CV comes from the MIDI tap; no ALSA/winmm auto-connections.
	opts.out_a = -1;
	opts.out_b = -1;
	opts.midi_in = -1;
	opts.state_file = statePath.c_str();

	oct_set_frame_callback(engineFrameCb);
	oct_set_midi_callback(engineMidiCb);
	oct_engine_start(&opts);

	// Fresh engine: all tracks default to MIDI channel 1, which merges
	// every track onto one CV voice. Assign unique channels so the
	// per-track outputs work out of the box (users can re-edit MCH).
	if (!oct_state_was_loaded()) {
		for (int i = 0; i < NUM_TRACKS; i++)
			oct_set_track_midi_channel(i, i + 1);
	}

	for (int i = 0; i < NUM_TRACKS; i++)
		trackCh_[i].store(oct_track_midi_channel(i));

	injectorThread_ = std::thread(&Engine::injectorLoop, this);
	return true;
}

void Engine::trackChannels(int out[NUM_TRACKS]) {
	for (int i = 0; i < NUM_TRACKS; i++)
		out[i] = trackCh_[i].load();
}

void Engine::queueClockPulse() {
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
void Engine::injectorLoop() {
	auto lastMap = std::chrono::steady_clock::now() - std::chrono::seconds(1);
	while (!stopping_.load()) {
		std::unique_lock<std::mutex> lock(injectorMutex_);
		injectorCv_.wait_for(lock, std::chrono::milliseconds(250));
		int pulses = clockPulses_.exchange(0);
		lock.unlock();
		for (int i = 0; i < pulses; i++)
			oct_send_midi_realtime(0xF8);

		auto now = std::chrono::steady_clock::now();
		if (now - lastMap > std::chrono::milliseconds(500)) {
			lastMap = now;
			for (int t = 0; t < NUM_TRACKS; t++)
				trackCh_[t].store(oct_track_midi_channel(t));
		}
	}
}

void Engine::shutdown() {
	bool expected = false;
	if (!shutDown_.compare_exchange_strong(expected, true))
		return;
	stopping_ = true;
	injectorCv_.notify_all();
	if (injectorThread_.joinable())
		injectorThread_.join();
	// Joins the sequencer/render/OSC threads so no frame or MIDI
	// callbacks fire after this object's members are destroyed.
	oct_engine_stop();
}

Engine::~Engine() {
	shutdown();
}

uint64_t Engine::mirVersion() {
	std::lock_guard<std::mutex> lock(mirMutex_);
	return mirVersion_;
}

void Engine::copyMir(uint8_t out[170]) {
	std::lock_guard<std::mutex> lock(mirMutex_);
	std::memcpy(out, mir_, 170);
}

int Engine::drainMidi(RawMidiEvent* out, int max) {
	std::lock_guard<std::mutex> lock(midiMutex_);
	int n = midiCount_ < max ? midiCount_ : max;
	std::memcpy(out, midi_, n * sizeof(RawMidiEvent));
	midiCount_ -= n;
	if (midiCount_ > 0)
		std::memmove(midi_, midi_ + n, midiCount_ * sizeof(RawMidiEvent));
	return n;
}

void Engine::onFrame(const uint8_t* buf, int len) {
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

void Engine::onMidi(int type, int val0, int val1, int val2) {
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

int oscSave(uint8_t* buf) {
	return packAddress(buf, "/save", ",");
}

void oscSend(const uint8_t* buf, int len) {
	oct_send_osc(buf, len);
}

} // namespace octopus

#pragma once
#include "rack.hpp"
#include "OctopusEngine.hpp"

namespace octopus {

using namespace rack;

struct OctopusModule : engine::Module {
	// Per-track outputs: GATE/PITCH/VEL triplets for tracks 0-9, plus
	// the MIDI clock trigger and the external clock input.
	enum OutputIds {
		TRACK_GATE_BASE,    // + 0..9
		TRACK_PITCH_BASE,   // + 0..9
		TRACK_VEL_BASE,     // + 0..9
		CLOCK_OUTPUT,
		NUM_OUTPUTS
	};
	enum InputIds {
		CLOCK_INPUT,
		NUM_INPUTS
	};

	// True for the module instance that started the engine; only the owner
	// drains the MIDI tap queue (single consumer).
	bool owner = false;

	float pitch_[NUM_TRACKS] = {};
	float gate_[NUM_TRACKS] = {};
	float vel_[NUM_TRACKS] = {};

	dsp::PulseGenerator clockPulse_;
	dsp::SchmittTrigger clockInput_;

	OctopusModule();

	void process(const ProcessArgs& args) override;
	void applyNote(int track, uint8_t note, uint8_t vel);
};

struct OctopusModuleWidget : app::ModuleWidget {
	OctopusModuleWidget(OctopusModule* module);
	void appendContextMenu(ui::Menu* menu) override;
};

} // namespace octopus

extern rack::plugin::Model* modelOctopus;

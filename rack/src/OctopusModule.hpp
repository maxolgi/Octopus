#pragma once
#include "rack.hpp"

namespace octopus {

using namespace rack;

struct OctopusModule : engine::Module {
	static const int NUM_OUTPUTS = 4;
	static const int MAX_CHANNELS = 16;
	enum OutputIds {
		PITCH_OUTPUT,
		GATE_OUTPUT,
		VEL_OUTPUT,
		CLOCK_OUTPUT,
	};

	// True for the module instance that started the engine; only the owner
	// drains the MIDI tap queue (single consumer).
	bool owner = false;

	float pitch_[MAX_CHANNELS] = {};
	float gate_[MAX_CHANNELS] = {};
	float vel_[MAX_CHANNELS] = {};
	bool clockPulse_ = false;

	OctopusModule();

	void process(const ProcessArgs& args) override;
	void applyNote(int channel, uint8_t note, uint8_t vel);
};

struct OctopusModuleWidget : app::ModuleWidget {
	OctopusModuleWidget(OctopusModule* module);
	void appendContextMenu(ui::Menu* menu) override;
};

} // namespace octopus

extern rack::plugin::Model* modelOctopus;

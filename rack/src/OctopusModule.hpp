#pragma once
#include "rack.hpp"
#include "OctopusEngine.hpp"

namespace octopus {

using namespace rack;

struct OctopusModule : engine::Module {
	// Per-track outputs: GATE/PITCH/VEL triplets for tracks 0-9, plus
	// the MIDI clock trigger and the external clock input.
	enum OutputIds {
		TRACK_GATE_BASE = 0,
		TRACK_PITCH_BASE = TRACK_GATE_BASE + NUM_TRACKS,
		TRACK_VEL_BASE = TRACK_PITCH_BASE + NUM_TRACKS,
		CLOCK_OUTPUT = TRACK_VEL_BASE + NUM_TRACKS,
		NUM_OUTPUTS = CLOCK_OUTPUT + 1
	};
	enum InputIds {
		CLOCK_INPUT,
		NUM_INPUTS
	};

	// This module's engine instance — every instance is a full
	// independent sequencer. NULL when no free slot remains.
	EngineInstance* engineInst = NULL;
	std::string statePath_;
	bool removed_ = false;

	float pitch_[NUM_TRACKS] = {};
	float gate_[NUM_TRACKS] = {};
	float vel_[NUM_TRACKS] = {};

	dsp::PulseGenerator clockPulse_;
	dsp::SchmittTrigger clockInput_;

	OctopusModule();

	void ensureEngine();
	void process(const ProcessArgs& args) override;
	void applyNote(int track, uint8_t note, uint8_t vel);

	void onAdd(const AddEvent& e) override;
	void onRemove(const RemoveEvent& e) override;

	// Rack patch save (and clean-exit autosave) → engine state save
	void onSave(const SaveEvent& e) override;
};

struct MirFramebuffer;
struct SurfaceWidget;

struct OctopusModuleWidget : app::ModuleWidget {
	EngineInstance* engine_ = NULL;
	MirFramebuffer* framebuffer_ = NULL;
	SurfaceWidget* surface_ = NULL;

	OctopusModuleWidget(OctopusModule* module);
	void step() override;
	void appendContextMenu(ui::Menu* menu) override;
};

} // namespace octopus

extern rack::plugin::Model* modelOctopus;

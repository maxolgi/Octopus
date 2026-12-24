#include "OctopusModule.hpp"
#include "OctopusEngine.hpp"
#include "OctopusWidget.hpp"

#include "componentlibrary.hpp"

namespace octopus {

// Per-track jacks: left columns aligned with the matrix rows
static float trackPortY(int track) {
	return ROW0_Y + track * ROW_H + 13.5f;
}

OctopusModule::OctopusModule() {
	config(0, NUM_INPUTS, NUM_OUTPUTS, 0);
	for (int t = 0; t < NUM_TRACKS; t++) {
		configOutput(TRACK_GATE_BASE + t, "Gate (10V)");
		configOutput(TRACK_PITCH_BASE + t, "Pitch (1V/oct)");
		configOutput(TRACK_VEL_BASE + t, "Velocity (10V)");
	}
	configOutput(CLOCK_OUTPUT, "MIDI clock trigger (24 PPQN)");
	configInput(CLOCK_INPUT, "External MIDI clock (set clock source to External)");
}

void OctopusModule::ensureEngine() {
	if (!removed_ && !engineInst && !statePath_.empty())
		engineInst = acquireEngine(statePath_);
}

void OctopusModule::onAdd(const AddEvent& e) {
	(void)e;
	removed_ = false;
	// Patch storage is module-specific and is restored with the Rack patch.
	statePath_ = createPatchStorageDirectory() + "/octopus_state.bin";
	ensureEngine();
}

void OctopusModule::onRemove(const RemoveEvent& e) {
	(void)e;
	removed_ = true;
	if (engineInst) {
		engineInst->saveState();
		releaseEngine(engineInst);
		engineInst = NULL;
	}
}

// Saving the Rack patch (or Rack's autosave on clean exit) persists the
// engine state, so sequences survive without the panel button.
void OctopusModule::onSave(const SaveEvent& e) {
	(void)e;
	ensureEngine();
	if (engineInst)
		engineInst->saveState();
}

void OctopusModule::applyNote(int track, uint8_t note, uint8_t vel) {
	if (track < 0 || track >= NUM_TRACKS)
		return;
	if (vel > 0) {
		pitch_[track] = note / 12.f;
		vel_[track] = 10.f * vel / 127.f;
		gate_[track] = 10.f;
	}
	else {
		gate_[track] = 0.f;
	}
}

void OctopusModule::process(const ProcessArgs& args) {
	// CLOCK input: rising edge queues a pulse for the injector thread
	// (the engine call takes the scheduler lock — not from the audio
	// thread). The engine ignores pulses unless clock source is EXT.
	if (engineInst && inputs[CLOCK_INPUT].isConnected()) {
		if (clockInput_.process(inputs[CLOCK_INPUT].getVoltage()))
			engineInst->queueClockPulse();
	}

	if (engineInst) {
		int trackCh[NUM_TRACKS];
		engineInst->trackChannels(trackCh);

		RawMidiEvent ev[64];
		int n = engineInst->drainMidi(ev, 64);
		for (int i = 0; i < n; i++) {
			const RawMidiEvent& e = ev[i];
			switch (e.type) {
				case 0: {
					// Route to every track whose channel (val0 encoding)
					// matches the event's. Unique MCH = 1 CV voice/track.
					for (int t = 0; t < NUM_TRACKS; t++) {
						if (trackCh[t] == e.val0)
							applyNote(t, e.val1, e.val2);
					}
					break;
				}
				case 3:
					if (e.val0 == 0xF8)
						clockPulse_.trigger(1e-3f);
					break;
				default:
					break;
			}
		}

		for (int t = 0; t < NUM_TRACKS; t++) {
			outputs[TRACK_GATE_BASE + t].setVoltage(gate_[t]);
			outputs[TRACK_PITCH_BASE + t].setVoltage(pitch_[t]);
			outputs[TRACK_VEL_BASE + t].setVoltage(vel_[t]);
		}
		outputs[CLOCK_OUTPUT].setVoltage(clockPulse_.process(args.sampleTime) * 10.f);
	}
	else {
		for (int i = 0; i < NUM_OUTPUTS; i++)
			outputs[i].setChannels(0);
	}
}

OctopusModuleWidget::OctopusModuleWidget(OctopusModule* module) {
	setModule(module);
	box.size = math::Vec(PANEL_W, PANEL_H);

	// Panel: framebuffer wrapper (MIR-driven redraws) + custom surface.
	if (module)
		module->ensureEngine();
	EngineInstance* engine = module ? module->engineInst : NULL;
	engine_ = engine;
	framebuffer_ = new MirFramebuffer();
	framebuffer_->engine_ = engine;
	framebuffer_->box.pos = math::Vec(0, 0);
	framebuffer_->box.size = box.size;
	surface_ = new SurfaceWidget(engine);
	surface_->box.pos = math::Vec(0, 0);
	surface_->box.size = box.size;
	framebuffer_->addChild(surface_);
	addChild(framebuffer_);

	if (module) {
		for (int t = 0; t < NUM_TRACKS; t++) {
			for (int c = 0; c < 3; c++) {
				int outputId = (c == 0 ? OctopusModule::TRACK_GATE_BASE
				              : c == 1 ? OctopusModule::TRACK_PITCH_BASE
				              : OctopusModule::TRACK_VEL_BASE) + t;
				addOutput(createOutputCentered<PJ301MPort>(
					math::Vec(TRACK_PORT_X[c], trackPortY(t)), module, outputId));
			}
		}
		addInput(createInputCentered<PJ301MPort>(
			math::Vec(CLOCK_PORT_X[0], CLOCK_PORT_Y), module, OctopusModule::CLOCK_INPUT));
		addOutput(createOutputCentered<PJ301MPort>(
			math::Vec(CLOCK_PORT_X[1], CLOCK_PORT_Y), module, OctopusModule::CLOCK_OUTPUT));
	}
}

void OctopusModuleWidget::step() {
	if (module) {
		OctopusModule* m = dynamic_cast<OctopusModule*>(module);
		if (m && m->engineInst != engine_) {
			engine_ = m->engineInst;
			if (framebuffer_) framebuffer_->engine_ = engine_;
			if (surface_) surface_->engine_ = engine_;
		}
	}
	ModuleWidget::step();
}

void OctopusModuleWidget::appendContextMenu(ui::Menu* menu) {
	OctopusModule* m = dynamic_cast<OctopusModule*>(module);
	if (!m)
		return;
	m->ensureEngine();
	EngineInstance* e = m->engineInst;

	menu->addChild(createMenuLabel("Octopus engine"));
	if (!e) {
		menu->addChild(createMenuLabel("No free engine slot — restart Rack"));
		return;
	}
	menu->addChild(createMenuLabel("State: " + e->statePath()));

	// Clock source: internal free-run or external (CLK IN pulses).
	int source = e->clockSource();
	menu->addChild(createMenuLabel("Clock source"));
	menu->addChild(createMenuItem("Internal (tempo)", CHECKMARK(source == 1), [=]() {
		uint8_t buf[64];
		e->send(buf, oscClockSource(buf, 1));
	}));
	menu->addChild(createMenuItem("External (CLK IN)", CHECKMARK(source == 2), [=]() {
		uint8_t buf[64];
		e->send(buf, oscClockSource(buf, 2));
	}));

	menu->addChild(createMenuItem("Save engine state", "", [=]() {
		e->saveState();
	}));
}

} // namespace octopus

rack::plugin::Model* modelOctopus = rack::createModel<octopus::OctopusModule, octopus::OctopusModuleWidget>("Octopus");

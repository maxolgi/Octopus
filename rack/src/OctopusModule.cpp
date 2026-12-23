#include "OctopusModule.hpp"
#include "OctopusEngine.hpp"
#include "OctopusWidget.hpp"

#include "componentlibrary.hpp"

namespace octopus {

static const float PORT_Y = 361.f;
static const float PORT_XS[OctopusModule::NUM_OUTPUTS] = {254.f, 296.f, 338.f, 380.f};
static const char* PORT_LABELS[OctopusModule::NUM_OUTPUTS] = {"PITCH", "GATE", "VEL", "CLK"};

OctopusModule::OctopusModule() {
	config(0, 0, NUM_OUTPUTS, 0);
	configOutput(PITCH_OUTPUT, "Pitch (1V/oct, poly = MIDI ch 1-16, port A)");
	configOutput(GATE_OUTPUT, "Gate (10V, poly = MIDI ch 1-16, port A)");
	configOutput(VEL_OUTPUT, "Velocity (10V, poly = MIDI ch 1-16, port A)");
	configOutput(CLOCK_OUTPUT, "MIDI clock trigger (one block per 0xF8)");
	owner = engine().start();
}

void OctopusModule::applyNote(int channel, uint8_t note, uint8_t vel) {
	if (channel < 0 || channel >= MAX_CHANNELS)
		return;
	if (vel > 0) {
		pitch_[channel] = note / 12.f;
		vel_[channel] = 10.f * vel / 127.f;
		gate_[channel] = 10.f;
	}
	else {
		gate_[channel] = 0.f;
	}
}

void OctopusModule::process(const ProcessArgs& args) {
	if (owner) {
		RawMidiEvent ev[64];
		int n = engine().drainMidi(ev, 64);
		for (int i = 0; i < n; i++) {
			const RawMidiEvent& e = ev[i];
			switch (e.type) {
				case 0: {
					// Channel encoding: 1-16 out_A, 17-32 out_B,
					// 33-48 out_A, 49-64 out_B. CV uses port A.
					int v0 = e.val0;
					if (v0 >= 1 && v0 <= 16)
						applyNote(v0 - 1, e.val1, e.val2);
					else if (v0 >= 33 && v0 <= 48)
						applyNote(v0 - 33, e.val1, e.val2);
					break;
				}
				case 3:
					if (e.val0 == 0xF8)
						clockPulse_ = true;
					break;
				default:
					break;
			}
		}
	}

	if (owner) {
		for (int i = 0; i < NUM_OUTPUTS; i++)
			outputs[i].setChannels(i == CLOCK_OUTPUT ? 1 : MAX_CHANNELS);
		for (int c = 0; c < MAX_CHANNELS; c++) {
			outputs[PITCH_OUTPUT].setVoltage(pitch_[c], c);
			outputs[GATE_OUTPUT].setVoltage(gate_[c], c);
			outputs[VEL_OUTPUT].setVoltage(vel_[c], c);
		}
		outputs[CLOCK_OUTPUT].setVoltage(clockPulse_ ? 10.f : 0.f);
	}
	else {
		for (int i = 0; i < NUM_OUTPUTS; i++)
			outputs[i].setChannels(0);
	}
	clockPulse_ = false;
}

OctopusModuleWidget::OctopusModuleWidget(OctopusModule* module) {
	setModule(module);
	box.size = math::Vec(PANEL_W, PANEL_H);

	// Panel: framebuffer wrapper (MIR-driven redraws) + custom surface.
	auto* fb = new MirFramebuffer();
	fb->box.pos = math::Vec(0, 0);
	fb->box.size = box.size;
	auto* surface = new SurfaceWidget(module ? module->owner : false);
	surface->box.pos = math::Vec(0, 0);
	surface->box.size = box.size;
	fb->addChild(surface);
	addChild(fb);

	if (module) {
		for (int i = 0; i < OctopusModule::NUM_OUTPUTS; i++) {
			addOutput(createOutputCentered<PJ301MPort>(
				math::Vec(PORT_XS[i], PORT_Y), module, i));
		}
	}
}

void OctopusModuleWidget::appendContextMenu(ui::Menu* menu) {
	OctopusModule* m = dynamic_cast<OctopusModule*>(module);
	if (!m)
		return;
	menu->addChild(createMenuLabel("Octopus engine"));
	if (!m->owner)
		menu->addChild(createMenuLabel("Engine owned by another Octopus module"));
	menu->addChild(createMenuLabel("State: " + rack::asset::userDir + "/octopus_state.bin"));
	menu->addChild(createMenuItem("Save engine state", "", [=]() {
		oct_save_state(nullptr);
	}));
}

} // namespace octopus

rack::plugin::Model* modelOctopus = rack::createModel<octopus::OctopusModule, octopus::OctopusModuleWidget>("Octopus");

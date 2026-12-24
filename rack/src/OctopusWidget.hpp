#pragma once
#include <memory>
#include "rack.hpp"

namespace octopus {

using namespace rack;

constexpr float PANEL_W = 1040.f;
constexpr float PANEL_H = 380.f;

// Matrix geometry — shared with the per-track port placement
constexpr float ROW0_Y = 40.f;
constexpr float ROW_H = 27.f;

// Jack field on the far left: per-track GATE/PITCH/VEL columns aligned
// with the matrix rows, clock jacks at the bottom.
constexpr float TRACK_PORT_X[3] = {20.f, 52.f, 84.f};
constexpr float CLOCK_PORT_X[2] = {20.f, 52.f};
constexpr float CLOCK_PORT_Y = 361.f;

struct SurfaceWidget;
struct EngineInstance;

// Caches the whole panel in a framebuffer; marks itself dirty whenever the
// engine publishes a new MIR frame so LEDs animate.
struct MirFramebuffer : widget::FramebufferWidget {
	uint64_t drawn_ = 0;
	std::shared_ptr<EngineInstance> engine_;
	void step() override;
};

// The whole Octopus control surface: matrix, attribute/mutator columns,
// mix strip, circle, rotaries. One widget that draws everything from the
// MIR snapshot and hit-tests mouse events against the same tables.
struct SurfaceWidget : widget::OpaqueWidget {
	// Empty when no free engine slot: the surface still draws (LEDs off)
	// and input is ignored.
	std::shared_ptr<EngineInstance> engine_;

	struct KeyButton {
		int key;               // OSC key index
		const char* label;
		math::Rect r;
		int ledSet, ledRow, ledBit;  // -1: no LED
		// 0: LED left, label right (wide buttons)
		// 1: LED above, label below (compact ring buttons)
		int style;
	};
	struct RotaryDef {
		int index;             // OSC rotary index
		const char* label;
		math::Vec c;           // knob center
		float angle;           // visual rotation (deg), like the web GUI nut
		RotaryDef() : index(0), label(NULL), angle(0.f) {}
		RotaryDef(int index, const char* label, math::Vec c)
		    : index(index), label(label), c(c), angle(0.f) {}
	};

	std::vector<KeyButton> keys_;
	std::vector<RotaryDef> rotaries_;

	// MIR snapshot (copied in step())
	uint8_t mir_[170];
	uint64_t mirVersion_ = 0;

	// Interaction state (UI thread)
	int heldKey_ = -1;
	bool painting_ = false;
	int lastPad_ = -1;
	int dragRotary_ = -1;
	float dragAccum_ = 0.f;
	math::Vec cursor_;

	// Wheel state: one detent per full notch; smooth trackpad deltas
	// accumulate, and the accumulator resets when hovering another knob.
	float scrollAccum_ = 0.f;
	int scrollRotary_ = -1;

	SurfaceWidget(std::shared_ptr<EngineInstance> engine);

	void step() override;
	void draw(const DrawArgs& args) override;
	void onButton(const ButtonEvent& e) override;
	void onDragMove(const DragMoveEvent& e) override;
	void onHoverScroll(const HoverScrollEvent& e) override;

	bool hitPad(const math::Vec& pos, int* key);
	bool hitKey(const math::Vec& pos, const KeyButton** out);
	bool hitRotary(const math::Vec& pos, int* index);

	void sendKey(int key, int press);
	void sendRotary(int index, int dir);
	void requestRepaint();

	// 0=off 1=red 2=green 3=yellow
	int ledState(int set, int row, int bit) const;

	void buildTables();

	void drawBackground(NVGcontext* vg);
	void drawMatrix(NVGcontext* vg);
	void drawMixStrip(NVGcontext* vg);
	void drawCircle(NVGcontext* vg);
	void drawBottomBar(NVGcontext* vg);
};

} // namespace octopus

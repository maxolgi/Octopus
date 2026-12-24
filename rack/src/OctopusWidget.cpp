#include "OctopusWidget.hpp"
#include "OctopusEngine.hpp"

#include <GLFW/glfw3.h>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace octopus {

using namespace rack;

// --- layout constants (mirrors web_gui.html geometry) ---

static const float PAD_W = 26.f;
static const float TRACKNO_X = 116.f;
static const float LROT_X = 136.f;
static const float ATTR_X = 154.f;
static const float ATTR_W = 38.f;
static const float BTN_H = 24.f;
static const float PADS_X = 196.f;
static const float PADS_W = 16.f * PAD_W;
static const float MUT_X = 618.f;
static const float MUT_W = 46.f;
static const float RROT_X = 679.f;
static const float RROT_LBL_X = 694.f;

static const float MIX_Y = 316.f;
static const float MIX_H = 18.f;

static const float CIRCLE_CX = 862.f;
// Aligned with the matrix center (between tracks 4 and 5)
static const float CIRCLE_CY = 175.f;
static const float R_OUT = 130.f;
static const float R_IN = 78.f;

static const float R_ARC = 165.f;  // chord-arc radius (outside the outer ring)

static const float TPO_X = 1020.f;
static const float TPO_Y = 50.f;

static const float SAVE_X = 96.f;
static const float SAVE_Y = 344.f;
static const float SAVE_W = 64.f;
static const float SAVE_H = 20.f;

static const char* ATTR_LABELS[10] = {"VEL", "PIT", "LEN", "STR", "POS", "DIR", "AMT", "GRV", "MCC", "MCH"};
static const char* MUT_LABELS[10] = {"TGGL", "SOLO", "CLR", "RND", "FLT", "RMX", "EFF", "ZOOM", "CPY", "PST"};
static const char* MIX_LABELS[16] = {"MIX", "SEL", "ATR", "VOL", "PAN", "MOD", "EXP", "U0", "U1", "U2", "U3", "U4", "U5", "MUT", "EDT", "ESC"};

// Center cluster: PAGE on top, GRID+STEP and TRK+PLAY pairs, MAP below
// (mirrors the hardware's center button arrangement)
struct CircleKey {
	int key;
	const char* label;
	int ledSet, ledRow, ledBit;
};
static const CircleKey OUTER_RING[32] = {
	{215, "BK9",  0, 13, 0}, {224, "100",  1, 13, 7}, {233, "200",  1, 13, 6}, {213, "CHN", 0, 14, 5},
	{214, "FLW",  0, 14, 6}, {243, "MY",   1, 13, 3}, {244, "PEN",  1, 13, 2}, {245, "WHL", 1, 13, 1},
	{246, "MAJ",  1, 13, 0}, {242, "PGM",  1, 13, 4}, {234, "TPO",  1, 13, 5}, {247, "MIN", 1, 14, 7},
	{248, "DIM",  1, 14, 6}, {250, "P4",   1, 14, 4}, {241, "P1",   1, 14, 2}, {232, "PSE", 1, 14, 1},
	{231, "STP",  1, 14, 0}, {223, "REC",  0, 14, 7}, {240, "P2",   1, 14, 3}, {249, "CHR", 1, 14, 5},
	{205, "CH1",  0, 14, 4}, {204, "CH2",  0, 14, 3}, {203, "CH3",  0, 14, 2}, {202, "CH4",  0, 14, 1},
	{201, "BK1",  0, 14, 0}, {200, "BK2",  0, 13, 7}, {199, "BK3",  0, 13, 6}, {198, "BK4",  0, 13, 5},
	{197, "BK5",  0, 13, 4}, {207, "BK6",  0, 13, 3}, {206, "BK7",  0, 13, 2}, {216, "BK8",  0, 13, 1},
};
static const CircleKey INNER_RING[16] = {
	{225, "F#",  0, 15, 0}, {226, "G",  1, 15, 7}, {235, "G#", 1, 15, 6}, {236, "A",  1, 15, 5},
	{237, "A#", 1, 15, 4}, {238, "B",  1, 15, 3}, {239, "CUP", 1, 15, 2}, {230, "CAD", 1, 15, 1},
	{222, "SSEL", 1, 15, 0}, {221, "SMOD", 0, 15, 7}, {212, "C", 0, 15, 6}, {211, "C#", 0, 15, 5},
	{210, "D",  0, 15, 4}, {209, "D#", 0, 15, 3}, {208, "E",  0, 15, 2}, {217, "F", 0, 15, 1},
};
// Center cluster: PAGE top, GRID/STEP + TRK/PLAY pairs, MAP bottom
static const CircleKey CENTER[6] = {
	{218, "GRID", 0, 16, 0}, {219, "PAGE", 0, 16, 1}, {220, "TRK", 0, 16, 4},
	{227, "STEP", 0, 16, 2}, {228, "MAP",  0, 16, 3}, {229, "PLAY", 0, 16, 5},
};
// (dx, dy) per CENTER entry: GRID, PAGE, TRK, STEP, MAP, PLAY
static const float CENTER_POS[6][2] = {
	{-36.f, -18.f},  // GRID
	{-17.f, -37.f},  // PAGE
	{-36.f, 1.f},    // TRK
	{2.f,   -18.f},  // STEP
	{-17.f, 20.f},   // MAP
	{2.f,   1.f},    // PLAY
};
// Side bow (chords), 2 rows x 4
static const CircleKey CHORDS[8] = {
	{251, "ALN", 1, 16, 7}, {258, "C0", 1, 16, 0}, {257, "C1", 1, 16, 1}, {256, "C2", 1, 16, 2},
	{255, "C3",  1, 16, 3}, {254, "C4", 1, 16, 4}, {253, "C5", 1, 16, 5}, {252, "C6", 1, 16, 6},
};

// --- colors ---

static const NVGcolor PANEL_BG = color::WHITE;
static const NVGcolor PANEL_EDGE = {0.16f, 0.15f, 0.13f, 1.f};
static const NVGcolor BTN_BG = {0.80f, 0.80f, 0.80f, 1.f};   // knob-body gray
static const NVGcolor BTN_EDGE = {0.53f, 0.53f, 0.53f, 1.f}; // knob rim gray
static const NVGcolor LED_OFF = {0.71f, 0.71f, 0.71f, 1.f}; // slightly darker than BTN_BG
static const NVGcolor LED_RED = {0.88f, 0.19f, 0.19f, 1.f};
static const NVGcolor LED_GREEN = {0.19f, 0.72f, 0.19f, 1.f};
static const NVGcolor LED_YELLOW = {0.88f, 0.75f, 0.19f, 1.f};
static const NVGcolor LABEL_FG = {0.f, 0.f, 0.f, 1.f};
static const NVGcolor PANEL_FG = {0.26f, 0.25f, 0.23f, 1.f};

// --- font ---

// Re-fetched each call: loadFont() caches by path, and holding a Font
// reference across frames breaks when the GL context is recreated
// (DAW-hosted Rack, see Migrate2 §2.1).
static std::shared_ptr<window::Font> panelFont() {
	return APP->window->loadFont(asset::system("res/fonts/DejaVuSans.ttf"));
}

static void drawText(NVGcontext* vg, float x, float y, float size, const char* s, NVGcolor color, int align) {
	auto font = panelFont();
	if (!font)
		return;
	nvgFontFaceId(vg, font->handle);
	nvgFontSize(vg, size);
	nvgFillColor(vg, color);
	nvgTextAlign(vg, align);
	nvgText(vg, x, y, s, NULL);
}

static void fillRounded(NVGcontext* vg, const math::Rect& r, float rad, NVGcolor fill, NVGcolor stroke) {
	nvgBeginPath(vg);
	nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, rad);
	nvgFillColor(vg, fill);
	nvgFill(vg);
	if (stroke.a > 0.f) {
		nvgStrokeColor(vg, stroke);
		nvgStrokeWidth(vg, 1.f);
		nvgStroke(vg);
	}
}

static void drawLed(NVGcontext* vg, math::Vec c, float radius, int state) {
	NVGcolor col = LED_OFF;
	if (state == 1) col = LED_RED;
	else if (state == 2) col = LED_GREEN;
	else if (state == 3) col = LED_YELLOW;
	nvgBeginPath(vg);
	nvgCircle(vg, c.x, c.y, radius);
	nvgFillColor(vg, col);
	nvgFill(vg);
}

// Hex-nut encoder knob — like the Octopus hardware and the web GUI's
// .knob-cap: pointy-top hexagon, diagonal metallic gradient, drop
// shadow, rotating ±20° per detent.
static void hexPath(NVGcontext* vg, float r) {
	for (int i = 0; i < 6; i++) {
		float a = -M_PI / 2.f + i * (M_PI / 3.f);
		float x = r * cosf(a);
		float y = r * sinf(a);
		if (i == 0)
			nvgMoveTo(vg, x, y);
		else
			nvgLineTo(vg, x, y);
	}
	nvgClosePath(vg);
}

static void drawKnob(NVGcontext* vg, math::Vec c, float radius, float angle) {
	nvgSave(vg);
	nvgTranslate(vg, c.x, c.y);
	nvgRotate(vg, angle * M_PI / 180.f);

	// Drop shadow
	nvgBeginPath(vg);
	nvgTranslate(vg, 0, 1.5f);
	hexPath(vg, radius);
	nvgTranslate(vg, 0, -1.5f);
	nvgFillColor(vg, nvgRGBA(0, 0, 0, 60));
	nvgFill(vg);

	// Nut with metallic gradient
	nvgBeginPath(vg);
	hexPath(vg, radius);
	NVGpaint grad = nvgLinearGradient(vg, -radius, -radius, radius, radius,
		nvgRGB(0xec, 0xec, 0xec), nvgRGB(0xa8, 0xa8, 0xa8));
	nvgFillPaint(vg, grad);
	nvgFill(vg);
	nvgStrokeColor(vg, nvgRGB(0x88, 0x88, 0x88));
	nvgStrokeWidth(vg, 1.f);
	nvgStroke(vg);
	nvgRestore(vg);
}

// ============================================================
// Table construction
// ============================================================

void SurfaceWidget::buildTables() {
	keys_.clear();
	rotaries_.clear();

	// Per-row: attribute + mutator buttons and both rotaries
	for (int r = 0; r < 10; r++) {
		float y = ROW0_Y + r * ROW_H;

		{
			KeyButton b;
			b.key = r + 1;
			b.label = ATTR_LABELS[r];
			b.r = math::Rect(ATTR_X, y + 1, ATTR_W, BTN_H);
			if (r < 5) { b.ledSet = 0; b.ledRow = 11; b.ledBit = 4 - r; }
			else       { b.ledSet = 0; b.ledRow = 12; b.ledBit = 10 - r; }
			b.style = 0;
			keys_.push_back(b);
		}
		{
			KeyButton b;
			b.key = 187 + r;
			b.label = MUT_LABELS[r];
			b.r = math::Rect(MUT_X, y + 1, MUT_W, BTN_H);
			if (r < 5) { b.ledSet = 1; b.ledRow = 11; b.ledBit = r + 1; }
			else       { b.ledSet = 1; b.ledRow = 12; b.ledBit = r - 5; }
			b.style = 0;
			keys_.push_back(b);
		}

		// Left rotary = track MIX knob (R9..R0), right = attribute knob
		rotaries_.push_back({20 - r, nullptr, math::Vec(LROT_X, y + 13)});
		rotaries_.push_back({r + 1, ATTR_LABELS[r], math::Vec(RROT_X, y + 13)});
	}

	// Mix strip
	for (int i = 0; i < 16; i++) {
		KeyButton b;
		b.key = 21 + 11 * i;
		b.label = MIX_LABELS[i];
		float x = PADS_X + i * PAD_W;
		if (i == 0)
			x = LROT_X - 12.f;                       // MIX: centered on the left knob column
		if (i == 1)
			x = ATTR_X;                              // SEL: below the attribute column, left-aligned
		if (i >= 7 && i <= 12)
			x = PADS_X + (i + 1) * PAD_W;            // U0..U5: one column right
		if (i == 13)
			x = MUT_X + MUT_W - (PAD_W - 1.f);       // MUT: right edge aligned with the mutators
		if (i == 14)
			x = RROT_X - 12.f;                       // EDT: centered on the knob column
		if (i == 15)
			x = RROT_X + 15.f;                       // ESC: same gap after EDT as MUT-to-EDT
		b.r = math::Rect(x, MIX_Y, PAD_W - 1.f, MIX_H);
		b.ledSet = i < 8 ? 0 : 1;
		b.ledRow = 10;
		b.ledBit = i < 8 ? i : i - 8;
		b.style = 0;
		keys_.push_back(b);
	}

	// Circle: outer ring (clockwise from top)
	for (int i = 0; i < 32; i++) {
		float a = i * (2.f * M_PI / 32.f);
		math::Vec c(CIRCLE_CX + R_OUT * std::sin(a), CIRCLE_CY - R_OUT * std::cos(a));
		KeyButton b;
		b.key = OUTER_RING[i].key;
		b.label = OUTER_RING[i].label;
		b.r = math::Rect(c.x - 10.f, c.y - 8.f, 20.f, 16.f);
		b.ledSet = OUTER_RING[i].ledSet;
		b.ledRow = OUTER_RING[i].ledRow;
		b.ledBit = OUTER_RING[i].ledBit;
		b.style = 1;
		keys_.push_back(b);
	}

	// Inner ring (clockwise from top)
	for (int i = 0; i < 16; i++) {
		float a = i * (2.f * M_PI / 16.f);
		math::Vec c(CIRCLE_CX + R_IN * std::sin(a), CIRCLE_CY - R_IN * std::cos(a));
		KeyButton b;
		b.key = INNER_RING[i].key;
		b.label = INNER_RING[i].label;
		b.r = math::Rect(c.x - 10.f, c.y - 8.f, 20.f, 16.f);
		b.ledSet = INNER_RING[i].ledSet;
		b.ledRow = INNER_RING[i].ledRow;
		b.ledBit = INNER_RING[i].ledBit;
		b.style = 1;
		keys_.push_back(b);
	}

	// Center cluster: PAGE top, GRID/STEP + TRK/PLAY pairs, MAP bottom
	for (int i = 0; i < 6; i++) {
		KeyButton b;
		b.key = CENTER[i].key;
		b.label = CENTER[i].label;
		b.r = math::Rect(CIRCLE_CX + CENTER_POS[i][0], CIRCLE_CY + CENTER_POS[i][1], 34.f, 16.f);
		b.ledSet = CENTER[i].ledSet;
		b.ledRow = CENTER[i].ledRow;
		b.ledBit = CENTER[i].ledBit;
		b.style = 0;
		keys_.push_back(b);
	}

	// Side bow (chords): ALN anchored below STP on the R_ARC circle, then
	// a gentle curve — every x step stays >= 20px so neighbors never
	// overlap, while the vertical gap growth is reduced (~3px/step
	// instead of the concentric circle's ~4px/step) so C6 ends lower.
	static const float CHORD_DX[7] = {27.5f, 26.f, 24.5f, 23.f, 21.5f, 20.5f, 20.f};
	static const float CHORD_DY[7] = {2.f, 5.f, 8.f, 11.f, 14.f, 17.f, 20.f};
	{
		math::Vec c(CIRCLE_CX, CIRCLE_CY + R_ARC);
		for (int i = 0; i < 8; i++) {
			if (i > 0) {
				c.x += CHORD_DX[i - 1];
				c.y -= CHORD_DY[i - 1];
			}
			KeyButton b;
			b.key = CHORDS[i].key;
			b.label = CHORDS[i].label;
			b.r = math::Rect(c.x - 10.f, c.y - 8.f, 20.f, 16.f);
			b.ledSet = CHORDS[i].ledSet;
			b.ledRow = CHORDS[i].ledRow;
			b.ledBit = CHORDS[i].ledBit;
			b.style = 1;
			keys_.push_back(b);
		}
	}

	// TPO rotary (index 0)
	rotaries_.push_back({0, "TPO", math::Vec(TPO_X, TPO_Y)});

	saveBtn_ = math::Rect(SAVE_X, SAVE_Y, SAVE_W, SAVE_H);
}

SurfaceWidget::SurfaceWidget(bool owner)
    : owner_(owner) {
	std::memset(mir_, 0, sizeof(mir_));
	buildTables();
}

// ============================================================
// Frame loop
// ============================================================

void MirFramebuffer::step() {
	if (engine().mirVersion() != drawn_) {
		drawn_ = engine().mirVersion();
		dirty = true;
	}
	FramebufferWidget::step();
}

void SurfaceWidget::step() {
	uint64_t v = engine().mirVersion();
	if (v != mirVersion_) {
		engine().copyMir(mir_);
		mirVersion_ = v;
	}
	OpaqueWidget::step();
}

// ============================================================
// OSC interaction
// ============================================================

void SurfaceWidget::sendKey(int key, int press) {
	uint8_t buf[64];
	oscSend(buf, oscKey(buf, key, press));
}

void SurfaceWidget::sendRotary(int index, int dir) {
	uint8_t buf[64];
	oscSend(buf, oscRotary(buf, index, dir));
	// Visual feedback: the nut turns 20° per detent, like the web GUI
	for (RotaryDef& r : rotaries_) {
		if (r.index == index)
			r.angle += (dir == 2) ? 20.f : -20.f;
	}
	requestRepaint();
}

// Widget-local visual state changed (nut rotation) — re-render even if
// the MIR has not. Called on the UI thread only.
void SurfaceWidget::requestRepaint() {
	if (auto* fb = dynamic_cast<MirFramebuffer*>(getParent()))
		fb->dirty = true;
}

void SurfaceWidget::sendSave() {
	uint8_t buf[64];
	oscSend(buf, oscSave(buf));
}

// ============================================================
// Hit testing
// ============================================================

bool SurfaceWidget::hitPad(const math::Vec& pos, int* key) {
	if (pos.x < PADS_X || pos.x >= PADS_X + PADS_W)
		return false;
	if (pos.y < ROW0_Y || pos.y >= ROW0_Y + 10 * ROW_H)
		return false;
	int col = (int)((pos.x - PADS_X) / PAD_W);
	int row = (int)((pos.y - ROW0_Y) / ROW_H);
	*key = 11 + col * 11 + row;
	return true;
}

bool SurfaceWidget::hitKey(const math::Vec& pos, const KeyButton** out) {
	for (const KeyButton& b : keys_) {
		if (b.r.contains(pos)) {
			*out = &b;
			return true;
		}
	}
	return false;
}

bool SurfaceWidget::hitRotary(const math::Vec& pos, int* index) {
	for (const RotaryDef& r : rotaries_) {
		float dx = pos.x - r.c.x, dy = pos.y - r.c.y;
		if (dx * dx + dy * dy < 13.f * 13.f) {
			*index = r.index;
			return true;
		}
	}
	return false;
}

// ============================================================
// Events
// ============================================================

void SurfaceWidget::onButton(const ButtonEvent& e) {
	if (e.button != GLFW_MOUSE_BUTTON_LEFT)
		return;

	if (e.action == GLFW_PRESS) {
		cursor_ = e.pos;
		int key;
		const KeyButton* b;
		int rot;
		if (hitPad(e.pos, &key)) {
			// Step pads toggle on click (press+release, like the web GUI)
			sendKey(key, 1);
			sendKey(key, 0);
			painting_ = true;
			lastPad_ = key;
			e.consume(this);
		}
		else if (hitKey(e.pos, &b)) {
			sendKey(b->key, 1);
			heldKey_ = b->key;
			e.consume(this);
		}
		else if (saveBtn_.contains(e.pos)) {
			sendSave();
			e.consume(this);
		}
		else if (hitRotary(e.pos, &rot)) {
			dragRotary_ = rot;
			dragAccum_ = 0.f;
			e.consume(this);
		}
	}
	else if (e.action == GLFW_RELEASE) {
		if (heldKey_ >= 0) {
			sendKey(heldKey_, 0);
			heldKey_ = -1;
			e.consume(this);
		}
		painting_ = false;
		lastPad_ = -1;
		dragRotary_ = -1;
	}
}

void SurfaceWidget::onDragMove(const DragMoveEvent& e) {
	if (painting_) {
		cursor_ = cursor_.plus(e.mouseDelta);
		int key;
		if (hitPad(cursor_, &key) && key != lastPad_) {
			sendKey(key, 1);
			sendKey(key, 0);
			lastPad_ = key;
		}
	}
	else if (dragRotary_ >= 0) {
		dragAccum_ -= e.mouseDelta.y;
		while (dragAccum_ >= 6.f) {
			sendRotary(dragRotary_, 2);
			dragAccum_ -= 6.f;
		}
		while (dragAccum_ <= -6.f) {
			sendRotary(dragRotary_, 1);
			dragAccum_ += 6.f;
		}
	}
}

// Mouse wheel over a knob: one detent per notch (like the web GUI),
// accumulating smooth trackpad deltas. Up = increment.
void SurfaceWidget::onHoverScroll(const HoverScrollEvent& e) {
	if (e.scrollDelta.y == 0.f)
		return;
	int rot;
	if (!hitRotary(e.pos, &rot)) {
		scrollRotary_ = -1;
		scrollAccum_ = 0.f;
		return;
	}
	if (rot != scrollRotary_) {
		scrollRotary_ = rot;
		scrollAccum_ = 0.f;
	}
	scrollAccum_ += e.scrollDelta.y;
	while (scrollAccum_ >= 1.f) {
		sendRotary(rot, 2);
		scrollAccum_ -= 1.f;
	}
	while (scrollAccum_ <= -1.f) {
		sendRotary(rot, 1);
		scrollAccum_ += 1.f;
	}
	e.consume(this);
}

// ============================================================
// LED decoding
// ============================================================

int SurfaceWidget::ledState(int set, int row, int bit) const {
	const uint8_t* p = mir_ + set * 85 + row * 5;
	int red = (p[1] >> bit) & 1;
	int green = (p[2] >> bit) & 1;
	return red | (green << 1);
}

// ============================================================
// Drawing
// ============================================================

void SurfaceWidget::draw(const DrawArgs& args) {
	NVGcontext* vg = args.vg;
	drawBackground(vg);
	drawMatrix(vg);
	drawMixStrip(vg);
	drawCircle(vg);
	drawBottomBar(vg);
}

void SurfaceWidget::drawBackground(NVGcontext* vg) {
	nvgBeginPath(vg);
	nvgRect(vg, 0, 0, PANEL_W, PANEL_H);
	nvgFillColor(vg, PANEL_BG);
	nvgFill(vg);
	nvgBeginPath(vg);
	nvgRect(vg, 0.5f, 0.5f, PANEL_W - 1.f, PANEL_H - 1.f);
	nvgStrokeColor(vg, PANEL_EDGE);
	nvgStrokeWidth(vg, 1.f);
	nvgStroke(vg);

	drawText(vg, 10, 20, 18, "OCTOPUS", PANEL_FG, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

	// Only the first module instance runs the engine; later ones are
	// extra control surfaces with inactive outputs — say so.
	if (!owner_) {
		drawText(vg, PANEL_W - 10, 22, 9, "engine owned by another module", PANEL_FG, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
	}
}

void SurfaceWidget::drawMatrix(NVGcontext* vg) {
	// Jack column headers (jacks themselves are ModuleWidget children)
	static const char* TRACK_PORT_LABELS[3] = {"GATE", "PITCH", "VEL"};
	for (int c = 0; c < 3; c++) {
		drawText(vg, TRACK_PORT_X[c], 34.f, 7, TRACK_PORT_LABELS[c], PANEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}

	for (int r = 0; r < 10; r++) {
		float y = ROW0_Y + r * ROW_H;

		// Track number
		char tn[4];
		snprintf(tn, sizeof(tn), "%d", r);
		drawText(vg, TRACKNO_X, y + 13, 9, tn, PANEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

		// Right attribute rotary label (nut drawn below, from rotaries_)
		drawText(vg, RROT_LBL_X, y + 13, 7, ATTR_LABELS[r], PANEL_FG, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	}

	// Hex-nut encoder knobs (TPO is drawn in the bottom bar)
	for (const RotaryDef& r : rotaries_) {
		if (r.index == 0)
			continue;
		drawKnob(vg, r.c, 12.f, r.angle);
	}

	// Step pads: 16 x 10. MIR: col 0-7 = set 0, col 8-15 = set 1
	for (int r = 0; r < 10; r++) {
		for (int c = 0; c < 16; c++) {
			math::Rect rect(PADS_X + c * PAD_W, ROW0_Y + r * ROW_H + 1.f, PAD_W - 1.f, PAD_W - 1.f);
			fillRounded(vg, rect, 3.f, BTN_BG, BTN_EDGE);
			int set = c < 8 ? 0 : 1;
			int bit = c < 8 ? c : c - 8;
			drawLed(vg, math::Vec(rect.pos.x + 12.5f, rect.pos.y + 12.5f), 7.f, ledState(set, r, bit));
		}
	}

	// Attribute and mutator buttons
	for (const KeyButton& b : keys_) {
		if (b.key < 1 || b.key > 10)
			continue;  // attribute column
		fillRounded(vg, b.r, 3.f, BTN_BG, BTN_EDGE);
		drawLed(vg, math::Vec(b.r.pos.x + 9.f, b.r.getCenter().y), 5.f, ledState(b.ledSet, b.ledRow, b.ledBit));
		drawText(vg, b.r.pos.x + 24.f, b.r.getCenter().y, 8, b.label, LABEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}
	for (const KeyButton& b : keys_) {
		if (b.key < 187 || b.key > 196)
			continue;  // mutator column
		fillRounded(vg, b.r, 3.f, BTN_BG, BTN_EDGE);
		drawLed(vg, math::Vec(b.r.pos.x + 9.f, b.r.getCenter().y), 5.f, ledState(b.ledSet, b.ledRow, b.ledBit));
		drawText(vg, b.r.pos.x + 26.f, b.r.getCenter().y, 7, b.label, LABEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}
}

void SurfaceWidget::drawMixStrip(NVGcontext* vg) {
	for (const KeyButton& b : keys_) {
		if (b.key < 21 || b.key > 186 || ((b.key - 10) % 11) != 0)
			continue;
		fillRounded(vg, b.r, 3.f, BTN_BG, BTN_EDGE);
		drawLed(vg, math::Vec(b.r.getCenter().x, b.r.pos.y + 6.f), 4.f, ledState(b.ledSet, b.ledRow, b.ledBit));
		drawText(vg, b.r.getCenter().x, b.r.pos.y + 13.f, 6, b.label, LABEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}
}

void SurfaceWidget::drawCircle(NVGcontext* vg) {
	// Ring, center cluster and chord buttons (everything not drawn above)
	for (const KeyButton& b : keys_) {
		if ((b.key >= 1 && b.key <= 10) || (b.key >= 187 && b.key <= 196))
			continue;  // matrix columns, drawn in drawMatrix
		if (b.key >= 21 && b.key <= 186 && ((b.key - 10) % 11) == 0)
			continue;  // mix strip, drawn in drawMixStrip
		fillRounded(vg, b.r, 3.f, BTN_BG, BTN_EDGE);
		if (b.style == 1) {
			// Ring button: LED above, label below
			drawLed(vg, math::Vec(b.r.getCenter().x, b.r.pos.y + 5.5f), 3.5f, ledState(b.ledSet, b.ledRow, b.ledBit));
			drawText(vg, b.r.getCenter().x, b.r.pos.y + 12.5f, 6, b.label, LABEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
		else {
			// Center cluster / chord button: LED left, label right
			drawLed(vg, math::Vec(b.r.pos.x + 7.f, b.r.getCenter().y), 4.f, ledState(b.ledSet, b.ledRow, b.ledBit));
			drawText(vg, b.r.pos.x + 22.f, b.r.getCenter().y, 7, b.label, LABEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
	}
}

void SurfaceWidget::drawBottomBar(NVGcontext* vg) {
	// SAVE button
	fillRounded(vg, saveBtn_, 3.f, BTN_BG, BTN_EDGE);
	drawText(vg, saveBtn_.getCenter().x, saveBtn_.getCenter().y, 9, "SAVE", LABEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

	// RUN indicator
	int run = engine().runBit();
	drawLed(vg, math::Vec(SAVE_X + SAVE_W + 24.f, SAVE_Y + 10.f), 6.f, run ? 2 : 0);
	drawText(vg, SAVE_X + SAVE_W + 36.f, SAVE_Y + 10.f, 8, run ? "RUN" : "STOP", PANEL_FG, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

	// Port labels (ports themselves are ModuleWidget children)
	static const char* CLK_LABELS[2] = {"CLK IN", "CLK OUT"};
	for (int i = 0; i < 2; i++) {
		drawText(vg, CLOCK_PORT_X[i], 344.f, 7, CLK_LABELS[i], PANEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}

	// TPO rotary label
	for (const RotaryDef& r : rotaries_) {
		if (r.index == 0) {
			drawKnob(vg, r.c, 12.f, r.angle);
			drawText(vg, r.c.x, r.c.y + 20.f, 7, "TPO", PANEL_FG, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
	}
}

} // namespace octopus

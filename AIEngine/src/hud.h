#pragma once
#include "vecmath.h"

#include <string>
#include <vector>

// HUD / 2D UI definitions (Sprint 3). Authored as text JSON inside the scene file ("hud" block) so the AI
// can edit it and Studio can preview it with the exact same renderer as the runtime.

struct Color4 {
  float r = 1.0f;
  float g = 1.0f;
  float b = 1.0f;
  float a = 1.0f;
};

struct HudWidgetDef {
  std::string type = "text";      // "text" | "rect" | "bar" | "button"
  std::string anchor = "topLeft"; // topLeft topCenter topRight center bottomLeft bottomCenter bottomRight
  float posX = 0.0f;
  float posY = 0.0f;
  float width = 120.0f;           // rect / bar / button size (reference 1280x720 pixels)
  float height = 28.0f;
  std::string text;               // template string, e.g. "のこり {remaining} / {total}"
  std::string textKey;            // optional localization key (locales/<lang>.json); "text" is the fallback
  float fontSize = 22.0f;         // text size in reference pixels
  std::string align = "left";     // "left" | "center" | "right"
  Color4 color{1.0f, 1.0f, 1.0f, 1.0f};        // text / rect fill / bar fill / button fill
  Color4 background{0.0f, 0.0f, 0.0f, 0.0f};   // rect / bar background
  Color4 textColor{1.0f, 1.0f, 1.0f, 1.0f};    // button label color
  Color4 hoverColor{0.30f, 0.56f, 0.96f, 1.0f}; // button fill while the mouse hovers it
  std::string action;              // button action: start | pause | resume | restart | quit | save | load
  std::string value = "collected"; // bar fill token: collected | remaining | total | time | frame
  std::string max = "total";       // bar max token
  std::string visible = "always";  // always | playing | cleared | notCleared | paused | title
  bool shadow = true;              // text drop shadow
};

struct HudCfg {
  std::vector<HudWidgetDef> widgets;
};

// Values resolved from the simulation state every frame (HUD tokens: {collected} {remaining} {total} {time} {frame}).
struct HudContext {
  int collected = 0;
  int total = 0;
  int remaining = 0;
  int frame = 0;
  float time = 0.0f;
  bool cleared = false;
  bool paused = false;
  bool title = false;
};

class Localization;

// Per-frame input to the HUD pass (shared by runtime play/watch and the Studio viewport).
struct HudFrameInput {
  const HudCfg* cfg = nullptr;
  HudContext ctx;
  const Localization* loc = nullptr;
  // Optional debug overlay lines (F3 in play/watch, --overlay, Studio checkbox): drawn in a panel at the left
  // under the top HUD row using the same 2D text pass.
  const std::vector<std::string>* debugLines = nullptr;
  // Interactive buttons (type "button"): widget index under the mouse and widget index held down (-1 = none).
  int hoveredWidget = -1;
  int pressedWidget = -1;
};

// Returns the index of the visible button widget under the mouse (target pixel coordinates; reference 1280x720
// layout scaled by height/720), or -1.
int hudHitTest(const HudFrameInput& hud, float mouseX, float mouseY, float width, float height);

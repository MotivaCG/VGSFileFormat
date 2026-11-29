// The VGS logo in the Info rollout: a PNG resource (logo.png, white lettering for Max's
// dark interface) drawn with GDI+ into an owner-drawn static control, over the rollout's
// own background colour.
#pragma once

#include <max.h>

namespace vgs {

/** Draws the logo, fitted and centred, into the owner-drawn control `item` describes. */
void drawLogo(const DRAWITEMSTRUCT &item);

/** Releases the decoded logo and shuts GDI+ down; called when the module unloads. */
void releaseLogo();

} // namespace vgs

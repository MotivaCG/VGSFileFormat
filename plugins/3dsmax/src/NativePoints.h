// Converts a SplatFrame into 3ds Max's native Gaussian splats.
//
// The Points system of 3ds Max 2027.3 (Advanced Modeling, PointObject.dlm) stores Gaussian
// splats as channels of an Editable_Point, which Arnold renders. Its C++ API is not public,
// so the object is filled through the PointObject Function Publishing interface, using the
// conventions of Max's own PLY importer (see probe/ and the research notes, section 5):
// linear scale and opacity in system units, wxyz rotations, colour 0.5 + C0 * DC, point
// normals in the InstanceNormal channel, and one F32 channel per SH coefficient named
// after the PLY's f_rest_<k>.
//
// Building takes about 1.5 s for 288k splats with third-degree harmonics, mostly spent
// boxing values for Function Publishing: fine for rendering, too slow for playback, which
// is why the viewport has its own renderer.
#pragma once

#include "CapturePlayer.h"
#include "RenderFilter.h"
#include "SplatColour.h"

#include <string>

class Object;

namespace vgs {

/** Whether this Max has the Points system (2027.3 with Advanced Modeling). */
bool nativePointsAvailable();

/**
 * A new Editable_Point holding `frame` as Gaussian splats, owned by the caller; null with
 * `error` set when the Points system is missing or a call fails. `filtered`, when given,
 * replaces the frame's scales and opacities (see RenderFilter.h); `grade` applies to the
 * colours (see SplatColour.h).
 *
 * With `viewpoint`, the harmonics are evaluated for it, as the rasterizer does, and only
 * the resulting colours are handed over. Without it they go in as `GS-f_rest` channels for
 * the renderer to evaluate per ray, turned from capture axes to object axes (Arnold
 * evaluates them in object axes; left in capture axes, as Max's PLY importer leaves them,
 * view-dependent colour comes out wrong: blue tints, washed-out eyes) and graded around
 * the base colour to first order.
 */
Object *buildNativePoints(const SplatFrame &frame, bool harmonics, const FilteredSplats *filtered,
                          const SplatGrade &grade, const Viewpoint *viewpoint,
                          std::string &error);

} // namespace vgs

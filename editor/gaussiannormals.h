// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#pragma once
#include <Eigen/Dense>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

// Outward surface normals for Gaussian splats, from the studio rig that captured them.
// Ported from SMNForge's PlyGaussianSplatting::fillNormals (same constants and steps,
// without its rotation baking: VGS stores the normal beside the splat instead).
namespace gaussiannormals {

enum class Rig { SmnV1, The4DScanner };

// One camera: world to camera, pinhole. Lens distortion is ignored on purpose.
struct View {
    Eigen::Matrix3f worldToCamera = Eigen::Matrix3f::Identity();
    Eigen::Vector3f translation = Eigen::Vector3f::Zero();
    float fx = 0, fy = 0, cx = 0, cy = 0;
    int width = 0, height = 0;
};

// Every camera of a studio rig, in the capture frame (Y up, metres). See normalrigs.cpp.
std::vector<View> rigViews(Rig rig);

// The same cameras for points mapped by a similarity x -> linear * x + offset, where
// linear is a rotation times a positive uniform scale: perspective ignores the scale.
std::vector<View> transformedViews(const std::vector<View> &views, const Eigen::Matrix3f &linear,
                                   const Eigen::Vector3f &offset);

// How finely computeNormals tells which splats a camera sees: the side of the depth buffer it
// draws the opaque splats into (a view larger than that is scaled down), the pinholes it closes
// between them, and how far behind the nearest a splat still counts as seen, as a fraction of
// its distance (on top of twice its own size, up to 1 %). limitToDensity: no finer than the
// splats are dense, neighbours at most 2 * closePixels apart, for the closing to join them: a
// finer buffer of sparse splats is mostly holes, every splat seen from everywhere (on a
// 6000-splat sphere at 1024 pixels: 8 % of the normals right).
// footprints: each opaque splat drawn as its own projected ellipse (2 sigma), at the depth of its
// plane along each ray, instead of its centre's pixel and the closing: no holes for a surface
// behind to be seen through, and a tilted splat no nearer than it is. probes: the side also from
// points at these distances on either side of each splat; from a camera on its outer side the
// outer point floats in front of the surface the camera sees, the inner one never does. Where the
// cameras that count tell the two apart, that decides the side; elsewhere the votes do.
struct Visibility {
    int resolution = 320;
    int closePixels = 1;
    float tolerance = 0.01f;
    bool limitToDensity = false;
    bool footprints = false;
    float probes[3] = {0, 0, 0}; // metres; 0: none
};

// A rig's cameras: SMNForge's values, kept equal so both tools agree.
inline constexpr Visibility kRigVisibility{};
// Cameras all around. Against gs2mesh's dense mesh of two captures (andreavictor, 127 000
// splats near it; the couple, 196 000), the side was wrong on 1.27 % / 1.39 % with 100 cameras
// and 1 % (3 cm at their distance: the back of fingers, ears and cloth edges passed as seen
// from the front and voted the wrong way); 0.44 % / 0.44 % with 0.1 %, and 0.40 % / 0.41 %
// with 256 cameras, in twice the time (1 s for 300 000 splats). 256 cameras at 1 % alone: no
// better than 100. With footprints and probes at 16, 8 and 4 mm (2026-11-16, against the same
// meshes, splats over 5 % opaque): 0.42 % -> 0.14 % and 0.53 % -> 0.25 %; on thin parts (an
// opposite surface within 25 mm) 3.6 % -> 1.5 % and 4.7 % -> 2.6 %; 2.4 s for 300 000 splats, 1.3 s
// since the same normals were made faster (2026-11-17: one pool of threads, the footprints drawn into
// one buffer, eight pixels at a time with AVX).
// A single 16 mm probe crossed plates thinner than it (6 mm: 3.0 % -> 3.6 % wrong); the three
// together 2.5 %. A fit of the plane with the neighbours' own shape and a robust pass gained
// 0.3 degrees on synthetic solids but smoothed faces in pictures: not used.
inline constexpr Visibility kSurroundingVisibility{320, 1, 0.001f, false, true, {0.016f, 0.008f, 0.004f}};
// Finer, for when the time is spent on purpose (the PGS editor's Estimate normals): 0.34 % /
// 0.36 % in nine times as long. 1536 pixels: 0.34 % / 0.33 % in 30 times as long. With footprints
// and probes (2026-11-16): 0.35 % -> 0.10 %, 0.49 % -> 0.20 % in about 12 s for 300 000 splats, 3 s
// since 2026-11-17.
inline constexpr Visibility kFineVisibility{1024, 3, 0.0005f, true, true, {0.016f, 0.008f, 0.004f}};
inline constexpr int kSurroundingViews = 256;
// The method's version, written with the normals it made (the VGS editor's export provenance)
// so that a re-export can keep them rather than compute them again. Raise it whenever the
// normals it gives change: 2 is cameras all around with footprints and probes (2026-11-16); 3 adds
// harmonizeNormals to the VGS export's normals (2026-11-17); 4 retains the observed surface
// direction during harmonization, preventing density-dependent diffusion drift (2026-12-12).
// 5 preserves the magnitude of the previous chunk's weighted normal sum.
inline constexpr int kNormalsVersion = 5;

struct Splats {
    size_t count = 0;
    const float *position = nullptr; // 3 per splat
    const float *rotation = nullptr; // 4 per splat, xyzw
    const float *scale = nullptr;    // 3 per splat, activated
    const float *opacity = nullptr;  // 1 per splat, activated
    const uint8_t *use = nullptr;    // 1 per splat: non-zero for the splats to consider, or null
};

struct Result {
    size_t splats = 0, opaque = 0, opaqueSeen = 0, resolved = 0;
    size_t rigOpaqueSeen = 0; // estimateNormals: the opaque splats the rig's own cameras saw
    bool surrounding = false; // estimateNormals: decided with cameras all around (surroundingViews)
};

// Cameras for splats no studio rig captured (a PLY from elsewhere, or a capture that is not in
// its rig's frame): `count` of them spread evenly over a sphere around the opaque splats
// (Fibonacci), each seeing all of them in `resolution` pixels. Which way is up does not matter. With them,
// computeNormals decides each splat's side from the outside, as a rig would, so what lies
// inside a fold or between the legs is decided by its neighbours instead.
std::vector<View> surroundingViews(const Splats &splats, int count = kSurroundingViews,
                                   int resolution = kSurroundingVisibility.resolution);

// Writes a unit normal for every used splat into normals (3 per splat); others are left
// as they are. Direction: the shortest axis on flat splats, the neighbourhood plane on
// round ones. Side: towards the cameras that see the splat through a coarse depth
// buffer, then propagated to the splats no camera decided, then smoothed. `poll`, when given,
// is called before each camera, from the calling thread: it may throw to stop the estimate
// (an export being canceled), which then leaves `normals` as they were part way.
Result computeNormals(const Splats &splats, const std::vector<View> &views, float *normals,
                      const Visibility &visibility = kRigVisibility, const std::function<void()> &poll = {});

// computeNormals with a rig's cameras, or with `surrounding` cameras all around the splats when
// `rig` is empty or its cameras see less than half of the opaque splats (not that rig's capture,
// or not in its frame): there they would only guess the sides. The rig's cameras see as
// kRigVisibility; those all around as `around`.
/*
 * Brings neighbouring normals into agreement: each becomes the mean of those around it within
 * `radius` (metres), weighted by opacity and by a Gaussian of the distance (sigma radius / 2),
 * leaving out those that face the other way, `passes` times. Every pass also retains the
 * original estimate as a surface constraint (20% of the combined weight), so denoising
 * does not progressively flatten curves or depend strongly on sampling density. computeNormals'
 * own smoothing keeps creases by hardly listening beyond 35 degrees; that leaves neighbouring
 * splats 15 to 30 degrees apart, which a static capture never shows but a video does: as the
 * splats that cover a pixel change from frame to frame, a lit surface flickers. VGS export only.
 * Anchors, when given (3 normals and 1 weight per splat, as `normals`), count every pass as fixed
 * neighbours of that weight, unless they face the other way: the VGS export ties a chunk to the
 * one before it that way, so that the lighting does not jump where they meet.
 */
void harmonizeNormals(const Splats &splats, float *normals, float radius, int passes,
                      const float *anchorNormals = nullptr, const float *anchorWeights = nullptr);

/*
 * For harmonizeNormals' anchors: for each query position (where `use` is non-zero, or all), the
 * opacity- and distance-weighted mean of the anchor normals within `radius` (as harmonizeNormals
 * weighs neighbours), and the length of the weighted sum; 0 where votes cancel or none is near.
 */
void anchorNormals(const float *queryPositions, const uint8_t *use, size_t count,
                   const float *anchorPositions, const float *anchorNormals, const float *anchorOpacities,
                   size_t anchors, float radius, float *outNormals, float *outWeights);

Result estimateNormals(const Splats &splats, const std::vector<View> &rig, float *normals,
                       int surrounding = kSurroundingViews, const Visibility &around = kSurroundingVisibility);

} // namespace gaussiannormals

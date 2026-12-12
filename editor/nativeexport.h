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
#include <algorithm>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include "exportcapture.h"
#include "gaussiannormals.h"

struct NativeChunkPlan { size_t sourceIndex=0; int first=0,intervals=0; };
bool supportsNativeTransform(const Project &);
// Writes every splat's outward normal into the chunk's optional normals attribute
// (FORMAT.md, Normals), its side decided by cameras all around the splats that see as
// `visibility`. Call it before motion samples are added.
//
// With a chain, chunk `index` is tied to the one before it: its splats near where that chunk's
// splats are at its last instant start from their normals (anchors in harmonizeNormals), so the
// lighting does not jump where they meet. It waits for that chunk (every export prepares chunks
// in order), then leaves its own last instant for the next. A chunk whose normals are not
// computed (kept from the source) must still be published, empty, with publishNormals.
struct NormalsChain {
    struct Boundary { std::vector<float> position, normal, opacity; };
    std::mutex mutex;
    std::condition_variable published;
    std::map<size_t, std::shared_ptr<const Boundary>> last;
};
void addNormals(vgs::DecodedChunk &, const gaussiannormals::Visibility &visibility, const ExportProgress &,
                NormalsChain *chain = nullptr, size_t index = 0, float radius = 0.04f, int passes = 20);
void publishNormals(NormalsChain &, size_t index, NormalsChain::Boundary boundary = {});
// The visibility of the chosen normals (CaptureSettings::normals): Normal or Fine.
const gaussiannormals::Visibility &normalsVisibility(const CaptureSettings &);
// Writes the frame's own normals (Frame::normal, xyz per record) into the optional normals
// attribute of the one-interval chunk packExportFrame made of it, whose records are the
// frame's in the same order: a still that has its normals already (the PGS editor's) keeps
// them, rather than have them estimated again.
void setFrameNormals(vgs::DecodedChunk &, const vgs::Frame &);
std::vector<NativeChunkPlan> nativeExportPlan(const vgs::Header &, int first, int frames);
vgs::DecodedChunk assembleNativeChunk(vgs::DecodedChunk);
void setNativeShDegree(vgs::DecodedChunk &, int sourceDegree, int targetDegree);
// `sampleModels`, when given, holds the world model at each of the plan's samples
// sourceStartFrame is the source frame of the plan's first sample: animated crops are
// evaluated there, sample by sample, like animated transforms.
// `pruned`, when given, is Prune low contribution's decision for the source chunk's records.
// (intervals + 1) for a capture that moves: modifiers then see where every splat really is
// at that instant, while project.transform is still what is baked into the data.
// Bake anti-aliasing's opacity factor, from each axis's s/sqrt(s^2+b^2): the product over
// the two largest axes. A capture trained with screen-space anti-aliasing is faded by the
// footprint a view projects, which for most views spans a splat's two largest axes: a flat
// splat seen face on keeps its opacity, a needle fades as seen from the side, a speck as a
// speck. Mip-Splatting's full 3D ratio would fade every flat splat by its thickness.
inline float bakedOpacityFactor(const float ratios[3]) {
    const float smallest=std::min({ratios[0],ratios[1],ratios[2]});
    return smallest>0 ? ratios[0]*ratios[1]*ratios[2]/smallest : std::max({ratios[0]*ratios[1],ratios[0]*ratios[2],ratios[1]*ratios[2]});
}
vgs::DecodedChunk editNativeChunk(vgs::DecodedChunk, const NativeChunkPlan &, const Project &,
                                 ExportResult *, const ExportProgress &, const vgs::DecodedChunk *classificationSource=nullptr,
                                 const std::vector<QMatrix4x4> *sampleModels=nullptr,int sourceStartFrame=0,
                                 const std::vector<uint8_t> *pruned=nullptr,const ExportVisibilityLookup &cachedVisibility = {},
                                 bool *geometryKept=nullptr);
// geometryKept, when given, is set when the chunk keeps every splat with its opacity and size:
// normals the source computed for it still hold.

// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#pragma once
#include "lightpresets.h"
#include <QMatrix4x4>
#include <memory>
#include <vector>
struct RenderFrame;
class CompiledModifiers;

// Optical visibility along a light ray through the capture's anisotropic Gaussians.
// The BVH is independent of the lights; static captures retain it while the rig turns.
class SplatSelfShadow {
public:
    SplatSelfShadow();
    ~SplatSelfShadow();
    void build(const RenderFrame &,const QMatrix4x4 &model,const CompiledModifiers &);
    // Eight slots per source record, in the same enabled-light order as the shader.
    std::vector<float> evaluate(const QVector<PresetLight> &,const QMatrix4x4 &model) const;
    // Stackless preorder BVH for the OpenGL 3.3 vertex shader: two texels per node,
    // four per Gaussian. lo.w is the escape index or negative leaf size, hi.w
    // is the first record of the leaf. The last two inverse rows' w slots
    // carry the forward and inverse permutations for spatially coherent rays.
    void gpuBuffers(std::vector<float> &nodes,std::vector<float> &splats) const;
    QVector3D extent() const;
private:
    struct State;
    std::unique_ptr<State> d;
};

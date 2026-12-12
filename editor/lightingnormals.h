// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#pragma once
#include "exportcapture.h"
#include <memory>
struct RenderFrame;
namespace vgs {struct DecodedChunk;}

// A source normal field, constant in each record's own frame. Persistent bakes hold only
// normals and the preceding chunk's boundary, not a second copy of the capture. Source
// identity and calculation settings are the key; changing the light rig never invalidates it.
class LightingNormals {
public:
    explicit LightingNormals(const Project &);
    ~LightingNormals();
    static QByteArray key(const Project &);
    void apply(RenderFrame &,const ExportProgress & = {});
    void apply(vgs::Frame &,size_t sourceChunk,const ExportProgress & = {});
    void apply(vgs::DecodedChunk &,size_t sourceChunk,const std::vector<uint32_t> *sourceRecords=nullptr,const ExportProgress & = {});
    void bake(const ExportProgress & = {});
private:
    struct State;
    std::unique_ptr<State> d;
};

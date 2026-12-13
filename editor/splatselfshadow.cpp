// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#include "splatselfshadow.h"
#include "captureworker.h"
#include <QQuaternion>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <numeric>
#include <thread>

namespace {
struct Primitive {
    QVector3D centre,normal,lo,hi;
    QVector3D inverse[3];
    float opacity=0;
    size_t source=0;
};
struct Node {QVector3D lo,hi;size_t first=0,count=0;int left=-1,right=-1,escape=0;};
bool intersects(const Node &node,const QVector3D &origin,const QVector3D &direction,float end) {
    if (node.hi.x()<node.lo.x() || node.hi.y()<node.lo.y() || node.hi.z()<node.lo.z()) return false;
    float begin=0;
    for (int c=0;c<3;++c) {
        if (std::abs(direction[c])<1e-12f) {if (origin[c]<node.lo[c] || origin[c]>node.hi[c]) return false;continue;}
        const float a=(node.lo[c]-origin[c])/direction[c],b=(node.hi[c]-origin[c])/direction[c];
        begin=std::max(begin,std::min(a,b));end=std::min(end,std::max(a,b));if (end<begin) return false;
    }
    return true;
}
}
struct SplatSelfShadow::State {
    std::vector<Primitive> splats;
    std::vector<size_t> order;
    std::vector<uint32_t> inverseOrder;
    std::vector<Node> nodes;
    size_t records=0;
    size_t chunk=size_t(-1);
    bool dense=false;
    void bound(Node &node) {
        node.lo={1e30f,1e30f,1e30f};node.hi=-node.lo;
        if (node.count) {
            for (size_t i=node.first;i<node.first+node.count;++i) {
                const auto &s=splats[order[i]];if (s.opacity<2.f/255) continue;
                for (int c=0;c<3;++c) {node.lo[c]=std::min(node.lo[c],s.lo[c]);node.hi[c]=std::max(node.hi[c],s.hi[c]);}
            }
        } else for (int c=0;c<3;++c) {node.lo[c]=std::min(nodes[size_t(node.left)].lo[c],nodes[size_t(node.right)].lo[c]);node.hi[c]=std::max(nodes[size_t(node.left)].hi[c],nodes[size_t(node.right)].hi[c]);}
    }
    int split(size_t first,size_t count) {
        const int index=int(nodes.size());nodes.emplace_back();Node node;node.first=first;node.count=count;
        bound(node);
        if (count>8) {
            const auto extent=node.hi-node.lo;const int axis=extent.x()>extent.y() ? (extent.x()>extent.z() ? 0 : 2) : (extent.y()>extent.z() ? 1 : 2);
            const size_t middle=first+count/2;
            std::nth_element(order.begin()+ptrdiff_t(first),order.begin()+ptrdiff_t(middle),order.begin()+ptrdiff_t(first+count),[&](size_t a,size_t b) {return splats[a].centre[axis]<splats[b].centre[axis];});
            node.left=split(first,middle-first);node.right=split(middle,first+count-middle);node.count=0;
        }
        node.escape=int(nodes.size());nodes[size_t(index)]=node;return index;
    }
    float visibility(const QVector3D &origin,const QVector3D &direction,float end,size_t own,float bias) const {
        int stack[96],size=1;stack[0]=0;float transmittance=1;
        while (size && transmittance>.02f) {
            const auto &node=nodes[size_t(stack[--size])];if (!intersects(node,origin,direction,end)) continue;
            if (!node.count) {stack[size++]=node.left;stack[size++]=node.right;continue;}
            for (size_t j=node.first;j<node.first+node.count;++j) {
                const auto &s=splats[order[j]];if (s.source==own) continue;
                const auto relative=origin-s.centre;QVector3D o,v;
                for (int c=0;c<3;++c) {o[c]=QVector3D::dotProduct(s.inverse[c],relative);v[c]=QVector3D::dotProduct(s.inverse[c],direction);}
                const float length=v.lengthSquared();if (!(length>1e-20f)) continue;
                const float t=-QVector3D::dotProduct(o,v)/length;if (t<=bias || t>=end) continue;
                const float distance=(o+v*t).lengthSquared();if (distance>12.25f) continue;
                const float alpha=s.opacity*std::exp(-.5f*distance);if (alpha<2.f/255) continue;
                // Fade in over one bias width so submillimetre motion across the
                // rejection plane cannot switch on a whole caster in one frame.
                const float f=std::clamp((t-bias)/bias,0.f,1.f);
                transmittance*=1.f-std::min(alpha,.995f)*f*f*(3.f-2.f*f);if (transmittance<=.02f) break;
            }
        }
        return transmittance;
    }
};
SplatSelfShadow::SplatSelfShadow():d(std::make_unique<State>()) {}
SplatSelfShadow::~SplatSelfShadow()=default;
QVector3D SplatSelfShadow::extent() const {return d->nodes.empty() ? QVector3D() : d->nodes[0].hi-d->nodes[0].lo;}
void SplatSelfShadow::gpuBuffers(std::vector<float> &nodes,std::vector<float> &splats) const {
    // Leaves already occupy contiguous, disjoint spans of order. Use those
    // offsets directly so refitting needs neither padding nor a serial append.
    nodes.resize(d->nodes.size()*8);splats.resize(d->order.size()*16);
    for (size_t i=0;i<d->nodes.size();++i) {
        const auto &node=d->nodes[i];
        const float data[]={node.lo.x(),node.lo.y(),node.lo.z(),node.count ? -float(node.count) : float(node.escape),
                            node.hi.x(),node.hi.y(),node.hi.z(),float(node.first)};
        std::copy_n(data,8,nodes.data()+i*8);
    }
#ifdef _OPENMP
#pragma omp parallel for schedule(static) num_threads(8) if(d->order.size()>16384)
#endif
    for (int i=0;i<int(d->order.size());++i) {
        const auto &s=d->splats[d->order[size_t(i)]];
        const float data[]={s.centre.x(),s.centre.y(),s.centre.z(),s.opacity,
                            s.inverse[0].x(),s.inverse[0].y(),s.inverse[0].z(),float(s.source),
                            s.inverse[1].x(),s.inverse[1].y(),s.inverse[1].z(),float(d->order[size_t(i)]),
                            s.inverse[2].x(),s.inverse[2].y(),s.inverse[2].z(),float(d->inverseOrder[size_t(i)])};
        std::copy_n(data,16,splats.data()+size_t(i)*16);
    }
}
void SplatSelfShadow::build(const RenderFrame &frame,const QMatrix4x4 &model,const CompiledModifiers &modifiers) {
    // Chunk-local IDs are stable during playback. Refit the same topology in linear
    // time instead of repartitioning every frame; keep inactive slots transparent.
    const bool dense=frame.records.size()<=std::max<size_t>(16,frame.points.size()*2);
    const bool refit=dense && d->dense && d->chunk==frame.chunkIndex && d->records==frame.records.size() && !d->nodes.empty();
    d->records=frame.records.size();d->chunk=frame.chunkIndex;d->dense=dense;
    d->splats.resize(dense ? d->records : frame.points.size());
    if (!refit) d->nodes.clear();
    auto filters=modifiers;if (frame.greensApplied) filters.greens.clear();
    // The preview contains one point per active source ID. Clear omitted
    // slots as well, so a previously visible caster cannot survive a refit.
    const bool filtered=!filters.crops.isEmpty() || !filters.greens.isEmpty();
#ifdef _OPENMP
#pragma omp parallel for schedule(static) num_threads(8) if(d->splats.size()>16384)
#endif
    for (int i=0;i<int(d->splats.size());++i) {
        auto &slot=d->splats[size_t(i)];slot.opacity=0;
        // Never partition inactive slots using coordinates from another chunk.
        if (!refit) slot.centre={};
    }
#ifdef _OPENMP
#pragma omp parallel for schedule(static) num_threads(8) if(frame.points.size()>16384)
#endif
    for (int i=0;i<int(frame.points.size());++i) {
        const auto &point=frame.points[size_t(i)];
        const size_t id=size_t(point.id);if (id>=frame.records.size() || point.modifierVisibility<.5f) continue;
        const auto &record=frame.records[id];const QVector3D position(point.position[0],point.position[1],point.position[2]),colour(point.color[0],point.color[1],point.color[2]);
        if (filtered && !filters.keeps(model.map(position),colour,colour)) continue;
        Primitive s;s.centre=position;s.source=id;s.opacity=std::clamp(record.color[3]*float(modifiers.opacity),0.f,.995f);if (s.opacity<2.f/255) continue;
        if (frame.normals.size()>=id*3+3) s.normal={frame.normals[id*3],frame.normals[id*3+1],frame.normals[id*3+2]};
        const auto *r=record.rotation;const auto axes=QQuaternion(r[3],r[0],r[1],r[2]).normalized().toRotationMatrix();QVector3D variance;
        for (int axis=0;axis<3;++axis) {
            const QVector3D direction(axes(0,axis),axes(1,axis),axes(2,axis));const float scale=std::max(record.scale[axis],1e-6f);s.inverse[axis]=direction/scale;
            for (int c=0;c<3;++c) variance[c]+=direction[c]*direction[c]*scale*scale;
        }
        QVector3D extent;for (int c=0;c<3;++c) extent[c]=3.5f*std::sqrt(variance[c]);s.lo=s.centre-extent;s.hi=s.centre+extent;
        d->splats[dense ? id : size_t(i)]=s;
    }
    if (!dense) d->splats.erase(std::remove_if(d->splats.begin(),d->splats.end(),[](const Primitive &s){return s.opacity==0;}),d->splats.end());
    if (refit) {
        // Leaves are independent. Propagate their bounds to parents bottom-up.
#ifdef _OPENMP
#pragma omp parallel for schedule(static) num_threads(8) if(d->nodes.size()>4096)
#endif
        for (int i=0;i<int(d->nodes.size());++i) if (d->nodes[size_t(i)].count) d->bound(d->nodes[size_t(i)]);
        for (size_t i=d->nodes.size();i>0;--i) if (!d->nodes[i-1].count) d->bound(d->nodes[i-1]);
        return;
    }
    d->order.resize(d->splats.size());std::iota(d->order.begin(),d->order.end(),size_t(0));d->nodes.reserve(d->splats.size()/3+1);
    if (!d->splats.empty()) d->split(0,d->splats.size());
    d->inverseOrder.resize(d->order.size());
    for (size_t i=0;i<d->order.size();++i) d->inverseOrder[d->order[i]]=uint32_t(i);
}
std::vector<float> SplatSelfShadow::evaluate(const QVector<PresetLight> &lights,const QMatrix4x4 &model) const {
    std::vector<float> result(d->records*8,1.f);if (d->nodes.empty() || lights.empty()) return result;
    bool invertible=false;const auto into=model.inverted(&invertible);if (!invertible) return result;
    const auto normalMatrix=model.normalMatrix();
    const float worldSize=model.mapVector(d->nodes[0].hi-d->nodes[0].lo).length();const float bias=std::clamp(worldSize*.0015f,.002f,.02f);
    std::atomic<size_t> next{0};
    auto work=[&] {
        for (;;) {
            const size_t first=next.fetch_add(128);if (first>=d->splats.size()) break;
            for (size_t i=first;i<std::min(first+128,d->splats.size());++i) {
                const auto &s=d->splats[i];if (s.opacity<2.f/255) continue;QVector3D worldNormal;
                for (int r=0;r<3;++r) for (int c=0;c<3;++c) worldNormal[r]+=normalMatrix(r,c)*s.normal[c];
                worldNormal.normalize();const auto origin=s.centre+into.mapVector(worldNormal*bias);
                for (int l=0;l<std::min(8,int(lights.size()));++l) {
                    const auto &light=lights[l];if (!(light.intensity>0)) continue;
                    QVector3D direction=light.directional ? into.mapVector(-light.direction) : into.map(light.position)-origin;
                    const float length=direction.length();if (!(length>1e-8f)) continue;direction/=length;
                    if (QVector3D::dotProduct(s.normal,direction)<=0) continue;
                    const float localBias=std::max(1e-6f,into.mapVector(worldNormal*bias).length()*.25f);
                    result[s.source*8+size_t(l)]=d->visibility(origin,direction,light.directional ? 1e20f : length,s.source,localBias);
                }
            }
        }
    };
    const size_t threads=std::min<size_t>({8,std::max(1u,std::thread::hardware_concurrency()),(d->splats.size()+511)/512});
    std::vector<std::thread> jobs;for (size_t t=1;t<threads;++t) jobs.emplace_back(work);work();for (auto &job:jobs) job.join();
    return result;
}

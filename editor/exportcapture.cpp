// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "exportcapture.h"
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <QFile>
#include "nativeexport.h"
#include "lightingnormals.h"
#include "mintwriter.h"
#include "loopmorph.h"
#include "isolation.h"
#include "pruning.h"
#include "audiomix.h"
#include "mintfile.h"
#include "captureworker.h"
#include "plyexport.h"
#include "dependencies/plyseq/plyfit.h"
#include "mintskinrecovery.h"
#include "despillcolor.h"
#include "vgsdecoder/vgsdecoder.h"
#include "vgssign.h"
#include <Eigen/Eigenvalues>
#include <Eigen/Geometry>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QTemporaryDir>
#include <qfloat16.h>
#include <limits>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <optional>
#include <unordered_map>

namespace {
constexpr double C0 = 0.28209479177387814, Pi = 3.14159265358979323846;
using Matrix = Eigen::Matrix3d;
using ShMatrix = Eigen::Matrix<double,16,16>;
using Colour = std::array<float,3>;
void report(const ExportProgress &progress,int value,const QString &message) {
    if (progress && !progress(value,message)) throw std::runtime_error("Export canceled.");
}
Matrix linear(const QMatrix4x4 &m) {
    Matrix a; for (int i=0;i<3;++i) for (int j=0;j<3;++j) a(i,j)=m(i,j); return a;
}
Eigen::Matrix<double,16,1> basis(const Eigen::Vector3d &d) {
    double x=d.x(),y=d.y(),z=d.z(); Eigen::Matrix<double,16,1> b;
    b << C0,-0.4886025119029199*y,0.4886025119029199*z,-0.4886025119029199*x,
        1.0925484305920792*x*y,-1.0925484305920792*y*z,0.31539156525252005*(2*z*z-x*x-y*y),
        -1.0925484305920792*x*z,0.5462742152960396*(x*x-y*y),
        -0.5900435899266435*y*(3*x*x-y*y),2.890611442640554*x*y*z,
        -0.4570457994644658*y*(4*z*z-x*x-y*y),0.3731763325901154*z*(2*z*z-3*x*x-3*y*y),
        -0.4570457994644658*x*(4*z*z-x*x-y*y),1.445305721320277*z*(x*x-y*y),
        -0.5900435899266435*x*(x*x-3*y*y); return b;
}
// Gauss-Legendre integration is exact for rotations of degree <= 3. General affine
// direction warps are projected to the chosen finite SH band (not closed under shear).
ShMatrix angularBake(const Matrix &a) {
    if (a.isApprox(Matrix::Identity(),1e-12)) return ShMatrix::Identity();
    const Matrix inverse=a.inverse(); ShMatrix result=ShMatrix::Zero();
    const int nz=24,np=48;
    for (int k=0;k<nz;++k) {
        double z=std::cos(Pi*(k+.75)/(nz+.5)),derivative=0;
        for (int step=0;step<24;++step) {
            double p=1,prev=0;
            for (int j=1;j<=nz;++j) { double next=((2*j-1)*z*p-(j-1)*prev)/j; prev=p;p=next; }
            derivative=nz*(z*p-prev)/(z*z-1); double next=z-p/derivative;
            if (std::abs(next-z)<1e-15) { z=next;break; } z=next;
        }
        const double weight=2/((1-z*z)*derivative*derivative)*2*Pi/np;
        for (int j=0;j<np;++j) {
            double phi=2*Pi*j/np,r=std::sqrt(std::max(0.,1-z*z));
            Eigen::Vector3d d(r*std::cos(phi),r*std::sin(phi),z);
            result.noalias() += weight*basis(d)*basis((inverse*d).normalized()).transpose();
        }
    }
    return result;
}
void processSh(std::vector<float> &sh,const CaptureSettings &settings) {
    const float strength=float(settings.despillStrength);
    for (size_t i=0;i+2<sh.size();i+=3) {
        float *v=sh.data()+i;
        const float excess=v[1]-.5f*(v[0]+v[2]),removed=strength*excess;
        v[0]+=.7152f*removed;v[1]-=.2848f*removed;v[2]+=.7152f*removed;
        const float luminance=.2126f*v[0]+.7152f*v[1]+.0722f*v[2];
        for (int j=0;j<3;++j) v[j]=luminance+float(settings.viewChromaScale)*(v[j]-luminance);
    }
}
void processColour(vgs::Frame &frame,const CaptureSettings &settings,const ExportProgress &progress) {
    if (!settings.despill) return;
    MintFrame original,corrected;
    if (settings.recoverSkin && settings.despillStrength>0) {
        original.count=frame.count;
        original.position=QVector<float>(frame.position.begin(),frame.position.end());
        original.colorDc=QVector<float>(frame.colorDc.begin(),frame.colorDc.end());
        original.opacity=QVector<float>(frame.opacity.begin(),frame.opacity.end());
        original.active=QVector<quint8>(frame.active.begin(),frame.active.end());
        if (frame.shCoefficients) {
            original.shRest.fill(0,qsizetype(frame.count)*45);
            for (size_t row=0;row<frame.count;++row) for (int k=0;k<frame.shCoefficients*3;++k)
                original.shRest[qsizetype(row)*45+k]=frame.shRest[row*frame.shCoefficients*3+k];
        }
    }
    const float strength=float(settings.despillStrength);
    for (size_t i=0;i<frame.count;++i) {
        float *c=frame.colorDc.data()+3*i;
        float in[3]={std::clamp(c[0],0.f,1.f),std::clamp(float(c[1]*settings.greenGain),0.f,1.f),std::clamp(c[2],0.f,1.f)},out[3];
        despillColor(in,MintDespillOptions{},out);
        const float raw[3]={std::clamp(c[0],0.f,1.f),std::clamp(c[1],0.f,1.f),std::clamp(c[2],0.f,1.f)};
        for (int j=0;j<3;++j) c[j]+=(in[j]-raw[j])+strength*(out[j]-in[j]);
        if (strength>=1) c[1]=std::min(c[1],.5f*(c[0]+c[2]));
        if ((i%8192)==0) report(progress,0,QStringLiteral("Processing colors"));
    }
    processSh(frame.shRest,settings);
    if (original.count) {
        corrected.colorDc=QVector<float>(frame.colorDc.begin(),frame.colorDc.end()); QVector<float> delta;
        if (!mintSkinRecovery(original,corrected,&delta,progress)) throw std::runtime_error("Export canceled.");
        for (size_t i=0;i<frame.colorDc.size();++i) frame.colorDc[i]+=strength*delta[qsizetype(i)];
        if (strength>=1) for (size_t i=0;i<frame.count;++i) frame.colorDc[3*i+1]=std::min(frame.colorDc[3*i+1],.5f*(frame.colorDc[3*i]+frame.colorDc[3*i+2]));
    }
    if (settings.removeFringe && strength>0) {
        MintFrame shown;shown.count=frame.count;
        shown.position=QVector<float>(frame.position.begin(),frame.position.end());
        shown.colorDc=QVector<float>(frame.colorDc.begin(),frame.colorDc.end());
        shown.opacity=QVector<float>(frame.opacity.begin(),frame.opacity.end());
        shown.active=QVector<quint8>(frame.active.begin(),frame.active.end());
        QVector<float> delta;
        if (!mintFringeRecovery(shown,&delta,progress)) throw std::runtime_error("Export canceled.");
        for (size_t i=0;i<frame.colorDc.size();++i) frame.colorDc[i]+=strength*delta[qsizetype(i)];
        if (strength>=1) for (size_t i=0;i<frame.count;++i) frame.colorDc[3*i+1]=std::min(frame.colorDc[3*i+1],.5f*(frame.colorDc[3*i]+frame.colorDc[3*i+2]));
    }
}
class Baker {
    QMatrix4x4 model;
    CompiledModifiers modifiers;
    Matrix a; ShMatrix sh;
    const Project &project;
    int coefficients;
    float bakeSize; // Bake anti-aliasing, world units; 0 for none
    ExportVisibilityLookup cachedVisibility;
    double frameRate;
public:
    Baker(const Project &p,int degree,ExportVisibilityLookup cached={},double rate=30) : model(p.transform.matrix()),modifiers(p),a(linear(model)),project(p),coefficients((degree+1)*(degree+1)-1),bakeSize(float(p.antialiasingBake())),cachedVisibility(std::move(cached)),frameRate(rate) {
        if (!a.allFinite() || std::abs(a.determinant())<1e-15) throw std::runtime_error("Cannot export a singular capture transform.");
        sh=angularBake(a);
    }
    // The records the stack keeps, and in `input` the frame with its colour processed.
    std::vector<uint8_t> decide(const vgs::Frame &source,vgs::Frame &input,const ExportProgress &progress,const std::vector<uint8_t> *pruned) const {
        std::vector<QVector3D> worldPositions(size_t(source.count));std::vector<uint8_t> keep(size_t(source.count));
        if (pruned && pruned->size()!=source.count) throw std::runtime_error("The pruning does not match the frame's records.");
        // The colour processing first: a Remove green below a Color modifier tests its result.
        input=source; processColour(input,project.captureSettings,progress);
        if (cachedVisibility && cachedVisibility(int(std::lround(source.seconds*frameRate)),source.active,keep)) return keep;
        auto sourceRgb=[&](size_t i) {return QVector3D(source.colorDc[3*i],source.colorDc[3*i+1],source.colorDc[3*i+2]);};
        auto processedRgb=[&](size_t i) {return QVector3D(input.colorDc[3*i],input.colorDc[3*i+1],input.colorDc[3*i+2]);};
        for (size_t i=0;i<source.count;++i) {worldPositions[i]=model.map({source.position[3*i],source.position[3*i+1],source.position[3*i+2]});keep[i]=source.active[i] && (!pruned || (*pruned)[i]) && modifiers.keeps(worldPositions[i],sourceRgb(i),processedRgb(i));}
        applyIsolation(worldPositions,keep,modifiers.isolations,[&] {report(progress,0,QStringLiteral("Purge Isolated: searching neighbors"));return false;});
        return keep;
    }
    std::vector<uint8_t> keeps(const vgs::Frame &source,const ExportProgress &progress,const std::vector<uint8_t> *pruned) const {vgs::Frame input;return decide(source,input,progress,pruned);}
    // `kept`, given, says which of the source's records each baked splat is.
    vgs::Frame bake(const vgs::Frame &source,const ExportProgress &progress,const std::vector<uint8_t> *pruned=nullptr,std::vector<uint32_t> *kept=nullptr) const {
        vgs::Frame input;const auto keep=decide(source,input,progress,pruned);if (kept) kept->clear();
        auto sourceRgb=[&](size_t i) {return QVector3D(source.colorDc[3*i],source.colorDc[3*i+1],source.colorDc[3*i+2]);};
        auto processedRgb=[&](size_t i) {return QVector3D(input.colorDc[3*i],input.colorDc[3*i+1],input.colorDc[3*i+2]);};
        vgs::Frame out;out.shCoefficients=coefficients;out.seconds=source.seconds;
        for (size_t i=0;i<input.count;++i) {
            if ((i%8192)==0) report(progress,0,QStringLiteral("Baking transforms and crop"));
            if (!keep[i]) continue;
            const QVector3D world=model.map(QVector3D(input.position[3*i],input.position[3*i+1],input.position[3*i+2]));
            if (!modifiers.keeps(world,sourceRgb(i),processedRgb(i))) continue;
            Eigen::Quaterniond q(input.rotation[4*i+3],input.rotation[4*i],input.rotation[4*i+1],input.rotation[4*i+2]);
            Eigen::Vector3d scale(input.scale[3*i],input.scale[3*i+1],input.scale[3*i+2]);
            if (!world.isNull() && (!std::isfinite(world.x()) || !std::isfinite(world.y()) || !std::isfinite(world.z()))) throw std::runtime_error("Non-finite Gaussian position.");
            if (!q.coeffs().allFinite() || q.norm()<1e-12 || !scale.allFinite() || scale.minCoeff()<0) throw std::runtime_error("Invalid Gaussian covariance.");
            q.normalize(); Matrix axes=a*q.toRotationMatrix(); Matrix covariance=axes*scale.array().square().matrix().asDiagonal()*axes.transpose();
            Eigen::SelfAdjointEigenSolver<Matrix> eigen(covariance);
            if (eigen.info()!=Eigen::Success) throw std::runtime_error("Gaussian covariance decomposition failed.");
            Matrix orientation=eigen.eigenvectors(); if (orientation.determinant()<0) orientation.col(0)*=-1;
            Eigen::Quaterniond rotation(orientation);rotation.normalize();
            float scales[3];for (int c=0;c<3;++c) scales[c]=float(std::sqrt(std::max(0.,eigen.eigenvalues()[c])));
            // Bake anti-aliasing: each axis widened, the opacity lowered by the growth of the
            // two largest (bakedOpacityFactor in nativeexport.h says why).
            float opacityFactor=1;
            if (bakeSize>0) {float ratios[3];for (int c=0;c<3;++c) {const float grown=std::sqrt(scales[c]*scales[c]+bakeSize*bakeSize);ratios[c]=grown>0 ? scales[c]/grown : 0;scales[c]=grown;}
                opacityFactor=bakedOpacityFactor(ratios);}
            for (int c=0;c<3;++c) { out.position.push_back(world[c]);out.scale.push_back(scales[c]); }
            for (int c=0;c<4;++c) out.rotation.push_back(float(rotation.coeffs()[c]));
            out.opacity.push_back(std::min(1.f,input.opacity[i]*opacityFactor*modifiers.opacity));out.active.push_back(1);if (kept) kept->push_back(uint32_t(i));
            Eigen::Matrix<double,16,3> colours=Eigen::Matrix<double,16,3>::Zero();
            for (int c=0;c<3;++c) colours(0,c)=(input.colorDc[3*i+c]-.5)/C0;
            for (int k=0;k<input.shCoefficients;++k) for (int c=0;c<3;++c) colours(k+1,c)=input.shRest[(i*input.shCoefficients+k)*3+c];
            colours=(sh*colours).eval();
            if (!colours.allFinite() || !std::isfinite(input.opacity[i])) throw std::runtime_error("Non-finite Gaussian color or opacity.");
            // Colour modifiers: the matrix on the colour (0.5 + C0*DC) and on every SH term.
            if (modifiers.colourChanges) {
                const auto &a=modifiers.colour;Eigen::Matrix3d m;m<<a[0],a[1],a[2],a[3],a[4],a[5],a[6],a[7],a[8];
                Eigen::Vector3d dc=(Eigen::Vector3d::Constant(.5)+C0*colours.row(0).transpose());dc=m*dc;colours.row(0)=((dc-Eigen::Vector3d::Constant(.5))/C0).transpose();
                for (int k=1;k<16;++k) colours.row(k)=(m*colours.row(k).transpose()).transpose();
            }
            for (int c=0;c<3;++c) out.colorDc.push_back(float(.5+C0*colours(0,c)));
            for (int k=0;k<coefficients;++k) for (int c=0;c<3;++c) out.shRest.push_back(float(colours(k+1,c)));
        }
        out.count=out.active.size();return out;
    }
};
void u16(vgs::Bytes &b,uint16_t value) { b.push_back(uint8_t(value));b.push_back(uint8_t(value>>8)); }
void u32(vgs::Bytes &b,uint32_t value) { for (int i=0;i<4;++i) b.push_back(uint8_t(value>>(8*i))); }
void u64(vgs::Bytes &b,uint64_t value) { for (int i=0;i<8;++i) b.push_back(uint8_t(value>>(8*i))); }
float half(float value,vgs::Bytes *bytes=nullptr) {
    if (!std::isfinite(value) || std::abs(value)>65504) throw std::runtime_error("Color exceeds the VGS half-float range.");
    qfloat16 h(value);uint16_t bits;std::memcpy(&bits,&h,2);if (bytes) u16(*bytes,bits);return float(h);
}
void f32(vgs::Bytes &b,float value) { uint32_t bits;std::memcpy(&bits,&value,4);u32(b,bits); }
uint64_t packPosition(const float *p,double lo,double hi) {
    uint64_t q[3]; for (int i=0;i<3;++i) q[i]=hi>lo ? uint64_t(std::clamp(std::round((p[i]-lo)/(hi-lo)*2097151.),0.,2097151.)) : 0;
    return (q[0]<<43)|(q[1]<<22)|(q[2]<<1);
}
uint32_t packRotation(const float *xyzw) {
    double q[4]={xyzw[3],xyzw[0],xyzw[1],xyzw[2]};int largest=0;
    for (int i=1;i<4;++i) if (std::abs(q[i])>std::abs(q[largest])) largest=i;
    const double sign=q[largest]<0 ? -1 : 1;uint32_t word=uint32_t(largest)<<30;int j=0;
    for (int i=0;i<4;++i) if (i!=largest) {
        const int shift[3]={20,10,1},limit[3]={1023,1023,511};
        word|=uint32_t(std::clamp(std::round((q[i]*sign*std::sqrt(2.)+1)*.5*limit[j]),0.,double(limit[j])))<<shift[j];++j;
    } return word;
}
// Two-stage per-coefficient RGB dictionaries. Small sets are represented exactly
// (apart from half storage); larger sets use bounded grids followed by residuals.
struct ColourBook {
    std::vector<Colour> values;
    std::vector<uint16_t> indices;
    ColourBook(const std::vector<Colour> &input,int capacity) {
        std::map<Colour,uint16_t> exact; bool small=true;
        for (const auto &v : input) { exact.emplace(v,0);if (exact.size()>size_t(capacity)) {small=false;break;} }
        indices.reserve(input.size());
        if (small) {
            for (auto &entry : exact) {entry.second=uint16_t(values.size());values.push_back(entry.first);}
            if (values.empty()) values.push_back({0,0,0});
            for (const auto &v : input) indices.push_back(exact.at(v));
        } else {
            Colour lo=input.front(),hi=lo;
            for (const auto &v : input) for (int c=0;c<3;++c) {lo[c]=std::min(lo[c],v[c]);hi[c]=std::max(hi[c],v[c]);}
            int bins[3]={capacity==4096 ? 16 : 8,capacity==4096 ? 16 : 8,capacity==4096 ? 16 : 8};
            if (capacity==1024) {int axis=0;for (int c=1;c<3;++c) if (hi[c]-lo[c]>hi[axis]-lo[axis]) axis=c;bins[axis]=16;}
            for (int r=0;r<bins[0];++r) for (int g=0;g<bins[1];++g) for (int b=0;b<bins[2];++b)
                values.push_back({lo[0]+(hi[0]-lo[0])*r/(bins[0]-1),lo[1]+(hi[1]-lo[1])*g/(bins[1]-1),lo[2]+(hi[2]-lo[2])*b/(bins[2]-1)});
            for (const auto &v : input) {
                int id=0;for (int c=0;c<3;++c) {int index=hi[c]>lo[c] ? int(std::round((v[c]-lo[c])/(hi[c]-lo[c])*(bins[c]-1))) : 0;id=id*bins[c]+std::clamp(index,0,bins[c]-1);}
                indices.push_back(uint16_t(id));
            }
        }
        for (auto &v : values) for (auto &c : v) c=half(c);
    }
    std::vector<Colour> residual(const std::vector<Colour> &input) const {
        auto out=input;for (size_t i=0;i<out.size();++i) for (int c=0;c<3;++c) out[i][c]-=values[indices[i]][c];return out;
    }
};
void add(vgs::DecodedChunk &chunk,uint32_t attribute,uint32_t group,vgs::Bytes bytes,int planes=0,uint64_t n=0) {
    vgs::DecodedPage page;page.descriptor.attribute=attribute;page.descriptor.group=group;
    auto &s=page.descriptor.spec;
    if (planes) {s.kind=3;s.width=planes;s.rows=n;s.fields={10,10,10,2};}
    else s.rows=bytes.size();
    page.descriptor.totalRows=s.rows;page.bytes=std::move(bytes);chunk.pages.push_back(std::move(page));
}
vgs::DecodedChunk packFrame(vgs::Frame frame,int degree) {
    // A fully cropped frame has a single dead sentinel, so the existing format's
    // nonempty-array rules are satisfied without drawing or exporting a live point.
    if (!frame.count) {
        frame.count=1;frame.position={0,0,0};frame.rotation={0,0,0,1};frame.scale={0,0,0};
        frame.opacity={0};frame.colorDc={.5f,.5f,.5f};frame.active={0};frame.shRest.resize(frame.shCoefficients*3);
    }
    const size_t n=size_t(frame.count); const int planes=degree==3 ? 5 : degree==2 ? 3 : degree;
    vgs::DecodedChunk chunk;vgs::Group shared,group;shared.intervals=group.intervals=1;
    group.type=1;group.flags=3;group.splats=n;
    const auto extent=std::minmax_element(frame.position.begin(),frame.position.end());
    group.positionMin=*extent.first;group.positionMax=*extent.second;
    chunk.groups={shared,group};vgs::Bytes positions,rotations,scales,lifetimes,sh0Indices,sh0Terms,opacityTerms;
    std::set<float> unique(frame.scale.begin(),frame.scale.end());std::vector<float> scaleLut;
    bool exactScale=unique.size()<=256;
    if (exactScale) scaleLut.assign(unique.begin(),unique.end());
    else {
        float minimum=std::numeric_limits<float>::max(),maximum=0;
        for (float s : frame.scale) if (s>0) {minimum=std::min(minimum,s);maximum=std::max(maximum,s);}
        scaleLut.push_back(0);for (int j=0;j<255;++j) scaleLut.push_back(float(std::exp(std::log(minimum)+(std::log(maximum)-std::log(minimum))*j/254)));
    }
    while (scaleLut.size()<256) scaleLut.push_back(scaleLut.back());
    vgs::Bytes scaleTable;for (auto value : scaleLut) f32(scaleTable,value);add(chunk,vgs::ScaleLut,0,std::move(scaleTable));
    std::vector<Colour> dc(n);
    for (size_t i=0;i<n;++i) for (int c=0;c<3;++c) dc[i][c]=float((frame.colorDc[3*i+c]-.5)/C0);
    ColourBook dcFirst(dc,4096),dcSecond(dcFirst.residual(dc),4096);
    const size_t dcStride=std::max(dcFirst.values.size(),dcSecond.values.size());
    chunk.groups[0].counts[2]=5*dcStride;chunk.groups[0].counts[3]=5*4096;
    vgs::Bytes dcTable,opacityTable;
    for (int stage=0;stage<5;++stage) for (size_t i=0;i<dcStride;++i) for (int sample=0;sample<2;++sample) for (int c=0;c<3;++c)
        half(stage==0 && i<dcFirst.values.size() ? dcFirst.values[i][c] : stage==1 && i<dcSecond.values.size() ? dcSecond.values[i][c] : 0,&dcTable);
    for (int stage=0;stage<5;++stage) for (int i=0;i<4096;++i) for (int sample=0;sample<2;++sample) half(stage==0 ? float(i)/4095 : 0,&opacityTable);
    add(chunk,vgs::Sh0Trajectories,0,std::move(dcTable));add(chunk,vgs::Sh0Lut,0,vgs::Bytes(512));add(chunk,vgs::OpacityTrajectories,0,std::move(opacityTable));
    for (size_t i=0;i<n;++i) {
        const auto packed=packPosition(frame.position.data()+3*i,group.positionMin,group.positionMax);
        u64(positions,packed);u64(positions,packed);const auto rotation=packRotation(frame.rotation.data()+4*i);u32(rotations,rotation);u32(rotations,rotation);
        for (int c=0;c<3;++c) {
            float value=frame.scale[3*i+c];auto next=std::lower_bound(scaleLut.begin(),scaleLut.end(),value);size_t index=std::min(size_t(next-scaleLut.begin()),size_t(255));
            if (index && std::abs(value-scaleLut[index-1])<std::abs(value-scaleLut[index])) --index;scales.push_back(uint8_t(index));sh0Indices.push_back(0);
        }
        lifetimes.push_back(0);lifetimes.push_back(frame.active[i] ? 1 : 0);
        u64(sh0Terms,uint64_t(dcFirst.indices[i]) | (uint64_t(dcSecond.indices[i])<<12));
        u64(opacityTerms,uint64_t(std::clamp(std::round(frame.opacity[i]*4095),0.f,4095.f)));
    }
    add(chunk,vgs::ScaleIndices,1,std::move(scales));add(chunk,vgs::PositionSamples,1,std::move(positions));
    add(chunk,vgs::RotationSamples,1,std::move(rotations));add(chunk,vgs::Lifetimes,1,std::move(lifetimes));
    add(chunk,vgs::Sh0Base,1,std::move(sh0Indices));add(chunk,vgs::Sh0Terms,1,std::move(sh0Terms));add(chunk,vgs::OpacityTerms,1,std::move(opacityTerms));
    if (planes) {
        std::vector<ColourBook> first,second;
        for (int k=0;k<planes*3;++k) {
            std::vector<Colour> values(n,Colour{0,0,0});
            if (k<frame.shCoefficients) for (size_t i=0;i<n;++i) for (int c=0;c<3;++c) values[i][c]=frame.shRest[(i*frame.shCoefficients+k)*3+c];
            first.emplace_back(values,1024);second.emplace_back(first.back().residual(values),1024);
        }
        size_t ns=1,nt=1;for (const auto &b : first) ns=std::max(ns,b.values.size());for (const auto &b : second) nt=std::max(nt,b.values.size());
        chunk.groups[0].counts[0]=ns;chunk.groups[0].counts[1]=nt;
        vgs::Bytes staticBook,temporalBook,staticIndices,temporalIndices;
        for (const auto &b : first) for (size_t i=0;i<ns;++i) for (int c=0;c<3;++c) half(i<b.values.size() ? b.values[i][c] : 0,&staticBook);
        for (int sample=0;sample<2;++sample) for (const auto &b : second) for (size_t i=0;i<nt;++i) for (int c=0;c<3;++c) half(i<b.values.size() ? b.values[i][c] : 0,&temporalBook);
        for (int plane=0;plane<planes;++plane) for (size_t i=0;i<n;++i) {
            uint32_t sw=0,tw=0;for (int c=0;c<3;++c) {sw|=uint32_t(first[plane*3+c].indices[i])<<((2-c)*10);tw|=uint32_t(second[plane*3+c].indices[i])<<((2-c)*10);}
            u32(staticIndices,sw);u32(temporalIndices,tw);
        }
        add(chunk,vgs::ShStaticBook,0,std::move(staticBook));add(chunk,vgs::ShTemporalBook,0,std::move(temporalBook));
        add(chunk,vgs::ShStaticIndices,1,std::move(staticIndices),planes,n);add(chunk,vgs::ShTemporalIndices,1,std::move(temporalIndices),planes,n);
    }
    return assembleNativeChunk(std::move(chunk));
}
class FileSource : public vgsdec::Source {
public:
    QFile file;
    explicit FileSource(const QString &path):file(path) { if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error(file.errorString().toStdString()); }
    bool read(uint64_t offset,size_t count,uint8_t *out) override {return file.seek(qint64(offset)) && file.read(reinterpret_cast<char *>(out),qint64(count))==qint64(count);}
    uint64_t size() const override {return uint64_t(file.size());}
};
// Transient logical chunks on disk: PLY trajectory fitting is done once, without
// retaining the whole take in the encoder's prepared-chunk RAM cache.
class PlyChunkSpool {
    QTemporaryFile file_;std::map<size_t,qint64> offsets_;
    void write(const void *data,size_t bytes) {if (file_.write(static_cast<const char *>(data),qint64(bytes))!=qint64(bytes)) throw std::runtime_error("Cannot spool PLY chunk.");}
    void read(void *data,size_t bytes) {if (file_.read(static_cast<char *>(data),qint64(bytes))!=qint64(bytes)) throw std::runtime_error("Cannot read PLY chunk spool.");}
public:
    PlyFitCheck check;
    vgs::DecodedChunk get(PlySequence &source,size_t index,int degree,const ExportProgress &progress,std::vector<uint32_t> &order) {
        const auto found=offsets_.find(index);
        if (found!=offsets_.end()) {
            if (!file_.seek(found->second)) throw std::runtime_error("Cannot seek PLY chunk spool.");
            uint32_t count=0;read(&count,4);if (count>10000000) throw std::runtime_error("Invalid PLY spool identity count.");order.resize(count);read(order.data(),order.size()*4);
            vgs::DecodedChunk out;read(&count,4);if (count>64) throw std::runtime_error("Invalid PLY spool group count.");out.groups.resize(count);read(out.groups.data(),out.groups.size()*sizeof(vgs::Group));
            read(&count,4);if (count>64) throw std::runtime_error("Invalid PLY spool page count.");out.pages.resize(count);
            for (auto &p:out.pages) {read(&p.descriptor.attribute,4);read(&p.descriptor.group,4);uint64_t bytes=0;read(&bytes,8);if (bytes>512*previewmemory::MiB) throw std::runtime_error("Invalid PLY spool page.");p.bytes.resize(size_t(bytes));read(p.bytes.data(),p.bytes.size());p.descriptor.spec.rows=p.descriptor.totalRows=bytes;}
            return assembleNativeChunk(std::move(out));
        }
        auto chunk=packPlySequenceChunk(source,index,degree,progress,&order,&check);
        if (!file_.isOpen() && !file_.open()) throw std::runtime_error("Cannot create PLY chunk spool.");
        if (!file_.seek(file_.size())) throw std::runtime_error("Cannot append PLY chunk spool.");offsets_[index]=file_.pos();
        uint32_t count=uint32_t(order.size());write(&count,4);write(order.data(),order.size()*4);
        count=uint32_t(chunk.groups.size());write(&count,4);write(chunk.groups.data(),chunk.groups.size()*sizeof(vgs::Group));count=uint32_t(chunk.pages.size());write(&count,4);
        for (const auto &p:chunk.pages) {write(&p.descriptor.attribute,4);write(&p.descriptor.group,4);uint64_t bytes=p.bytes.size();write(&bytes,8);write(p.bytes.data(),p.bytes.size());}
        return chunk;
    }
};
vgs::Frame copyFrame(const vgsdec::Frame &f) {
    vgs::Frame out;out.count=f.splatCount;out.seconds=f.seconds;out.shCoefficients=f.shCoefficients;
    const size_t n=size_t(f.splatCount);out.position.assign(f.positions,f.positions+3*n);out.rotation.assign(f.rotations,f.rotations+4*n);
    out.scale.assign(f.scales,f.scales+3*n);out.opacity.assign(f.opacities,f.opacities+n);out.colorDc.assign(f.colors,f.colors+3*n);out.active.assign(f.active,f.active+n);
    if (f.sphericalHarmonics) out.shRest.assign(f.sphericalHarmonics,f.sphericalHarmonics+n*f.shCoefficients*3);
    if (f.normals) out.normal.assign(f.normals,f.normals+3*n); // a .ply export can keep them (keptSourceNormals)
    return out;
}
// ---- motion ------------------------------------------------------------------------
//
// A capture that moves as a whole is exported as the data with one fixed transform baked
// in, plus a rigid motion with uniform scale per sample that readers apply on top. These
// convert between that motion and the editor's matrices.

// The chunk's motion samples, removed from it: everything downstream edits the capture
// in its own space and the motion is written again afterwards.
std::vector<vgs::Motion> takeMotionSamples(vgs::DecodedChunk &chunk) {
    std::vector<vgs::DecodedPage> pages;
    for (auto it=chunk.pages.begin();it!=chunk.pages.end();)
        if (it->descriptor.attribute==vgs::MotionSamples) {pages.push_back(std::move(*it));it=chunk.pages.erase(it);} else ++it;
    if (pages.empty()) return {};
    std::sort(pages.begin(),pages.end(),[](const auto &a,const auto &b) {return a.descriptor.firstRow<b.descriptor.firstRow;});
    vgs::Bytes bytes;for (const auto &page:pages) bytes.insert(bytes.end(),page.bytes.begin(),page.bytes.end());
    return vgs::unpackMotionSamples(bytes.data(),bytes.size(),chunk.groups.front().intervals+1);
}
QMatrix4x4 motionMatrix(const vgs::Motion &motion) {
    double rows[12];motion.matrix(rows);QMatrix4x4 result;
    for (int row=0;row<3;++row) for (int col=0;col<4;++col) result(row,col)=float(rows[row*4+col]);return result;
}
// A rotation and a uniform scale, or a clear refusal: anything else (non-uniform scale,
// shear, a mirror) changes the shape of the splats and cannot be carried as motion.
vgs::Motion similarityFrom(const QMatrix4x4 &m,int frame) {
    Matrix linear;for (int i=0;i<3;++i) for (int j=0;j<3;++j) linear(i,j)=m(i,j);
    const double determinant=linear.determinant();
    if (!(determinant>0) || !std::isfinite(determinant))
        throw std::runtime_error(QStringLiteral("The animated transform at frame %1 mirrors or collapses the capture, which cannot be exported as motion.").arg(frame).toStdString());
    const double scale=std::cbrt(determinant);const Matrix rotation=linear/scale;
    if (!(rotation.transpose()*rotation).isApprox(Matrix::Identity(),1e-4))
        throw std::runtime_error(QStringLiteral("The animated transform at frame %1 changes scale unevenly or shears. Motion export supports moving, rotating and uniform scaling; keep the animated scale equal on all three axes.").arg(frame).toStdString());
    Eigen::Quaterniond q(rotation);q.normalize();
    vgs::Motion result;result.translation[0]=m(0,3);result.translation[1]=m(1,3);result.translation[2]=m(2,3);
    result.rotation[0]=q.x();result.rotation[1]=q.y();result.rotation[2]=q.z();result.rotation[3]=q.w();result.scale=scale;
    return result;
}
vgs::DecodedPage motionPage(const std::vector<vgs::Motion> &samples) {
    vgs::DecodedPage page;page.descriptor.attribute=vgs::MotionSamples;page.descriptor.group=0;page.descriptor.layer=0;
    page.descriptor.spec=vgs::motionSamplesSpec(samples.size());page.descriptor.totalRows=page.descriptor.spec.rows;
    page.bytes=vgs::packMotionSamples(samples);page.descriptor.decodedSize=page.bytes.size();return page;
}

vgs::Frame copyFrame(const MintFrame &f) {
    vgs::Frame out;out.count=f.count;out.seconds=f.seconds;out.shCoefficients=f.shRest.isEmpty() ? 0 : 15;
    auto copy=[](const auto &v,auto &dest) {dest.assign(v.begin(),v.end());};
    copy(f.position,out.position);copy(f.rotation,out.rotation);copy(f.scale,out.scale);copy(f.opacity,out.opacity);copy(f.colorDc,out.colorDc);copy(f.active,out.active);copy(f.shRest,out.shRest);return out;
}
}

vgs::DecodedChunk packExportFrame(const vgs::Frame &frame,int degree) {
    if (degree<0 || degree>3) throw std::runtime_error("Invalid export SH degree.");
    return packFrame(frame,degree);
}
std::array<double,256> exportShTransform(const Transform &transform) {
    const auto matrix=angularBake(linear(transform.matrix()));std::array<double,256> result;
    for (int row=0;row<16;++row) for (int col=0;col<16;++col) result[row*16+col]=matrix(row,col);return result;
}

// Despill is the Colour modifier's: its settings become the export's, and without one that
// despills there is none (projects that despilled in their export settings were given one
// when they were read).
// A set of Prune modifiers as a key: a chunk's pruning is scored once for each set it meets.
static QString pruneSignature(const QVector<PruneFilter> &prunes) {
    QString key;for (const auto &p:prunes) key+=QStringLiteral("%1/%2;").arg(p.percent,0,'g',17).arg(p.protectAbove,0,'g',17);return key;
}
static Project withModifierDespill(Project project) {
    const CompiledModifiers compiled(project);auto &s=project.captureSettings;s.despill=compiled.despill;
    if (compiled.despill) {s.despillStrength=compiled.despillStrength;s.greenGain=compiled.greenGain;s.viewChromaScale=compiled.viewChroma;s.recoverSkin=compiled.recoverSkin;s.removeFringe=compiled.removeFringe;}
    return project;
}
// One scored chunk in the totals: with several prune modifiers, which apply in turn, what
// all of them removed, the sum of what each asked of what it saw, and limited when any was.
void countPruning(ExportResult &result,const std::vector<PruneStats> &stats,const std::vector<uint8_t> &keep) {
    if (stats.empty()) return;
    quint64 asked=0;bool limited=false;for (const auto &s:stats) {asked+=s.asked;limited|=s.limited();}
    result.pruneRecords+=keep.size();result.pruneAsked+=asked;result.pruneRemoved+=quint64(std::count(keep.begin(),keep.end(),uint8_t(0)));
    ++result.pruneChunks;if (limited) ++result.pruneLimited;
}
QString pruningNote(const ExportResult &result) {
    if (!result.pruneChunks || !result.pruneRecords) return {};
    const double removed=100.0*double(result.pruneRemoved)/double(result.pruneRecords),asked=100.0*double(result.pruneAsked)/double(result.pruneRecords);
    if (!result.pruneLimited) return QStringLiteral("Prune low contribution removed %1% of the splats, as asked.").arg(removed,0,'f',1);
    return QStringLiteral("Prune low contribution removed %1% of the splats, not the %2% asked: Protect above kept the rest in %3 of %4 chunks.")
        .arg(removed,0,'f',1).arg(asked,0,'f',1).arg(result.pruneLimited).arg(result.pruneChunks);
}
void despillFrame(vgs::Frame &frame,const CaptureSettings &settings) {CaptureSettings s=settings;s.despill=true;processColour(frame,s,{});}
void despillSh(std::vector<float> &sh,const CaptureSettings &settings) {processSh(sh,settings);}
// What the rig's cameras saw, in the export's notes. Cameras that see little of it describe
// another frame: the sides are then guessed.
// How the cameras all around the splats see for the chosen normals (CaptureSettings::normals).
const gaussiannormals::Visibility &normalsVisibility(const CaptureSettings &s) {
    return s.normals==CaptureSettings::NormalsFine ? gaussiannormals::kFineVisibility : gaussiannormals::kSurroundingVisibility;
}
// How the normals of an export were made, in its provenance: {"mode": "NORMAL" | "FINE",
// "version": gaussiannormals::kNormalsVersion}.
static QJsonObject normalsRecord(int mode) {
    return {{"mode",mode==CaptureSettings::NormalsFine ? QStringLiteral("FINE") : QStringLiteral("NORMAL")},{"version",gaussiannormals::kNormalsVersion}};
}
// The mode a record names when it is this version's, None otherwise (another method, or none).
static int normalsMode(const QJsonObject &record) {
    if (record["sourceField"].toBool()) return CaptureSettings::NormalsNone;
    if (record["version"].toInt()!=gaussiannormals::kNormalsVersion) return CaptureSettings::NormalsNone;
    const auto mode=record["mode"].toString();
    return mode==QLatin1String("FINE") ? CaptureSettings::NormalsFine : mode==QLatin1String("NORMAL") ? CaptureSettings::NormalsNormal : CaptureSettings::NormalsNone;
}
// Every splat group of the chunk carries normals.
static bool hasNormals(const vgs::DecodedChunk &chunk) {
    for (uint32_t group=1;group<chunk.groups.size();++group)
        if (std::none_of(chunk.pages.begin(),chunk.pages.end(),[&](const auto &p) {return p.descriptor.attribute==vgs::Normals && p.descriptor.group==group;})) return false;
    return chunk.groups.size()>1;
}
static void normalsNote(const CaptureSettings &s,ExportResult *result,int kept=0,int computed=0,const QString &units=QStringLiteral("chunks")) {
    const QString mode=s.normals==CaptureSettings::NormalsFine ? QStringLiteral("Fine") : QStringLiteral("Normal");
    if (!kept) result->notes << QStringLiteral("Normals written (%1).").arg(mode);
    else if (!computed) result->notes << QStringLiteral("Normals written (%1): the source's kept, made the same way and nothing that decides them changed.").arg(mode);
    else result->notes << QStringLiteral("Normals written (%1): the source's kept in %2 of %3 %4, computed again where splats were removed or changed.").arg(mode).arg(kept).arg(kept+computed).arg(units);
}
// Outward normals into a baked frame's `normal`, decided by cameras all around its splats.
static void bakeFrameNormals(vgs::Frame &baked,const Project &project,const ExportProgress &progress,int percent) {
    gaussiannormals::Splats splats;splats.count=size_t(baked.count);splats.position=baked.position.data();splats.rotation=baked.rotation.data();
    splats.scale=baked.scale.data();splats.opacity=baked.opacity.data();splats.use=baked.active.size()==baked.count ? baked.active.data() : nullptr;
    baked.normal.assign(size_t(baked.count)*3,0.f);
    const auto &visibility=normalsVisibility(project.captureSettings);
    gaussiannormals::computeNormals(splats,gaussiannormals::surroundingViews(splats,gaussiannormals::kSurroundingViews,visibility.resolution),
                                    baked.normal.data(),visibility,[&] {report(progress,percent,QStringLiteral("Computing normals"));});
}
// A .ply frame's normals taken from its source .vgs where they still hold: made by this method as
// finely or finer, no splat removed, none with its opacity or size changed, and the capture only
// moved, turned or evenly scaled (the normals turn with it). False: they are to be computed.
static bool keptSourceNormals(vgs::Frame &written,const vgs::Frame &source,const std::vector<uint32_t> &kept,const Project &project,double frameRate,int sourceMode) {
    const auto &s=project.captureSettings;
    if (s.normals==CaptureSettings::NormalsNone || (!project.lighting() && sourceMode<s.normals)) return false;
    if (source.normal.size()!=size_t(source.count)*3 || kept.size()!=size_t(written.count)) return false;
    if (!project.lighting() && size_t(std::count(source.active.begin(),source.active.end(),uint8_t(1)))!=size_t(written.count)) return false;
    if (!project.lighting() && (project.antialiasingBake()>0 || CompiledModifiers(project.modifiersAtFrame(std::round(source.seconds*frameRate))).opacity!=1)) return false;
    const QMatrix4x4 model=project.transformAtFrame(source.seconds*frameRate).matrix();
    Matrix linear;for (int i=0;i<3;++i) for (int j=0;j<3;++j) linear(i,j)=model(i,j);
    const double determinant=linear.determinant();
    if (!(determinant>0) || !std::isfinite(determinant)) return false;
    Matrix rotation=linear/std::cbrt(determinant);
    if (project.lighting()) rotation=linear.inverse().transpose();
    else if (!(rotation.transpose()*rotation).isApprox(Matrix::Identity(),1e-4)) return false;
    written.normal.resize(size_t(written.count)*3);
    for (size_t i=0;i<size_t(written.count);++i) {
        const size_t k=kept[i];
        Eigen::Vector3d n=rotation*Eigen::Vector3d(source.normal[k*3],source.normal[k*3+1],source.normal[k*3+2]);
        if (const double length=n.norm();length>0) n/=length;
        for (int c=0;c<3;++c) written.normal[i*3+c]=float(n[c]);
    }
    return true;
}
vgs::Frame bakeExportFrame(const vgs::Frame &frame,const Project &project,int degree,const ExportProgress &progress,double frameRate,const std::vector<uint8_t> *pruned,std::vector<uint32_t> *kept) {
    if (degree<0 || degree>3) throw std::runtime_error("Invalid export SH degree.");
    Project pose=withModifierDespill(project);pose.transform=project.transformAtFrame(frame.seconds*frameRate);pose.modifiers=project.modifiersAtFrame(std::round(frame.seconds*frameRate));
    return Baker(pose,degree).bake(frame,progress,pruned,kept);
}

// A Loop morph's End or Start frame as the modifiers above it leave it, carried by `into` into
// the End frame's capture coordinates: the splats it keeps, with their own colours (the
// morph's frames are colour processed with the rest of the export).
static loopmorph::Cloud morphCloud(const vgs::Frame &source,const std::vector<uint8_t> &keep,const QMatrix4x4 &into) {
    Matrix a;for (int r=0;r<3;++r) for (int c=0;c<3;++c) a(r,c)=into(r,c);
    Eigen::JacobiSVD<Matrix> svd(a,Eigen::ComputeFullU|Eigen::ComputeFullV);Matrix rotation=svd.matrixU()*svd.matrixV().transpose();if (rotation.determinant()<0) rotation=-rotation;
    const Eigen::Quaterniond turn(rotation);const float grow=float(std::cbrt(std::abs(a.determinant())));
    loopmorph::Cloud c;c.shCoefficients=source.shCoefficients;c.reserve(size_t(source.count));const size_t terms=size_t(source.shCoefficients)*3;
    for (size_t i=0;i<source.count;++i) {
        if (!keep[i]) continue;
        const QVector3D p=into.map({source.position[3*i],source.position[3*i+1],source.position[3*i+2]});
        const Eigen::Quaterniond q=(turn*Eigen::Quaterniond(source.rotation[4*i+3],source.rotation[4*i],source.rotation[4*i+1],source.rotation[4*i+2]).normalized()).normalized();
        c.position.insert(c.position.end(),{p.x(),p.y(),p.z()});c.rotation.insert(c.rotation.end(),{float(q.x()),float(q.y()),float(q.z()),float(q.w())});
        c.scale.insert(c.scale.end(),{source.scale[3*i]*grow,source.scale[3*i+1]*grow,source.scale[3*i+2]*grow});
        c.colour.insert(c.colour.end(),{source.colorDc[3*i],source.colorDc[3*i+1],source.colorDc[3*i+2]});c.opacity.push_back(source.opacity[i]);
        if (terms) c.sh.insert(c.sh.end(),source.shRest.begin()+std::ptrdiff_t(terms*i),source.shRest.begin()+std::ptrdiff_t(terms*(i+1)));
    }
    return c;
}
static vgs::Frame morphFrameOf(const loopmorph::Cloud &c,double seconds) {
    vgs::Frame f;f.seconds=seconds;f.count=c.size();f.shCoefficients=c.shCoefficients;
    f.position=c.position;f.rotation=c.rotation;f.scale=c.scale;f.colorDc=c.colour;f.opacity=c.opacity;f.shRest=c.sh;f.active.assign(c.size(),1);
    return f;
}
// Reads one source frame: its attributes with SH, the chunk it is in and where that chunk
// starts and ends.
using SourceFrameReader=std::function<vgs::Frame(double seconds,int *chunk,double *chunkStart,double *chunkEnd)>;
// A project's Loop morph for an export, fitted on its End and Start frames (`last`, `first`) as
// the modifiers above it leave them and, when it overlaps the range's end, followed back
// through the frames before End (and before Start, leading in). `project` carries the full
// transform and stack. Its frames read the source as they are made, through `read`, which
// must be safe to call from the thread making each.
class ExportMorph {
public:
    int frames=0,pairs=0;bool overlaps=false,leadIn=false;
    ExportMorph(const Project &project,int first,int last,double rate,int degree,bool antialiased,SourceFrameReader read,const ExportProgress &progress)
        : project_(project),first_(first),last_(last),rate_(rate),degree_(degree),antialiased_(antialiased),read_(std::move(read)) {
        frames=project.morphFrames(rate);overlaps=project.morphOverlaps();leadIn=project.morphLeadsIn(rate);
        report(progress,0,QStringLiteral("Loop morph: reading End and Start"));
        bool invertible=false;unEnd_=project.transformAtFrame(last).matrix().inverted(&invertible);
        if (!invertible) throw std::runtime_error("The loop morph needs an invertible transform at End.");
        const QMatrix4x4 toEnd=intoEnd(first);
        std::vector<loopmorph::Pair> list;for (const auto &pair:project.morphPairs(rate)) list.push_back({pair.end,toEnd.map(pair.start)});
        pairs=int(list.size());
        auto end=shaped(last,progress,&end_),start=shaped(first,progress,&start_);
        report(progress,0,QStringLiteral("Loop morph: fitting"));
        const auto cancelled=[&] {return progress && !progress(0,QStringLiteral("Loop morph: fitting"));};
        morph_=std::make_unique<loopmorph::Morph>(std::move(end),std::move(start),list,cancelled);
        if (overlaps && frames) {
            report(progress,0,QStringLiteral("Loop morph: following the frames before End"));
            const auto back=followed(last);for (const auto &t:back) endChunks_.push_back(int(t.chunk));
            morph_->follow(false,back,cancelled);
            if (leadIn) {const auto before=followed(first);for (const auto &t:before) startChunks_.push_back(int(t.chunk));morph_->follow(true,before,cancelled);}
        }
    }
    // The morph's frame k of `frames`, k/(frames+1) of the way, so neither End nor Start shows
    // twice, in End's capture coordinates. Overlapping, it is the capture's frame as many
    // before End as there are morph frames still to come, End itself standing for Start.
    // `identity`, given, names each splat by the source frame's record it comes from: the
    // same splat from frame to frame while those frames are in one source chunk.
    vgs::Frame frame(int k,double seconds,const ExportProgress &progress,std::vector<uint64_t> *identity=nullptr) const {
        const double s=double(k)/double(frames+1);std::vector<uint32_t> source;
        if (!overlaps) {
            const auto cloud=morph_->evaluate(s,identity ? &source : nullptr);
            if (identity) identify(source,end_,start_,identity);
            return morphFrameOf(cloud,seconds);
        }
        loopmorph::Morph::Live live;live.back=size_t(frames+1-k);Side endSide,startSide=start_;
        const auto end=shaped(last_-int(live.back),progress,&endSide);live.end=&end;
        loopmorph::Cloud start;if (leadIn) {start=shaped(first_-int(live.back),progress,&startSide);live.start=&start;}
        const auto cloud=morph_->evaluate(s,live,identity ? &source : nullptr);
        if (identity) identify(source,endSide,startSide,identity);
        return morphFrameOf(cloud,seconds);
    }
    // Where the morph's chunks start, as frames k: at its first, and wherever a source frame it
    // follows is in another source chunk than the frame before, for a splat is only the same
    // one within a chunk; and after at most `longest` frames.
    std::vector<int> chunkStarts(int longest) const {
        std::vector<int> starts;std::pair<int,int> previous{-1,-1};
        for (int k=1;k<=frames;++k) {
            const size_t back=size_t(frames+1-k);
            const std::pair<int,int> sources{overlaps && back<endChunks_.size() ? endChunks_[back] : end_.chunk,leadIn && back<startChunks_.size() ? startChunks_[back] : start_.chunk};
            if (starts.empty() || sources!=previous || k-starts.back()>=longest) starts.push_back(k);
            previous=sources;
        }
        return starts;
    }
private:
    // A shaped frame's source chunk, and the record each of its cloud's splats is.
    struct Side {int chunk=-1;std::vector<uint32_t> records;};
    const Project &project_;int first_,last_;double rate_;int degree_;bool antialiased_;SourceFrameReader read_;
    QMatrix4x4 unEnd_;std::unique_ptr<loopmorph::Morph> morph_;
    Side end_,start_;
    // The source chunk of the frame `i` before End, and before Start, as followed.
    std::vector<int> endChunks_,startChunks_;
    mutable std::mutex pruneMutex_;mutable std::map<std::pair<int,QString>,std::vector<uint8_t>> pruned_; // per source chunk and set of Prune modifiers
    // A frame's capture coordinates carried into End's.
    QMatrix4x4 intoEnd(int frame) const {return unEnd_*project_.transformAtFrame(frame).matrix();}
    // The morph numbers the End side's splats first, then the Start side's.
    static void identify(const std::vector<uint32_t> &source,const Side &end,const Side &start,std::vector<uint64_t> *identity) {
        identity->resize(source.size());const size_t ends=end.records.size();
        auto key=[](uint64_t side,int chunk,uint32_t record) {return side<<63 | uint64_t(uint32_t(chunk) & 0x7FFFFFFF)<<32 | record;};
        for (size_t i=0;i<source.size();++i) {
            const size_t v=source[i];
            if (v<ends) (*identity)[i]=key(0,end.chunk,end.records[v]);
            else if (v-ends<start.records.size()) (*identity)[i]=key(1,start.chunk,start.records[v-ends]);
            else throw std::runtime_error("The loop morph names a splat it does not have.");
        }
    }
    // A frame as the modifiers above the morph leave it, in End's capture coordinates.
    loopmorph::Cloud shaped(int frame,const ExportProgress &progress,Side *side=nullptr) const {
        int chunk=0;double start=0,end=0;const vgs::Frame f=read_(frame/rate_,&chunk,&start,&end);
        Project above=project_;above.transform=project_.transformAtFrame(frame);above.modifiers=project_.modifiersAboveMorph(frame);
        for (auto &m:above.modifiers) m.showErased=false;
        const CompiledModifiers stack(above.modifiers);std::vector<uint8_t> mask;
        if (!stack.prunes.isEmpty()) {
            std::lock_guard<std::mutex> guard(pruneMutex_);const std::pair<int,QString> key{chunk,pruneSignature(stack.prunes)};auto found=pruned_.find(key);
            if (found==pruned_.end()) found=pruned_.emplace(key,pruneChunk(start,end,[&](double t) {int c;double a,b;auto sample=read_(t,&c,&a,&b);sample.shRest.clear();sample.shCoefficients=0;return sample;},
                antialiased_,stack.prunes,[&] {report(progress,0,QStringLiteral("Loop morph: scoring splats"));return false;},nullptr)).first;
            mask=found->second;
        }
        if (!stack.erased.empty()) {const auto erase=stack.eraseKeep(chunk,f.count);if (mask.empty()) mask=erase;else for (size_t i=0;i<mask.size() && i<erase.size();++i) mask[i]&=erase[i];}
        const auto keep=Baker(above,degree_).keeps(f,progress,mask.empty() ? nullptr : &mask);
        if (side) {side->chunk=chunk;side->records.clear();for (size_t i=0;i<keep.size();++i) if (keep[i]) side->records.push_back(uint32_t(i));}
        return morphCloud(f,keep,intoEnd(frame));
    }
    // Every splat the source shows at `from` and the morph's length of frames before it, in
    // End's capture coordinates, for the morph to follow.
    std::vector<loopmorph::Track> followed(int from) const {
        std::vector<loopmorph::Track> back;
        for (int k=0;k<=frames && from-k>=0;++k) {
            int chunk=0;double start=0,end=0;const vgs::Frame f=read_((from-k)/rate_,&chunk,&start,&end);const QMatrix4x4 into=intoEnd(from-k);
            loopmorph::Track t;t.chunk=chunk;
            for (size_t i=0;i<f.count;++i) {
                if (!f.active.empty() && !f.active[i]) continue;
                const QVector3D p=into.map({f.position[3*i],f.position[3*i+1],f.position[3*i+2]});
                t.position.insert(t.position.end(),{p.x(),p.y(),p.z()});t.colour.insert(t.colour.end(),{f.colorDc[3*i],f.colorDc[3*i+1],f.colorDc[3*i+2]});t.record.push_back(uint32_t(i));
            }
            back.push_back(std::move(t));
        }
        return back;
    }
};
// One of the morph's frames, `k`, baked as the capture is: in the world as End is placed (or,
// `baked` given, in that baked frame's coordinates), through what is below the morph.
static vgs::Frame bakeMorphFrame(const ExportMorph &morph,int k,const Project &project,int last,int degree,const ExportProgress &progress,
                                 double seconds,const Transform *baked=nullptr,std::vector<uint64_t> *identity=nullptr) {
    Project pose=project;pose.transform=baked ? *baked : project.transformAtFrame(last);pose.modifiers=project.modifiersBelowMorph(last);
    std::vector<uint64_t> named;std::vector<uint32_t> kept;
    auto out=Baker(pose,degree).bake(morph.frame(k,seconds,progress,identity ? &named : nullptr),progress,nullptr,identity ? &kept : nullptr);
    if (identity) {identity->resize(kept.size());for (size_t i=0;i<kept.size();++i) (*identity)[i]=named[kept[i]];}
    return out;
}
namespace {
// Baked frames of a Loop morph packed as one native chunk, as a PLY sequence's chunk is: a
// splat followed by its identity through the frames it shows in without a break is one record,
// fitted along those frames. Its scale is the one it starts with, its higher SH its average.
class MorphChunk {
public:
    MorphChunk(int frames,int coefficients) : frames_(frames),samples_(size_t(frames)+1),terms_(size_t(coefficients)*3) {}
    void add(const vgs::Frame &f,const std::vector<uint64_t> &identity) {
        const int s=added_++;
        if (s>=frames_ || identity.size()!=f.count || (f.count && size_t(f.shCoefficients)*3!=terms_)) throw std::runtime_error("Invalid loop morph frame.");
        for (size_t i=0;i<f.count;++i) {
            auto &open=open_.try_emplace(identity[i],Open{}).first->second;
            if (open.last==s) continue; // the same splat twice: the first stands
            if (open.last!=s-1) {open.record=grow();lives_.push_back({uint32_t(s),uint32_t(s)});
                for (int c=0;c<3;++c) tracks_.scale[size_t(open.record)*3+c]=std::log(std::max(f.scale[3*i+c],1e-30f));}
            open.last=s;const size_t r=open.record,at=r*samples_+size_t(s);lives_[r].last=uint32_t(s);
            std::copy_n(f.position.data()+3*i,3,tracks_.position.data()+at*3);tracks_.opacity[at]=f.opacity[i];
            tracks_.rotation[at*4]=f.rotation[4*i+3];for (int c=0;c<3;++c) tracks_.rotation[at*4+1+c]=f.rotation[4*i+c];
            for (int c=0;c<3;++c) tracks_.color[at*3+c]=float((f.colorDc[3*i+c]-.5)/C0);
            for (size_t k=0;k<terms_;++k) tracks_.rest[r*terms_+k]+=f.shRest[i*terms_+k];
            ++shown_[r];
        }
    }
    vgs::DecodedChunk finish(int degree,const ExportProgress &progress) {
        if (added_!=frames_) throw std::runtime_error("A loop morph chunk is missing frames.");
        const size_t n=lives_.size(),S=samples_;
        if (!n) return emptyTemporalChunk(frames_,degree);
        tracks_.count=n;tracks_.samples=S;tracks_.weight.assign(n*S,0);
        for (size_t r=0;r<n;++r) {
            const auto &life=lives_[r];
            // Before and after its frames a record holds where it is, as the PLY packer's do.
            for (size_t s=0;s<S;++s) if (s<life.first || s>life.last) {
                const size_t from=r*S+std::clamp<size_t>(s,life.first,life.last),to=r*S+s;
                std::copy_n(tracks_.position.data()+from*3,3,tracks_.position.data()+to*3);std::copy_n(tracks_.rotation.data()+from*4,4,tracks_.rotation.data()+to*4);
                std::copy_n(tracks_.color.data()+from*3,3,tracks_.color.data()+to*3);tracks_.opacity[to]=tracks_.opacity[from];
            }
            for (size_t s=1;s<S;++s) {auto *q=tracks_.rotation.data()+(r*S+s)*4;const auto *previous=q-4;float dot=0;
                for (int c=0;c<4;++c) dot+=q[c]*previous[c];if (dot<0) for (int c=0;c<4;++c) q[c]=-q[c];}
            for (size_t s=life.first;s<=std::min<size_t>(life.last+1,S-1);++s) tracks_.weight[r*S+s]=1;
            for (size_t k=0;k<terms_;++k) tracks_.rest[r*terms_+k]/=float(shown_[r]);
        }
        auto result=plyfit::fit(std::move(tracks_),lives_,terms_/3,[&](const std::string &stage) {report(progress,0,QString::fromStdString(stage));});
        return assembleNativeChunk(std::move(result.chunk));
    }
private:
    struct Open {uint32_t record=0;int last=-2;};
    int frames_,added_=0;size_t samples_,terms_;
    std::unordered_map<uint64_t,Open> open_;
    std::vector<plyfit::Record> lives_;std::vector<uint32_t> shown_;
    plyfit::Tracks tracks_;
    uint32_t grow() {
        const size_t r=lives_.size(),n=r+1,S=samples_;
        tracks_.position.resize(n*S*3);tracks_.rotation.resize(n*S*4);tracks_.color.resize(n*S*3);tracks_.opacity.resize(n*S);
        tracks_.scale.resize(n*3);tracks_.rest.resize(n*terms_);shown_.push_back(0);return uint32_t(r);
    }
};
}
// What an export says of its Loop morph.
static QString morphNote(const ExportMorph &morph,const Project &project,int last) {
    if (!morph.overlaps) return QStringLiteral("Loop morph: %1 frames after End (%2 marker pairs).").arg(morph.frames).arg(morph.pairs);
    QString note=QStringLiteral("Loop morph: the %1 frames before End (%2 to %3) carry the capture into Start, End standing for Start (%4 marker pairs).")
        .arg(morph.frames).arg(last-morph.frames).arg(last-1).arg(morph.pairs);
    if (morph.leadIn) note+=QStringLiteral(" It blends into the frames before Start.");
    else if (project.loopMorph()->morphLeadIn) note+=QStringLiteral(" The source has fewer than %1 frames before Start, so it does not blend into them.").arg(morph.frames);
    return note;
}

ExportResult exportCaptureFile(const Project &projectAsGiven,const QString &destination,const ExportProgress &progress,const QByteArray &thumbnailJpeg) {
    if (QFileInfo(destination).suffix().compare("ply",Qt::CaseInsensitive)==0) return exportPlySequence(projectAsGiven,destination,progress);
    const Project inputProject=withModifierDespill(projectAsGiven);
    const auto audioModifiers=inputProject.audioModifiers();
    const bool hasAudioLayers=std::any_of(inputProject.modifiers.begin(),inputProject.modifiers.end(),[](const Modifier &m) {return m.type==ModifierType::Audio;});
    const bool mutedAudio=hasAudioLayers && audioModifiers.isEmpty();
    // Without ffmpeg the soundtrack cannot be mixed or cut: the last Audio modifier's file
    // travels as delivered, or the source's track whole, as before ffmpeg was used.
    const bool mixing=!ffmpegPath().isEmpty();
    const Modifier *audioModifier=audioModifiers.isEmpty() ? nullptr : audioModifiers.back();
    const bool audioFile=audioModifier && !audioModifier->audioFile.isEmpty();
    const double audioOffset=audioModifier ? audioModifier->audioOffset : 0;
    vgs::Bytes sourceAudio,mintAudio;uint32_t sourceAudioFormat=0;
    Project project=inputProject;const bool animated=project.hasAnimatedMotion();if (!animated) project.transform=inputProject.transformAtFrame(0);
    const bool mintOutput=QFileInfo(destination).suffix().compare("mint",Qt::CaseInsensitive)==0;
    if (animated && mintOutput) throw std::runtime_error("MINT cannot store an animated transform. Export to .vgs, which carries it as motion samples, or remove the animation.");
    QString error;if (!project.captureSettings.validate(&error)) throw std::runtime_error(error.toStdString());
    if (QFileInfo(project.asset).absoluteFilePath().compare(QFileInfo(destination).absoluteFilePath(),Qt::CaseInsensitive)==0)
        throw std::runtime_error("Choose a destination different from the source capture.");
    report(progress,0,QStringLiteral("Opening source capture"));
    std::unique_ptr<MintFile> mint;std::unique_ptr<FileSource> source;std::unique_ptr<vgsdec::Capture> capture;std::unique_ptr<PlySequence> ply;
    ExportResult result;
    double rate,duration;int sourceDegree=3;vgs::Header header,sourceHeader;vgs::EncodeOptions options;
    std::unique_ptr<vgs::MintLogicalSource> nativeMint;bool native=supportsNativeTransform(project);
    // Native blocks test Remove green on the source's colours; one below a despilling Color
    // modifier needs the despilled ones, which only the sampled path has.
    if (native && project.captureSettings.despill && CompiledModifiers(project).greensAfterColour()) {native=false;result.notes << QStringLiteral("A Remove green below a despilling Color modifier tests despilled colours, so the export is sampled.");}
    // Native blocks evaluate crops and the transform at each sample, but the rest of the stack
    // once per chunk: a modifier on part of the timeline only needs the frames one by one.
    if (native && std::any_of(project.modifiers.cbegin(),project.modifiers.cend(),[](const Modifier &m) {
            return m.active() && m.type!=ModifierType::Crop && m.type!=ModifierType::AnimateTransform && m.type!=ModifierType::Audio
                   && (m.ranged() || (Modifier::fades(m.type) && m.fadeIn>0));})) {
        native=false;result.notes << QStringLiteral("A modifier acts on part of the timeline only, so the export is sampled frame by frame.");
    }
    if (QFileInfo(project.asset).suffix().compare("ply",Qt::CaseInsensitive)==0) {
        auto spec=project.plySequence;if (!spec.empty()) spec.rowOffset=project.captureSettings.plyRowOffset;
        ply=std::make_unique<PlySequence>(project.asset,spec,project.captureSettings.plyFps,[&](int done,int total,const QString &) {report(progress,0,QStringLiteral("Indexing PLY sequence %1 / %2").arg(done).arg(total));});
        rate=ply->fps();duration=ply->frames()/rate;sourceDegree=ply->degree();sourceHeader=plySequenceHeader(*ply);
        header.timeNumerator=sourceHeader.timeNumerator;header.timeDenominator=sourceHeader.timeDenominator;
        result.notes << QStringLiteral("PLY sequence: %1 frames, %2 source chunks, birth events %3; invisible-to-visible and scale-change splits enabled.").arg(ply->frames()).arg(ply->chunks().size()).arg(ply->spec().births.isEmpty() ? "absent (inferred records)" : "applied");
    } else if (QFileInfo(project.asset).suffix().compare("mint",Qt::CaseInsensitive)==0) {
        mint=std::make_unique<MintFile>();if (!mint->openReadOnly(project.asset,&error)) throw std::runtime_error(error.toStdString());
        if (mint->hasAudio()) {
            const auto track=mint->audio();sourceAudio.assign(track.begin(),track.end());sourceAudioFormat=vgs::Mp3;
            if (!mixing && !audioFile && !mutedAudio) options.extras.push_back({vgs::AudioExtra,vgs::Mp3,sourceAudio});
        }
        if (!mint->frameRateProblem().isEmpty()) {native=false;result.notes << QStringLiteral("The source uses varying sample rates and is resampled at the timeline frame rate.");}
        rate=mint->frameRate();duration=mint->duration();sourceDegree=mint->shDegree();
        header.timeNumerator=1000000;header.timeDenominator=uint32_t(std::round(rate*header.timeNumerator));
    } else {
        source=std::make_unique<FileSource>(project.asset);capture=std::make_unique<vgsdec::Capture>(vgsdec::Capture::openStream(*source));capture->setCachePolicy({0,0,128ull*1024*1024});
        rate=capture->frameRate();duration=capture->duration();sourceDegree=capture->shDegree();
        std::array<uint8_t,vgs::FixedHeaderSize> prefix{};if (!source->read(0,prefix.size(),prefix.data())) throw std::runtime_error("Cannot read source header.");
        vgs::Bytes structural(size_t(vgs::structuralSize(prefix.data(),prefix.size())));
        if (!source->read(0,structural.size(),structural.data())) throw std::runtime_error("Cannot read source structure.");
        const auto original=vgs::readHeader(structural.data(),structural.size());header.timeNumerator=original.timeNumerator;header.timeDenominator=original.timeDenominator;
        if (mintOutput && vgs::declaresMotion(original)) throw std::runtime_error("This capture moves as a whole, and MINT cannot store that motion. Export to .vgs instead.");
        header.motionType=original.motionType;header.movingSpeed=original.movingSpeed;sourceHeader=original;
        // A lossy source has no native blocks to edit (bones and tracks, not trajectories).
        if (original.encoding==3 && native) {native=false;result.notes << QStringLiteral("The source is lossy (bones and tracks), so the export is sampled frame by frame.");}
        for (const auto &extra : original.extras) {
            // A new thumbnail replaces the source's; the audio is kept whole (startTick places it)
            // unless an Audio modifier brings a file instead.
            if (extra.type==vgs::ThumbnailExtra && !thumbnailJpeg.isEmpty()) continue;
            if (extra.type==vgs::AudioExtra && mutedAudio) continue;
            if (extra.type==vgs::AudioExtra && audioFile && !mixing) continue;
            vgs::Bytes bytes(size_t(extra.size));
            if (!source->read(extra.offset,bytes.size(),bytes.data()) || vgs::digest(bytes.data(),bytes.size())!=extra.digest) throw std::runtime_error(vgs::InvalidCapture);
            // Mixing, the source's track is one of the inputs rather than an extra of its own.
            if (extra.type==vgs::AudioExtra && mixing) {sourceAudio=std::move(bytes);sourceAudioFormat=extra.format;continue;}
            options.extras.push_back({extra.type,extra.format,std::move(bytes)});
        }
    }
    if (!std::isfinite(rate) || rate<1 || rate>1000 || !std::isfinite(duration) || duration<=0 || duration*rate>1000000)
        throw std::runtime_error("Invalid or excessive export timeline.");
    const int available=std::max(1,int(std::ceil(duration*rate-1e-6)));
    const int first=std::clamp(int(std::round(project.in*rate)),0,available-1),last=std::clamp(int(std::round(project.out*rate)),first,available-1);
    result.frames=last-first+1;
    // A Loop morph's frames follow the range, in every format. Overlapping, they take the place
    // of the range's last frames instead, and End, which stands for Start, is not written.
    const int morphFrames=project.morphFrames(rate);
    if (project.morphOverlaps() && morphFrames) result.frames-=morphFrames+1;
    const int totalFrames=result.frames+morphFrames;
    const int degree=project.captureSettings.shDegree<0 ? sourceDegree : project.captureSettings.shDegree;
    // Where the range starts on the audio's timeline, for players: the source's own track runs
    // on the source's timeline; a file starts `offset` seconds into the capture's. Players
    // cannot hold a track back, so a range that begins before the track does starts with it.
    // With ffmpeg the soundtrack is made for the range: every active Audio modifier's track (or,
    // with none, the source's own) placed where it plays, at its volume, mixed and cut to the
    // range's length as AAC, so it starts with the range and nothing outside it is stored.
    QTemporaryDir audioDir;
    if (mixing) {
        const double rangeStart=first/rate,length=totalFrames/rate,sourceStart=mint ? 0. : sourceHeader.startTick/rate;
        QString ownTrack;
        auto own=[&]() -> QString {
            if (sourceAudio.empty()) return {};
            if (ownTrack.isEmpty()) {
                const QString suffix=sourceAudioFormat==vgs::Mp3 ? "mp3" : sourceAudioFormat==vgs::Aac ? "m4a" : sourceAudioFormat==vgs::Opus ? "ogg" : "wav";
                QFile file(audioDir.filePath("source."+suffix));
                if (!audioDir.isValid() || !file.open(QIODevice::WriteOnly) || file.write(reinterpret_cast<const char *>(sourceAudio.data()),qint64(sourceAudio.size()))!=qint64(sourceAudio.size()))
                    throw std::runtime_error("Cannot write the source's audio for mixing.");
                ownTrack=file.fileName();
            }
            return ownTrack;
        };
        QVector<AudioInput> inputs;int silent=0;
        if (!hasAudioLayers) {if (const auto path=own();!path.isEmpty()) inputs.append({path,rangeStart+sourceStart,1,false});}
        else for (const auto *m:audioModifiers) {
            AudioInput input;
            if (!m->audioFile.isEmpty()) input={m->audioFile,rangeStart-m->audioOffset,m->audioVolume,m->audioLoop};
            else if (const auto path=own();!path.isEmpty()) input={path,rangeStart+sourceStart-m->audioOffset,m->audioVolume,m->audioLoop};
            else {++silent;continue;}
            // Its part of the timeline, in the soundtrack's seconds.
            if (m->ranged() || m->fadeIn>0) {
                input.from=std::max(0,m->start)/rate-rangeStart;if (m->end>=0) input.to=(m->end+1)/rate-rangeStart;
                input.fadeIn=m->fadeIn/rate;input.fadeOut=m->end>=0 ? m->fadeOut/rate : 0;
            }
            inputs.append(input);
        }
        if (silent) result.notes << QStringLiteral("%1 Audio modifier(s) use the capture's own track, and it has none.").arg(silent);
        if (!inputs.isEmpty()) {
            report(progress,0,QStringLiteral("Mixing the soundtrack"));
            const auto cancelled=[&] {return progress && !progress(0,QStringLiteral("Mixing the soundtrack"));};
            const QByteArray bytes=mintOutput ? mixAudioMp3(inputs,length,cancelled) : mixAudioAac(inputs,length,cancelled);
            if (mintOutput) mintAudio.assign(bytes.begin(),bytes.end());
            else options.extras.push_back({vgs::AudioExtra,vgs::Aac,vgs::Bytes(bytes.begin(),bytes.end())});
            options.startTick=0;const QString format=mintOutput ? QStringLiteral("MP3") : QStringLiteral("AAC");
            result.notes << (inputs.size()>1 ? QStringLiteral("The soundtrack mixes %1 tracks, cut to the exported range (%2 s), as %3.").arg(inputs.size()).arg(length,0,'f',2).arg(format)
                                             : QStringLiteral("The soundtrack is cut to the exported range (%1 s), as %2.").arg(length,0,'f',2).arg(format));
        }
    } else {
        const qint64 shift=qint64(std::llround(audioOffset*rate)),start=qint64(audioFile ? 0 : (mint ? 0 : sourceHeader.startTick))+first-shift;
        options.startTick=uint64_t(std::max<qint64>(0,start));
        if (!mutedAudio && start<0 && (audioFile || (capture && capture->hasAudio())) && !mintOutput)
            result.notes << QStringLiteral("The audio starts %1 s after the exported range begins; players start it with the range.").arg(-start/rate,0,'f',2);
        if (!mutedAudio && !mintOutput && (audioFile || (capture && capture->hasAudio())))
            result.notes << QStringLiteral("ffmpeg was not found beside the editor (tools/ffmpeg.exe): the audio is not cut to the range, and only one track is kept.");
    }
    if (audioFile && !mixing) {
        QFile track(audioModifier->audioFile);if (!track.open(QIODevice::ReadOnly)) throw std::runtime_error(QStringLiteral("Cannot read the audio file %1.").arg(audioModifier->audioFile).toStdString());
        const QByteArray bytes=track.readAll();const QString suffix=QFileInfo(audioModifier->audioFile).suffix().toLower();
        const uint32_t format=suffix=="mp3" ? vgs::Mp3 : suffix=="m4a" || suffix=="aac" ? vgs::Aac : suffix=="opus" || suffix=="ogg" ? vgs::Opus : suffix=="wav" ? vgs::Wav : 0;
        if (!format || bytes.isEmpty()) throw std::runtime_error("The audio file is not MP3, AAC (.m4a), Opus or WAV.");
        options.extras.push_back({vgs::AudioExtra,format,vgs::Bytes(bytes.begin(),bytes.end())});
        result.notes << QStringLiteral("The audio is %1, as delivered.").arg(QFileInfo(audioModifier->audioFile).fileName());
    }
    if (mintOutput && !mixing) for (auto &extra:options.extras) if (extra.type==vgs::AudioExtra && !extra.bytes.empty()) {
        // MINT has no startTick for its track. Without a mixer only an unchanged MP3
        // starting at the capture's beginning can be carried without losing sync.
        if (extra.format!=vgs::Mp3 || options.startTick || audioOffset!=0 || audioModifiers.size()>1 ||
            (audioModifier && (audioModifier->audioVolume!=1 || audioModifier->audioLoop)))
            throw std::runtime_error("MINT audio needs ffmpeg (tools/ffmpeg.exe) to convert, mix or align the soundtrack. Without it, only an MP3 starting with the capture can be kept unchanged.");
        mintAudio=std::move(extra.bytes);
        result.notes << QStringLiteral("The source MP3 is embedded in MINT unchanged.");
    }
    if (!thumbnailJpeg.isEmpty()) options.extras.push_back({vgs::ThumbnailExtra,vgs::Jpeg,vgs::Bytes(thumbnailJpeg.begin(),thumbnailJpeg.end())});
    // A capture that moves - animated here, or already moving in a .vgs source - keeps its
    // native blocks and stores the motion as samples beside them. The transform at the first
    // exported frame is baked into the data; every sample stores the rest of the way to the
    // world, which must be a rotation with uniform scale.
    const bool sourceMoves=!mint && vgs::declaresMotion(sourceHeader);
    const bool moving=animated || (native && sourceMoves);
    if (animated) {
        project.transform=inputProject.transformAtFrame(first);
        native=supportsNativeTransform(project) && (!mint || mint->frameRateProblem().isEmpty());
        if (!native) throw std::runtime_error("Animated export needs a transform without non-uniform scale or shear at the first exported frame, and a source with a constant frame rate.");
    }
    // MINT has no per-splat opacity factor, which a native baked block needs: sampled.
    if (mintOutput && project.antialiasingBake()>0 && native) {native=false;result.notes << QStringLiteral("Bake anti-aliasing into MINT: frames are resampled, since MINT cannot hold a per-splat opacity factor.");}
    const QMatrix4x4 unbake=project.transform.matrix().inverted();
    if (native && mint) {
        const auto &bytes=mint->bytes();report(progress,0,QStringLiteral("Reading native temporal dictionaries"));nativeMint=std::make_unique<vgs::MintLogicalSource>(reinterpret_cast<const uint8_t *>(bytes.constData()),size_t(bytes.size()),degree);
        sourceHeader=nativeMint->header();header.timeNumerator=sourceHeader.timeNumerator;header.timeDenominator=sourceHeader.timeDenominator;
    }
    const auto nativePlan=native ? nativeExportPlan(sourceHeader,first,result.frames) : std::vector<NativeChunkPlan>{};
    const size_t rangeChunks=native ? nativePlan.size() : size_t(result.frames);
    header.shDegree=degree;header.frameCount=header.durationTicks=totalFrames;

    // Native chunks are prepared on the chunk workers; the sampled path decodes frames
    // through one reader and one baker, which are not shared.
    options.threadSafeProvider=native && !ply;
    if (ply) {options.chunkThreads=1;options.chunkMemoryBudget=512*previewmemory::MiB;options.preparedCacheBudget=0;}
    options.shDegree=degree;options.shPruneTolerance=float(project.captureSettings.shPrune);options.signer=vgs::authoringSigner();options.compression=project.captureSettings.uncompressed ? vgs::Compression::None : vgs::Compression::Auto;
    options.playbackMode=project.captureSettings.playbackMode<0 ? (capture ? vgs::PlaybackMode(capture->playbackMode()) : vgs::PlaybackMode::Loop) : vgs::PlaybackMode(project.captureSettings.playbackMode);
    options.motionType=header.motionType;options.movingSpeed=header.movingSpeed;
    // How the splats are meant to be drawn travels with them: Gracia trains with
    // anti-aliasing, and a .vgs source says so (or not) in its own header.
    options.renderHints=mint ? uint32_t(vgs::AntialiasedSplats) : sourceHeader.renderHints;
    // Baked for plain renderers: the result no longer wants the compensation.
    // Pruning scores the source as it is drawn, compensated when it was trained with anti-aliasing.
    const bool sourceAntialiased=options.renderHints & uint32_t(vgs::AntialiasedSplats);
    if (project.antialiasingBake()>0) options.renderHints&=~uint32_t(vgs::AntialiasedSplats);
    // A Walk modifier is not baked: the capture stays where it is and the header tells
    // players it walks, at this speed along +Z, for them to carry it.
    if (project.walkSpeed()>0) {options.motionType=vgs::MotionType::Walking;options.movingSpeed=float(project.walkSpeed());}
    const auto &s=project.captureSettings;auto utf=[](const QString &v) {return v.toUtf8().toStdString();};
    auto &m=options.metadata;m.id=utf(s.catalogueId);m.title=utf(s.title);m.author=utf(s.author);m.projectName=utf(s.projectName);m.takeName=utf(s.takeName);
    m.captureStudio=utf(s.studio);m.copyright=utf(s.copyright);m.softwareName=utf(s.softwareName);m.softwareVersion=utf(s.softwareVersion);
    for (const auto &tag : s.tags) m.tags.push_back(utf(tag));
    QJsonObject provenance{{"editorExportVersion",2},{"colourProcessingVersion",2},{"sampling",native ? "native-temporal" : "native-frame-hold"},{"sourceInFrame",first},{"sourceOutFrame",last},{"loopMorphFrames",morphFrames},{"loopMorphOverlaps",project.morphOverlaps()},
        {"transform",inputProject.json({})["transform"]},{"crop",project.json({})["crop"]},{"modifiers",project.modifierJson()},{"processing",s.json()},
        // The editor's view as the export was made: where players without a camera of their
        // own look from. The exported data is in these coordinates, transform baked.
        {"view",[&] {const auto &c=project.camera;const auto eye=c.position();
            return QJsonObject{{"target",QJsonArray{c.target.x(),c.target.y(),c.target.z()}},{"position",QJsonArray{eye.x(),eye.y(),eye.z()}},{"verticalFov",45}};}()}};
    if (!s.extraJson.trimmed().isEmpty()) {const auto doc=QJsonDocument::fromJson(s.extraJson.toUtf8());provenance["userMetadata"]=doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());}
    for (const auto &extra : options.extras) if (extra.type==vgs::MetadataExtra2) provenance["sourceMetadata"]=QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char *>(extra.bytes.data()),qsizetype(extra.bytes.size()))).object();
    // Normals: how they were made, so that a re-export can keep them (normalsRecord). A chunk
    // keeps its source's only when they are as fine or finer, so the mode asked for holds for all.
    const bool normals=s.normals!=CaptureSettings::NormalsNone && !mintOutput;
    if (normals) {
        auto record=normalsRecord(s.normals);
        if (const auto *l=inputProject.lighting()) {record["sourceField"]=true;record["radius"]=l->normalRadius;record["passes"]=l->normalPasses;}
        provenance["normals"]=record;
    }
    const auto sourceNormals=normalsMode(provenance["sourceMetadata"].toObject()["normals"].toObject());
    const bool keepSourceNormals=normals && native && sourceNormals>=s.normals;
    options.extras.erase(std::remove_if(options.extras.begin(),options.extras.end(),[](const auto &e) {return e.type==vgs::MetadataExtra2;}),options.extras.end());
    const auto json=QJsonDocument(provenance).toJson(QJsonDocument::Compact);options.extras.push_back({vgs::MetadataExtra2,vgs::JsonUtf8,vgs::Bytes(json.begin(),json.end())});
    QTemporaryFile temporary(QFileInfo(destination).absolutePath()+"/.vgs-export-XXXXXX");if (!temporary.open()) throw std::runtime_error(temporary.errorString().toStdString());
    const auto cachedVisibility=CaptureWorker::exportVisibilityLookup(inputProject);
    const Baker baker(project,degree,cachedVisibility,rate);std::atomic<int> currentPercent{0};std::atomic<bool> writing{false};const bool animatedCrops=project.hasAnimatedCrop() || project.hasRangedModifiers();
    // Native chunks are prepared on the encoder's chunk workers (EncodeOptions::
    // threadSafeProvider): answering costs seconds of decoding, despilling and refitting,
    // and doing it one chunk at a time starved those workers. What the provider shares is
    // taken under a lock or kept per chunk, and the caller's progress callback is only
    // ever called from this thread - a worker asks it nothing and only reads whether the
    // export was cancelled, since a callback that paints cannot be called from one.
    const auto callerThread=std::this_thread::get_id();
    std::atomic<bool> cancelled{false};
    std::mutex readerMutex,stateMutex;
    std::map<size_t,ExportResult> chunkStatistics;   // merged in chunk order, as a serial run counted them
    auto reportHere=[&](const QString &message) {
        if (std::this_thread::get_id()!=callerThread) {
            if (cancelled.load()) throw std::runtime_error("Export canceled.");
            return;
        }
        if (progress && !progress(currentPercent.load(),message)) {cancelled=true;throw std::runtime_error("Export canceled.");}
    };
    auto innerProgress=[&](int,const QString &message){reportHere(message);return true;};
    // Sampled export: each source chunk is scored once, as the preview scores it.
    const auto pruneFilters=CompiledModifiers(project).prunes;std::map<std::pair<size_t,QString>,std::vector<uint8_t>> pruneCache;
    const CompiledModifiers handErased(project); // Erase: the splats picked by hand, per source chunk
    // With a Prune or Erase on part of the timeline, each frame prunes and erases with its own
    // stack; a chunk is scored once for each set of Prune modifiers it meets.
    const bool timedRemoval=project.hasTimedRemoval();
    auto sourcePruning=[&](size_t chunk,const QVector<PruneFilter> &pruneFilters) {
        double start,end;
        if (ply) {const auto &c=ply->chunks().at(qsizetype(chunk));start=c.first/rate;end=(c.first+c.frames)/rate;}
        else if (mint) {const auto &c=mint->chunks().at(qsizetype(chunk));start=c.start;end=c.start+c.duration;}
        else {const auto &c=capture->chunk(chunk);start=c.startSeconds;end=c.endSeconds;}
        std::vector<PruneStats> stats;
        auto keep=pruneChunk(start,end,[&](double t) {
            if (ply) return ply->frame(t,false);
            if (mint) {MintFrame decoded;if (!mint->decode(t,&decoded,false,&error)) throw std::runtime_error(error.toStdString());return copyFrame(decoded);}
            return copyFrame(capture->setTime(t,false));},sourceAntialiased,pruneFilters,[&] {report(progress,currentPercent,QStringLiteral("Prune low contribution: scoring splats"));return false;},&stats);
        countPruning(result,stats,keep);return keep;
    };
    // Normals are computed on what is written, with cameras all around it, unless the source's
    // still hold: made the same way or finer, and the chunk keeps every splat as it was.
    if (s.normals!=CaptureSettings::NormalsNone && mintOutput) result.notes << QStringLiteral("MINT cannot hold normals: they are not written.");
    std::atomic<int> normalsKept{0},normalsComputed{0};
    // Each chunk's normals tied to those of the chunk before where they meet (addNormals).
    NormalsChain normalsChain;
    std::unique_ptr<LightingNormals> lightingNormals;
    if (inputProject.lighting() && normals) lightingNormals=std::make_unique<LightingNormals>(inputProject);
    auto withNormals=[&](size_t index,vgs::DecodedChunk chunk,bool geometryKept=false) {
        if (!normals) return chunk;
        if (lightingNormals && hasNormals(chunk)) {++normalsKept;publishNormals(normalsChain,index);return chunk;}
        if (geometryKept && keepSourceNormals && hasNormals(chunk)) {++normalsKept;publishNormals(normalsChain,index);return chunk;}
        const auto *l=inputProject.lighting();
        addNormals(chunk,normalsVisibility(s),innerProgress,&normalsChain,index,l ? float(l->normalRadius) : .04f,l ? l->normalPasses : 20);++normalsComputed;
        return chunk;
    };
    // The Loop morph: fitted once here for the End and Start frames as the modifiers above it
    // leave them, then each of its frames is a sampled chunk after the range, drawn with the
    // modifiers below it and moving, when the capture does, as it is at End. Its frames read
    // the source as they are made, beside native chunks on other workers: under the lock.
    std::unique_ptr<ExportMorph> morph;
    if (morphFrames) {
        const SourceFrameReader read=[&](double seconds,int *chunk,double *start,double *end) {
            std::lock_guard<std::mutex> guard(readerMutex);seconds=std::min(seconds,duration-1e-7);
            if (ply) {const size_t ci=ply->chunkAt(seconds);const auto &c=ply->chunks()[qsizetype(ci)];*chunk=int(ci);*start=c.first/rate;*end=(c.first+c.frames)/rate;return ply->frame(seconds,true);}
            if (mint) {
                MintFrame decoded;if (!mint->decode(seconds,&decoded,true,&error)) throw std::runtime_error(error.toStdString());
                const auto &c=mint->chunks().at(decoded.chunkIndex);*chunk=decoded.chunkIndex;*start=c.start;*end=c.start+c.duration;return copyFrame(decoded);
            }
            const size_t index=capture->chunkAt(seconds);const auto &c=capture->chunk(index);*chunk=int(index);*start=c.startSeconds;*end=c.endSeconds;
            return copyFrame(capture->setTime(seconds,true));
        };
        morph=std::make_unique<ExportMorph>(inputProject,first,last,rate,degree,sourceAntialiased,read,progress);
        result.notes << morphNote(*morph,inputProject,last);
    }
    // The range's chunks, then the morph's: several frames each. At most 48, so a morph that
    // follows a source chunk of 32 frames is not split where its reader takes the frame after
    // it from that chunk's closing sample, as float time can at a chunk change.
    const std::vector<int> morphStarts=morph ? morph->chunkStarts(48) : std::vector<int>{};
    auto morphChunk=[&](size_t m) {return std::make_pair(morphStarts[m],(m+1<morphStarts.size() ? morphStarts[m+1] : morphFrames+1)-morphStarts[m]);};
    header.chunks.resize(rangeChunks+morphStarts.size());
    uint64_t outputTick=0;
    for (size_t i=0;i<header.chunks.size();++i) {
        header.chunks[i].startTick=outputTick;
        header.chunks[i].intervals=i>=rangeChunks ? uint64_t(morphChunk(i-rangeChunks).second) : native ? nativePlan[i].intervals : 1;
        outputTick+=header.chunks[i].intervals;
    }
    const QMatrix4x4 morphWorld=inputProject.transformAtFrame(last).matrix();
    std::mutex morphMutex;
    PlyChunkSpool plyChunks;
    auto provider=[&](size_t index) {
        reportHere(QStringLiteral("%1 %2 %3 / %4").arg(writing ? "Writing" : "Preparing",index>=rangeChunks ? "loop morph frame" : native ? "native block" : "frame").arg(index+1).arg(header.chunks.size()));
        if (index>=rangeChunks) {
            // Frame k of n is k/(n+1) of the way, so neither End nor Start shows twice. The
            // morph is in End's capture coordinates: the baked transform takes it to the world,
            // or, moving, to where the data is baked, and its motion samples the rest. One
            // morph chunk at a time: its frames' tracks are a whole chunk's worth of memory.
            const auto [start,length]=morphChunk(index-rangeChunks);
            std::lock_guard<std::mutex> one(morphMutex);
            MorphChunk packed(length,(degree+1)*(degree+1)-1);std::vector<uint64_t> identity;uint64_t kept=0;
            for (int k=start;k<start+length;++k) {
                reportHere(QStringLiteral("%1 loop morph frame %2 / %3").arg(writing ? "Writing" : "Preparing").arg(k).arg(morphFrames));
                const auto baked=bakeMorphFrame(*morph,k,inputProject,last,degree,innerProgress,double(result.frames+k-1)/rate,&project.transform,&identity);
                kept+=baked.count;packed.add(baked,identity);
            }
            if (!writing) {std::lock_guard<std::mutex> guard(stateMutex);result.kept+=kept;}
            auto chunk=withNormals(index,packed.finish(degree,innerProgress));
            if (moving) {const auto sample=similarityFrom(morphWorld*unbake,last);chunk.pages.push_back(motionPage(std::vector<vgs::Motion>(size_t(length)+1,sample)));}
            return chunk;
        }
        if (native) {
            const auto &plan=nativePlan[index];vgs::DecodedChunk chunk;std::vector<uint32_t> plyOrder;
            // The source is read under a lock and nothing else is: reading a chunk is
            // milliseconds against the seconds of work that follow it.
            if (ply) {std::lock_guard<std::mutex> guard(readerMutex);chunk=plyChunks.get(*ply,plan.sourceIndex,degree,innerProgress,plyOrder);}
            else if (nativeMint) {reportHere(QStringLiteral("Loading native attributes"));std::lock_guard<std::mutex> guard(readerMutex);chunk=nativeMint->chunk(plan.sourceIndex);}
            else {
                const auto &entry=sourceHeader.chunks[plan.sourceIndex];vgs::Bytes bytes(size_t(entry.size));
                {std::lock_guard<std::mutex> guard(readerMutex);
                 if (!source->read(entry.offset,bytes.size(),bytes.data())) throw std::runtime_error("Cannot read native source chunk.");}
                chunk=assembleNativeChunk(vgs::decodeChunk(sourceHeader,plan.sourceIndex,bytes.data(),bytes.size()));
                setNativeShDegree(chunk,sourceDegree,degree);
            }
            if (nativeMint && !sourceDegree && degree) setNativeShDegree(chunk,0,degree);
            if (lightingNormals) lightingNormals->apply(chunk,plan.sourceIndex,ply ? &plyOrder : nullptr,innerProgress);
            // The world at every sample: the editor's transform over whatever motion the
            // source already had. What is baked is taken back out, and the rest is stored.
            const auto sourceMotion=takeMotionSamples(chunk);
            std::vector<QMatrix4x4> models;std::vector<vgs::Motion> samples;
            if (moving) {
                const int start=int(sourceHeader.chunks[plan.sourceIndex].startTick)+plan.first;
                for (int sample=0;sample<=plan.intervals;++sample) {
                    QMatrix4x4 world=inputProject.transformAtFrame(start+sample).matrix();
                    if (!sourceMotion.empty()) world=world*motionMatrix(sourceMotion[size_t(plan.first+sample)]);
                    models.push_back(world);samples.push_back(similarityFrom(world*unbake,start+sample));
                }
            }
            // Scored once per source chunk, before colour processing, as the preview scores it;
            // with the splats an Erase modifier picked in that chunk.
            std::vector<uint8_t> keepMask;const std::vector<uint8_t> *pruned=nullptr;
            if (!pruneFilters.isEmpty()) {
                // Held for the whole scoring: two workers on the same source chunk would
                // otherwise score it twice and count its splats twice.
                std::lock_guard<std::mutex> guard(stateMutex);
                const std::pair<size_t,QString> key{plan.sourceIndex,pruneSignature(pruneFilters)};
                auto found=pruneCache.find(key);
                if (found==pruneCache.end()) {
                    const vgs::FrameDecoder scorer(chunk);std::vector<PruneStats> stats;
                    auto keep=pruneChunk(0,1,[&](double t) {return scorer.evaluate(std::min(t,1.-1e-9),false);},sourceAntialiased,pruneFilters,
                                         [&] {reportHere(QStringLiteral("Prune low contribution: scoring splats"));return false;},&stats);
                    countPruning(result,stats,keep);found=pruneCache.emplace(key,std::move(keep)).first;
                }
                keepMask=found->second;
            }
            if (!handErased.erased.empty()) {
                size_t records=0;for (const auto &g:chunk.groups) if (g.type==1) records+=g.splats;
                auto erase=handErased.eraseKeep(int(plan.sourceIndex),records);
                if (!plyOrder.empty()) {const auto sourceKeep=erase;for (size_t i=0;i<plyOrder.size();++i) erase[i]=sourceKeep[plyOrder[i]];}
                if (keepMask.empty()) keepMask=erase;else for (size_t i=0;i<keepMask.size() && i<erase.size();++i) keepMask[i]&=erase[i];
            }
            if (!keepMask.empty()) pruned=&keepMask;
            std::optional<vgs::DecodedChunk> classification;
            if (s.despill && !CompiledModifiers(project).greens.isEmpty()) classification=chunk;
            if (s.despill) {
                MintDespillOptions processing;processing.strength=s.despillStrength;processing.greenGain=s.greenGain;
                processing.viewChromaScale=s.viewChromaScale;processing.recoverSkinColour=s.recoverSkin;processing.removeMagentaFringe=s.removeFringe;
                reportHere(QStringLiteral("Processing native color dictionaries"));
                QString despillError;
                if (!MintFile::despillLogical(&chunk,1/rate,processing,innerProgress,&despillError)) throw std::runtime_error(despillError.toStdString());
            }
            // What it counts goes to this chunk own result and is merged in chunk order
            // below, so the report does not depend on which worker finished first.
            ExportResult chunkResult;
            ExportVisibilityLookup orderedVisibility=cachedVisibility;
            if (!plyOrder.empty() && cachedVisibility) orderedVisibility=[&](int frame,const std::vector<uint8_t> &active,std::vector<uint8_t> &keep) {
                std::vector<uint8_t> original(active.size()),sourceKeep;
                for (size_t i=0;i<plyOrder.size();++i) original[plyOrder[i]]=active[i];
                if (!cachedVisibility(frame,original,sourceKeep) || sourceKeep.size()!=original.size()) return false;
                keep.resize(sourceKeep.size());for (size_t i=0;i<plyOrder.size();++i) keep[i]=sourceKeep[plyOrder[i]];return true;
            };
            bool geometryKept=false;
            auto edited=editNativeChunk(std::move(chunk),plan,project,writing ? nullptr : &chunkResult,innerProgress,classification ? &*classification : nullptr,moving ? &models : nullptr,
                                        int(sourceHeader.chunks[plan.sourceIndex].startTick)+plan.first,pruned,orderedVisibility,&geometryKept);
            if (!writing) {std::lock_guard<std::mutex> guard(stateMutex);chunkStatistics[index]=std::move(chunkResult);}
            edited=withNormals(index,std::move(edited),geometryKept);
            if (moving) edited.pages.push_back(motionPage(samples));
            return edited;
        }
        const double seconds=std::min(double(first+int(index))/rate,duration-1e-7);vgs::Frame frame;size_t sourceChunk=0;
        if (ply) {frame=ply->frame(seconds,true);sourceChunk=ply->chunkAt(seconds);}
        else if (mint) {MintFrame decoded;if (!mint->decode(seconds,&decoded,true,&error)) throw std::runtime_error(error.toStdString());frame=copyFrame(decoded);sourceChunk=size_t(decoded.chunkIndex);}
        else {frame=copyFrame(capture->setTime(seconds,true));sourceChunk=capture->chunkAt(seconds);}
        if (lightingNormals) lightingNormals->apply(frame,sourceChunk,innerProgress);
        std::vector<uint8_t> keepMask;const std::vector<uint8_t> *pruned=nullptr;
        const CompiledModifiers frameStack(timedRemoval ? inputProject.modifiersAtFrame(first+int(index)) : QVector<Modifier>{});
        const auto &prunes=timedRemoval ? frameStack.prunes : pruneFilters;const auto &erasing=timedRemoval ? frameStack : handErased;
        if (!prunes.isEmpty()) {
            const std::pair<size_t,QString> key{sourceChunk,pruneSignature(prunes)};
            auto found=pruneCache.find(key);
            if (found==pruneCache.end()) found=pruneCache.emplace(key,sourcePruning(sourceChunk,prunes)).first;
            keepMask=found->second;
        }
        if (!erasing.erased.empty()) {
            const auto erase=erasing.eraseKeep(int(sourceChunk),frame.count);
            if (keepMask.empty()) keepMask=erase;else for (size_t i=0;i<keepMask.size() && i<erase.size();++i) keepMask[i]&=erase[i];
        }
        if (!keepMask.empty()) pruned=&keepMask;
        std::vector<uint32_t> normalRecords;
        auto baked=[&] {
            if (!animated && !animatedCrops) return baker.bake(frame,innerProgress,pruned,lightingNormals ? &normalRecords : nullptr);
            Project pose=project;if (animated) pose.transform=inputProject.transformAtFrame(first+int(index));
            pose.modifiers=inputProject.modifiersAtFrame(first+int(index));return Baker(pose,degree,cachedVisibility,rate).bake(frame,innerProgress,pruned,lightingNormals ? &normalRecords : nullptr);}();
        if (!writing) {result.kept+=baked.count;result.removed+=std::count(frame.active.begin(),frame.active.end(),uint8_t(1))-baked.count;}
        if (lightingNormals) keptSourceNormals(baked,frame,normalRecords,inputProject,rate,CaptureSettings::NormalsFine);
        auto packed=packFrame(baked,degree);if (lightingNormals && !baked.normal.empty()) setFrameNormals(packed,baked);
        return withNormals(index,std::move(packed));
    };
    auto sink=[&](uint64_t offset,const uint8_t *data,size_t count) {
        if (!temporary.seek(qint64(offset)) || temporary.write(reinterpret_cast<const char *>(data),qint64(count))!=qint64(count)) throw std::runtime_error(temporary.errorString().toStdString());
    };
    // Canceled here, while chunks are prepared on the workers, they hear of it too (reportHere
    // sets `cancelled`): otherwise each would finish its chunk - minutes of Fine normals - before
    // the encoder could stop waiting for it.
    auto encodingProgress=[&](int done,int total) {writing=done>=int(header.chunks.size());currentPercent=total ? 85*done/total : 0;reportHere(QStringLiteral("Encoding capture"));return true;};
    // Lossy: each chunk the provider prepares is refitted as bones and tracks (FORMAT.md,
    // encoding 3). A sampled export's chunks hold one frame each, nothing to fit motion to.
    vgs::ChunkProvider encoded=provider;
    if (s.lossy && !mintOutput) {
        if (!native) throw std::runtime_error("A lossy .vgs is fitted to the source's own blocks, and this export is sampled frame by frame (see why in a lossless export's notes). Save it lossless.");
        header.encoding=3;header.maxChunkSplatRecords=header.maxSplatsPerFrame=0;
        vgs::LossyOptions fit;fit.threads=options.threadSafeProvider ? 2u : 0u;
        encoded=[&provider,degree,fit](size_t index) {return vgs::lossyChunk(provider(index),uint32_t(degree),fit);};
        result.notes << QStringLiteral("Saved lossy: bones and tracks fitted to every chunk.");
    }
    if (mintOutput) writeMintSequence(header,provider,sink,encodingProgress,mintAudio);
    else vgs::encodeSequence(header,encoded,sink,options,encodingProgress);
    for (const auto &entry : chunkStatistics) {
        result.kept+=entry.second.kept;result.removed+=entry.second.removed;result.notes << entry.second.notes;
    }
    if (ply && native) result.notes << plyChunks.check.note();
    if (normals) normalsNote(s,&result,normalsKept,normalsComputed);
    if (!result.kept) throw std::runtime_error("The selected range contains no Gaussian records after applying active modifiers.");
    if (!temporary.flush()) throw std::runtime_error(temporary.errorString().toStdString());
    if (mintOutput) {
        MintFile verified;if (!verified.openReadOnly(temporary.fileName(),&error)) throw std::runtime_error(error.toStdString());
        for (int i=0;i<totalFrames;++i) {report(progress,85+10*i/totalFrames,QStringLiteral("Verifying MINT frame %1 / %2").arg(i+1).arg(totalFrames));MintFrame frame;if (!verified.decode(i/rate,&frame,true,&error)) throw std::runtime_error(error.toStdString());}
        if (project.walkSpeed()>0) result.notes << QStringLiteral("MINT has no walking flag: the Walk modifier is not stored.");
        if (verified.audio()!=QByteArray(reinterpret_cast<const char *>(mintAudio.data()),qsizetype(mintAudio.size()))) throw std::runtime_error("MINT audio verification failed.");
        result.notes << QStringLiteral("This editor's MINT export omits capture metadata, thumbnail and playback hints. Degree 0 omits higher SH; degrees 1 and 2 use the degree-3 layout with zero padding.");
    } else {
        FileSource verifySource(temporary.fileName());auto verified=vgsdec::Capture::openStream(verifySource);verified.setCachePolicy({0,0,64ull*1024*1024});
        for (int i=0;i<totalFrames;++i) {report(progress,85+10*i/totalFrames,QStringLiteral("Verifying frame %1 / %2").arg(i+1).arg(totalFrames));verified.setTime(i/rate,true);}
    }
    if (mintOutput && mintAudio.empty()) {
        const QFileInfo file(destination);const auto companion=file.dir().filePath(file.completeBaseName()+QStringLiteral(".mp3"));
        if (QFileInfo::exists(companion)) throw std::runtime_error(QStringLiteral("This export has no audio, but %1 already exists and GraciaStudio would load it. Choose another output name or remove that companion MP3.").arg(companion).toStdString());
    }
    QSaveFile output(destination);output.setDirectWriteFallback(false);if (!output.open(QIODevice::WriteOnly)) throw std::runtime_error(output.errorString().toStdString());
    temporary.seek(0);while (!temporary.atEnd()) {
        report(progress,95,QStringLiteral("Saving verified capture"));auto bytes=temporary.read(4*1024*1024);
        if (bytes.isEmpty() || output.write(bytes)!=bytes.size()) throw std::runtime_error("Cannot save the exported capture.");
    }
    // Studio opens the companion MP3 by basename, independently of the embedded track.
    // Stage it before committing either output; never replace the capture's source audio.
    std::unique_ptr<QSaveFile> companion;
    if (mintOutput && !mintAudio.empty()) {
        const auto destinationInfo=QFileInfo(destination);
        const QString audioPath=destinationInfo.dir().filePath(destinationInfo.completeBaseName()+QStringLiteral(".mp3"));
        const auto sourceInfo=QFileInfo(project.asset);
        const QString sourceCompanion=sourceInfo.dir().filePath(sourceInfo.completeBaseName()+QStringLiteral(".mp3"));
        bool unchanged=false;
        if (QFileInfo::exists(audioPath)) {
            QFile existing(audioPath);if (!existing.open(QIODevice::ReadOnly)) throw std::runtime_error(existing.errorString().toStdString());
            const auto expected=QByteArray::fromRawData(reinterpret_cast<const char *>(mintAudio.data()),qsizetype(mintAudio.size()));
            unchanged=existing.size()==qint64(mintAudio.size());qsizetype compared=0;
            while (unchanged && compared<expected.size()) {const auto bytes=existing.read(std::min<qsizetype>(1024*1024,expected.size()-compared));unchanged=!bytes.isEmpty() && std::memcmp(bytes.constData(),expected.constData()+compared,size_t(bytes.size()))==0;compared+=bytes.size();}
            const auto samePath=[&](const QString &path) {return QFileInfo(audioPath).absoluteFilePath().compare(QFileInfo(path).absoluteFilePath(),Qt::CaseInsensitive)==0;};
            bool sourceTrack=samePath(sourceCompanion);for (const auto *m:audioModifiers) if (!m->audioFile.isEmpty() && samePath(m->audioFile)) sourceTrack=true;
            if (!unchanged && sourceTrack)
                throw std::runtime_error("The companion MP3 would overwrite the source soundtrack. Choose a different output name or folder.");
        }
        if (!unchanged) {
            companion=std::make_unique<QSaveFile>(audioPath);companion->setDirectWriteFallback(false);
            if (!companion->open(QIODevice::WriteOnly) || companion->write(reinterpret_cast<const char *>(mintAudio.data()),qint64(mintAudio.size()))!=qint64(mintAudio.size()))
                throw std::runtime_error(companion->errorString().toStdString());
        }
        result.notes << QStringLiteral("The companion MP3 is saved beside the MINT for GraciaStudio: %1.").arg(QFileInfo(audioPath).fileName());
    }
    report(progress,99,QStringLiteral("Finishing export"));if (!output.commit()) throw std::runtime_error(output.errorString().toStdString());
    if (companion && !companion->commit()) throw std::runtime_error(companion->errorString().toStdString());
    if (const auto note=pruningNote(result);!note.isEmpty()) result.notes << note;
    result.notes << (native ? QStringLiteral("Native temporal blocks are retained; unused Gaussian records and dictionary entries are removed.")
                          : QStringLiteral("Native-frame sampling; frames are held between samples. Attributes are requantized to the existing VGS dictionaries."));
    if (!native) result.notes << QStringLiteral("Nonuniform scale/shear and variable-rate sources currently use sampled export, which can produce larger files.");
    if (moving) result.notes << QStringLiteral("The capture moves as a whole: its motion is stored as samples beside the native blocks, so the file stays the size of a static export. Readers built before motion samples refuse it rather than play it in place; MINT cannot store it.");
    const Matrix a=linear(project.transform.matrix()),metric=a.transpose()*a;
    if (!metric.isApprox(Matrix::Identity()*metric.trace()/3,1e-5)) result.notes << QStringLiteral("SH under nonuniform scale or shear is projected to the selected SH degree.");
    if ((sourceAudioFormat || (capture && capture->hasAudio())) && !mutedAudio && !mintOutput && !audioFile && !mixing) result.notes << QStringLiteral("The source audio is kept whole; players start it where the exported range begins.");
    if (!thumbnailJpeg.isEmpty() && !mintOutput) result.notes << QStringLiteral("The thumbnail is the viewport as it was when the export started.");
    return result;
}

ExportEstimate estimateExportSize(const Project &project,const ExportProgress &progress,const QByteArray &thumbnailJpeg) {
    double rate=0,duration=0;QString error;
    if (QFileInfo(project.asset).suffix().compare("ply",Qt::CaseInsensitive)==0) {rate=project.captureSettings.plyFps;duration=(project.plySequence.empty() ? PlySequence(project.asset).frames() : project.plySequence.files.size())/rate;}
    else if (QFileInfo(project.asset).suffix().compare("mint",Qt::CaseInsensitive)==0) {MintFile mint;if (!mint.open(project.asset,&error)) throw std::runtime_error(error.toStdString());rate=mint.frameRate();duration=mint.duration();}
    else {FileSource source(project.asset);const auto capture=vgsdec::Capture::openStream(source);rate=capture.frameRate();duration=capture.duration();}
    if (!(rate>0) || !(duration>0)) throw std::runtime_error("Invalid capture timeline.");
    const int available=std::max(1,int(std::ceil(duration*rate-1e-6)));
    const int first=std::clamp(int(std::round(project.in*rate)),0,available-1),last=std::clamp(int(std::round(project.out*rate)),first,available-1),frames=last-first+1;
    ExportEstimate estimate;estimate.seconds=frames/rate;
    const int window=std::max(1,int(std::round(rate)));
    std::vector<int> starts;
    if (frames<=4*window) {starts={first};estimate.exact=true;}
    else for (int k=0;k<4;++k) starts.push_back(first+int(std::llround(double(frames-window)*k/3)));
    QTemporaryDir dir;if (!dir.isValid()) throw std::runtime_error("Cannot create a temporary folder for the estimate.");
    double chunkBytes=0,chunkSeconds=0,overhead=0;
    for (size_t k=0;k<starts.size();++k) {
        Project part=project;part.in=starts[k]/rate;part.out=(estimate.exact ? last : starts[k]+window-1)/rate;part.time=part.in;
        const QString path=dir.filePath(QStringLiteral("window-%1.vgs").arg(k));part.captureSettings.uncompressed=false;
        exportCaptureFile(part,path,[&](int percent,const QString &message) {
            return !progress || progress(int((k*100+percent)/starts.size()),QStringLiteral("Estimating: window %1 of %2 - %3").arg(k+1).arg(starts.size()).arg(message));},thumbnailJpeg);
        const auto capture=vgsdec::Capture::openFile(path.toStdString());double inChunks=0;
        for (size_t c=0;c<capture.chunkCount();++c) {
            const auto &chunk=capture.chunk(c);inChunks+=double(chunk.size);
            const double span=chunk.endSeconds-chunk.startSeconds;if (span>0) estimate.peakMbps=std::max(estimate.peakMbps,double(chunk.size)*8/span/1e6);
        }
        chunkBytes+=inChunks;chunkSeconds+=capture.duration();if (k==0) overhead=double(QFileInfo(path).size())-inChunks;
        ++estimate.windows;
    }
    const double perSecond=chunkSeconds>0 ? chunkBytes/chunkSeconds : 0;
    estimate.bytes=overhead+perSecond*estimate.seconds;estimate.averageMbps=perSecond*8/1e6;
    return estimate;
}

void writePly(const vgs::Frame &frame,const QString &destination) {
    QSaveFile file(destination);if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error(file.errorString().toStdString());
    const size_t n=size_t(frame.count),bands=size_t(frame.shCoefficients);
    QByteArray header="ply\nformat binary_little_endian 1.0\nelement vertex "+QByteArray::number(qulonglong(n))+"\n";
    for (const char *name:{"x","y","z","nx","ny","nz","f_dc_0","f_dc_1","f_dc_2"}) header+=QByteArray("property float ")+name+"\n";
    for (size_t i=0;i<bands*3;++i) header+="property float f_rest_"+QByteArray::number(qulonglong(i))+"\n";
    for (const char *name:{"opacity","scale_0","scale_1","scale_2","rot_0","rot_1","rot_2","rot_3"}) header+=QByteArray("property float ")+name+"\n";
    header+="end_header\n";
    if (file.write(header)!=header.size()) throw std::runtime_error(file.errorString().toStdString());
    std::vector<float> row;QByteArray block;
    for (size_t i=0;i<n;++i) {
        row.clear();
        for (int c=0;c<3;++c) row.push_back(frame.position[3*i+c]);
        // Outward normals when the export computed them, zero as 3DGS training writes otherwise.
        if (frame.normal.size()==n*3) row.insert(row.end(),{frame.normal[3*i],frame.normal[3*i+1],frame.normal[3*i+2]});
        else row.insert(row.end(),{0,0,0});
        for (int c=0;c<3;++c) row.push_back(float((frame.colorDc[3*i+c]-.5)/C0));
        // f_rest is channel-major: every band's red, then green, then blue.
        for (int c=0;c<3;++c) for (size_t k=0;k<bands;++k) row.push_back(frame.shRest[(i*bands+k)*3+c]);
        // The PLY stores what comes before activation: logit opacity, log scale; and wxyz.
        const float opacity=std::clamp(frame.opacity[i],1e-6f,1-1e-6f);row.push_back(std::log(opacity/(1-opacity)));
        for (int c=0;c<3;++c) row.push_back(std::log(std::max(1e-12f,frame.scale[3*i+c])));
        row.insert(row.end(),{frame.rotation[4*i+3],frame.rotation[4*i],frame.rotation[4*i+1],frame.rotation[4*i+2]});
        block.append(reinterpret_cast<const char *>(row.data()),qsizetype(row.size()*sizeof(float)));
        if (block.size()>(1<<22)) {if (file.write(block)!=block.size()) throw std::runtime_error(file.errorString().toStdString());block.clear();}
    }
    if (file.write(block)!=block.size() || !file.commit()) throw std::runtime_error(file.errorString().toStdString());
}

namespace {
// What a .ply export reads: the source opened once, a frame at a time, with what Prune low
// contribution and Eraser keep of its chunk - pruning scored once per chunk, not per frame.
class PlySource {
public:
    PlySource(const Project &project,const ExportProgress &progress) : project_(project),progress_(progress),prunes_(CompiledModifiers(project).prunes) {
        QString error;
        if (QFileInfo(project.asset).suffix().compare("ply",Qt::CaseInsensitive)==0) {
            auto spec=project.plySequence;if (!spec.empty()) spec.rowOffset=project.captureSettings.plyRowOffset;
            ply_=std::make_unique<PlySequence>(project.asset,spec,project.captureSettings.plyFps,[&](int done,int total,const QString &) {report(progress,0,QStringLiteral("Reading PLY sequence %1 / %2").arg(done).arg(total));});
            rate=ply_->fps();duration=ply_->frames()/rate;sourceDegree=ply_->degree();antialiased_=false;
        } else if (QFileInfo(project.asset).suffix().compare("mint",Qt::CaseInsensitive)==0) {
            mint_=std::make_unique<MintFile>();if (!mint_->openReadOnly(project.asset,&error)) throw std::runtime_error(error.toStdString());
            rate=mint_->frameRate();duration=mint_->duration();sourceDegree=mint_->shDegree();antialiased_=true;
        } else {
            source_=std::make_unique<FileSource>(project.asset);capture_=std::make_unique<vgsdec::Capture>(vgsdec::Capture::openStream(*source_));
            rate=capture_->frameRate();duration=capture_->duration();sourceDegree=capture_->shDegree();antialiased_=capture_->antialiased();
        }
        if (!(rate>0) || !(duration>0)) throw std::runtime_error("Invalid capture timeline.");
        sourceFiles_.insert(pathKey(project.asset));if (ply_) for (const auto &file:ply_->spec().files) sourceFiles_.insert(pathKey(file));
    }
    void protectDestination(const QString &path) const {if (sourceFiles_.count(pathKey(path))) throw std::runtime_error("Choose an output that does not overwrite a source PLY or capture.");}
    // The source's frame at `seconds` as it is, with the chunk it is in and where that starts and ends.
    vgs::Frame raw(double seconds,int *chunk,double *chunkStart,double *chunkEnd) {
        QString error;const double at=std::min(seconds,duration-1e-7);
        if (ply_) {const size_t index=ply_->chunkAt(at);const auto &c=ply_->chunks()[qsizetype(index)];*chunk=int(index);*chunkStart=c.first/rate;*chunkEnd=(c.first+c.frames)/rate;return ply_->frame(at,true);}
        if (mint_) {
            MintFrame decoded;if (!mint_->decode(at,&decoded,true,&error)) throw std::runtime_error(error.toStdString());
            const auto &c=mint_->chunks().at(decoded.chunkIndex);*chunk=decoded.chunkIndex;*chunkStart=c.start;*chunkEnd=c.start+c.duration;return copyFrame(decoded);
        }
        const size_t index=capture_->chunkAt(at);const auto &c=capture_->chunk(index);*chunk=int(index);*chunkStart=c.startSeconds;*chunkEnd=c.endSeconds;
        return copyFrame(capture_->setTime(at,true));
    }
    bool antialiased() const {return antialiased_;}
    // How the source .vgs's normals were made (its provenance's record); None for any other source.
    int sourceNormalsMode() const {
        if (!capture_ || !capture_->hasMetadataJson2()) return CaptureSettings::NormalsNone;
        const auto json=capture_->metadataJson2();
        return normalsMode(QJsonDocument::fromJson(QByteArray(json.data(),qsizetype(json.size()))).object()["normals"].toObject());
    }
    // The frame at `seconds`, and in `keep` what survives pruning and erasing (empty: all).
    vgs::Frame frame(double seconds,std::vector<uint8_t> *keep,ExportResult &result) {
        QString error;int chunk=0;double chunkStart=0,chunkEnd=0;
        const double at=std::min(seconds,duration-1e-7);
        auto frame=raw(at,&chunk,&chunkStart,&chunkEnd);
        if (project_.lighting() && project_.captureSettings.normals) {
            if (!lightingNormals_) lightingNormals_=std::make_unique<LightingNormals>(project_);
            lightingNormals_->apply(frame,size_t(chunk),progress_);
        }
        keep->clear();
        // With a Prune or Erase on part of the timeline, the frame's own stack decides.
        const CompiledModifiers stack(project_.hasTimedRemoval() ? project_.modifiersAtFrame(std::lround(at*rate)) : project_.modifiers);
        const auto &prunes=project_.hasTimedRemoval() ? stack.prunes : prunes_;
        if (!prunes.isEmpty()) {
            const std::pair<int,QString> key{chunk,pruneSignature(prunes)};
            auto found=pruned_.find(key);
            if (found==pruned_.end()) {
                std::vector<PruneStats> stats;
                auto scoring=[&] {report(progress_,10,QStringLiteral("Prune low contribution: scoring splats"));return false;};
                auto pruned=pruneChunk(chunkStart,chunkEnd,[&](double t) {
                    if (ply_) return ply_->frame(t,false);
                    if (mint_) {MintFrame f;if (!mint_->decode(t,&f,false,&error)) throw std::runtime_error(error.toStdString());return copyFrame(f);}
                    return copyFrame(capture_->setTime(t,false));},antialiased_,prunes,scoring,&stats);
                countPruning(result,stats,pruned);found=pruned_.emplace(key,std::move(pruned)).first;
            }
            *keep=found->second;
        }
        if (!stack.erased.empty()) {
            const auto erase=stack.eraseKeep(chunk,frame.count);
            if (keep->empty()) *keep=erase;else for (size_t i=0;i<keep->size() && i<erase.size();++i) (*keep)[i]&=erase[i];
        }
        return frame;
    }
    double rate=0,duration=0;int sourceDegree=3;
private:
    static QString pathKey(const QString &path) {const QFileInfo file(path);const auto real=file.canonicalFilePath();auto result=QDir::cleanPath(real.isEmpty() ? file.absoluteFilePath() : real);
#ifdef Q_OS_WIN
        result=result.toCaseFolded();
#endif
        return result;
    }
    std::set<QString> sourceFiles_;
    const Project &project_;ExportProgress progress_;QVector<PruneFilter> prunes_;
    std::unique_ptr<MintFile> mint_;std::unique_ptr<FileSource> source_;std::unique_ptr<vgsdec::Capture> capture_;std::unique_ptr<PlySequence> ply_;
    std::unique_ptr<LightingNormals> lightingNormals_;
    bool antialiased_=true;std::map<std::pair<int,QString>,std::vector<uint8_t>> pruned_;
};
}

ExportResult exportFramePly(const Project &projectAsGiven,double seconds,const QString &destination,const ExportProgress &progress) {
    const Project project=withModifierDespill(projectAsGiven);
    QString error;if (!project.captureSettings.validate(&error)) throw std::runtime_error(error.toStdString());
    report(progress,0,QStringLiteral("Decoding the frame"));
    PlySource source(project,progress);ExportResult result;std::vector<uint8_t> keep;
    source.protectDestination(destination);
    const int degree=project.captureSettings.shDegree<0 ? source.sourceDegree : project.captureSettings.shDegree;
    vgs::Frame frame,baked;double fraction=0;std::vector<uint32_t> kept;bool morphed=false;
    if (project.inMorph(seconds,source.rate,&fraction)) {
        morphed=true;
        const int first=int(std::lround(project.in*source.rate)),last=int(std::lround(project.out*source.rate));
        const ExportMorph morph(project,first,last,source.rate,degree,source.antialiased(),
            [&](double time,int *chunk,double *start,double *end) {return source.raw(time,chunk,start,end);},progress);
        frame=morph.frame(int(std::lround(fraction*(morph.frames+1))),seconds,progress);
        Project pose=project;pose.transform=project.transformAtFrame(last);pose.modifiers=project.modifiersBelowMorph(last);
        baked=Baker(pose,degree).bake(frame,progress);
    } else {
        frame=source.frame(seconds,&keep,result);
        baked=bakeExportFrame(frame,project,degree,progress,source.rate,keep.empty() ? nullptr : &keep,&kept);
    }
    if (!baked.count) throw std::runtime_error("No Gaussian records remain at this frame after applying active modifiers.");
    auto written=baked;
    if (project.captureSettings.normals) {
        const bool reused=!morphed && keptSourceNormals(written,frame,kept,project,source.rate,source.sourceNormalsMode());
        if (!reused) {report(progress,80,QStringLiteral("Computing normals"));bakeFrameNormals(written,project,progress,80);}
        normalsNote(project.captureSettings,&result,reused ? 1 : 0,0,QStringLiteral("frames"));
    }
    report(progress,90,QStringLiteral("Writing the .ply"));writePly(written,destination);
    result.frames=1;result.kept=baked.count;result.bytes=quint64(QFileInfo(destination).size());
    if (const auto note=pruningNote(result);!note.isEmpty()) result.notes << note;
    result.removed=quint64(std::count(frame.active.begin(),frame.active.end(),uint8_t(1)))-baked.count;
    return result;
}

QString plySequenceFile(const QString &destination,int frame,int digits) {
    const QFileInfo info(destination);
    return info.dir().filePath(QStringLiteral("%1%2.ply").arg(info.completeBaseName()).arg(frame,digits,10,QChar('0')));
}

ExportResult exportPlySequence(const Project &projectAsGiven,const QString &destination,const ExportProgress &progress) {
    const Project project=withModifierDespill(projectAsGiven);
    QString error;if (!project.captureSettings.validate(&error)) throw std::runtime_error(error.toStdString());
    report(progress,0,QStringLiteral("Opening source capture"));
    PlySource source(project,progress);
    const double rate=source.rate;
    if (source.duration*rate>1000000) throw std::runtime_error("Invalid or excessive export timeline.");
    // The range in the source's own frame numbers, which name the files: a range that starts
    // at frame 30 writes name0030.ply first.
    const int available=std::max(1,int(std::ceil(source.duration*rate-1e-6)));
    const int first=std::clamp(int(std::round(project.in*rate)),0,available-1),last=std::clamp(int(std::round(project.out*rate)),first,available-1);
    // A Loop morph's frames follow, numbered on from End; overlapping, they are the frames
    // before End, numbered as those, and End, which stands for Start, is not written.
    const int morphFrames=project.morphFrames(rate);const bool overlaps=project.morphOverlaps() && morphFrames;
    const int plainLast=overlaps ? last-morphFrames-1 : last,firstMorph=plainLast+1,lastWritten=plainLast+morphFrames;
    const int digits=std::max(4,int(QString::number(lastWritten).size()));
    for (int frame=first;frame<=lastWritten;++frame) source.protectDestination(plySequenceFile(destination,frame,digits));
    const int degree=project.captureSettings.shDegree<0 ? source.sourceDegree : project.captureSettings.shDegree;
    ExportResult result;std::vector<uint8_t> keep;std::vector<uint32_t> kept;int empty=0,normalsKept=0,normalsComputed=0;
    const int sourceNormals=source.sourceNormalsMode();
    for (int f=first;f<=plainLast;++f) {
        const int percent=int(100.0*(f-first)/std::max(1,lastWritten-first+1));
        report(progress,percent,QStringLiteral("Frame %1 of %2").arg(f-first+1).arg(lastWritten-first+1));
        const auto frame=source.frame(f/rate,&keep,result);
        // Each frame through its own pose and keyframed modifiers, as the capture export does;
        // the progress of baking it stays inside the frame's step.
        const auto baked=bakeExportFrame(frame,project,degree,[&](int,const QString &message) {return !progress || progress(percent,message);},rate,keep.empty() ? nullptr : &keep,&kept);
        if (!baked.count) ++empty;
        auto written=baked;
        if (project.captureSettings.normals) {
            if (keptSourceNormals(written,frame,kept,project,rate,sourceNormals)) ++normalsKept;
            else {bakeFrameNormals(written,project,progress,percent);++normalsComputed;}
        }
        const QString file=plySequenceFile(destination,f,digits);writePly(written,file);
        result.kept+=baked.count;result.removed+=quint64(std::count(frame.active.begin(),frame.active.end(),uint8_t(1)))-baked.count;
        result.bytes+=quint64(QFileInfo(file).size());++result.frames;
    }
    if (morphFrames) {
        const ExportMorph morph(project,first,last,rate,degree,source.antialiased(),
            [&](double seconds,int *chunk,double *start,double *end) {return source.raw(seconds,chunk,start,end);},progress);
        for (int k=1;k<=morphFrames;++k) {
            const int percent=int(100.0*(firstMorph+k-1-first)/std::max(1,lastWritten-first+1));
            report(progress,percent,QStringLiteral("Loop morph frame %1 of %2").arg(k).arg(morphFrames));
            auto written=bakeMorphFrame(morph,k,project,last,degree,progress,(plainLast+k)/rate);
            if (!written.count) ++empty;result.kept+=written.count;
            if (project.captureSettings.normals) {bakeFrameNormals(written,project,progress,percent);++normalsComputed;}
            const QString file=plySequenceFile(destination,plainLast+k,digits);writePly(written,file);
            result.bytes+=quint64(QFileInfo(file).size());++result.frames;
        }
        result.notes << morphNote(morph,project,last)+QStringLiteral(" Files %1 to %2.")
            .arg(QFileInfo(plySequenceFile(destination,firstMorph,digits)).fileName(),QFileInfo(plySequenceFile(destination,lastWritten,digits)).fileName());
    }
    report(progress,100,QStringLiteral("Finishing export"));
    if (project.captureSettings.normals) normalsNote(project.captureSettings,&result,normalsKept,normalsComputed,QStringLiteral("frames"));
    result.notes << QStringLiteral("%1 .ply files, %2 to %3, numbered by the source's frame.").arg(result.frames)
        .arg(QFileInfo(plySequenceFile(destination,first,digits)).fileName(),QFileInfo(plySequenceFile(destination,lastWritten,digits)).fileName());
    if (empty) result.notes << QStringLiteral("%1 frame(s) kept no Gaussian records and are empty .ply files.").arg(empty);
    if (const auto note=pruningNote(result);!note.isEmpty()) result.notes << note;
    result.notes << QStringLiteral("A .ply holds no audio, thumbnail, metadata or motion samples: an animated transform is baked into each frame.");
    return result;
}

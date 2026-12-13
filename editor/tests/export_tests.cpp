// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 VÃ­ctor M. Feliz. All rights reserved.
//
// Proprietary software owned by VÃ­ctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See ../LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "exportcapture.h"
#include "vgsframe.h"
#include "exporttask.h"
#include <QDir>
#include "vgssign.h"
#include "vgsdecoder/vgsdecoder.h"
#include "rangeslider.h"
#include "mintfile.h"
#include "mintskinrecovery.h"
#include "audiomix.h"
#include "mintwriter.h"
#include "nativeexport.h"
#include "captureworker.h"
#include "lightingnormals.h"
#include "lightpresets.h"
#include "splatselfshadow.h"
#include <Eigen/Geometry>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QFile>
#include <QtTest>
#include <cstring>
#include <random>
#include <QElapsedTimer>
#include <QImage>
#include <QQuaternion>
#include <QPainter>
#include <numeric>
#include <qfloat16.h>
#include <mutex>
#include <thread>

namespace {
void word32(uint8_t *p,uint32_t v) {for (int i=0;i<4;++i) p[i]=uint8_t(v>>(i*8));}
void word64(uint8_t *p,uint64_t v) {for (int i=0;i<8;++i) p[i]=uint8_t(v>>(i*8));}
uint64_t positionWord(float x,float y,float z,double maximum) {
    const auto q=[&](float v) {return uint64_t(std::llround(v/maximum*2097151));};return (q(x)<<43)|(q(y)<<22)|(q(z)<<1);
}
// `born`, when not 0: the one interval the second half of the splats lives in.
vgs::DecodedChunk temporalFixture(bool residual,size_t T=6,uint8_t born=0) {
    const size_t n=600,S=T+1;vgs::Frame f;f.count=n;f.shCoefficients=15;
    f.active.assign(n,1);f.opacity.assign(n,.7f);f.shRest.resize(n*45);
    for (size_t i=0;i<n;++i) {
        f.position.insert(f.position.end(),{i<300 ? 0.f : 3.f,1,0});f.rotation.insert(f.rotation.end(),{0,0,0,1});f.scale.insert(f.scale.end(),{.1f,.2f,.3f});f.colorDc.insert(f.colorDc.end(),{.8f,.9f,.3f});
        for (int k=0;k<45;++k) f.shRest[i*45+k]=float(k)*.001f;
    }
    auto chunk=packExportFrame(f,3);
    auto repeat=[&](vgs::Bytes &bytes,size_t stride) {
        const size_t rows=bytes.size()/(2*stride);vgs::Bytes result(rows*S*stride);
        for (size_t row=0;row<rows;++row) for (size_t sample=0;sample<S;++sample) std::memcpy(result.data()+(row*S+sample)*stride,bytes.data()+row*2*stride,stride);bytes=std::move(result);
    };
    for (auto &p:chunk.pages) switch (p.descriptor.attribute) {
    case vgs::PositionSamples:repeat(p.bytes,8);break;
    case vgs::RotationSamples:repeat(p.bytes,4);break;
    case vgs::Sh0Trajectories:repeat(p.bytes,6);break;
    case vgs::OpacityTrajectories:repeat(p.bytes,2);break;
    case vgs::ShTemporalBook: {
        const size_t stride=p.bytes.size()/2;vgs::Bytes expanded(S*stride);
        for (size_t sample=0;sample<S;++sample) std::memcpy(expanded.data()+sample*stride,p.bytes.data(),stride);p.bytes=std::move(expanded);break;
    }
    case vgs::Lifetimes:for (size_t row=0;row<n;++row) {p.bytes[2*row]=row<300 ? 0 : born;p.bytes[2*row+1]=uint8_t(row<300 || !born ? T : born+1u);}break;
    default:break;
    }
    for (auto &g:chunk.groups) g.intervals=T;
    auto add=[&](uint32_t attribute,uint32_t group,vgs::Bytes bytes) {vgs::DecodedPage page;page.descriptor.attribute=attribute;page.descriptor.group=group;page.bytes=std::move(bytes);chunk.pages.push_back(std::move(page));};
    if (residual) {
        vgs::Bytes bases(n*8);
        for (const auto &p:chunk.pages) if (p.descriptor.attribute==vgs::PositionSamples) for (size_t row=0;row<n;++row) std::memcpy(bases.data()+row*8,p.bytes.data()+row*S*8,8);
        chunk.pages.erase(std::remove_if(chunk.pages.begin(),chunk.pages.end(),[](const auto &p) {return p.descriptor.attribute==vgs::PositionSamples || p.descriptor.attribute==vgs::RotationSamples;}),chunk.pages.end());
        chunk.groups[1].flags=0;chunk.groups[0].counts[5]=2;chunk.groups[0].counts[4]=1;chunk.groups[0].trajectoryMin=0;chunk.groups[0].trajectoryMax=2;
        vgs::Bytes trajectory(2*S*8);word64(trajectory.data()+(S+2)*8,positionWord(2,0,0,2));
        add(vgs::PositionTrajectories,0,std::move(trajectory));add(vgs::PositionBase,1,std::move(bases));
        vgs::Bytes terms(n*4);for (size_t row=0;row<n;++row) word32(terms.data()+row*4,(0x3c00u<<16)|(row==0 ? 1u : 0u));add(vgs::PositionTerms,1,std::move(terms));
        vgs::Bytes boundary(16);for (int i=0;i<4;++i) word32(boundary.data()+i*4,uint32_t(n));add(vgs::PositionRanks,1,std::move(boundary));
        vgs::Bytes rotations(n*4);const uint32_t identity=(512u<<20)|(512u<<10)|(256u<<1);
        for (size_t i=0;i<n;++i) word32(rotations.data()+i*4,identity);add(vgs::RotationBase,1,std::move(rotations));add(vgs::RotationTerms,1,vgs::Bytes(n*2));
        vgs::Bytes rotationBoundary(20);for (int i=0;i<5;++i) word32(rotationBoundary.data()+i*4,uint32_t(n));add(vgs::RotationRanks,1,std::move(rotationBoundary));
        add(vgs::RotationInitial,0,{0,0x3c,0,0,0,0,0,0});add(vgs::RotationDeltas,0,vgs::Bytes(T*4));add(vgs::RotationDeltaLut,0,vgs::Bytes(1024));
    } else {
        for (auto &p:chunk.pages) if (p.descriptor.attribute==vgs::PositionSamples) word64(p.bytes.data()+2*8,positionWord(2,1,0,3));
    }
    // Shape the independently authored fixture as complete logical arrays.
    for (auto &p:chunk.pages) {
        auto &d=p.descriptor;d.firstRow=0;d.spec={};d.spec.rows=p.bytes.size();d.totalRows=d.spec.rows;
        if (d.attribute==vgs::ShStaticIndices || d.attribute==vgs::ShTemporalIndices) {d.spec.kind=3;d.spec.width=5;d.spec.fields={10,10,10,2};d.spec.rows=n;d.totalRows=n;}
    }
    return assembleNativeChunk(std::move(chunk));
}
vgs::Frame sample() {
    vgs::Frame f;f.count=3;f.position={0,1,0, 3,1,0, 0,1,0};
    f.rotation={0,0,0,1, 0,0,0,1, 0,0,0,1};f.scale={.1f,.2f,.3f,.1f,.2f,.3f,.1f,.2f,.3f};
    f.opacity={.7f,0,1};f.colorDc={.8f,.9f,.3f, .1f,.2f,.3f, .1f,.2f,.3f};f.active={1,1,0};
    f.shCoefficients=15;f.shRest.resize(135);
    for (size_t i=0;i<f.shRest.size();++i) f.shRest[i]=float(int(i%11)-5)*.02f;return f;
}
void sourceFile(const QString &path,int frames=3,bool allEmpty=false) {
    vgs::Header h;h.frameCount=h.durationTicks=frames;h.timeDenominator=25;h.chunks.resize(frames);
    for (int i=0;i<frames;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
    vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;
    options.metadata.title="Source title";options.playbackMode=vgs::PlaybackMode::PingPong;
    QFile file(path);if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error("Cannot create fixture.");
    vgs::encodeSequence(h,[&](size_t i) {auto f=sample();if (allEmpty || i==1) f.active={0,0,0};return packExportFrame(f,3);},
        [&](uint64_t offset,const uint8_t *bytes,size_t count) {if (!file.seek(qint64(offset)) || file.write(reinterpret_cast<const char *>(bytes),qint64(count))!=qint64(count)) throw std::runtime_error("Cannot write fixture.");},options);
}
// A ball of flat splats inside the SMNV1 rig, each tangent to it but with its shortest axis
// turned inwards for half of them, and that axis on x, y or z at random: what normals must
// sort out from the cameras alone.
const Eigen::Vector3f kBallCentre(0,1,0);
void ballFile(const QString &path,int count=60000,const Eigen::Vector3f &centre=kBallCentre) {
    vgs::Frame f;f.count=uint64_t(count);std::mt19937 random(7);std::normal_distribution<float> gauss;std::uniform_int_distribution<int> pick(0,5);
    for (int i=0;i<count;++i) {
        Eigen::Vector3f d(gauss(random),gauss(random),gauss(random));d.normalize();const Eigen::Vector3f p=centre+.4f*d;
        const int shortest=pick(random)%3;const bool inwards=pick(random)<3;
        // Rotation taking local axis `shortest` to +-d.
        const Eigen::Quaternionf q=Eigen::Quaternionf::FromTwoVectors(Eigen::Vector3f::Unit(shortest),inwards ? -d : d);
        f.position.insert(f.position.end(),{p.x(),p.y(),p.z()});f.rotation.insert(f.rotation.end(),{q.x(),q.y(),q.z(),q.w()});
        float s[3]={.03f,.035f,.04f};s[shortest]=.002f;f.scale.insert(f.scale.end(),{s[0],s[1],s[2]});
        f.opacity.push_back(.9f);f.colorDc.insert(f.colorDc.end(),{.6f,.5f,.4f});f.active.push_back(1);
    }
    f.shCoefficients=15;f.shRest.assign(size_t(count)*45,0.f);
    vgs::Header h;h.frameCount=h.durationTicks=2;h.timeDenominator=25;h.chunks.resize(2);
    for (int i=0;i<2;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
    vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;
    QFile file(path);if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error("Cannot create fixture.");
    vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,3);},
        [&](uint64_t offset,const uint8_t *bytes,size_t n) {if (!file.seek(qint64(offset)) || file.write(reinterpret_cast<const char *>(bytes),qint64(n))!=qint64(n)) throw std::runtime_error("Cannot write fixture.");},options);
}
Eigen::Matrix3d covariance(const float *q,const float *s) {
    Eigen::Quaterniond rotation(q[3],q[0],q[1],q[2]);rotation.normalize();auto r=rotation.toRotationMatrix();
    return r*Eigen::Vector3d(s[0]*s[0],s[1]*s[1],s[2]*s[2]).asDiagonal()*r.transpose();
}
Eigen::Matrix<double,16,1> basis(const Eigen::Vector3d &d) {
    double x=d.x(),y=d.y(),z=d.z();Eigen::Matrix<double,16,1> b;
    b << .28209479177387814,-.4886025119029199*y,.4886025119029199*z,-.4886025119029199*x,
        1.0925484305920792*x*y,-1.0925484305920792*y*z,.31539156525252005*(2*z*z-x*x-y*y),
        -1.0925484305920792*x*z,.5462742152960396*(x*x-y*y),
        -.5900435899266435*y*(3*x*x-y*y),2.890611442640554*x*y*z,
        -.4570457994644658*y*(4*z*z-x*x-y*y),.3731763325901154*z*(2*z*z-3*x*x-3*y*y),
        -.4570457994644658*x*(4*z*z-x*x-y*y),1.445305721320277*z*(x*x-y*y),
        -.5900435899266435*x*(x*x-3*y*y);return b;
}
// The encoder stores splats in spatial order, so an exported capture holds the frame's
// splats in another order: this puts them back in the order of `expected`, pairing each
// expected splat with the closest unused one by position, colour, opacity and life.
vgs::Frame matchedTo(const vgs::Frame &actual,const vgs::Frame &expected) {
    vgs::Frame out=actual;std::vector<bool> used(actual.count,false);
    const size_t sh=size_t(actual.shCoefficients)*3;
    auto move=[](auto &to,const auto &from,size_t width,size_t at,size_t row) {if (!from.empty()) std::copy_n(from.begin()+row*width,width,to.begin()+at*width);};
    for (size_t at=0;at<std::min(actual.count,expected.count);++at) {
        size_t best=0;double closest=1e300;
        for (size_t i=0;i<actual.count;++i) if (!used[i]) {
            double d=0;for (int c=0;c<3;++c) d+=std::abs(actual.position[i*3+c]-expected.position[at*3+c])+std::abs(actual.colorDc[i*3+c]-expected.colorDc[at*3+c]);
            if (!actual.opacity.empty() && !expected.opacity.empty()) d+=std::abs(actual.opacity[i]-expected.opacity[at]);
            if (!actual.active.empty() && !expected.active.empty()) d+=actual.active[i]!=expected.active[at];
            if (d<closest) {closest=d;best=i;}
        }
        used[best]=true;
        move(out.position,actual.position,3,at,best);move(out.rotation,actual.rotation,4,at,best);move(out.scale,actual.scale,3,at,best);
        move(out.opacity,actual.opacity,1,at,best);move(out.colorDc,actual.colorDc,3,at,best);move(out.active,actual.active,1,at,best);move(out.shRest,actual.shRest,sh,at,best);
    }
    return out;
}
double colour(const vgs::Frame &f,const Eigen::Vector3d &direction,int c) {
    auto b=basis(direction);double out=f.colorDc[c];for (int i=0;i<f.shCoefficients;++i) out+=b[i+1]*f.shRest[3*i+c];return out;
}
}
namespace {
    // Without ffmpeg: what the audio does then, with a fake track no ffmpeg could read anyway.
    struct NoFfmpeg {NoFfmpeg() {qputenv("VGS_FFMPEG","no-ffmpeg-here.exe");} ~NoFfmpeg() {qunsetenv("VGS_FFMPEG");}};
void writeTone(const QString &path,double seconds,double hertz) {
        const int rate=48000,count=int(seconds*rate);QByteArray pcm;pcm.reserve(count*2);
        for (int i=0;i<count;++i) {const qint16 v=qint16(8000*std::sin(2*3.14159265358979*hertz*i/rate));pcm.append(char(v&0xff));pcm.append(char((v>>8)&0xff));}
        auto u32=[](QByteArray &b,quint32 v) {for (int k=0;k<4;++k) b.append(char((v>>(8*k))&0xff));};auto u16=[](QByteArray &b,quint16 v) {b.append(char(v&0xff));b.append(char(v>>8));};
        QByteArray wav("RIFF");u32(wav,36+pcm.size());wav+="WAVEfmt ";u32(wav,16);u16(wav,1);u16(wav,1);u32(wav,rate);u32(wav,rate*2);u16(wav,2);u16(wav,16);wav+="data";u32(wav,pcm.size());wav+=pcm;
        QFile file(path);if (file.open(QIODevice::WriteOnly)) file.write(wav);
    }
    // An .m4a's length from its movie header.
double m4aSeconds(const QByteArray &bytes) {
        const qsizetype at=bytes.indexOf("mvhd");if (at<0) return -1;
        auto be32=[&](qsizetype i) {return (quint32(quint8(bytes[i]))<<24)|(quint32(quint8(bytes[i+1]))<<16)|(quint32(quint8(bytes[i+2]))<<8)|quint32(quint8(bytes[i+3]));};
        if (bytes[at+4]!=0) return -1;return double(be32(at+20))/be32(at+16);
    }
}

class ExportTests : public QObject {
    Q_OBJECT
private slots:
    void animatedOffsetsBakeReferenceTrimCovarianceAndSh() {
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);Project project;project.asset=source;project.in=.08;project.out=.16;project.transform.position={1,2,3};project.modifiers.clear();
        Modifier animation;animation.id=Project::newId();animation.name="Motion";animation.type=ModifierType::AnimateTransform;Transform end;end.position={2,0,0};end.rotation={0,90,0};end.scale={2,1,1};animation.animation.setKey(0,{});animation.animation.setKey(4,end);project.modifiers.append(animation);
        auto original=vgsdec::Capture::openFile(source.toStdString());
        const auto guardedOutput=dir.filePath("existing.vgs");QFile guardedFile(guardedOutput);QVERIFY(guardedFile.open(QIODevice::WriteOnly));guardedFile.write("existing");guardedFile.close();
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(project,guardedOutput),std::runtime_error);QVERIFY(guardedFile.open(QIODevice::ReadOnly));QCOMPARE(guardedFile.readAll(),QByteArray("existing"));guardedFile.close();
        // Non-uniform animated scale cannot be stored as motion, so the export above is
        // refused; the reference bake it would be compared with is still checked here.
        for (int frame=2;frame<5;++frame) {const auto input=copy(original.setTime(frame/25.,true));const auto expected=bakeExportFrame(input,project,3,{},25);QVERIFY(expected.count>0);}
        animation.animation.keys={animation.animation.keys.back()};project.modifiers[0]=animation;
        for (const auto &extension:{QString("vgs"),QString("uncompressed.vgs"),QString("mint")}) {
            project.captureSettings.uncompressed=extension.startsWith("uncompressed");const auto path=dir.filePath("animated."+extension);const auto result=exportCaptureFile(project,path);QCOMPARE(result.frames,3);
            std::unique_ptr<vgsdec::Capture> capture;MintFile mint;QString error;if (extension=="mint") QVERIFY(mint.open(path,&error));else capture=std::make_unique<vgsdec::Capture>(vgsdec::Capture::openFile(path.toStdString()));
            for (int sample=0;sample<3;++sample) {
                const auto input=copy(original.setTime((sample+2)/25.,true));const auto expected=bakeExportFrame(input,project,3,{},25);vgs::Frame actual;
                if (capture) actual=copy(capture->setTime((sample+.25)/25.,true));else {MintFrame frame;QVERIFY(mint.decode((sample+.25)/25.,&frame,true,&error));actual.count=frame.count;actual.position={frame.position.begin(),frame.position.end()};actual.rotation={frame.rotation.begin(),frame.rotation.end()};actual.scale={frame.scale.begin(),frame.scale.end()};actual.colorDc={frame.colorDc.begin(),frame.colorDc.end()};actual.shRest={frame.shRest.begin(),frame.shRest.end()};actual.shCoefficients=15;}
                QCOMPARE(actual.count,expected.count);actual=matchedTo(actual,expected);for (size_t row=0;row<actual.count;++row) {
                    for (int c=0;c<3;++c) QVERIFY(std::abs(actual.position[row*3+c]-expected.position[row*3+c])<1e-4f);
                    QVERIFY((covariance(actual.rotation.data()+row*4,actual.scale.data()+row*3)-covariance(expected.rotation.data()+row*4,expected.scale.data()+row*3)).norm()<.002);
                    for (int c=0;c<3;++c) QVERIFY(std::abs(actual.colorDc[row*3+c]-expected.colorDc[row*3+c])<.003);
                    for (int c=0;c<45;++c) QVERIFY(std::abs(actual.shRest[row*45+c]-expected.shRest[row*45+c])<.003);
                }
            }
        }
    }
    void realMintAtLowerShDegrees() {
        // Reading a MINT at a lower degree once handed over five SH index planes against
        // codebooks rebuilt for fewer, so exporting at degree 2 or 1 failed or read past them.
        const QString asset=qEnvironmentVariable("EDITOR_TEST_CAPTURE");if (asset.isEmpty()) QSKIP("Set EDITOR_TEST_CAPTURE to exercise a real MINT capture.");
        QTemporaryDir dir;std::map<int,QString> outputs;
        for (int degree:{3,2,1,0}) {
            Project project;project.asset=asset;project.in=0;project.out=.5;project.captureSettings.shDegree=degree;
            outputs[degree]=dir.filePath(QString("sh%1.vgs").arg(degree));exportCaptureFile(project,outputs[degree]);
            exportCaptureFile(project,dir.filePath(QString("sh%1.mint").arg(degree)));
        }
        auto full=vgsdec::Capture::openFile(outputs[3].toStdString());const auto reference=copy(full.setTime(.25,true));
        for (int degree:{2,1}) {
            auto lower=vgsdec::Capture::openFile(outputs[degree].toStdString());const auto frame=copy(lower.setTime(.25,true));
            const int kept=degree==2 ? 8 : 3;QCOMPARE(frame.shCoefficients,kept);QCOMPARE(frame.count,reference.count);
            for (size_t i=0;i<frame.count;++i) for (int k=0;k<kept*3;++k) QCOMPARE(frame.shRest[i*kept*3+k],reference.shRest[i*45+k]);
        }
    }
    void realMintShReductionIsBoundedAndSmaller() {
        // SH reduction drops bands per splat: kept coefficients are exact, and what a
        // splat loses stays within the tolerance (RMS over its coefficients, any instant).
        const QString asset=qEnvironmentVariable("EDITOR_TEST_CAPTURE");if (asset.isEmpty()) QSKIP("Set EDITOR_TEST_CAPTURE to exercise a real MINT capture.");
        QTemporaryDir dir;const auto full=dir.filePath("full.vgs"),reduced=dir.filePath("reduced.vgs");constexpr double tolerance=.06;
        Project project;project.asset=asset;project.in=0;project.out=.5;project.captureSettings.shDegree=2;exportCaptureFile(project,full);
        project.captureSettings.shPrune=tolerance;exportCaptureFile(project,reduced);
        qInfo("SH reduction %.2f: %lld -> %lld bytes",tolerance,QFileInfo(full).size(),QFileInfo(reduced).size());
        QVERIFY(QFileInfo(reduced).size()<QFileInfo(full).size());
        auto a=vgsdec::Capture::openFile(full.toStdString()),b=vgsdec::Capture::openFile(reduced.toStdString());QCOMPARE(b.shDegree(),2u);
        size_t changed=0;
        for (double t:{.05,.25,.45}) {
            const auto x=copy(a.setTime(t,true)),y=copy(b.setTime(t,true));QCOMPARE(y.count,x.count);QCOMPARE(y.shCoefficients,8);
            for (size_t i=0;i<x.count;++i) {
                double squares=0;for (int k=0;k<24;++k) squares+=std::pow(double(x.shRest[i*24+k])-y.shRest[i*24+k],2);
                QVERIFY2(std::sqrt(squares/24)<=tolerance+1e-3,qPrintable(QString("splat %1 at %2").arg(i).arg(t)));changed+=squares>0;
                for (int k=0;k<3;++k) QCOMPARE(y.position[i*3+k],x.position[i*3+k]);
            }
        }
        QVERIFY(changed>0);
    }
    void animatedMotionIsStoredAsSamples() {
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);
        Project project;project.asset=source;project.in=.08;project.out=.16;project.transform.position={1,2,3};project.transform.rotation={0,20,0};project.modifiers.clear();
        Modifier animation;animation.id=Project::newId();animation.name="Walk";animation.type=ModifierType::AnimateTransform;
        Transform end;end.position={2,0,1};end.rotation={10,90,30};end.scale={1.5f,1.5f,1.5f};animation.animation.setKey(0,{});animation.animation.setKey(4,end);project.modifiers.append(animation);
        QVERIFY(project.hasAnimatedMotion());
        auto original=vgsdec::Capture::openFile(source.toStdString());
        Project still=project;still.modifiers.clear();const auto staticPath=dir.filePath("static.vgs");exportCaptureFile(still,staticPath);
        auto compare=[&](vgsdec::Capture &capture,const Project &reference,double tolerance) {
            for (int sample=0;sample<3;++sample) {
                const auto input=copy(original.setTime((sample+2)/25.,true));const auto expected=bakeExportFrame(input,reference,3,{},25);
                const auto actual=matchedTo(copy(capture.setTime(sample/25.,true)),expected);QCOMPARE(actual.count,expected.count);
                for (size_t row=0;row<actual.count;++row) {
                    for (int c=0;c<3;++c) QVERIFY2(std::abs(actual.position[row*3+c]-expected.position[row*3+c])<tolerance,qPrintable(QString("sample %1 row %2").arg(sample).arg(row)));
                    QVERIFY((covariance(actual.rotation.data()+row*4,actual.scale.data()+row*3)-covariance(expected.rotation.data()+row*4,expected.scale.data()+row*3)).norm()<.002);
                    for (int c=0;c<3;++c) QVERIFY(std::abs(actual.colorDc[row*3+c]-expected.colorDc[row*3+c])<.003);
                    for (int c=0;c<45;++c) QVERIFY(std::abs(actual.shRest[row*45+c]-expected.shRest[row*45+c])<.003);
                }
                // The box a player culls with holds every splat that is alive.
                const auto &box=capture.chunk(capture.chunkAt(sample/25.)).bounds;
                for (size_t row=0;row<actual.count;++row) if (actual.active[row]) for (int c=0;c<3;++c)
                    QVERIFY(actual.position[row*3+c]>=box[c]-1e-5f && actual.position[row*3+c]<=box[c+3]+1e-5f);
            }
        };
        for (const auto &extension:{QString("vgs"),QString("uncompressed.vgs")}) {
            project.captureSettings.uncompressed=extension.startsWith("uncompressed");const auto path=dir.filePath("moving."+extension);const auto result=exportCaptureFile(project,path);QCOMPARE(result.frames,3);
            auto capture=vgsdec::Capture::openFile(path.toStdString());QVERIFY(capture.hasMotion());
            compare(capture,project,1e-4);
            // The first exported frame is what is baked, so the motion starts at the identity.
            capture.setTime(0,false);const auto start=capture.motionAt(0);
            QVERIFY(std::abs(start.translation[0])+std::abs(start.translation[1])+std::abs(start.translation[2])<1e-5);
            QVERIFY(std::abs(std::abs(start.rotation[3])-1)<1e-6 && std::abs(start.scale-1)<1e-6);
            // Positions alone are moved the same way setTime moves them.
            uint64_t count=0;const float *positions=capture.positionsAt(1/25.,&count);const auto frame=copy(capture.setTime(1/25.,false));
            QCOMPARE(count,frame.count);for (size_t i=0;i<count*3;++i) QCOMPARE(positions[i],frame.position[i]);
            if (extension=="vgs") QVERIFY(QFileInfo(path).size()<QFileInfo(staticPath).size()+4096);
        }
        // A moving .vgs edited again keeps its motion, composed with the new transform once.
        Project again;again.asset=dir.filePath("moving.vgs");again.in=0;again.out=2./25;again.modifiers.clear();again.transform.position={0,.5f,0};
        const auto twice=dir.filePath("twice.vgs");exportCaptureFile(again,twice);
        auto first=vgsdec::Capture::openFile(again.asset.toStdString()),second=vgsdec::Capture::openFile(twice.toStdString());QVERIFY(second.hasMotion());
        for (int sample=0;sample<3;++sample) {
            const auto a=copy(first.setTime(sample/25.,true)),b=matchedTo(copy(second.setTime(sample/25.,true)),a);QCOMPARE(b.count,a.count);
            for (size_t row=0;row<a.count;++row) for (int c=0;c<3;++c) QVERIFY(std::abs(b.position[row*3+c]-(a.position[row*3+c]+(c==1 ? .5f : 0.f)))<1e-4f);
        }
        // MINT has nowhere to put motion: refused, and the destination is left alone.
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(project,dir.filePath("moving.mint")),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(again,dir.filePath("again.mint")),std::runtime_error);
        QVERIFY(!QFileInfo::exists(dir.filePath("moving.mint")));
    }
    void pruneRemovesWhatAddsLeastAndNothingElse() {
        // Forty splats that make a picture and eight faint specks: 15% of 48 is seven, all specks.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");
        vgs::Frame f;f.count=0;f.shCoefficients=0;
        auto add=[&](float x,float y,float scale,float opacity) {f.position.insert(f.position.end(),{x,y,0});f.rotation.insert(f.rotation.end(),{0,0,0,1});
            f.scale.insert(f.scale.end(),{scale,scale,scale});f.colorDc.insert(f.colorDc.end(),{.5f,.5f,.5f});f.opacity.push_back(opacity);f.active.push_back(1);++f.count;};
        for (int i=0;i<40;++i) add((i%8)*.1f,1+(i/8)*.1f,.04f,.9f);
        for (int i=0;i<8;++i) add(.05f+i*.1f,1.05f,.0004f,.02f);
        {vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=3;h.timeDenominator=25;h.chunks.resize(3);for (int i=0;i<3;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
         vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
         QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));
         vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,0);},[&](uint64_t offset,const uint8_t *data,size_t count) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(data),qint64(count));},options);}
        Project project;project.asset=source;project.in=0;project.out=2./25;project.modifiers.clear();project.captureSettings.shDegree=0;
        Modifier prune;prune.id=Project::newId();prune.name="Prune";prune.type=ModifierType::PruneLowContribution;project.modifiers={prune};
        QStringList notes;
        auto exported=[&](const Project &p,const QString &name) {
            const auto path=dir.filePath(name);notes=exportCaptureFile(p,path).notes;auto capture=vgsdec::Capture::openFile(path.toStdString());
            const auto frame=copy(capture.setTime(1/25.,false));size_t live=0,specks=0;
            for (size_t i=0;i<frame.count;++i) if (frame.active[i]) {++live;specks+=frame.opacity[i]<.1f;}
            return qMakePair(live,specks);};
        QCOMPARE(exported(project,"pruned.vgs"),qMakePair(size_t(41),size_t(1)));
        // The summary gives the share that really went: seven of 48 in each of the three chunks.
        QVERIFY2(notes.contains("Prune low contribution removed 14.6% of the splats, as asked."),qPrintable(notes.join('\n')));
        // The protection wins over the share: with nothing protected below zero, nothing goes.
        project.modifiers[0].prune.protectAbove=0;QCOMPARE(exported(project,"protected.vgs"),qMakePair(size_t(48),size_t(8)));
        QVERIFY2(notes.contains("Prune low contribution removed 0.0% of the splats, not the 14.6% asked: Protect above kept the rest in 3 of 3 chunks."),qPrintable(notes.join('\n')));
        project.modifiers[0].prune.protectAbove=.25;project.modifiers[0].enabled=false;QCOMPARE(exported(project,"off.vgs"),qMakePair(size_t(48),size_t(8)));
        // The frame exported as a .ply is pruned the same way.
        project.modifiers[0].enabled=true;const auto ply=dir.filePath("frame.ply");const auto result=exportFramePly(project,1/25.,ply);QCOMPARE(result.kept,quint64(41));
        QVERIFY(result.notes.contains("Prune low contribution removed 14.6% of the splats, as asked."));
    }
    void plySequenceIsNumberedByTheSourceFrame() {
        // A range from frame 2 to 4 of a 5-frame source: name0002.ply to name0004.ply, each
        // the frame Export current frame as PLY writes, and nothing else beside them.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);
        Project project;project.asset=source;project.in=2./25;project.out=4./25;project.time=project.in;project.modifiers.clear();
        const auto destination=dir.filePath("take.ply");const auto result=exportCaptureFile(project,destination);
        QCOMPARE(result.frames,3);QVERIFY(!QFileInfo::exists(destination));QVERIFY(result.bytes>0);
        for (int f:{2,3,4}) QVERIFY2(QFileInfo::exists(dir.filePath(QString("take%1.ply").arg(f,4,10,QChar('0')))),qPrintable(QString::number(f)));
        QVERIFY(!QFileInfo::exists(dir.filePath("take0001.ply")) && !QFileInfo::exists(dir.filePath("take0005.ply")));
        QVERIFY2(result.notes.contains("3 .ply files, take0002.ply to take0004.ply, numbered by the source's frame."),qPrintable(result.notes.join('\n')));
        QFile one(dir.filePath("take0003.ply"));QVERIFY(one.open(QIODevice::ReadOnly));
        exportFramePly(project,3./25,dir.filePath("single.ply"));QFile single(dir.filePath("single.ply"));QVERIFY(single.open(QIODevice::ReadOnly));
        QCOMPARE(one.readAll(),single.readAll());
        QCOMPARE(plySequenceFile(destination,12345,5),dir.filePath("take12345.ply"));
        // A task may write one too.
        ExportTask task;task.project=project;task.output=destination;task.path=dir.filePath("take.ply.vgstask");QCOMPARE(checkExportTask(task),QString());
    }
    void soundtrackIsMixedAndCutToTheRange() {
        if (ffmpegPath().isEmpty()) QSKIP("No ffmpeg beside the tests (tools/ffmpeg.exe).");
        // Two modifiers - a song and a short looped jingle at a lower volume - mix into one AAC
        // track exactly as long as the range, which players start with it.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);
        writeTone(dir.filePath("song.wav"),3,440);writeTone(dir.filePath("jingle.wav"),.05,880);
        Project project;project.asset=source;project.in=1./25;project.out=4./25;project.time=project.in;project.modifiers.clear();
        Modifier song;song.id=Project::newId();song.name="Song";song.type=ModifierType::Audio;song.audioFile=dir.filePath("song.wav");song.audioOffset=-1;
        Modifier jingle=song;jingle.id=Project::newId();jingle.name="Jingle";jingle.audioFile=dir.filePath("jingle.wav");jingle.audioOffset=.5;jingle.audioVolume=.3;jingle.audioLoop=true;
        project.modifiers={song,jingle};
        const auto path=dir.filePath("mixed.vgs");const auto result=exportCaptureFile(project,path);
        QVERIFY2(result.notes.contains("The soundtrack mixes 2 tracks, cut to the exported range (0.16 s), as AAC."),qPrintable(result.notes.join('\n')));
        auto capture=vgsdec::Capture::openFile(path.toStdString());QVERIFY(capture.hasAudio());QCOMPARE(capture.audioFormat(),vgsdec::Capture::AudioFormat::Aac);
        QCOMPARE(capture.startSeconds(),0.);
        const auto track=capture.audio();const QByteArray m4a(reinterpret_cast<const char *>(track.data()),qsizetype(track.size()));
        QVERIFY(m4a.mid(4,4)=="ftyp");QVERIFY2(std::abs(m4aSeconds(m4a)-4./25)<.03,qPrintable(QString::number(m4aSeconds(m4a))));
        // The direct mix too: a track that comes in late is padded, and the length holds.
        const auto alone=mixAudioAac({{dir.filePath("jingle.wav"),-.5,1,false}},1.);QVERIFY(std::abs(m4aSeconds(alone)-1)<.03);
        // Disabled, a modifier is out of the mix; with none left the file has no track.
        project.modifiers[0].enabled=project.modifiers[1].enabled=false;exportCaptureFile(project,dir.filePath("silent.vgs"));
        QVERIFY(!vgsdec::Capture::openFile(dir.filePath("silent.vgs").toStdString()).hasAudio());
    }
    void exportKeepsAudioInSyncAndTakesTheThumbnail() {
        // A source with a track and a thumbnail: a range from frame 2 keeps the whole track,
        // starts 2 frames into it, and takes the thumbnail it is given.
        NoFfmpeg noFfmpeg;
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");
        {vgs::Header h;h.frameCount=h.durationTicks=5;h.timeDenominator=25;h.chunks.resize(5);for (int i=0;i<5;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
         vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;
         options.extras.push_back({vgs::AudioExtra,vgs::Mp3,vgs::Bytes{'I','D','3',4,0,0}});options.extras.push_back({vgs::ThumbnailExtra,vgs::Png,vgs::Bytes{0x89,'P','N','G'}});
         QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));
         vgs::encodeSequence(h,[&](size_t) {return packExportFrame(sample(),3);},[&](uint64_t offset,const uint8_t *data,size_t count) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(data),qint64(count));},options);}
        Project project;project.asset=source;project.in=2./25;project.out=4./25;project.time=project.in;project.modifiers.clear();
        const auto kept=dir.filePath("kept.vgs");const auto result=exportCaptureFile(project,kept);
        {auto capture=vgsdec::Capture::openFile(kept.toStdString());QVERIFY(capture.hasAudio());QCOMPARE(capture.audio(),(std::vector<uint8_t>{'I','D','3',4,0,0}));
         QVERIFY(std::abs(capture.startSeconds()-2./25)<1e-9);QVERIFY(capture.hasThumbnail());QCOMPARE(capture.thumbnail(),(std::vector<uint8_t>{0x89,'P','N','G'}));}
        QVERIFY(result.notes.contains("The source audio is kept whole; players start it where the exported range begins."));
        // The editor's view travels with it, for players without a camera of their own.
        {project.camera.target={0,1,0};project.camera.yaw=90;project.camera.pitch=0;project.camera.distance=3;const auto viewed=dir.filePath("viewed.vgs");exportCaptureFile(project,viewed);
         const auto json=QJsonDocument::fromJson(QByteArray::fromStdString(vgsdec::Capture::openFile(viewed.toStdString()).metadataJson2())).object()["view"].toObject();
         QCOMPARE(json["target"].toArray(),(QJsonArray{0,1,0}));QCOMPARE(json["verticalFov"].toInt(),45);
         const auto eye=json["position"].toArray();QVERIFY(std::abs(eye[0].toDouble()-3)<1e-5 && std::abs(eye[1].toDouble()-1)<1e-5 && std::abs(eye[2].toDouble())<1e-5);}
        const QByteArray jpeg("\xff\xd8\xff\xe0 viewport",14);const auto shot=dir.filePath("shot.vgs");exportCaptureFile(project,shot,{},jpeg);
        {auto capture=vgsdec::Capture::openFile(shot.toStdString());QVERIFY(capture.hasThumbnail());const auto thumb=capture.thumbnail();QCOMPARE(QByteArray(reinterpret_cast<const char *>(thumb.data()),qsizetype(thumb.size())),jpeg);}
        // A task carries the thumbnail it was made with.
        ExportTask task;task.project=project;task.output=dir.filePath("task.vgs");task.path=dir.filePath("task.vgs.vgstask");task.frames=3;task.thumbnail=jpeg;QString error;
        QVERIFY2(writeExportTask(task,&error),qPrintable(error));ExportTask read;QVERIFY2(readExportTask(task.path,&read,&error),qPrintable(error));QCOMPARE(read.thumbnail,jpeg);
    }
    void audioModifierBringsItsFileInSync() {
        NoFfmpeg noFfmpeg;
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);
        QFile song(dir.filePath("song.mp3"));QVERIFY(song.open(QIODevice::WriteOnly));song.write("ID3 song");song.close();
        Project project;project.asset=source;project.in=2./25;project.out=4./25;project.time=project.in;project.modifiers.clear();
        Modifier audio;audio.id=Project::newId();audio.name="Song";audio.type=ModifierType::Audio;audio.audioFile=song.fileName();audio.audioOffset=1./25;project.modifiers={audio};
        // The song starts one frame into the capture; the range starts at frame 2, one frame into the song.
        const auto path=dir.filePath("song.vgs");auto result=exportCaptureFile(project,path);
        {auto capture=vgsdec::Capture::openFile(path.toStdString());QVERIFY(capture.hasAudio());QCOMPARE(capture.audioFormat(),vgsdec::Capture::AudioFormat::Mp3);
         const auto track=capture.audio();QCOMPARE(QByteArray(reinterpret_cast<const char *>(track.data()),qsizetype(track.size())),QByteArray("ID3 song"));
         QVERIFY(std::abs(capture.startSeconds()-1./25)<1e-9);}
        QVERIFY(result.notes.contains("The audio is song.mp3, as delivered."));
        // A song that starts after the range does: it plays from the range's start, and says so.
        project.modifiers[0].audioOffset=5./25;result=exportCaptureFile(project,dir.filePath("late.vgs"));
        QVERIFY2(result.notes.contains("The audio starts 0.12 s after the exported range begins; players start it with the range."),qPrintable(result.notes.join('\n')));
        QCOMPARE(vgsdec::Capture::openFile(dir.filePath("late.vgs").toStdString()).startSeconds(),0.);
        // Without ffmpeg, MINT can keep an unchanged MP3 but cannot align a trimmed track.
        project.modifiers[0].audioOffset=0;
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(project,dir.filePath("trimmed.mint")),std::runtime_error);
        project.in=0;result=exportCaptureFile(project,dir.filePath("song.mint"));
        MintFile mint;QString error;QVERIFY2(mint.openReadOnly(dir.filePath("song.mint"),&error),qPrintable(error));QCOMPARE(mint.audio(),QByteArray("ID3 song"));
        QFile companion(dir.filePath("song.mp3"));QVERIFY(companion.open(QIODevice::ReadOnly));QCOMPARE(companion.readAll(),mint.audio());
        // A silent replacement cannot leave an old companion playing in Studio.
        const auto withTrack=project.modifiers;project.modifiers.clear();
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(project,dir.filePath("song.mint")),std::runtime_error);
        project.modifiers=withTrack;
        // Not a sound file the container knows.
        QFile other(dir.filePath("song.flac"));QVERIFY(other.open(QIODevice::WriteOnly));other.write("fLaC");other.close();project.modifiers[0].audioFile=other.fileName();
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(project,dir.filePath("flac.vgs")),std::runtime_error);
    }
    void mintAudioUsesPayloadOffsetsAndSurvivesConversion() {
        NoFfmpeg noFfmpeg;QTemporaryDir dir;const auto path=dir.filePath("audio.mint");
        const vgs::Bytes track={'I','D','3',4,0,0,0,0,0,0};
        vgs::Header h;h.frameCount=h.durationTicks=1;h.timeDenominator=25;h.chunks.resize(1);h.chunks[0].intervals=1;
        {QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));
         writeMintSequence(h,[&](size_t) {return packExportFrame(sample(),3);},[&](uint64_t off,const uint8_t *data,size_t size) {QVERIFY(file.seek(qint64(off)));QCOMPARE(file.write(reinterpret_cast<const char *>(data),qint64(size)),qint64(size));},{},track);}
        const QByteArray expected(reinterpret_cast<const char *>(track.data()),qsizetype(track.size()));
        QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();file.close();
        auto u64=[&](qsizetype off) {quint64 v=0;for (int j=0;j<8;++j) v|=quint64(quint8(bytes[off+j]))<<(j*8);return v;};
        QCOMPARE(u64(8),quint64(2));QCOMPARE(u64(48),quint64(2));QCOMPARE(u64(56),quint64(0));
        QCOMPARE(u64(72),quint64(track.size()));QCOMPARE(u64(16)+u64(64)+u64(72),quint64(bytes.size()));
        QCOMPARE(bytes.mid(qsizetype(u64(16)+u64(64)),qsizetype(u64(72))),expected);
        QString error;MintFile header;QVERIFY2(header.openHeader(path,&error),qPrintable(error));QVERIFY(header.hasAudio());QVERIFY(header.audio().isEmpty());
        MintFile mint;QVERIFY2(mint.openReadOnly(path,&error),qPrintable(error));QCOMPARE(mint.audio(),expected);
        MintFile owned;QVERIFY2(owned.open(path,&error),qPrintable(error));QCOMPARE(owned.audio(),expected);owned.close();QVERIFY(!owned.hasAudio());
        CaptureWorker worker;QSignalSpy opened(&worker,&CaptureWorker::opened);worker.open(path,1,false);QCOMPARE(opened.size(),1);
        const auto info=qvariant_cast<CaptureInfo>(opened[0][0]);QCOMPARE(info.audio,expected);QCOMPARE(info.audioSuffix,QString("mp3"));
        Project project;project.asset=path;project.in=project.out=0;project.modifiers.clear();
        const auto output=dir.filePath("converted.vgs");
        try {exportCaptureFile(project,output);} catch (const std::exception &e) {QFAIL(e.what());}
        auto converted=vgsdec::Capture::openFile(output.toStdString());
        QVERIFY(converted.hasAudio());QCOMPARE(converted.audioFormat(),vgsdec::Capture::AudioFormat::Mp3);QCOMPARE(converted.audio(),track);
        // Direct SDK import retains the embedded track too, without the editor's reader.
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;
        const auto encoded=vgs::encodeMint(reinterpret_cast<const uint8_t *>(bytes.constData()),size_t(bytes.size()),options);
        const auto sdkPath=dir.filePath("sdk.vgs");QFile sdk(sdkPath);QVERIFY(sdk.open(QIODevice::WriteOnly));sdk.write(reinterpret_cast<const char *>(encoded.data()),qint64(encoded.size()));sdk.close();
        QCOMPARE(vgsdec::Capture::openFile(sdkPath.toStdString()).audio(),track);
        // Muting the embedded layer must not fall back to the source track, even
        // without ffmpeg, in either container.
        Modifier muted;muted.id=Project::newId();muted.type=ModifierType::Audio;muted.enabled=false;project.modifiers={muted};
        for (const auto &asset:{path,output}) for (const auto &suffix:{QString("vgs"),QString("mint")}) {
            project.asset=asset;const auto silent=dir.filePath(QFileInfo(asset).baseName()+"-muted."+suffix);exportCaptureFile(project,silent);
            if (suffix=="vgs") QVERIFY(!vgsdec::Capture::openFile(silent.toStdString()).hasAudio());
            else {MintFile silentMint;QVERIFY(silentMint.openReadOnly(silent,&error));QVERIFY(!silentMint.hasAudio());}
        }
        // Invalid payload-relative offsets and sizes must fail even in a metadata-only open.
        for (int field:{64,72}) {
            auto invalid=bytes;for (int j=0;j<8;++j) invalid[field+j]=char(0xff);
            const auto bad=dir.filePath(QString("bad%1.mint").arg(field));QFile broken(bad);QVERIFY(broken.open(QIODevice::WriteOnly));broken.write(invalid);broken.close();
            MintFile rejected;QVERIFY(!rejected.openReadOnly(bad,&error));QVERIFY(!rejected.openHeader(bad,&error));
        }
    }
    void mintSoundtrackIsMixedAsMp3() {
        if (ffmpegPath().isEmpty()) QSKIP("No ffmpeg beside the tests (tools/ffmpeg.exe).");
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);writeTone(dir.filePath("tone.wav"),1,440);
        Project project;project.asset=source;project.in=1./25;project.out=4./25;project.modifiers.clear();
        Modifier song;song.id=Project::newId();song.type=ModifierType::Audio;song.audioFile=dir.filePath("tone.wav");song.audioOffset=.08;song.audioVolume=.4;
        Modifier loop=song;loop.id=Project::newId();loop.audioLoop=true;loop.audioOffset=-.04;project.modifiers={song,loop};
        const auto path=dir.filePath("mixed.mint");const auto result=exportCaptureFile(project,path);
        QVERIFY2(result.notes.contains("The soundtrack mixes 2 tracks, cut to the exported range (0.16 s), as MP3."),qPrintable(result.notes.join('\n')));
        QString error;MintFile mint;QVERIFY2(mint.openReadOnly(path,&error),qPrintable(error));QVERIFY(mint.hasAudio());
        const auto track=mint.audio();QVERIFY(track.size()>4);QCOMPARE(quint8(track[0]),quint8(0xff));QVERIFY((quint8(track[1])&0xe0)==0xe0);
        // A subsequent conversion takes the MINT's own track through the existing AAC mixer.
        project.asset=path;project.in=0;project.out=3./25;project.modifiers.clear();const auto converted=dir.filePath("mixed.vgs");
        try {exportCaptureFile(project,converted);} catch (const std::exception &e) {QFAIL(e.what());}
        auto capture=vgsdec::Capture::openFile(converted.toStdString());QVERIFY(capture.hasAudio());QCOMPARE(capture.audioFormat(),vgsdec::Capture::AudioFormat::Aac);
        const auto audio=capture.audio();QVERIFY(std::abs(m4aSeconds(QByteArray(reinterpret_cast<const char *>(audio.data()),qsizetype(audio.size())))-.16)<.03);
        Modifier muted;muted.id=Project::newId();muted.type=ModifierType::Audio;muted.enabled=false;project.modifiers={muted};
        for (const auto &asset:{path,converted}) for (const auto &suffix:{QString("vgs"),QString("mint")}) {
            project.asset=asset;const auto silent=dir.filePath(QFileInfo(asset).fileName()+"-muted."+suffix);exportCaptureFile(project,silent);
            if (suffix=="vgs") QVERIFY(!vgsdec::Capture::openFile(silent.toStdString()).hasAudio());
            else {MintFile silentMint;QVERIFY(silentMint.openReadOnly(silent,&error));QVERIFY(!silentMint.hasAudio());}
        }
    }
    void mintAudioGraciaReference() {
        const auto path=qEnvironmentVariable("MINT_AUDIO_REFERENCE");if (path.isEmpty()) QSKIP("Set MINT_AUDIO_REFERENCE to a Gracia MINT with embedded MP3.");
        NoFfmpeg noFfmpeg;QString error;MintFile source;QVERIFY2(source.openReadOnly(path,&error),qPrintable(error));QVERIFY(source.hasAudio());
        const auto expected=source.audio();QVERIFY(!expected.isEmpty());
        CaptureWorker worker;QSignalSpy opened(&worker,&CaptureWorker::opened);worker.open(path,1,false);QCOMPARE(opened.size(),1);QCOMPARE(qvariant_cast<CaptureInfo>(opened[0][0]).audio,expected);
        QTemporaryDir dir;const auto requested=qEnvironmentVariable("MINT_AUDIO_ROUNDTRIP");const auto output=requested.isEmpty() ? dir.filePath("roundtrip.mint") : requested;
        Project project;project.asset=path;project.in=0;project.out=(source.frameCount()-1)/source.frameRate();project.modifiers.clear();
        try {exportCaptureFile(project,output);} catch (const std::exception &e) {QFAIL(e.what());}
        MintFile roundtrip;QVERIFY2(roundtrip.openReadOnly(output,&error),qPrintable(error));QCOMPARE(roundtrip.audio(),expected);QCOMPARE(roundtrip.frameCount(),source.frameCount());
        QFile companion(QFileInfo(output).dir().filePath(QFileInfo(output).completeBaseName()+".mp3"));QVERIFY(companion.open(QIODevice::ReadOnly));QCOMPARE(companion.readAll(),expected);
    }
    void mintOmitsHigherShAtDegreeZero() {
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source);QString error;
        Project project;project.asset=source;project.out=.08;project.modifiers.clear();project.captureSettings.shDegree=0;
        const auto path=dir.filePath("base.mint");exportCaptureFile(project,path);
        MintFile mint;QVERIFY2(mint.openReadOnly(path,&error),qPrintable(error));QCOMPARE(mint.shDegree(),0);
        for (const auto &c:mint.chunks()) {
            QCOMPARE(c.sharedBlock()->shStaticEntries,quint64(0));QCOMPARE(c.sharedBlock()->shTemporalEntries,quint64(0));
            QVERIFY(c.sharedBlock()->array("sh_static_codebooks").isEmpty());QVERIFY(c.sharedBlock()->array("sh_temporal_codebooks").isEmpty());
            for (const auto *g:c.splatGroups()) {QVERIFY(g->array("sh_static_indices").isEmpty());QVERIFY(g->array("sh_temporal_indices").isEmpty());}
        }
        MintFrame frame;std::vector<float> sh{1};QVERIFY2(mint.decode(.01,&frame,true,&error,&sh),qPrintable(error));QVERIFY(sh.empty());QVERIFY(frame.shRest.isEmpty());
        CaptureWorker worker;QSignalSpy opened(&worker,&CaptureWorker::opened);worker.open(path,1,true);QCOMPARE(opened.size(),1);QCOMPARE(qvariant_cast<CaptureInfo>(opened[0][0]).shDegree,0);QCOMPARE(qvariant_cast<FramePtr>(opened[0][1])->coefficients,0);
        // Automatic degree preserves a MINT with no higher SH, including SDK import.
        project.asset=path;project.captureSettings.shDegree=-1;const auto converted=dir.filePath("base.vgs");exportCaptureFile(project,converted);QCOMPARE(vgsdec::Capture::openFile(converted.toStdString()).shDegree(),0u);
        const auto again=dir.filePath("again.mint");exportCaptureFile(project,again);MintFile output;QVERIFY(output.openReadOnly(again,&error));QCOMPARE(output.shDegree(),0);
        vgs::MintLogicalSource logical(reinterpret_cast<const uint8_t *>(mint.bytes().constData()),size_t(mint.bytes().size()));QCOMPARE(logical.header().shDegree,0u);
    }
    void mintWithoutShGraciaReference() {
        const auto path=qEnvironmentVariable("MINT_NO_SH_REFERENCE");if (path.isEmpty()) QSKIP("Set MINT_NO_SH_REFERENCE to a MINT without higher SH.");
        NoFfmpeg noFfmpeg;MintFile source;QString error;QVERIFY2(source.openReadOnly(path,&error),qPrintable(error));QCOMPARE(source.shDegree(),0);
        MintFrame frame;QVERIFY2(source.decode(.5,&frame,true,&error),qPrintable(error));QVERIFY(frame.shRest.isEmpty());
        QTemporaryDir dir;const auto requested=qEnvironmentVariable("MINT_NO_SH_ROUNDTRIP");const auto output=requested.isEmpty() ? dir.filePath("no-sh.mint") : requested;
        Project project;project.asset=path;project.out=(source.frameCount()-1)/source.frameRate();project.modifiers.clear();
        try {exportCaptureFile(project,output);} catch (const std::exception &e) {QFAIL(e.what());}
        MintFile roundtrip;QVERIFY2(roundtrip.openReadOnly(output,&error),qPrintable(error));QCOMPARE(roundtrip.shDegree(),0);QCOMPARE(roundtrip.audio(),source.audio());QCOMPARE(roundtrip.frameCount(),source.frameCount());
    }
    // Diagnostic: two exports of one project, so their splats correspond row for row (only
    // the encodings differ). Reports orientation error in degrees and the view-dependent
    // colour change in 8-bit levels over fixed random directions, on every MINT_COMPARE_STEP-th frame.
    void mintExportComparison() {
        const auto a=qEnvironmentVariable("MINT_COMPARE_A"),b=qEnvironmentVariable("MINT_COMPARE_B");
        if (a.isEmpty() || b.isEmpty()) QSKIP("Set MINT_COMPARE_A and MINT_COMPARE_B to two exports of the same project.");
        MintFile x,y;QString error;QVERIFY2(x.openReadOnly(a,&error),qPrintable(error));QVERIFY2(y.openReadOnly(b,&error),qPrintable(error));QCOMPARE(x.frameCount(),y.frameCount());
        const int step=std::max(1,qEnvironmentVariableIntValue("MINT_COMPARE_STEP"));
        std::mt19937 random(7);std::normal_distribution<float> normal;std::vector<std::array<float,15>> bases;
        for (int i=0;i<8;++i) {
            float d[3]={normal(random),normal(random),normal(random)};const float l=std::sqrt(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]),px=d[0]/l,py=d[1]/l,pz=d[2]/l,xx=px*px,yy=py*py,zz=pz*pz;
            bases.push_back({-.48860251f*py,.48860251f*pz,-.48860251f*px,1.09254843f*px*py,-1.09254843f*py*pz,.31539157f*(2*zz-xx-yy),-1.09254843f*px*pz,.54627422f*(xx-yy),
                -.59004359f*py*(3*xx-yy),2.89061144f*px*py*pz,-.45704580f*py*(4*zz-xx-yy),.37317633f*pz*(2*zz-3*xx-3*yy),-.45704580f*px*(4*zz-xx-yy),1.44530572f*pz*(xx-yy),-.59004359f*px*(xx-3*yy)});
        }
        // Histograms: 0.01 degree and 0.01 level bins, up to 180 degrees and 255 levels.
        std::vector<uint64_t> angles(18001),colours(25501);double angleSum=0,colourSquares=0,positionMax=0,dcMax=0;uint64_t splats=0,samples=0;
        auto percentile=[](const std::vector<uint64_t> &h,double p) {uint64_t total=std::accumulate(h.begin(),h.end(),uint64_t(0)),seen=0;for (size_t i=0;i<h.size();++i) if ((seen+=h[i])>=p*total) return i*.01;return (h.size()-1)*.01;};
        MintFrame fa,fb;
        for (int frame=0;frame<x.frameCount();frame+=step) {
            QVERIFY2(x.decode(x.frameTime(frame),&fa,true,&error),qPrintable(error));QVERIFY2(y.decode(y.frameTime(frame),&fb,true,&error),qPrintable(error));
            QCOMPARE(fa.count,fb.count);QCOMPARE(fa.shRest.size(),fb.shRest.size());const bool sh=!fa.shRest.isEmpty();
            for (quint64 i=0;i<fa.count;++i) if (fa.active[i]) {
                ++splats;double dot=0;for (int c=0;c<4;++c) dot+=double(fa.rotation[i*4+c])*fb.rotation[i*4+c];
                const double angle=2*std::acos(std::min(1.,std::abs(dot)))*57.29577951308232;angleSum+=angle;++angles[std::min<size_t>(18000,size_t(angle*100))];
                for (int c=0;c<3;++c) {positionMax=std::max(positionMax,double(std::abs(fa.position[i*3+c]-fb.position[i*3+c])));dcMax=std::max(dcMax,double(std::abs(fa.colorDc[i*3+c]-fb.colorDc[i*3+c])));}
                if (sh) for (const auto &basis:bases) for (int c=0;c<3;++c) {
                    double delta=0;for (int k=0;k<15;++k) delta+=basis[k]*(fa.shRest[(i*15+k)*3+c]-fb.shRest[(i*15+k)*3+c]);
                    const double levels=std::abs(delta)*255;colourSquares+=levels*levels;++samples;++colours[std::min<size_t>(25500,size_t(levels*100))];
                }
            }
        }
        qInfo("%llu active splat-frames. Orientation: mean %.3f, p50 %.2f, p99 %.2f, max %.2f degrees.",splats,splats ? angleSum/splats : 0.,percentile(angles,.5),percentile(angles,.99),percentile(angles,1));
        qInfo("View-dependent colour (8-bit levels): RMS %.3f, p50 %.2f, p99 %.2f, p99.9 %.2f, max %.2f.",samples ? std::sqrt(colourSquares/samples) : 0.,percentile(colours,.5),percentile(colours,.99),percentile(colours,.999),percentile(colours,1));
        qInfo("Unchanged attributes: position max %.3g, DC max %.3g.",positionMax,dcMax);
    }
    void exportReusesOnlyMatchingPreviewVisibility() {
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");ballFile(source,2000);
        Project project;project.asset=source;project.in=0;project.out=1./25;project.modifiers.clear();
        Modifier purge;purge.id=Project::newId();purge.type=ModifierType::PurgeIsolated;purge.isolation={4,300};project.modifiers={purge};
        CaptureWorker worker;worker.open(source,1,true);QSignalSpy finished(&worker,&CaptureWorker::cacheFinished);worker.precalculate(project,1,701);QCOMPARE(finished.size(),1);QVERIFY(finished[0][3].toString().isEmpty());
        QVERIFY(CaptureWorker::exportVisibilityLookup(project));const auto before=worker.exportVisibilityHits();
        const auto cached=dir.filePath("cached.vgs");exportCaptureFile(project,cached);QVERIFY(worker.exportVisibilityHits()>before);
        Project changed=project;changed.modifiers[0].isolation.neighbour=6;QVERIFY(!CaptureWorker::exportVisibilityLookup(changed));
        changed=project;changed.transform.position={.1f,0,0};QVERIFY(!CaptureWorker::exportVisibilityLookup(changed));
        worker.setCachingEnabled(false);QVERIFY(!CaptureWorker::exportVisibilityLookup(project));
        const auto cold=dir.filePath("cold.vgs");exportCaptureFile(project,cold);auto a=vgsdec::Capture::openFile(cached.toStdString()),b=vgsdec::Capture::openFile(cold.toStdString());
        for (double t:{.01,.05}) {const auto x=copy(a.setTime(t,true)),y=copy(b.setTime(t,true));QCOMPARE(x.position,y.position);QCOMPARE(x.rotation,y.rotation);QCOMPARE(x.opacity,y.opacity);QCOMPARE(x.shRest,y.shRest);}
    }
    void realCaptureExportCacheTiming() {
        const auto source=qEnvironmentVariable("VGS_EXPORT_PERF_CAPTURE");if (source.isEmpty()) QSKIP("Set VGS_EXPORT_PERF_CAPTURE to time export against a baked preview.");
        NoFfmpeg noFfmpeg;QTemporaryDir dir;MintFile mint;QString error;QVERIFY2(mint.openReadOnly(source,&error),qPrintable(error));
        Project project;project.asset=source;project.in=0;project.out=std::min(1.,(mint.frameCount()-1)/mint.frameRate());project.modifiers.clear();
        Modifier purge;purge.id=Project::newId();purge.type=ModifierType::PurgeIsolated;purge.isolation={4,300};project.modifiers={purge};
        QElapsedTimer timer;timer.start();const auto cold=dir.filePath("cold.vgs");exportCaptureFile(project,cold);const double coldMs=timer.nsecsElapsed()/1e6;
        CaptureWorker worker;worker.open(source,1,true);QSignalSpy finished(&worker,&CaptureWorker::cacheFinished);timer.restart();worker.precalculate(project,1,801);const double bakeMs=timer.nsecsElapsed()/1e6;
        QCOMPARE(finished.size(),1);QVERIFY2(finished[0][3].toString().isEmpty(),qPrintable(finished[0][3].toString()));
        timer.restart();const auto warm=dir.filePath("warm.vgs");exportCaptureFile(project,warm);const double warmMs=timer.nsecsElapsed()/1e6;
        QVERIFY(worker.exportVisibilityHits()>0);qInfo("EXPORT_CACHE cold_ms=%.1f bake_ms=%.1f warm_ms=%.1f hits=%zu visibility_bytes=%zu",coldMs,bakeMs,warmMs,worker.exportVisibilityHits(),worker.visibilityBytes());
        auto a=vgsdec::Capture::openFile(cold.toStdString()),b=vgsdec::Capture::openFile(warm.toStdString());
        for (double t:{.01,.5,.99}) {const auto x=copy(a.setTime(t,true)),y=copy(b.setTime(t,true));QCOMPARE(x.position,y.position);QCOMPARE(x.colorDc,y.colorDc);QCOMPARE(x.opacity,y.opacity);QCOMPARE(x.shRest,y.shRest);}
    }
    void estimateMatchesTheExport() {
        // A short range is exported whole: the estimate is the file. A long one is sampled.
        QTemporaryDir dir;const auto shortSource=dir.filePath("short_source.vgs");sourceFile(shortSource,5);
        Project project;project.asset=shortSource;project.in=0;project.out=4./25;project.modifiers.clear();
        const auto estimate=estimateExportSize(project);QVERIFY(estimate.exact);QCOMPARE(estimate.windows,1);
        const auto real=dir.filePath("short.vgs");exportCaptureFile(project,real);
        QVERIFY2(std::abs(estimate.bytes-double(QFileInfo(real).size()))<64,qPrintable(QString("%1 vs %2").arg(estimate.bytes).arg(QFileInfo(real).size())));
        QVERIFY(std::abs(estimate.seconds-5./25)<1e-9);QVERIFY(estimate.averageMbps>0 && estimate.peakMbps>=estimate.averageMbps*0.99);
        const auto longSource=dir.filePath("long_source.vgs");sourceFile(longSource,250);project.asset=longSource;project.out=249./25;
        const auto sampled=estimateExportSize(project);QVERIFY(!sampled.exact);QCOMPARE(sampled.windows,4);
        const auto full=dir.filePath("long.vgs");exportCaptureFile(project,full);const double size=double(QFileInfo(full).size());
        QVERIFY2(std::abs(sampled.bytes-size)<0.15*size,qPrintable(QString("%1 vs %2").arg(sampled.bytes).arg(size)));
    }
    void loopMorphFramesFollowTheRangeAndCloseTheLoop() {
        // Four frames of a body with an arm that turns 10 degrees about Y each frame, and a
        // floater above it in every frame. A Loop morph after End carries it back to Start.
        QTemporaryDir dir;const auto source=dir.filePath("arm.vgs");
        auto armFrame=[](int f) {
            vgs::Frame frame;std::mt19937 random(11+f);std::uniform_real_distribution<float> unit(0,1);
            QMatrix4x4 turn;turn.rotate(10.f*f,0,1,0);
            auto add=[&](QVector3D p) {frame.position.insert(frame.position.end(),{p.x(),p.y(),p.z()});frame.rotation.insert(frame.rotation.end(),{0,0,0,1});
                frame.scale.insert(frame.scale.end(),{.01f,.01f,.01f});frame.opacity.push_back(.9f);frame.colorDc.insert(frame.colorDc.end(),{.5f,.4f,.3f});frame.active.push_back(1);};
            for (int i=0;i<3000;++i) {const float a=unit(random)*6.2831853f;add({.1f*std::cos(a),1.6f*unit(random),.1f*std::sin(a)});}
            for (int i=0;i<2000;++i) {const float a=unit(random)*6.2831853f;add(turn.map(QVector3D(.1f+.8f*unit(random),1.3f+.04f*std::cos(a),.04f*std::sin(a))));}
            for (int i=0;i<50;++i) add({unit(random)*.05f,3+unit(random)*.05f,0}); // the floater
            frame.count=frame.opacity.size();frame.shCoefficients=15;frame.shRest.assign(frame.count*45,0.f);return frame;
        };
        {
            vgs::Header h;h.frameCount=h.durationTicks=4;h.timeDenominator=25;h.chunks.resize(4);
            for (int i=0;i<4;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
            vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;
            QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));
            vgs::encodeSequence(h,[&](size_t i) {return packExportFrame(armFrame(int(i)),3);},
                [&](uint64_t offset,const uint8_t *bytes,size_t n) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(bytes),qint64(n));},options);
        }
        Project project;project.asset=source;project.in=0;project.out=3./25;project.modifiers.clear();
        Modifier floater;floater.id=Project::newId();floater.name="Floater";floater.crop.enabled=true;floater.crop.remove=true;floater.crop.radius=.3f;floater.crop.height=.4f;floater.crop.transform.position={0,2.8f,0};
        Modifier morph;morph.id=Project::newId();morph.name="Loop morph";morph.type=ModifierType::LoopMorph;morph.morphSeconds=.2;
        // The arm's root, middle and tip on End (frame 3, 30 degrees) and on Start (frame 0).
        QMatrix4x4 end;end.rotate(30,0,1,0);int number=1;
        for (QVector3D p:{QVector3D(.1f,1.3f,.04f),QVector3D(.5f,1.3f,.04f),QVector3D(.9f,1.3f,.04f),QVector3D(0,1.6f,.1f)}) {
            MorphMarker k;k.number=number++;k.hasEnd=k.hasStart=true;k.end=p.x()<.05f ? p : end.map(p);k.start=p;k.endFrame=3;k.startFrame=0;morph.morphMarkers.append(k);}
        project.modifiers={floater,morph};
        QCOMPARE(project.morphFrames(25),5);QCOMPARE(project.morphPairs(25).size(),4);
        QVERIFY(project.inMorph(4./25,25) && project.inMorph(8./25,25) && !project.inMorph(3./25,25) && !project.inMorph(9./25,25));
        const auto path=dir.filePath("looped.vgs");const auto result=exportCaptureFile(project,path);
        QCOMPARE(result.frames,4);
        auto capture=vgsdec::Capture::openFile(path.toStdString());QCOMPARE(capture.frameCount(),uint64_t(9));
        // The arm's direction about Y in the world, from the opacity-weighted mean of its outer half.
        auto armAngle=[](const vgs::Frame &f) {
            double x=0,z=0;for (size_t i=0;i<f.count;++i) {
                if (!f.active[i]) continue;const double px=f.position[3*i],py=f.position[3*i+1],pz=f.position[3*i+2];
                if (std::hypot(px,pz)<.45 || std::abs(py-1.3)>.15) continue;x+=f.opacity[i]*px;z+=f.opacity[i]*pz;}
            return qRadiansToDegrees(std::atan2(-z,x));
        };
        auto floaterGone=[](const vgs::Frame &f) {
            for (size_t i=0;i<f.count;++i) if (f.active[i] && f.opacity[i]>.01f && QVector3D(f.position[3*i],f.position[3*i+1]-3,f.position[3*i+2]).length()<.5f) return false;
            return true;
        };
        // Frame k of the five is k/6 of the way: the arm from End's 30 degrees down to Start's 0,
        // and the Remove crop above the morph took the floater from the frames it morphs.
        for (int k=1;k<=5;++k) {
            const auto f=copy(capture.setTime((3+k)/25.,false));const double angle=armAngle(f),expected=30*(1-k/6.);
            QVERIFY2(std::abs(angle-expected)<3,qPrintable(QString("frame %1: %2 degrees, not %3").arg(3+k).arg(angle).arg(expected)));QVERIFY(floaterGone(f));
        }
        QVERIFY(std::abs(armAngle(copy(capture.setTime(0,false))))<1);QVERIFY(std::abs(armAngle(copy(capture.setTime(3/25.,false)))-30)<1);
        // A single-frame PLY must contain this same morph, including crops above it.
        Project plyProject=project;Modifier colour;colour.type=ModifierType::Colour;colour.colourDespill=Modifier::DespillOnExport;colour.colourRecoverSkin=false;plyProject.modifiers.prepend(colour);
        const auto single=dir.filePath("morph-frame.ply");exportFramePly(plyProject,6/25.,single);
        const auto singlePrefix=dir.filePath("morph-sequence.ply");exportPlySequence(plyProject,singlePrefix);
        QFile singleFile(single),sequenceFile(dir.filePath("morph-sequence0006.ply"));
        QVERIFY(singleFile.open(QIODevice::ReadOnly));QVERIFY(sequenceFile.open(QIODevice::ReadOnly));QCOMPARE(singleFile.readAll(),sequenceFile.readAll());
        // The preview shows the same frames: halfway, the arm at 15 degrees, its splats in no
        // source chunk, and the floater gone.
        {
            CaptureWorker worker;QSignalSpy decoded(&worker,&CaptureWorker::decoded);worker.open(source,1,true);worker.decode(6/25.,1,true,project);QCOMPARE(decoded.size(),1);
            const auto preview=qvariant_cast<FramePtr>(decoded[0][0]);QCOMPARE(preview->chunkIndex,RenderFrame::MorphChunk);
            vgs::Frame shown;shown.count=preview->records.size();
            for (const auto &r:preview->records) {shown.position.insert(shown.position.end(),r.position,r.position+3);shown.opacity.push_back(r.color[3]);shown.active.push_back(1);}
            QVERIFY2(std::abs(armAngle(shown)-15)<3,qPrintable(QString::number(armAngle(shown))));QVERIFY(floaterGone(shown));
            Project cachedProject=project;cachedProject.previewPlaying=true;
            Modifier purge;purge.type=ModifierType::PurgeIsolated;purge.id=Project::newId();purge.isolation={4,1200};cachedProject.modifiers.append(purge);
            worker.decode(6/25.,1,true,cachedProject);const size_t evaluations=worker.isolationEvaluations();QVERIFY(evaluations>0);
            const auto computed=qvariant_cast<FramePtr>(decoded.back()[0]);
            worker.decode(6/25.,1,true,cachedProject);QCOMPARE(worker.isolationEvaluations(),evaluations);
            const auto cached=qvariant_cast<FramePtr>(decoded.back()[0]);QVERIFY(cached->visibilityFromCache && cached->morphShapeFromCache);
            QCOMPARE(cached->points.size(),computed->points.size());
            for (size_t i=0;i<cached->points.size();++i) QCOMPARE(cached->points[i].modifierVisibility,computed->points[i].modifierVisibility);
            // Moving End re-fits it; frames up to End stay the capture's own.
            worker.decode(3/25.,1,true,project);QVERIFY(qvariant_cast<FramePtr>(decoded.back()[0])->chunkIndex!=RenderFrame::MorphChunk);
        }
        // Moving as a whole, the morph's frames carry motion samples as End is placed (turned
        // 45 degrees), and they still end where Start is in the world: the arm sweeps from 75
        // degrees to 0.
        Modifier spin;spin.id=Project::newId();spin.name="Spin";spin.type=ModifierType::AnimateTransform;Transform a,b;b.rotation={0,45,0};spin.animation.setKey(0,a);spin.animation.setKey(3,b);
        project.modifiers.append(spin);QVERIFY(project.hasAnimatedMotion());
        const auto moving=dir.filePath("moving.vgs");exportCaptureFile(project,moving);
        auto movingCapture=vgsdec::Capture::openFile(moving.toStdString());QVERIFY(movingCapture.hasMotion());QCOMPARE(movingCapture.frameCount(),uint64_t(9));
        QVERIFY(std::abs(armAngle(copy(movingCapture.setTime(3/25.,false)))-75)<1);
        for (int k=1;k<=5;++k) {
            const double angle=armAngle(copy(movingCapture.setTime((3+k)/25.,false))),expected=75*(1-k/6.);
            QVERIFY2(std::abs(angle-expected)<4,qPrintable(QString("moving frame %1: %2 degrees, not %3").arg(3+k).arg(angle).arg(expected)));
        }
        // MINT carries the morph's frames too: 4 of the range and 5 after End; and a .ply
        // sequence numbers them on from End, 0004 to 0008.
        project.modifiers={floater,morph};exportCaptureFile(project,dir.filePath("looped.mint"));
        {MintFile looped;QString error;QVERIFY2(looped.open(dir.filePath("looped.mint"),&error),qPrintable(error));QCOMPARE(int(std::lround(looped.duration()*looped.frameRate())),9);}
        exportCaptureFile(project,dir.filePath("looped.ply"));
        for (int f=0;f<=8;++f) QVERIFY2(QFileInfo::exists(dir.filePath(QString("looped%1.ply").arg(f,4,10,QChar('0')))),qPrintable(QString::number(f)));
        QVERIFY(!QFileInfo::exists(dir.filePath("looped0009.ply")));
    }
    void loopMorphOverlapCarriesThePlayingCaptureIntoStart() {
        // A body and an arm swinging about Y, wider each cycle: twelve frames make a cycle, so End
        // (frame 15) is on Start's pose (frame 3) but 6 degrees further. Every frame is a chunk of
        // its own, so following the frames back always crosses a chunk change.
        QTemporaryDir dir;const auto source=dir.filePath("swing.vgs");
        auto swing=[](int f) {return (4+.5*f)*std::sin(2*M_PI*f/12);};
        {
            constexpr int frames=18;vgs::Header h;h.frameCount=h.durationTicks=frames;h.timeDenominator=25;h.chunks.resize(frames);
            for (int i=0;i<frames;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
            vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;
            QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));
            vgs::encodeSequence(h,[&](size_t i) {
                vgs::Frame frame;std::mt19937 random(31+int(i));std::uniform_real_distribution<float> unit(0,1);QMatrix4x4 turn;turn.rotate(float(swing(int(i))),0,1,0);
                auto add=[&](QVector3D p) {frame.position.insert(frame.position.end(),{p.x(),p.y(),p.z()});frame.rotation.insert(frame.rotation.end(),{0,0,0,1});
                    frame.scale.insert(frame.scale.end(),{.01f,.01f,.01f});frame.opacity.push_back(.9f);frame.colorDc.insert(frame.colorDc.end(),{.5f,.4f,.3f});frame.active.push_back(1);};
                for (int k=0;k<3000;++k) {const float a=unit(random)*6.2831853f;add({.1f*std::cos(a),1.6f*unit(random),.1f*std::sin(a)});}
                for (int k=0;k<2000;++k) {const float a=unit(random)*6.2831853f;add(turn.map(QVector3D(.1f+.8f*unit(random),1.3f+.04f*std::cos(a),.04f*std::sin(a))));}
                frame.count=frame.opacity.size();frame.shCoefficients=15;frame.shRest.assign(frame.count*45,0.f);return packExportFrame(frame,3);},
                [&](uint64_t offset,const uint8_t *bytes,size_t n) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(bytes),qint64(n));},options);
        }
        // Three frames overlapped, with the arm's root, middle and tip and the head as markers.
        Project project;project.asset=source;project.in=3./25;project.out=15./25;project.modifiers.clear();
        Modifier morph;morph.id=Project::newId();morph.name="Loop morph";morph.type=ModifierType::LoopMorph;morph.morphSeconds=-3./25;
        QMatrix4x4 end,start;end.rotate(float(swing(15)),0,1,0);start.rotate(float(swing(3)),0,1,0);int number=1;
        for (QVector3D p:{QVector3D(.1f,1.3f,.04f),QVector3D(.5f,1.3f,.04f),QVector3D(.9f,1.3f,.04f),QVector3D(0,1.6f,.1f)}) {
            MorphMarker k;k.number=number++;k.hasEnd=k.hasStart=true;k.end=p.x()<.05f ? p : end.map(p);k.start=p.x()<.05f ? p : start.map(p);k.endFrame=15;k.startFrame=3;morph.morphMarkers.append(k);}
        project.modifiers={morph};
        QCOMPARE(project.morphFrames(25),3);QCOMPARE(project.morphTail(25),0);QVERIFY(project.inMorph(12./25,25) && project.inMorph(14./25,25) && !project.inMorph(11./25,25) && !project.inMorph(15./25,25));
        auto armAngle=[](const vgs::Frame &f) {
            double x=0,z=0;for (size_t i=0;i<f.count;++i) {
                if (!f.active[i]) continue;const double px=f.position[3*i],py=f.position[3*i+1],pz=f.position[3*i+2];
                if (std::hypot(px,pz)<.45 || std::abs(py-1.3)>.15) continue;x+=f.opacity[i]*px;z+=f.opacity[i]*pz;}
            return qRadiansToDegrees(std::atan2(-z,x));
        };
        // Frames 3 to 11 as they are, then 12 to 14 the morph's, k/4 of the way: the arm swings
        // on as captured and takes k/4 of the 6 degrees off - or, leading in, the motion also
        // passes into that of frames 0 to 2, as far before Start. End is not written.
        for (const bool leadIn:{false,true}) {
            project.modifiers[0].morphLeadIn=leadIn;QCOMPARE(project.morphLeadsIn(25),leadIn);
            const auto path=dir.filePath(leadIn ? "lead.vgs" : "overlap.vgs");const auto result=exportCaptureFile(project,path);
            QCOMPARE(result.frames,9);QVERIFY2(result.notes.join('\n').contains(leadIn ? "It blends into the frames before Start." : "carry the capture into Start"),qPrintable(result.notes.join('\n')));
            auto capture=vgsdec::Capture::openFile(path.toStdString());QCOMPARE(capture.frameCount(),uint64_t(12));
            for (int i=0;i<12;++i) {
                const int f=3+i;double expected=swing(f);
                if (f>=12) {const double s=(f-11)/4.;const int back=15-f;expected=leadIn ? (1-s)*swing(f)+s*swing(3-back) : swing(f)+s*(swing(3)-swing(15));}
                const double angle=armAngle(copy(capture.setTime(i/25.,false)));
                QVERIFY2(std::abs(angle-expected)<1.5,qPrintable(QString("%1frame %2: %3 degrees, not %4").arg(leadIn ? "lead-in " : "").arg(f).arg(angle).arg(expected)));
            }
        }
        project.modifiers[0].morphLeadIn=false;
        // The preview shows the same frame, its markers carried with it; End is the capture's own.
        {
            CaptureWorker worker;QSignalSpy decoded(&worker,&CaptureWorker::decoded);worker.open(source,1,true);worker.decode(13/25.,1,true,project);QCOMPARE(decoded.size(),1);
            const auto preview=qvariant_cast<FramePtr>(decoded[0][0]);QCOMPARE(preview->chunkIndex,RenderFrame::MorphChunk);QCOMPARE(preview->morphMarkers.size(),size_t(4));
            vgs::Frame shown;shown.count=preview->records.size();
            for (const auto &r:preview->records) {shown.position.insert(shown.position.end(),r.position,r.position+3);shown.opacity.push_back(r.color[3]);shown.active.push_back(1);}
            const double expected=swing(13)+.5*(swing(3)-swing(15));
            QVERIFY2(std::abs(armAngle(shown)-expected)<1.5,qPrintable(QString("%1 vs %2").arg(armAngle(shown)).arg(expected)));
            Project cachedProject=project;cachedProject.previewPlaying=true;
            Modifier purge;purge.type=ModifierType::PurgeIsolated;purge.id=Project::newId();purge.isolation={4,1200};cachedProject.modifiers.prepend(purge);
            worker.decode(13/25.,1,true,cachedProject);const size_t evaluations=worker.isolationEvaluations();QVERIFY(evaluations>0);
            worker.decode(13/25.,1,true,cachedProject);QCOMPARE(worker.isolationEvaluations(),evaluations);
            QVERIFY(qvariant_cast<FramePtr>(decoded.back()[0])->morphShapeFromCache);
            // The tip's marker rides on the arm: at the tip's angle by now.
            for (const auto &[n,p]:preview->morphMarkers) if (n==3) {const double tip=qRadiansToDegrees(std::atan2(-p.z(),p.x()));QVERIFY2(std::abs(tip-expected)<2,qPrintable(QString::number(tip)));}
            worker.decode(15/25.,1,true,project);QVERIFY(qvariant_cast<FramePtr>(decoded.back()[0])->chunkIndex!=RenderFrame::MorphChunk);
        }
        // A .ply sequence numbers them as the frames they take the place of: 0003 to 0014.
        exportCaptureFile(project,dir.filePath("overlap.ply"));
        for (int f=3;f<=14;++f) QVERIFY2(QFileInfo::exists(dir.filePath(QString("overlap%1.ply").arg(f,4,10,QChar('0')))),qPrintable(QString::number(f)));
        QVERIFY(!QFileInfo::exists(dir.filePath("overlap0015.ply")));
        for (bool leadIn:{false,true}) {
            project.modifiers[0].morphLeadIn=leadIn;
            const auto single=dir.filePath("overlap-single.ply");exportFramePly(project,13/25.,single);
            exportPlySequence(project,dir.filePath("compare.ply"));
            QFile singleFile(single),sequenceFile(dir.filePath("compare0013.ply"));
            QVERIFY(singleFile.open(QIODevice::ReadOnly));QVERIFY(sequenceFile.open(QIODevice::ReadOnly));QCOMPARE(singleFile.readAll(),sequenceFile.readAll());
        }
    }
    void mintPlaybackReaderIsReadOnlyAndChecksRankTables() {
        QTemporaryDir dir;const auto source=dir.filePath("clip.vgs");sourceFile(source,3);
        Project project;project.asset=source;project.out=2./25;project.modifiers.clear();const auto path=dir.filePath("clip.mint");exportCaptureFile(project,path);
        // The playback reader maps the file: it decodes, and refuses to be edited in place.
        MintFile reader;QString error;QVERIFY2(reader.openReadOnly(path,&error),qPrintable(error));
        MintFrame frame;QVERIFY2(reader.decode(0,&frame,true,&error),qPrintable(error));QVERIFY(frame.count>0);
        QVERIFY(!reader.despill(MintDespillOptions{},{},&error));QVERIFY2(error.contains("read-only"),qPrintable(error));
        // A rank boundary beyond its group's splats would index past the term array: refused.
        // The editor's own MINT samples every frame and has no rank tables, so this half needs a
        // Gracia capture (EDITOR_MINT_CAPTURE), copied here before it is broken.
        const QString gracia=qEnvironmentVariable("EDITOR_MINT_CAPTURE");const QString original=gracia.isEmpty() ? path : gracia;
        MintFile layout;QVERIFY2(layout.open(original,&error),qPrintable(error));quint64 at=0;
        for (const auto &chunk:layout.chunks()) for (const auto *group:chunk.splatGroups()) if (!at) {
            if (!group->positionPerSample) at=group->array("position_rank_boundaries").absolute;
            else if (!group->rotationPerSample) at=group->array("rotation_rank_boundaries").absolute;
        }
        if (!at) QSKIP("This MINT holds no rank tables to corrupt: set EDITOR_MINT_CAPTURE to a Gracia .mint.");
        layout.close();QFile broken(dir.filePath("broken.mint"));QVERIFY(QFile::copy(original,broken.fileName()));QVERIFY(broken.open(QIODevice::ReadWrite));
        QVERIFY(broken.seek(qint64(at)));const char huge[4]={'\xff','\xff','\xff','\x7f'};broken.write(huge,4);broken.close();
        MintFile corrupt;QVERIFY2(corrupt.openReadOnly(broken.fileName(),&error),qPrintable(error));
        bool refused=false;for (int f=0;f<3 && !refused;++f) refused=!corrupt.decode(f/25.,&frame,true,&error);
        QVERIFY(refused);QVERIFY2(error.contains("malformed rank table"),qPrintable(error));
    }
    void visibilityIsKeptAsPlayedAndDroppedOnAnyChange() {
        QTemporaryDir dir;const auto source=dir.filePath("cached.vgs");sourceFile(source,5);
        Project project;project.asset=source;project.in=0;project.out=4./25;project.modifiers.clear();
        Modifier purge;purge.id=Project::newId();purge.name="Purge";purge.type=ModifierType::PurgeIsolated;purge.isolation={4,300};project.modifiers={purge};
        CaptureWorker worker;QSignalSpy decoded(&worker,&CaptureWorker::decoded);worker.open(source,1,true);
        auto visibility=[&] {std::vector<float> v;for (const auto &p:qvariant_cast<FramePtr>(decoded.back()[0])->points) v.push_back(p.modifierVisibility);return v;};
        // Seeking keeps nothing; playing keeps every frame it shows.
        worker.decode(2/25.,1,true,project);QCOMPARE(worker.visibilityFrames(),size_t(0));const auto computed=visibility();
        project.previewPlaying=true;for (int f=0;f<5;++f) worker.decode(f/25.,1,true,project);
        QCOMPARE(worker.visibilityFrames(),size_t(5));QVERIFY(worker.visibilityBytes()>0 && worker.visibilityBytes()<64*1024);
        // Seen again, the frame is the same, from the cache.
        project.previewPlaying=false;worker.decode(2/25.,1,true,project);QCOMPARE(visibility(),computed);QCOMPARE(worker.visibilityFrames(),size_t(5));
        // Any change empties it, and only playing fills it again.
        project.modifiers[0].isolation.neighbour=6;worker.decode(2/25.,1,true,project);QCOMPARE(worker.visibilityFrames(),size_t(0));
        project.previewPlaying=true;worker.decode(2/25.,1,true,project);QCOMPARE(worker.visibilityFrames(),size_t(1));
        project.transform.position={0,.1f,0};worker.decode(3/25.,1,true,project);QCOMPARE(worker.visibilityFrames(),size_t(1)); // emptied, then frame 3
        // Nothing that removes splats: nothing kept.
        project.modifiers.clear();worker.decode(3/25.,1,true,project);QCOMPARE(worker.visibilityFrames(),size_t(0));
    }
    void precalculationWarmsTheTimelineWithoutPublishingFrames() {
        using namespace previewmemory;
        QTemporaryDir dir;const auto path=dir.filePath("precalculate.vgs");sourceFile(path,5);
        CaptureWorker worker(nullptr,[] {return Snapshot{32*GiB,16*GiB,64*GiB,32*GiB,true,false};});worker.open(path,1,true);
        QSignalSpy decoded(&worker,&CaptureWorker::decoded),progress(&worker,&CaptureWorker::cacheProgress),finished(&worker,&CaptureWorker::cacheFinished);
        Project project;project.modifiers.clear();project.in=0;project.out=4/25.;project.previewRevision=42;
        Modifier purge;purge.type=ModifierType::PurgeIsolated;purge.isolation={4,1200};
        Modifier colour;colour.type=ModifierType::Colour;colour.colourDespill=Modifier::DespillAlways;colour.colourRecoverSkin=false;project.modifiers={purge,colour};
        worker.precalculate(project,1,101);QCOMPARE(decoded.size(),0);QCOMPARE(finished.size(),1);
        QCOMPARE(finished.back()[0].toInt(),5);QCOMPARE(finished.back()[1].toInt(),5);QVERIFY(!finished.back()[2].toBool());QVERIFY(finished.back()[3].toString().isEmpty());
        QCOMPARE(progress.back()[0].toInt(),5);QCOMPARE(worker.visibilityFrames(),size_t(5));QCOMPARE(worker.colourCacheFrames(),size_t(5));
        const auto isolation=worker.isolationEvaluations(),despill=worker.despillEvaluations();
        project.previewPlaying=true;worker.decode(2/25.,1,true,project);QCOMPARE(decoded.size(),1);
        const auto frame=qvariant_cast<FramePtr>(decoded.back()[0]);QVERIFY(frame->visibilityFromCache && frame->colourFromCache);
        QVERIFY(frame->cache.visibility && frame->cache.colour);QCOMPARE(frame->cache.revision,quint64(42));
        QCOMPARE(worker.isolationEvaluations(),isolation);QCOMPARE(worker.despillEvaluations(),despill);
        worker.setColourCacheBudget(0);worker.precalculate(project,1,102);QVERIFY(finished.back()[2].toBool());
        // A cancel received before the queued job starts must still stop it.
        worker.cancelPrecalculate(103);worker.precalculate(project,1,103);QCOMPARE(finished.back()[0].toInt(),0);QVERIFY(finished.back()[3].toString().isEmpty());
        worker.precalculate(project,2,104);QVERIFY(!finished.back()[3].toString().isEmpty());
    }
    void bakingAgainComputesOnlyWhatChanged() {
        using namespace previewmemory;
        QTemporaryDir dir;const auto path=dir.filePath("rebake.vgs");sourceFile(path,5);
        CaptureWorker worker(nullptr,[] {return Snapshot{32*GiB,16*GiB,64*GiB,32*GiB,true,false};});worker.open(path,1,true);
        QSignalSpy finished(&worker,&CaptureWorker::cacheFinished);
        Project project;project.modifiers.clear();project.in=0;project.out=4/25.;
        Modifier purge;purge.type=ModifierType::PurgeIsolated;purge.isolation={4,1200};Modifier morph;morph.type=ModifierType::LoopMorph;morph.morphSeconds=.08;
        Modifier colour;colour.type=ModifierType::Colour;colour.colourDespill=Modifier::DespillAlways;colour.colourRecoverSkin=false;
        project.modifiers={purge,morph,colour};
        worker.precalculate(project,1,301);QCOMPARE(worker.bakeEvaluations(),size_t(7));QCOMPARE(finished.back()[0].toInt(),7);
        // Nothing changed: nothing is computed, and every frame counts as baked.
        worker.precalculate(project,1,302);QCOMPARE(worker.bakeEvaluations(),size_t(7));QCOMPARE(finished.back()[0].toInt(),7);
        // A longer morph: only its four frames.
        project.modifiers[1].morphSeconds=.16;worker.precalculate(project,1,303);QCOMPARE(worker.bakeEvaluations(),size_t(11));
        // Overlapping: frames 0 and 1 are kept, the morph's 2 and 3 computed, End not played.
        project.modifiers[1].morphSeconds=-.08;worker.precalculate(project,1,304);QCOMPARE(finished.back()[1].toInt(),4);QCOMPARE(worker.bakeEvaluations(),size_t(13));
        worker.precalculate(project,1,305);QCOMPARE(worker.bakeEvaluations(),size_t(13));
        // The colour below the morph changes every frame.
        project.modifiers[2].colourDespillStrength=.5;worker.precalculate(project,1,306);QCOMPARE(worker.bakeEvaluations(),size_t(17));
    }
    void morphEditsPreserveUpstreamVisibilityAndCacheCanBeDisabled() {
        using namespace previewmemory;
        QTemporaryDir dir;const auto path=dir.filePath("dependencies.vgs");sourceFile(path,5);
        CaptureWorker worker(nullptr,[] {return Snapshot{32*GiB,16*GiB,64*GiB,32*GiB,true,false};});worker.open(path,1,true);
        QSignalSpy decoded(&worker,&CaptureWorker::decoded),fits(&worker,&CaptureWorker::morphFitting),computing(&worker,&CaptureWorker::cacheComputing);
        Project project;project.modifiers.clear();project.in=0;project.out=4/25.;project.previewPlaying=true;
        Modifier purge;purge.type=ModifierType::PurgeIsolated;purge.isolation={4,1200};Modifier morph;morph.type=ModifierType::LoopMorph;morph.morphSeconds=.08;
        project.modifiers={purge,morph};worker.precalculate(project,1,201);QVERIFY(worker.morphCacheBytes()>0);QVERIFY(computing.size()>0);
        const auto evaluated=worker.isolationEvaluations();project.modifiers[1].morphSeconds=.16;
        worker.decode(2/25.,1,true,project);QVERIFY(qvariant_cast<FramePtr>(decoded.back()[0])->visibilityFromCache);QCOMPARE(worker.isolationEvaluations(),evaluated);
        worker.decode(5/25.,1,true,project);QCOMPARE(worker.isolationEvaluations(),evaluated);const auto fitted=fits.size();
        project.modifiers.append(purge);worker.decode(5/25.,1,true,project);QCOMPARE(fits.size(),fitted);QVERIFY(qvariant_cast<FramePtr>(decoded.back()[0])->morphShapeFromCache);
        project.previewPlaying=false;worker.decode(5/25.,1,true,project);const auto held=qvariant_cast<FramePtr>(decoded.back()[0]);
        project.previewCacheEnabled=false;worker.decode(5/25.,1,true,project);const auto uncached=qvariant_cast<FramePtr>(decoded.back()[0]);
        QVERIFY(!uncached->cache.enabled);QCOMPARE(worker.visibilityBytes(),size_t(0));QCOMPARE(worker.colourCacheBytes(),size_t(0));QCOMPARE(worker.morphCacheBytes(),size_t(0));QCOMPARE(worker.reusableFrameBytes(),size_t(0));
        QCOMPARE(uncached->records.size(),held->records.size());QVERIFY(uncached->sh==held->sh);
        worker.decode(5/25.,1,true,project);QCOMPARE(worker.visibilityFrames(),size_t(0));QVERIFY(!qvariant_cast<FramePtr>(decoded.back()[0])->morphShapeFromCache);
        project.previewCacheEnabled=true;project.previewPlaying=true;worker.decode(5/25.,1,true,project);QVERIFY(worker.morphCacheBytes()>0);
        worker.decode(5/25.,1,true,project);QVERIFY(qvariant_cast<FramePtr>(decoded.back()[0])->morphShapeFromCache);
    }
    void frameBufferReusePreservesPublishedSnapshots() {
        QTemporaryDir dir;const auto path=dir.filePath("buffers.vgs");sourceFile(path,5);
        CaptureWorker worker;FramePtr current;
        connect(&worker,&CaptureWorker::decoded,[&](FramePtr frame,quint64) {current=std::move(frame);});
        worker.open(path,1,true);worker.decode(0,1,true);QVERIFY(current);
        const FramePtr held=current;const auto records=held->records;const auto sh=held->sh;const auto active=held->active;
        for (int i=0;i<15;++i) {worker.decode((i%5)/25.,1,(i%2)==0);QVERIFY(current);}
        QCOMPARE(held->seconds,0.);QCOMPARE(held->records.size(),records.size());
        QVERIFY(std::memcmp(held->records.data(),records.data(),records.size()*sizeof(Splat))==0);
        QVERIFY(held->sh==sh && held->active==active);
        worker.clear();QVERIFY(held->sh==sh && held->active==active);
    }
    void loopMorphTimingOnARealCapture() {
        // How long the preview waits on a real capture: the fit, on the first of the morph's
        // frames, and then each frame after it.
        // Or a project's own Loop morph (LOOP_MORPH_PROJECT).
        const QString projectPath=qEnvironmentVariable("LOOP_MORPH_PROJECT");Project project;QString error;
        if (!projectPath.isEmpty()) QVERIFY2(Project::read(projectPath,&project,&error),qPrintable(error));
        const QString path=projectPath.isEmpty() ? qEnvironmentVariable("LOOP_MORPH_CAPTURE") : project.asset;
        if (path.isEmpty()) QSKIP("Set LOOP_MORPH_CAPTURE to a .vgs or .mint, or LOOP_MORPH_PROJECT to a project, to time the Loop morph.");
        CaptureWorker worker;QSignalSpy opened(&worker,&CaptureWorker::opened),decoded(&worker,&CaptureWorker::decoded),failed(&worker,&CaptureWorker::failed);
        worker.open(path,1,true);QCOMPARE(opened.size(),1);const auto info=qvariant_cast<CaptureInfo>(opened[0][0]);
        if (projectPath.isEmpty()) {
            project.asset=path;project.modifiers.clear();project.in=0;project.out=std::min(3.0,(info.frames-1)/info.fps);
            Modifier morph;morph.id=Project::newId();morph.name="Loop morph";morph.type=ModifierType::LoopMorph;morph.morphSeconds=1;project.modifiers={morph};
        }
        const int frames=project.morphFrames(info.fps);QElapsedTimer timer;
        for (int k:{1,2,frames/2}) {
            timer.start();worker.decode(project.out+k/info.fps,1,true,project);const double ms=timer.nsecsElapsed()/1e6;
            QVERIFY2(failed.isEmpty(),failed.isEmpty() ? "" : qPrintable(failed.back()[0].toString()));
            const auto f=qvariant_cast<FramePtr>(decoded.back()[0]);qInfo("morph frame %d of %d: %.0f ms, %zu splats",k,frames,ms,f->records.size());
        }
        // How saturated the colours are, weighted by opacity, at End, through the morph and at
        // Start: blending two patterns that do not line up washes them out.
        for (int k:{0,frames/4,frames/2,3*frames/4,frames+1}) {
            worker.decode(k==frames+1 ? project.in : project.out+k/info.fps,1,false,project);const auto f=qvariant_cast<FramePtr>(decoded.back()[0]);
            double weight=0,saturation=0,value=0;
            for (const auto &p:f->points) {
                if (p.modifierVisibility<.5f) continue;const float o=f->records[size_t(p.id)].color[3];
                const float hi=std::clamp(std::max({p.color[0],p.color[1],p.color[2]}),0.f,1.f),lo=std::clamp(std::min({p.color[0],p.color[1],p.color[2]}),0.f,1.f);
                weight+=o;saturation+=o*(hi>0 ? (hi-lo)/hi : 0);value+=o*hi;
            }
            qInfo("morph frame %d of %d: %zu splats, saturation %.3f, value %.3f",k,frames,f->points.size(),saturation/weight,value/weight);
        }
        // A strip of front views, End to Start through the morph, drawn from the splats' centres.
        const QString strip=qEnvironmentVariable("LOOP_MORPH_STRIP");if (strip.isEmpty()) return;
        const QVector<double> times{project.out,project.out+frames/6./info.fps,project.out+frames/3./info.fps,project.out+frames/2./info.fps,project.out+2*frames/3./info.fps,project.out+5*frames/6./info.fps,project.in};
        const int side=360;QImage image(side*int(times.size()),side*2,QImage::Format_RGB32);image.fill(QColor(24,24,28));QPainter painter(&image);
        for (int view=0;view<2;++view) for (int column=0;column<times.size();++column) {
            worker.decode(times[column],1,false,project);const auto f=qvariant_cast<FramePtr>(decoded.back()[0]);
            std::vector<size_t> order(f->points.size());std::iota(order.begin(),order.end(),size_t(0));
            auto depth=[&](const PointVertex &p) {return view==0 ? p.position[2] : -p.position[0];};
            std::sort(order.begin(),order.end(),[&](size_t a,size_t b) {return depth(f->points[a])<depth(f->points[b]);});
            const QVector3D low=info.minimum,high=info.maximum;const float span=std::max({high.x()-low.x(),high.y()-low.y(),high.z()-low.z()});
            for (size_t i:order) {
                const auto &p=f->points[i];const auto &r=f->records[size_t(p.id)];if (p.modifierVisibility<.5f) continue;
                const float across=view==0 ? p.position[0]-low.x() : p.position[2]-low.z();
                const float x=column*side+side*.05f+across/span*side*.9f,y=view*side+side*.95f-(p.position[1]-low.y())/span*side*.9f;
                QColor c=QColor::fromRgbF(std::clamp(p.color[0],0.f,1.f),std::clamp(p.color[1],0.f,1.f),std::clamp(p.color[2],0.f,1.f),std::clamp(r.color[3],0.f,1.f)*.6f);
                painter.fillRect(QRectF(x,y,1.6,1.6),c);
            }
            painter.setPen(Qt::white);painter.drawText(column*side+8,view*side+18,column==0 ? QString("End") : column+1==times.size() ? QString("Start") : QString("morph %1/6").arg(column));
        }
        painter.end();QVERIFY(image.save(strip));qInfo("strip: %s",qPrintable(strip));
    }
    void erasedSplatsAreNotExported() {
        // The fixture's chunks each hold three records (live at x=0 and x=3, and a dead one).
        // Erasing the one at x=3 in the last chunk removes it there and nowhere else.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,3);
        uint32_t atThree=0;{auto original=vgsdec::Capture::openFile(source.toStdString());const auto f=copy(original.setTime(2./25,false));
            for (size_t i=0;i<f.count;++i) if (f.active[i] && std::abs(f.position[i*3]-3)<1e-3f) atThree=uint32_t(i);}
        Project project;project.asset=source;project.in=0;project.out=2./25;project.modifiers.clear();
        Modifier erase;erase.id=Project::newId();erase.name="Erase";erase.type=ModifierType::Erase;erase.erased[2]={atThree};project.modifiers={erase};
        auto live=[&](const QString &path,double seconds) {auto capture=vgsdec::Capture::openFile(path.toStdString());const auto f=copy(capture.setTime(seconds,false));
            std::vector<float> xs;for (size_t i=0;i<f.count;++i) if (f.active[i]) xs.push_back(f.position[i*3]);std::sort(xs.begin(),xs.end());return xs;};
        const auto path=dir.filePath("erased.vgs");exportCaptureFile(project,path);
        QCOMPARE(live(path,0).size(),size_t(2));QCOMPARE(live(path,2./25).size(),size_t(1));QVERIFY(std::abs(live(path,2./25)[0])<1e-4f);
        // The frame as a .ply too.
        QCOMPARE(exportFramePly(project,2./25,dir.filePath("frame.ply")).kept,quint64(1));
        QCOMPARE(exportFramePly(project,0,dir.filePath("first.ply")).kept,quint64(2));
    }
    void removeCropDeletesWhatIsInsideIt() {
        // The fixture's live splats sit at x=0 and x=3; a Remove cylinder at the origin takes the first.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,3);
        Project project;project.asset=source;project.in=0;project.out=0;project.modifiers.clear();
        Modifier remove;remove.id=Project::newId();remove.name="Remove";remove.crop.enabled=true;remove.crop.remove=true;remove.crop.radius=1;remove.crop.height=3;
        project.modifiers.append(remove);project.selectedModifier=remove.id;
        const auto path=dir.filePath("removed.vgs");exportCaptureFile(project,path);
        auto capture=vgsdec::Capture::openFile(path.toStdString());const auto frame=copy(capture.setTime(0,false));
        std::vector<float> xs;for (size_t i=0;i<frame.count;++i) if (frame.active[i]) xs.push_back(frame.position[i*3]);
        QCOMPARE(xs.size(),size_t(1));QVERIFY(std::abs(xs[0]-3)<1e-4f);
    }
    void antialiasingHintTravelsWithTheSplats() {
        // A plain source has no hint; a .vgs keeps the one it carries; a Gracia .mint is
        // trained with anti-aliasing, so what is exported from it says so.
        QTemporaryDir dir;const auto plain=dir.filePath("plain.vgs");sourceFile(plain,3);
        Project project;project.asset=plain;project.in=0;project.out=2.0/25;project.modifiers.clear();
        auto hinted=[](const QString &path) {return vgsdec::Capture::openFile(path.toStdString()).antialiased();};
        QVERIFY(!hinted(plain));
        const auto fromPlain=dir.filePath("from_plain.vgs");exportCaptureFile(project,fromPlain);QVERIFY(!hinted(fromPlain));
        const auto mint=dir.filePath("source.mint");exportCaptureFile(project,mint);
        Project fromMint=project;fromMint.asset=mint;const auto viaMint=dir.filePath("via_mint.vgs");exportCaptureFile(fromMint,viaMint);QVERIFY(hinted(viaMint));
        Project again=project;again.asset=viaMint;const auto kept=dir.filePath("kept.vgs");exportCaptureFile(again,kept);QVERIFY(hinted(kept));
        // The editor reads it when it opens a capture: that is what its Gaussian view draws with.
        auto opened=[](const QString &path) {CaptureWorker worker;CaptureInfo info;bool done=false;
            QObject::connect(&worker,&CaptureWorker::opened,[&](CaptureInfo i,FramePtr,quint64) {info=i;done=true;});worker.open(path,1,false);return done ? int(info.antialiased) : -1;};
        QCOMPARE(opened(fromPlain),0);QCOMPARE(opened(viaMint),1);QCOMPARE(opened(kept),1);QCOMPARE(opened(mint),1);
        if (!qEnvironmentVariable("CHECK_VGS").isEmpty()) for (const auto &path:qEnvironmentVariable("CHECK_VGS").split(';')) qInfo("%s: antialiased %d",qPrintable(QFileInfo(path).fileName()),opened(path));
    }
    void lightingModifierPersistsAndKeepsBakeIndependentOfLights() {
        QTemporaryDir dir;Project p;p.asset=dir.filePath("source.vgs");ballFile(p.asset,80);p.modifiers.clear();
        Modifier m;m.id=Project::newId();m.name="Lighting";m.type=ModifierType::Lighting;m.lightingPreset=3;m.selfIllumination=.42;m.recalculateNormals=true;p.modifiers.append(m);
        QString error;Project read;QVERIFY2(Project::fromJson(p.json({}),{},&read,&error),qPrintable(error));
        QVERIFY(read.lighting());QCOMPARE(read.lighting()->lightingPreset,3);QCOMPARE(read.lighting()->selfIllumination,.42);QCOMPARE(read.lighting()->normalPasses,20);
        const auto key=LightingNormals::key(p);p.modifiers[0].lightingPreset=0;p.modifiers[0].selfIllumination=1;QCOMPARE(LightingNormals::key(p),key);
        p.modifiers[0].selfShadows=true;QCOMPARE(LightingNormals::key(p),key);
        p.modifiers[0].lightTurnSeconds=12;p.modifiers[0].lightClockwise=true;QCOMPARE(LightingNormals::key(p),key);
        p.modifiers[0].normalRadius=.06;QVERIFY(LightingNormals::key(p)!=key);
        QCOMPARE(inspectionPresetNames().size(),5);QVERIFY(inspectionPreset(0,{},1).empty());QCOMPARE(inspectionPreset(4,{},1).size(),2);
        for (const auto &light:inspectionPreset(4,{},1)) QVERIFY(light.directional);
        m.id=Project::newId();m.lightingPreset=2;p.modifiers.append(m);QCOMPARE(p.lighting()->lightingPreset,2);p.modifiers.back().enabled=false;QCOMPARE(p.lighting()->lightingPreset,0);
    }
    void selfShadowsRespectGaussianOpacityLightDistanceAndVisibility() {
        RenderFrame f;f.records.resize(3);f.normals={0,0,1, 0,0,1, 0,0,1};
        for (size_t i=0;i<3;++i) {
            auto &r=f.records[i];r.position[0]=i==2 ? .5f : 0;r.position[2]=i==1 ? .5f : 0;r.rotation[3]=1;
            r.scale[0]=r.scale[1]=.08f;r.scale[2]=.001f;r.color[3]=.9f;
            PointVertex p{};std::copy_n(r.position,3,p.position);p.id=float(i);f.points.push_back(p);
        }
        PresetLight sun;sun.directional=true;sun.direction={0,0,-1};SplatSelfShadow shadows;CompiledModifiers modifiers(QVector<Modifier>{});
        shadows.build(f,{},modifiers);const auto shade=shadows.evaluate({sun},{});
        QVERIFY(shade[0]<.15f);QVERIFY(shade[8]>.99f);QVERIFY(shade[16]>.99f);
        PresetLight point;point.position={0,0,.25f};QVERIFY(shadows.evaluate({point},{})[0]>.99f);point.position.setZ(1);QVERIFY(shadows.evaluate({point},{})[0]<.15f);
        f.records[1].color[3]=.25f;shadows.build(f,{},modifiers);const auto transparent=shadows.evaluate({sun},{});QVERIFY(transparent[0]>.74f && transparent[0]<.77f);
        f.points[1].modifierVisibility=0;shadows.build(f,{},modifiers);QVERIFY(shadows.evaluate({sun},{})[0]>.99f);
        // The small fixture uses the minimum 2 mm normal offset and 0.5 mm ray bias.
        // A caster crossing it must darken the receiver progressively.
        f.points[1].modifierVisibility=1;f.records[1].color[3]=.9f;
        auto at=[&](float z) {
            f.records[1].position[2]=f.points[1].position[2]=z;
            shadows.build(f,{},modifiers);return shadows.evaluate({sun},{})[0];
        };
        QVERIFY(at(.00249f)>.99f);QVERIFY(std::abs(at(.00275f)-.55f)<.01f);QVERIFY(at(.00301f)<.11f);
    }
    void lightingNormalBakeMatchesPreviewAndExport_data() {
        QTest::addColumn<QString>("format");for (const auto &format:{"vgs","mint","ply","ply-stored"}) QTest::newRow(format)<<QString(format);
    }
    void lightingNormalBakeMatchesPreviewAndExport() {
        QFETCH(QString,format);QTemporaryDir dir;Project p;p.asset=dir.filePath("source.vgs");ballFile(p.asset,180);p.modifiers.clear();p.out=1./25;
        if (format=="mint") {const auto path=dir.filePath("source.mint");exportCaptureFile(p,path);p.asset=path;}
        if (format.startsWith("ply")) {
            auto source=vgsdec::Capture::openFile(p.asset.toStdString());const auto &raw=source.setTime(0,true);vgs::Frame frame;
            frame.count=raw.splatCount;frame.position.assign(raw.positions,raw.positions+frame.count*3);frame.rotation.assign(raw.rotations,raw.rotations+frame.count*4);frame.scale.assign(raw.scales,raw.scales+frame.count*3);
            frame.opacity.assign(raw.opacities,raw.opacities+frame.count);frame.colorDc.assign(raw.colors,raw.colors+frame.count*3);frame.active.assign(frame.count,1);
            if (format=="ply-stored") {frame.normal.assign(frame.count*3,0.f);for (size_t i=0;i<frame.count;++i) frame.normal[i*3+2]=1;}
            p.asset=dir.filePath("source.ply");writePly(frame,p.asset);p.out=0;
        }
        Modifier light;light.id=Project::newId();light.name="Lighting";light.type=ModifierType::Lighting;light.lightingPreset=4;light.recalculateNormals=format!="ply-stored";p.modifiers.append(light);
        bool computed=false;LightingNormals bake(p);bake.bake([&](int,const QString &message) {computed|=message.contains("Computing normals");return true;});QCOMPARE(computed,format!="ply-stored");
        CaptureWorker worker;FramePtr shown;QString failure;
        connect(&worker,&CaptureWorker::decoded,[&](FramePtr f,quint64) {shown=f;});connect(&worker,&CaptureWorker::failed,[&](const QString &e,quint64,bool) {failure=e;});
        worker.open(p.asset,1,false);worker.decode(0,1,false,p);QVERIFY2(failure.isEmpty(),qPrintable(failure));QVERIFY(shown);QCOMPARE(shown->normals.size(),shown->records.size()*3);
        RenderFrame warm=*shown;warm.normals.clear();LightingNormals reopened(p);
        reopened.applyPreview(warm);QVERIFY(warm.normals==shown->normals);
        QCOMPARE(LightingNormals::bakedChunks(p),format.startsWith("ply") ? 1 : 2);
        const auto local=reopened.previewLocal(0);
        QVERIFY(local);QCOMPARE(local->size(),shown->records.size()*3);QVERIFY(local==reopened.previewLocal(0));
        for (size_t i=0;i<shown->records.size();++i) {
            const auto *q=shown->records[i].rotation;const auto n=QQuaternion(q[3],q[0],q[1],q[2]).normalized().rotatedVector({(*local)[i*3],(*local)[i*3+1],(*local)[i*3+2]});
            QVERIFY(QVector3D::dotProduct(n,{shown->normals[i*3],shown->normals[i*3+1],shown->normals[i*3+2]})>.9999f);
        }
        const auto output=dir.filePath("lit.vgs");exportCaptureFile(p,output);auto result=vgsdec::Capture::openFile(output.toStdString());const auto &decoded=result.setTime(0,false);
        QCOMPARE(decoded.splatCount,quint64(shown->records.size()));QVERIFY(decoded.normals);
        for (size_t i=0;i<shown->records.size();++i) {
            const auto &r=shown->records[i];const Eigen::Vector3f before(shown->normals.data()+i*3),after(decoded.normals+i*3);
            QVERIFY2(before.dot(after)>.999f,"Export must reuse the preview normal field.");
            for (int c=0;c<3;++c) QVERIFY(std::abs(decoded.positions[i*3+c]-r.position[c])<.0001f);
        }
        if (format=="vgs") {
            // Seeking into a later chunk first uses the same predecessor anchors as playback.
            worker.decode(1./25,1,false,p);QVERIFY2(failure.isEmpty(),qPrintable(failure));RenderFrame later=*shown;later.normals.clear();
            LightingNormals seek(p);seek.prefetchBaked(later.chunkIndex);seek.applyPreview(later);QVERIFY(later.normals==shown->normals);
            p.transform.scale={1.5f,.7f,1};const auto ply=dir.filePath("scaled.ply");exportFramePly(p,0,ply);PlySequence exported(ply);const auto scaled=exported.frame(0,false);
            QVERIFY(!scaled.normal.empty());QCOMPARE(scaled.count,decoded.splatCount);
            for (size_t i=0;i<scaled.count;++i) {
                Eigen::Vector3f expected(decoded.normals[i*3]/1.5f,decoded.normals[i*3+1]/.7f,decoded.normals[i*3+2]);expected.normalize();
                QVERIFY(expected.dot(Eigen::Vector3f(scaled.normal.data()+i*3))>.9999f);
            }
        }
    }
    void lightingNormalBakeResumesAfterCancellation() {
        QTemporaryDir dir;Project p;p.asset=dir.filePath("source.vgs");ballFile(p.asset,100);p.modifiers.clear();
        Modifier light;light.id=Project::newId();light.name="Lighting";light.type=ModifierType::Lighting;light.recalculateNormals=true;p.modifiers.append(light);
        bool cancelled=false;try {LightingNormals bake(p);bake.bake([](int percent,const QString &) {return percent<50;});} catch (const std::exception &) {cancelled=true;}
        QVERIFY(cancelled);bool recomputedFirst=false,second=false;int currentChunk=-1;LightingNormals resumed(p);
        resumed.bake([&](int,const QString &message) {
            if (message=="Normals: chunk 1 / 2") currentChunk=0;if (message=="Normals: chunk 2 / 2") currentChunk=1;
            if (message.contains("Computing normals")) {recomputedFirst|=currentChunk==0;second|=currentChunk==1;}return true;
        });QVERIFY(!recomputedFirst);QVERIFY(second);
    }
    void normalAnchorsKeepOnlyTheAgreedDirection() {
        // Two faces of a thin canopy overlap in the search radius. Their residual
        // must not steer the next chunk as strongly as two agreeing neighbours.
        const float origin[3]={},positions[6]={},opacity[2]={1.f,.99f};
        float normals[6]={0,0,1, 0,0,-1},n[3],weight;
        auto sample=[&] {gaussiannormals::anchorNormals(origin,nullptr,1,positions,normals,opacity,2,.04f,n,&weight);};
        sample();QVERIFY(std::abs(n[2]*weight-.01f)<1e-5f);
        normals[5]=1;sample();QVERIFY(std::abs(n[2]*weight-1.99f)<1e-5f);
    }
    void normalHarmonizationPreservesCurvatureWhileDenoising() {
        // A curved strip with alternating 8-degree estimation noise. Unconstrained repeated
        // averaging smooths the strip towards a plane and makes its direction depend on
        // how many neighbours each frame contains. Keep curvature as well as removing noise.
        constexpr int width=41,height=9,count=width*height;
        const float pi=std::acos(-1.f);
        std::vector<float> positions(count*3),observed(count*3),surface(count*3),opacity(count,.8f);
        for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
            const int i=y*width+x;
            const float theta=(float(x)/(width-1)-.5f)*1.4f,noise=((x+y)%2 ? 1.f : -1.f)*8*pi/180;
            positions[i*3]=.08f*std::sin(theta);positions[i*3+1]=(y-4)*.002f;positions[i*3+2]=.08f*std::cos(theta);
            surface[i*3]=std::sin(theta);surface[i*3+2]=std::cos(theta);
            observed[i*3]=std::sin(theta+noise);observed[i*3+2]=std::cos(theta+noise);
        }
        gaussiannormals::Splats splats;splats.count=count;splats.position=positions.data();splats.opacity=opacity.data();
        auto smoothed=observed;gaussiannormals::harmonizeNormals(splats,smoothed.data(),.04f,20);
        auto angle=[&](const float *a,const float *b) {
            const double dot=double(a[0])*b[0]+double(a[1])*b[1]+double(a[2])*b[2];
            return std::acos(std::clamp(dot,-1.,1.))*180/pi;
        };
        double error=0,rawVariation=0,variation=0;int pairs=0;std::vector<double> errors;
        for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
            const int i=y*width+x;errors.push_back(angle(smoothed.data()+i*3,surface.data()+i*3));error+=errors.back();
            if (x>0) {rawVariation+=angle(observed.data()+i*3,observed.data()+(i-1)*3);variation+=angle(smoothed.data()+i*3,smoothed.data()+(i-1)*3);++pairs;}
        }
        error/=count;variation/=pairs;rawVariation/=pairs;std::sort(errors.begin(),errors.end());
        qInfo("curved strip: mean surface error %.3f degrees, p95 %.3f; adjacent variation %.3f -> %.3f",error,errors[count*95/100],rawVariation,variation);
        QVERIFY2(error<4.0,"Smoothing must preserve the observed curved surface.");
        QVERIFY(errors[count*95/100]<11.0);
        QVERIFY2(variation<rawVariation*.25,"The surface prior must retain substantial noise reduction.");
    }
    void normalHarmonizationKeepsThinSurfaceSidesSeparate() {
        constexpr int side=15,count=side*side*2;
        std::vector<float> position(count*3),normal(count*3),opacity(count,.8f);
        for (int y=0;y<side;++y) for (int x=0;x<side;++x) for (int face=0;face<2;++face) {
            const int i=(y*side+x)*2+face;position[i*3]=x*.002f;position[i*3+1]=y*.002f;position[i*3+2]=face ? -.001f : .001f;
            normal[i*3+2]=face ? -1.f : 1.f;
        }
        gaussiannormals::Splats splats;splats.count=count;splats.position=position.data();splats.opacity=opacity.data();
        gaussiannormals::harmonizeNormals(splats,normal.data(),.04f,20);
        for (int i=0;i<count;++i) QVERIFY(i%2 ? normal[i*3+2]<-.999f : normal[i*3+2]>.999f);
    }
    void normalCodesStayWithinADegree() {
        // Every direction, every axis order: under a degree, and a flat splat's normal at the pole.
        std::mt19937 random(3);std::normal_distribution<float> gauss;std::uniform_int_distribution<int> index(0,255);double worst=0;
        for (int i=0;i<200000;++i) {
            Eigen::Vector3f n(gauss(random),gauss(random),gauss(random));n.normalize();
            const uint8_t scales[3]={uint8_t(index(random)),uint8_t(index(random)),uint8_t(index(random))};uint8_t code[2];float back[3];
            vgs::encodeNormal(n.data(),scales,code);vgs::decodeNormal(code,scales,back);
            worst=std::max(worst,std::acos(std::clamp(double(n.dot(Eigen::Vector3f(back[0],back[1],back[2]))),-1.,1.))*180/3.14159265358979);
        }
        QVERIFY2(worst<1.0,qPrintable(QString("worst %1 degrees").arg(worst)));
        const uint8_t scales[3]={40,7,90};const float axis[3]={0,-1,0};uint8_t code[2];vgs::encodeNormal(axis,scales,code);
        QCOMPARE(int(code[0]),128);QCOMPARE(int(code[1]),129);
    }
    void normalsFaceOutwardsInEveryFrame_data() {
        // Cameras all around the splats wherever they are: as captured, moved and turned, and
        // far from where any studio rig would look; Normal and Fine.
        QTest::addColumn<bool>("transformed");QTest::addColumn<int>("mode");QTest::addColumn<bool>("far");QTest::addColumn<QString>("note");
        QTest::newRow("as captured")<<false<<int(CaptureSettings::NormalsNormal)<<false<<QStringLiteral("Normals written (Normal).");
        QTest::newRow("moved and turned")<<true<<int(CaptureSettings::NormalsNormal)<<false<<QStringLiteral("Normals written (Normal).");
        QTest::newRow("far away")<<true<<int(CaptureSettings::NormalsNormal)<<true<<QStringLiteral("Normals written (Normal).");
        QTest::newRow("fine")<<true<<int(CaptureSettings::NormalsFine)<<false<<QStringLiteral("Normals written (Fine).");
    }
    void normalsFaceOutwardsInEveryFrame() {
        QFETCH(bool,transformed);QFETCH(int,mode);QFETCH(bool,far);QFETCH(QString,note);
        // Far: the ball itself 60 m up.
        const Eigen::Vector3f ball=far ? Eigen::Vector3f(0,60,0) : kBallCentre;
        QTemporaryDir dir;const auto source=dir.filePath("ball.vgs");ballFile(source,60000,ball);
        Project project;project.asset=source;project.in=0;project.out=1.0/25;project.modifiers.clear();
        project.captureSettings.normals=mode;
        if (transformed) {project.transform.position={2.f,0,-1};project.transform.rotation={0,90,0};project.transform.scale={1.5f,1.5f,1.5f};}
        const auto path=dir.filePath("normals.vgs");const auto result=exportCaptureFile(project,path);
        QVERIFY2(result.notes.join(' ').contains(note),qPrintable(result.notes.join(' ')));
        // Optional, so readers that predate normals still play it.
        QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.read(1<<20);
        const auto header=vgs::readHeader(reinterpret_cast<const uint8_t *>(bytes.constData()),size_t(bytes.size()));
        bool optional=false;for (const auto &policy:header.policies) if (policy.attribute==vgs::Normals) optional=(policy.flags & vgs::OptionalAttribute)!=0;
        QVERIFY(optional);
        const QMatrix4x4 model=project.transform.matrix();const QVector3D centre=model.map(QVector3D(ball.x(),ball.y(),ball.z()));
        auto capture=vgsdec::Capture::openFile(path.toStdString());
        for (double t:{0.0,1.0/25}) {
            const auto &frame=capture.setTime(t,false);QVERIFY(frame.normals);size_t outwards=0,live=0;
            for (size_t i=0;i<frame.splatCount;++i) if (frame.active[i]) {
                const QVector3D n(frame.normals[i*3],frame.normals[i*3+1],frame.normals[i*3+2]);
                const QVector3D radial=(QVector3D(frame.positions[i*3],frame.positions[i*3+1],frame.positions[i*3+2])-centre).normalized();
                QVERIFY(std::abs(n.length()-1)<1e-3f);++live;outwards+=QVector3D::dotProduct(n,radial)>.9f;
            }
            QVERIFY2(outwards>=live*98/100,qPrintable(QString("%1 of %2 face outwards").arg(outwards).arg(live)));
        }
        // None: the capture carries none.
        Project plain=project;plain.captureSettings.normals=CaptureSettings::NormalsNone;const auto without=dir.filePath("without.vgs");exportCaptureFile(plain,without);
        auto other=vgsdec::Capture::openFile(without.toStdString());QVERIFY(!other.setTime(0,false).normals);
        if (!transformed) {
            // MINT cannot hold them: said, and the export goes on.
            const auto mint=exportCaptureFile(project,dir.filePath("normals.mint"));QVERIFY(mint.notes.join(' ').contains("MINT cannot hold normals"));
            qInfo("normals add %lld bytes to %lld",qlonglong(QFileInfo(path).size()-QFileInfo(without).size()),qlonglong(QFileInfo(without).size()));
        }
    }
    void reexportKeepsNormalsThatStillHold() {
        // A .vgs exported Fine says so; exported again Normal, moved and turned, it keeps them
        // (still outward); asked Fine from Normal ones, or with splats cut away, they are made again.
        QTemporaryDir dir;const auto source=dir.filePath("ball.vgs");ballFile(source,20000);
        auto exported=[&](const QString &asset,int mode,const QString &name,const QVector<Modifier> &modifiers={},bool moved=false) {
            Project project;project.asset=asset;project.in=0;project.out=1.0/25;project.modifiers=modifiers;project.captureSettings.normals=mode;
            if (moved) {project.transform.position={2.f,0,-1};project.transform.rotation={0,90,0};project.transform.scale={1.5f,1.5f,1.5f};}
            const auto result=exportCaptureFile(project,dir.filePath(name));return std::make_pair(result.notes.join(' '),project.transform.matrix());
        };
        auto outwards=[&](const QString &name,const QMatrix4x4 &model) {
            const QVector3D centre=model.map(QVector3D(kBallCentre.x(),kBallCentre.y(),kBallCentre.z()));
            auto capture=vgsdec::Capture::openFile(dir.filePath(name).toStdString());const auto &frame=capture.setTime(0,false);
            if (!frame.normals) return 0.0;size_t facing=0,live=0;
            for (size_t i=0;i<frame.splatCount;++i) if (frame.active[i]) {
                ++live;facing+=QVector3D::dotProduct(QVector3D(frame.normals[i*3],frame.normals[i*3+1],frame.normals[i*3+2]),
                                                     (QVector3D(frame.positions[i*3],frame.positions[i*3+1],frame.positions[i*3+2])-centre).normalized())>.9f;
            }
            return live ? double(facing)/double(live) : 0.0;
        };
        QVERIFY(!exported(source,CaptureSettings::NormalsFine,"fine.vgs").first.contains("kept"));
        const auto kept=exported(dir.filePath("fine.vgs"),CaptureSettings::NormalsNormal,"kept.vgs",{},true);
        QVERIFY2(kept.first.contains("Normals written (Normal): the source's kept"),qPrintable(kept.first));
        QVERIFY(outwards("kept.vgs",kept.second)>=.98);
        // What it kept says how they were made, so a third export keeps them as well.
        QVERIFY(exported(dir.filePath("kept.vgs"),CaptureSettings::NormalsNormal,"again.vgs").first.contains("the source's kept"));
        const auto finer=exported(dir.filePath("kept.vgs"),CaptureSettings::NormalsFine,"finer.vgs");
        QVERIFY2(finer.first.contains("Normals written (Fine).") && !finer.first.contains("kept"),qPrintable(finer.first));
        Modifier cut;cut.id=Project::newId();cut.name="Cut";cut.crop.enabled=true;cut.crop.remove=true;cut.crop.radius=cut.crop.radiusZ=.25f;cut.crop.height=.5f;cut.crop.transform.position={.4f,.75f,0};
        const auto cropped=exported(dir.filePath("fine.vgs"),CaptureSettings::NormalsFine,"cut.vgs",{cut});
        QVERIFY2(cropped.first.contains("Normals written (Fine).") && !cropped.first.contains("kept"),qPrintable(cropped.first));
        QVERIFY(outwards("cut.vgs",QMatrix4x4())>=.98);
    }
    void normalsReachSplatsBornWhereFloatTimeFallsShort() {
        // Over 41 intervals, sample 1 as float time is 0.99999...: taken there, the splats
        // born at 1 were never alive and normals went round for ever.
        auto chunk=temporalFixture(false,41,1);
        addNormals(chunk,gaussiannormals::kSurroundingVisibility,{});
        size_t pages=0;for (const auto &p:chunk.pages) pages+=p.descriptor.attribute==vgs::Normals;
        QVERIFY(pages>0);
    }
    void cancelingStopsSoonWhileNormalsAreComputed() {
        // EDITOR_CANCEL_CAPTURE=<capture>[;<NORMAL|FINE>[;<seconds before canceling>[;<seconds of it>]]]: how long an
        // export takes to stop once canceled while it works out normals.
        const auto spec=qEnvironmentVariable("EDITOR_CANCEL_CAPTURE").split(';');
        if (spec.first().isEmpty()) QSKIP("Set EDITOR_CANCEL_CAPTURE to time canceling on a real capture.");
        QTemporaryDir dir;Project project;project.asset=spec[0];project.in=0;project.out=spec.size()>3 ? spec[3].toDouble() : 1;project.modifiers.clear(); // seconds of it
        project.captureSettings.normals=spec.size()>1 && spec[1]=="FINE" ? CaptureSettings::NormalsFine : CaptureSettings::NormalsNormal;
        const double wait=spec.size()>2 ? spec[2].toDouble() : 2.0;
        QElapsedTimer timer;timer.start();qint64 seenAt=-1,previous=0,longest=0;QString last,quiet;QSet<QString> rounds;
        bool threw=false;
        try {
            const auto result=exportCaptureFile(project,dir.filePath("canceled.vgs"),[&](int,const QString &message) {
                if (message.startsWith("Computing normals")) rounds.insert(message);
                const qint64 now=timer.elapsed();if (now-previous>longest) {longest=now-previous;quiet=last;}previous=now;last=message;
                if (now<wait*1000) return true;
                if (seenAt<0) seenAt=now;
                return false;
            });
            qInfo("%d frames written, notes: %s",result.frames,qPrintable(result.notes.join(' ')));
        } catch (const std::exception &) {threw=true;}
        qInfo("export %s after %.1f s; the callback said cancel from %.1f s; last \"%s\"; normals estimates seen: %s",threw ? "threw" : "returned",timer.elapsed()/1000.0,
              seenAt/1000.0,qPrintable(last),qPrintable(QStringList(rounds.begin(),rounds.end()).join(", ")));
        QVERIFY(threw);QVERIFY(seenAt>=0);
        const double stopped=(timer.elapsed()-wait*1000)/1000.0;
        qInfo("canceled at %.1f s: seen %.1f s later (\"%s\"), stopped %.1f s after it; longest silence %.1f s after \"%s\"",
              wait,(seenAt-wait*1000)/1000.0,qPrintable(last),stopped,longest/1000.0,qPrintable(quiet));
        QVERIFY2(stopped<1,"canceling took more than 1 s");
    }
    void normalsOnARealCapture() {
        // EDITOR_NORMALS_CAPTURE=<capture>;<NORMAL|FINE>[;<out.vgs>]: what normals cost.
        const auto spec=qEnvironmentVariable("EDITOR_NORMALS_CAPTURE").split(';');
        if (spec.size()<2) QSKIP("Set EDITOR_NORMALS_CAPTURE to measure normals on a real capture.");
        QTemporaryDir dir;Project project;project.asset=spec[0];project.in=0;project.out=1e9;project.modifiers.clear();
        auto timed=[&](bool normals,const QString &path) {
            project.captureSettings.normals=!normals ? CaptureSettings::NormalsNone : spec[1]=="FINE" ? CaptureSettings::NormalsFine : CaptureSettings::NormalsNormal;
            QElapsedTimer timer;timer.start();const auto result=exportCaptureFile(project,path);
            qInfo("%s: %lld bytes in %.1f s. %s",normals ? "with normals" : "without",qlonglong(QFileInfo(path).size()),timer.elapsed()/1000.0,qPrintable(result.notes.join(' ')));
            return QFileInfo(path).size();
        };
        const auto without=timed(false,dir.filePath("without.vgs")),with=timed(true,spec.size()>2 ? spec[2] : dir.filePath("with.vgs"));
        auto capture=vgsdec::Capture::openFile((spec.size()>2 ? spec[2] : dir.filePath("with.vgs")).toStdString());
        const auto &frame=capture.setTime(0,false);QVERIFY(frame.normals);
        qInfo("normals: +%lld bytes, +%.2f%%",qlonglong(with-without),100.0*double(with-without)/double(without));
    }
    void bakedAntialiasingWidensSplatsAndFadesThem() {
        // From a Gracia source (anti-aliased), unbaked and baked: every axis grows to
        // sqrt(s^2+b^2) and the opacity falls by s/s' of the two largest, native and sampled.
        QTemporaryDir dir;const auto plain=dir.filePath("plain.vgs");sourceFile(plain,3);
        Project base;base.asset=plain;base.in=0;base.out=2.0/25;base.modifiers.clear();
        const auto mint=dir.filePath("source.mint");exportCaptureFile(base,mint);base.asset=mint;
        Project baked=base;Modifier bake;bake.id=Project::newId();bake.name="Bake";bake.type=ModifierType::BakeAntialiasing;bake.bakeDistance=300;bake.bakeScreenHeight=1080;
        baked.modifiers.append(bake);const double b=baked.antialiasingBake();QVERIFY(b>.1 && b<.2);
        const auto reference=dir.filePath("reference.vgs"),nativeOut=dir.filePath("baked.vgs"),sampled=dir.filePath("baked.mint");
        exportCaptureFile(base,reference);const auto result=exportCaptureFile(baked,nativeOut);exportCaptureFile(baked,sampled);
        auto before=vgsdec::Capture::openFile(reference.toStdString()),after=vgsdec::Capture::openFile(nativeOut.toStdString());
        QVERIFY(before.antialiased());QVERIFY(!after.antialiased());
        // The factor travels as an optional attribute: readers that predate it may skip it.
        QFile file(nativeOut);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.read(1<<20);
        const auto header=vgs::readHeader(reinterpret_cast<const uint8_t *>(bytes.constData()),size_t(bytes.size()));
        bool optional=false;for (const auto &policy:header.policies) if (policy.attribute==vgs::OpacityScales) optional=(policy.flags & vgs::OptionalAttribute)!=0;
        QVERIFY(optional);
        MintFile sampledMint;QString error;QVERIFY2(sampledMint.open(sampled,&error),qPrintable(error));MintFrame mintFrame;QVERIFY(sampledMint.decode(0,&mintFrame,false,&error));
        const auto &f0=before.setTime(0,false);std::vector<float> s0(f0.scales,f0.scales+3*f0.splatCount),o0(f0.opacities,f0.opacities+f0.splatCount);std::vector<uint8_t> a0(f0.active,f0.active+f0.splatCount);
        const auto &f1=after.setTime(0,false);QCOMPARE(f1.splatCount,f0.splatCount);
        int checked=0;
        for (size_t i=0;i<f0.splatCount;++i) if (a0[i]) {
            float ratios[3];
            for (int c=0;c<3;++c) {const float s=s0[i*3+c],grown=std::sqrt(s*s+float(b*b));ratios[c]=s/grown;
                QVERIFY2(std::abs(f1.scales[i*3+c]-grown)<grown*.01f,qPrintable(QString("%1 vs %2").arg(f1.scales[i*3+c]).arg(grown)));}
            // The two largest axes' growth: here the smallest is 0.1 m, so it is left out.
            const float expected=o0[i]*ratios[1]*ratios[2];
            QVERIFY2(std::abs(f1.opacities[i]-expected)<=expected*.03f+1e-4f,qPrintable(QString("%1 vs %2").arg(f1.opacities[i]).arg(expected)));
            ++checked;
        }
        QVERIFY(checked>0);
        // The sampled MINT carries the same splats, baked into its own tables.
        int live=0;for (int i=0;i<int(mintFrame.count);++i) if (mintFrame.active[i]) {++live;QVERIFY(mintFrame.opacity[i]<=o0[0]+1e-3f);}
        QCOMPARE(live,checked);QVERIFY(!result.notes.isEmpty());
    }
    void exportTasksKeepTheProjectAndFollowAMovedFolder() {
        QTemporaryDir root;const QString first=root.filePath("first");QVERIFY(QDir().mkpath(first+"/out"));
        sourceFile(first+"/source.vgs",3);
        Project project;project.asset=first+"/source.vgs";project.in=0;project.out=2.0/25;project.transform.position={.5f,0,0};
        // The same output name with another extension gets a task of its own.
        QCOMPARE(exportTaskPath(first+"/out/result.vgs"),first+"/out/result.vgs.vgstask");QVERIFY(exportTaskPath(first+"/out/result.mint")!=exportTaskPath(first+"/out/result.vgs"));
        ExportTask task;task.project=project;task.output=first+"/out/result.vgs";task.path=first+"/out/result.vgstask";task.frames=exportFrameCount(project,25);
        QCOMPARE(task.frames,3);QString error;QVERIFY2(writeExportTask(task,&error),qPrintable(error));
        // The project is a copy: editing it afterwards does not change the task.
        project.transform.position={9,9,9};
        ExportTask read;QVERIFY2(readExportTask(task.path,&read,&error),qPrintable(error));
        QCOMPARE(read.project.transform.position,QVector3D(.5f,0,0));QCOMPARE(read.frames,3);QCOMPARE(QFileInfo(read.output).absoluteFilePath(),QFileInfo(task.output).absoluteFilePath());
        QCOMPARE(checkExportTask(read),QString());
        // Run twice: the second run overwrites the first.
        QCOMPARE(runExportTask(read).frames,3);QVERIFY(QFile::exists(read.output));const auto firstWrite=QFileInfo(read.output).lastModified();
        QTest::qWait(1100);runExportTask(read);QVERIFY(QFileInfo(read.output).lastModified()>firstWrite);
        // The whole folder moved: the absolute paths are gone, the relative ones lead home.
        const QString moved=root.filePath("moved");QVERIFY(QDir().rename(first,moved));
        QVERIFY2(readExportTask(moved+"/out/result.vgstask",&read,&error),qPrintable(error));
        QCOMPARE(QFileInfo(read.project.asset).absoluteFilePath(),QFileInfo(moved+"/source.vgs").absoluteFilePath());
        QCOMPARE(QFileInfo(read.output).absoluteFilePath(),QFileInfo(moved+"/out/result.vgs").absoluteFilePath());QCOMPARE(checkExportTask(read),QString());
        // What cannot run says why, before anything runs.
        ExportTask missing=read;missing.project.asset=moved+"/nowhere.vgs";QVERIFY(checkExportTask(missing).contains("missing"));
        ExportTask animated=read;animated.output=moved+"/out/result.mint";Modifier move;move.id=Project::newId();move.type=ModifierType::AnimateTransform;
        Transform a,b;b.position={1,0,0};move.animation.setKey(0,a);move.animation.setKey(2,b);animated.project.modifiers.append(move);
        QVERIFY(checkExportTask(animated).contains("MINT"));
        QFile junk(moved+"/junk.vgstask");QVERIFY(junk.open(QIODevice::WriteOnly));junk.write("{}");junk.close();QVERIFY(!readExportTask(moved+"/junk.vgstask",&read,&error));
    }
    void currentFrameIsWrittenAsAnEditedPly() {
        // Frame 0 has live splats at x=0 and x=3; the capture moves 1 m along X and keeps SH1.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,3);
        Project project;project.asset=source;project.in=0;project.out=2.0/25;project.modifiers.clear();
        project.transform.position={1,0,0};project.captureSettings.shDegree=1;
        const auto path=dir.filePath("frame.ply");const auto result=exportFramePly(project,0,path);
        QCOMPARE(result.kept,quint64(2));QCOMPARE(result.removed,quint64(0));
        QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();
        const int end=bytes.indexOf("end_header\n");QVERIFY(end>0);const QString header=QString::fromLatin1(bytes.left(end));
        QVERIFY(header.startsWith("ply\nformat binary_little_endian 1.0\nelement vertex 2\n"));
        QCOMPARE(header.count("f_rest_"),9);QCOMPARE(header.count("property float"),3+3+3+9+1+3+4);
        const auto *v=reinterpret_cast<const float *>(bytes.constData()+end+11);const int stride=26;
        QCOMPARE(qsizetype(end+11+2*stride*4),bytes.size());
        auto near=[](float a,float b,float tolerance) {return std::abs(a-b)<=tolerance;};
        QVERIFY(near(v[0],1,1e-4f) && near(v[1],1,1e-4f) && near(v[stride],4,1e-4f));          // x+1
        QVERIFY(near(v[6],float((.8-.5)/0.28209479177387814),.02f));                             // f_dc from rgb
        QVERIFY(near(v[18],std::log(.7f/.3f),.02f));                                              // logit opacity
        QVERIFY(near(v[19],std::log(.1f),.02f) && near(v[21],std::log(.3f),.02f));               // log scale
        // wxyz: any orientation that rebuilds the same covariance (the axes of diag(.1, .2, .3)).
        const float xyzw[4]={v[23],v[24],v[25],v[22]},scale[3]={std::exp(v[19]),std::exp(v[20]),std::exp(v[21])};
        const auto rebuilt=covariance(xyzw,scale);QVERIFY((rebuilt-Eigen::Vector3d(.01,.04,.09).asDiagonal().toDenseMatrix()).norm()<2e-3);
        // A frame where nothing is alive has nothing to write.
        bool threw=false;try {exportFramePly(project,1.0/25,dir.filePath("empty.ply"));} catch (const std::exception &) {threw=true;}
        QVERIFY(threw);QVERIFY(!QFile::exists(dir.filePath("empty.ply")));
    }
    void plyCarriesNormalsWhenAsked() {
        // nx ny nz face outwards in a frame and in every file of a sequence, moved and turned;
        // with Normals None they stay zero, as 3DGS training writes them.
        QTemporaryDir dir;const auto source=dir.filePath("ball.vgs");ballFile(source);
        Project project;project.asset=source;project.in=0;project.out=1.0/25;project.modifiers.clear();
        project.transform.position={2,0,-1};project.transform.rotation={0,90,0};
        const QMatrix4x4 model=project.transform.matrix();const QVector3D centre=model.map(QVector3D(kBallCentre.x(),kBallCentre.y(),kBallCentre.z()));
        auto outwards=[&](const QString &path) {
            QFile file(path);if (!file.open(QIODevice::ReadOnly)) return -1.0;const auto bytes=file.readAll();
            const int end=bytes.indexOf("end_header\n");const int stride=bytes.left(end).count("property float");
            const auto *v=reinterpret_cast<const float *>(bytes.constData()+end+11);const size_t n=size_t(bytes.size()-end-11)/size_t(stride*4);
            size_t facing=0;
            for (size_t i=0;i<n;++i) {
                const float *row=v+i*size_t(stride);const QVector3D normal(row[3],row[4],row[5]);
                facing+=QVector3D::dotProduct(normal,(QVector3D(row[0],row[1],row[2])-centre).normalized())>.9f;
            }
            return n ? double(facing)/double(n) : -1.0;
        };
        project.captureSettings.normals=CaptureSettings::NormalsNone;
        QCOMPARE(outwards((exportFramePly(project,0,dir.filePath("plain.ply")),dir.filePath("plain.ply"))),0.0);
        project.captureSettings.normals=CaptureSettings::NormalsNormal;
        const auto frame=exportFramePly(project,0,dir.filePath("frame.ply"));
        QVERIFY2(frame.notes.join(' ').contains("Normals written (Normal)."),qPrintable(frame.notes.join(' ')));
        QVERIFY(outwards(dir.filePath("frame.ply"))>=.98);
        const auto sequence=exportCaptureFile(project,dir.filePath("seq.ply"));QCOMPARE(sequence.frames,2);
        QVERIFY2(sequence.notes.join(' ').contains("Normals written"),qPrintable(sequence.notes.join(' ')));
        for (const char *file:{"seq0000.ply","seq0001.ply"}) QVERIFY2(outwards(dir.filePath(file))>=.98,file);
        // From a .vgs with Fine normals, a .ply keeps them, turned with the capture; where a crop
        // removes splats they are computed again.
        Project fine;fine.asset=source;fine.in=0;fine.out=1.0/25;fine.modifiers.clear();fine.captureSettings.normals=CaptureSettings::NormalsFine;
        exportCaptureFile(fine,dir.filePath("fine.vgs"));
        Project reused=project;reused.asset=dir.filePath("fine.vgs");reused.captureSettings.normals=CaptureSettings::NormalsFine;
        const auto keptFrame=exportFramePly(reused,0,dir.filePath("kept.ply"));
        QVERIFY2(keptFrame.notes.join(' ').contains("the source's kept"),qPrintable(keptFrame.notes.join(' ')));
        QVERIFY(outwards(dir.filePath("kept.ply"))>=.98);
        const auto keptSequence=exportCaptureFile(reused,dir.filePath("kept.ply"));
        QVERIFY2(keptSequence.notes.join(' ').contains("the source's kept"),qPrintable(keptSequence.notes.join(' ')));
        for (const char *file:{"kept0000.ply","kept0001.ply"}) QVERIFY2(outwards(dir.filePath(file))>=.98,file);
        Modifier cut;cut.id=Project::newId();cut.name="Cut";cut.crop.enabled=true;cut.crop.remove=true;cut.crop.radius=cut.crop.radiusZ=.25f;cut.crop.height=.5f;
        cut.crop.transform.position=model.map(QVector3D(.4f,.75f,0));
        Project cropped=reused;cropped.modifiers={cut};
        const auto computed=exportFramePly(cropped,0,dir.filePath("cut.ply"));
        QVERIFY2(computed.notes.join(' ').contains("Normals written (Fine).") && !computed.notes.join(' ').contains("kept"),qPrintable(computed.notes.join(' ')));
        QVERIFY(outwards(dir.filePath("cut.ply"))>=.98);
    }
    void walkMarksTheHeaderAndLeavesTheDataInPlace() {
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);
        Project project;project.asset=source;project.in=.08;project.out=.16;project.modifiers.clear();
        Modifier walk;walk.id=Project::newId();walk.name="Walk";walk.type=ModifierType::Walk;walk.walkSpeed=1.5;walk.walkKmh=true;project.modifiers.append(walk);project.selectedModifier=walk.id;project.time=project.in;
        QCOMPARE(project.walkSpeed(),1.5);QCOMPARE(project.walkDistance(.08+2),3.);
        Project restored;QString error;QVERIFY2(Project::fromJson(project.json(dir.filePath("scene.vgsproj")),dir.path(),&restored,&error),qPrintable(error));
        QCOMPARE(restored.modifiers.size(),1);QCOMPARE(restored.modifiers[0].type,ModifierType::Walk);QCOMPARE(restored.modifiers[0].walkSpeed,1.5);QVERIFY(restored.modifiers[0].walkKmh);
        Project still=project;still.modifiers.clear();
        const auto walking=dir.filePath("walking.vgs"),inPlace=dir.filePath("in-place.vgs");exportCaptureFile(project,walking);exportCaptureFile(still,inPlace);
        auto a=vgsdec::Capture::openFile(walking.toStdString()),b=vgsdec::Capture::openFile(inPlace.toStdString());
        QCOMPARE(a.motionType(),vgsdec::MotionType::Walking);QCOMPARE(a.movingSpeed(),1.5f);QVERIFY(!a.hasMotion());
        QCOMPARE(b.motionType(),vgsdec::MotionType::InPlace);QCOMPARE(b.movingSpeed(),0.f);
        for (int sample=0;sample<3;++sample) {
            const auto x=copy(a.setTime(sample/25.,true)),y=copy(b.setTime(sample/25.,true));QCOMPARE(x.count,y.count);
            for (size_t i=0;i<x.position.size();++i) QCOMPARE(x.position[i],y.position[i]);
        }
        // MINT has nowhere to say it: exported, and the loss is reported.
        const auto mint=exportCaptureFile(project,dir.filePath("walking.mint"));
        QVERIFY(std::any_of(mint.notes.begin(),mint.notes.end(),[](const QString &n) {return n.contains("Walk");}));
    }
    void isolationMatchesNativeSampledAndWorkerPreview() {
        QTemporaryDir dir;const auto source=dir.filePath("cloud.vgs");vgs::Frame cloud;cloud.count=26;cloud.active.assign(26,1);cloud.opacity.assign(26,1);
        for (int i=0;i<26;++i) {cloud.position.insert(cloud.position.end(),{i==25 ? 5.f : (i%5)*.01f,i==25 ? 5.f : 1.f,i==25 ? 5.f : (i/5)*.01f});cloud.rotation.insert(cloud.rotation.end(),{0,0,0,1});cloud.scale.insert(cloud.scale.end(),{.01f,.02f,.03f});cloud.colorDc.insert(cloud.colorDc.end(),{.8f,.4f,.2f});}
        vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=2;h.chunks.resize(2);for (int i=0;i<2;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));
        vgs::encodeSequence(h,[&](size_t frame) {auto sample=cloud;if (frame) {sample.position[75]=.025f;sample.position[76]=1;sample.position[77]=.025f;}return packExportFrame(sample,0);},[&](uint64_t at,const uint8_t *data,size_t n) {if (!file.seek(at) || file.write(reinterpret_cast<const char *>(data),n)!=qint64(n)) throw std::runtime_error("Fixture write failed.");},options);file.close();
        Project project;project.asset=source;project.out=1./30;project.modifiers.clear();Modifier purge;purge.id=Project::newId();purge.name="Purge";purge.type=ModifierType::PurgeIsolated;purge.isolation={4,300};project.modifiers.append(purge);
        for (bool sampled:{false,true}) {project.transform.scale=sampled ? QVector3D(1,.8f,1) : QVector3D(1,1,1);const auto output=dir.filePath(sampled ? "sampled.vgs" : "native.vgs");exportCaptureFile(project,output);auto capture=vgsdec::Capture::openFile(output.toStdString());QCOMPARE(capture.setTime(0,true).activeCount,25ull);QCOMPARE(capture.setTime(1./30,true).activeCount,26ull);}
        CaptureWorker worker;QSignalSpy decoded(&worker,&CaptureWorker::decoded);worker.open(source,1,true);worker.decode(0,1,true,project);QCOMPARE(decoded.size(),1);const auto preview=qvariant_cast<FramePtr>(decoded[0][0]);QCOMPARE(preview->points.size(),size_t(26));QCOMPARE(preview->records.size(),size_t(26));QCOMPARE(std::count_if(preview->points.begin(),preview->points.end(),[](const auto &point) {return point.modifierVisibility>.5;}),25);
        project.modifiers[0].enabled=false;worker.decode(0,1,true,project);const auto disabled=qvariant_cast<FramePtr>(decoded[1][0]);QCOMPARE(std::count_if(disabled->points.begin(),disabled->points.end(),[](const auto &point) {return point.modifierVisibility>.5;}),26);
    }
    void mintExportPreservesEditedAttributesAndEmptyFrames() {
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source);
        Project project;project.asset=source;project.out=.08;project.crop().enabled=true;project.transform.position={.2f,0,0};project.captureSettings.shDegree=1;QString error;
        for (bool sampled:{false,true}) {
            project.transform.scale=sampled ? QVector3D(1,.8f,1) : QVector3D(1,1,1);
            const auto reference=dir.filePath(sampled ? "sampled.vgs" : "native.vgs"),output=dir.filePath(sampled ? "sampled.mint" : "native.mint");
            exportCaptureFile(project,reference);const auto result=exportCaptureFile(project,output);QCOMPARE(result.frames,3);QCOMPARE(result.kept,2ull);
            MintFile mint;QVERIFY2(mint.open(output,&error),qPrintable(error));QCOMPARE(mint.frameRate(),25.);QCOMPARE(mint.frameCount(),3);
            MintFile mapped;QVERIFY2(mapped.openReadOnly(output,&error),qPrintable(error));
            auto expected=vgsdec::Capture::openFile(reference.toStdString());
            for (int frame=0;frame<3;++frame) {
                // The MINT runtime converts time to float32. Sample inside each
                // frame to avoid choosing different sides of a chunk boundary.
                const double seconds=(frame+.25)/25.;MintFrame actual;QVERIFY2(mint.decode(seconds,&actual,true,&error),qPrintable(error));const auto &before=expected.setTime(seconds,true);
                MintFrame streamed;std::vector<float> sharedSh;QVERIFY2(mapped.decode(seconds,&streamed,true,&error,&sharedSh),qPrintable(error));
                QCOMPARE(streamed.position,actual.position);QCOMPARE(streamed.rotation,actual.rotation);QCOMPARE(streamed.scale,actual.scale);
                QCOMPARE(streamed.opacity,actual.opacity);QCOMPARE(streamed.colorDc,actual.colorDc);QCOMPARE(streamed.active,actual.active);
                QVERIFY(streamed.shRest.isEmpty());QCOMPARE(sharedSh.size(),size_t(actual.shRest.size()));QVERIFY(std::equal(sharedSh.begin(),sharedSh.end(),actual.shRest.constBegin()));
                QCOMPARE(actual.count,before.splatCount);for (size_t row=0;row<actual.count;++row) {QCOMPARE(actual.active[int(row)],before.active[row]);
                    for (int c=0;c<3;++c) {QVERIFY(std::abs(actual.position[int(row*3+c)]-before.positions[row*3+c])<1e-5f);QVERIFY(std::abs(actual.scale[int(row*3+c)]-before.scales[row*3+c])<1e-5f);QVERIFY(std::abs(actual.colorDc[int(row*3+c)]-before.colors[row*3+c])<1e-5f);}
                    for (int c=0;c<9;++c) QVERIFY(std::abs(actual.shRest[int(row*45+c)]-before.sphericalHarmonics[row*9+c])<1e-5f);
                    for (int c=0;c<4;++c) QVERIFY(std::abs(actual.rotation[int(row*4+c)]-before.rotations[row*4+c])<1e-5f);
                    QVERIFY(std::abs(actual.opacity[int(row)]-before.opacities[row])<1e-5f);
                    for (int c=9;c<45;++c) QCOMPARE(actual.shRest[int(row*45+c)],0.f);
                }
            }
            const auto bytes=mint.bytes();vgs::MintLogicalSource logical(reinterpret_cast<const uint8_t *>(bytes.constData()),size_t(bytes.size()));QCOMPARE(logical.header().frameCount,3ull);
            mapped.close();QVERIFY(!mapped.isOpen());QVERIFY2(mapped.openReadOnly(output,&error),qPrintable(error));
        }
        const auto destination=dir.filePath("cancelled.mint");QFile existing(destination);QVERIFY(existing.open(QIODevice::WriteOnly));existing.write("existing");existing.close();
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(project,destination,[](int value,const QString &) {return value<95;}),std::runtime_error);
        QVERIFY(existing.open(QIODevice::ReadOnly));QCOMPARE(existing.readAll(),QByteArray("existing"));
    }
    void modifiersMatchAcrossNativeAndSampledExportBeforeDespill() {
        vgs::Frame frame;frame.count=4;frame.position={-1.5f,1,0,1.5f,1,0,1.5f,1,0,0,1,0};frame.active={1,1,1,1};frame.opacity={1,1,1,1};
        frame.colorDc={.9f,.1f,.1f,.1f,.1f,.9f,0,1,0,.8f,.8f,.8f};
        for (int i=0;i<4;++i) {frame.rotation.insert(frame.rotation.end(),{0,0,0,1});frame.scale.insert(frame.scale.end(),{.1f,.2f,.3f});}
        Project project;project.modifiers.clear();
        Modifier first;first.id=Project::newId();first.name="First";first.crop.enabled=true;first.crop.radius=.5f;first.crop.height=2;first.crop.transform.position={-1.5f,0,0};
        Modifier second=first;second.id=Project::newId();second.name="Second";second.crop.transform.position={1.5f,0,0};
        Modifier green;green.id=Project::newId();green.name="Green";green.type=ModifierType::RemoveGreen;project.modifiers={first,second,green};project.selectedModifier=green.id;
        project.captureSettings.despill=true;project.captureSettings.recoverSkin=false;
        // Enabled future modifiers leave both export paths unchanged.
        Modifier animate;animate.id=Project::newId();animate.name="Animate";animate.type=ModifierType::AnimateTransform;
        Modifier purge=animate;purge.id=Project::newId();purge.name="Purge";purge.type=ModifierType::PurgeIsolated;
        project.modifiers.insert(0,animate);project.modifiers.insert(0,purge);
        QCOMPARE(bakeExportFrame(frame,project,0).count,2ull);
        auto source=packExportFrame(frame,0);auto processed=source;MintDespillOptions options;options.recoverSkinColour=false;QString error;
        QVERIFY(MintFile::despillLogical(&processed,1./30,options,{},&error));
        ExportResult result;auto edited=editNativeChunk(processed,{0,0,1},project,&result,{},&source);vgs::FrameDecoder decoded(edited);
        auto output=decoded.evaluate(0,false);QCOMPARE(std::count(output.active.begin(),output.active.end(),uint8_t(1)),2);QCOMPARE(result.kept,2ull);QCOMPARE(result.removed,2ull);
        project.modifiers.back().enabled=false;QCOMPARE(bakeExportFrame(frame,project,0).count,3ull);
        project.modifiers[2].enabled=false;QCOMPARE(bakeExportFrame(frame,project,0).count,2ull);
        project.modifiers[3].enabled=false;QCOMPARE(bakeExportFrame(frame,project,0).count,4ull);
    }
    void skinRecoveryProtectsNeutralClothWithSkinLikeDc() {
        const int n=402;MintFrame original,corrected;original.count=corrected.count=n;
        original.active.fill(1,n);original.opacity.fill(1,n);original.position.resize(n*3);original.colorDc.resize(n*3);original.shRest.fill(0,n*45);corrected.colorDc.resize(n*3);
        for (int i=0;i<n;++i) {
            original.position[i*3]=i<400 ? float(i%20)*.01f : .09f;
            original.position[i*3+1]=i<400 ? 1+float(i/20)*.01f : 1.09f;original.position[i*3+2]=i<400 ? 0 : .01f;
            const float colour[3]={.65f,.42f,.39f};for (int c=0;c<3;++c) original.colorDc[i*3+c]=corrected.colorDc[i*3+c]=colour[c];
        }
        for (int i=400;i<n;++i) {corrected.colorDc[i*3]=.55f;corrected.colorDc[i*3+1]=.50f;corrected.colorDc[i*3+2]=.47f;}
        // Both targets have identical skin-like DC; only the cloth has a neutral
        // view-dependent response. Its angular signal must participate in detection.
        const float dc[3]={.65f,.42f,.39f},white[3]={.8f,.8f,.8f};
        for (int c=0;c<3;++c) original.shRest[401*45+5*3+c]=2.3f*(white[c]-dc[c])/.6307831305f;
        QVector<float> deltas;QVERIFY(mintSkinRecovery(original,corrected,&deltas,{}));
        QVERIFY(deltas[400*3]>.05f);
        for (int c=0;c<3;++c) QCOMPARE(deltas[401*3+c],0.f);
        original.shRest.clear();QVERIFY(mintSkinRecovery(original,corrected,&deltas,{}));QVERIFY(deltas[401*3]>.05f);
    }
    void skinRecoveryNeverTintsPastTheSourceColour() {
        // Red and white cloth beside a face passes for skin once despilled; the skin next to it
        // may only move back towards its own source colour, not take the cloth's pink.
        const int n=401;MintFrame original,corrected;original.count=corrected.count=n;
        original.active.fill(1,n);original.opacity.fill(1,n);original.position.resize(n*3);original.colorDc.resize(n*3);corrected.colorDc.resize(n*3);
        for (int i=0;i<n;++i) {
            original.position[i*3]=i<400 ? float(i%20)*.01f : .09f;
            original.position[i*3+1]=i<400 ? 1+float(i/20)*.01f : 1.09f;original.position[i*3+2]=i<400 ? 0 : .01f;
            const float cloth[3]={.75f,.35f,.33f},skin[3]={.70f,.52f,.42f},despilled[3]={.70f,.50f,.42f};
            for (int c=0;c<3;++c) {original.colorDc[i*3+c]=i<400 ? cloth[c] : skin[c];corrected.colorDc[i*3+c]=i<400 ? cloth[c] : despilled[c];}
        }
        QVector<float> deltas;QVERIFY(mintSkinRecovery(original,corrected,&deltas,{}));
        QCOMPARE(deltas[400*3],0.f);QCOMPARE(deltas[400*3+2],0.f);
        QVERIFY(deltas[400*3+1]>=0 && deltas[400*3+1]<=.02f);
    }
    void fringeRecoveryRecoloursOnlyTranslucentMagenta() {
        // A dark brown opaque patch (hair) with, on it: a translucent magenta splat (the
        // fringe), an opaque magenta one, a translucent pink one (lips) and a translucent
        // reddish one; and apart, an opaque violet patch (a garment) with a translucent
        // splat of its own colour at its edge.
        const int patch=100,n=2*patch+5;MintFrame f;f.count=n;
        f.active.fill(1,n);f.opacity.fill(.9f,n);f.position.resize(n*3);f.colorDc.resize(n*3);
        auto set=[&](int i,float x,float y,const float c[3],float opacity) {
            f.position[i*3]=x;f.position[i*3+1]=y;f.position[i*3+2]=0;f.opacity[i]=opacity;for (int k=0;k<3;++k) f.colorDc[i*3+k]=c[k];};
        const float hair[3]={.22f,.15f,.12f},violet[3]={.45f,.20f,.55f},magenta[3]={.31f,.14f,.26f},pink[3]={.62f,.32f,.34f},reddish[3]={.5f,.3f,.2f};
        for (int i=0;i<patch;++i) {set(i,float(i%10)*.005f,1+float(i/10)*.005f,hair,.9f);set(patch+i,1+float(i%10)*.005f,1+float(i/10)*.005f,violet,.9f);}
        const int fringe=2*patch,opaqueMagenta=fringe+1,lips=fringe+2,red=fringe+3,garmentEdge=fringe+4;
        set(fringe,.02f,1.02f,magenta,.12f);set(opaqueMagenta,.03f,1.03f,magenta,.9f);set(lips,.02f,1.03f,pink,.12f);
        set(red,.03f,1.02f,reddish,.12f);set(garmentEdge,1.02f,1.02f,violet,.12f);
        QVector<float> d;QVERIFY(mintFringeRecovery(f,&d,{}));
        // The fringe moves most of the way to the hair's colour.
        for (int k=0;k<3;++k) QVERIFY2(std::abs(f.colorDc[fringe*3+k]+d[fringe*3+k]-hair[k])<.03f,qPrintable(QString::number(d[fringe*3+k])));
        for (int i:{opaqueMagenta,lips,red,garmentEdge}) for (int k=0;k<3;++k) QVERIFY2(std::abs(d[i*3+k])<1e-4f,qPrintable(QStringLiteral("splat %1").arg(i)));
        for (int i=0;i<2*patch;++i) for (int k=0;k<3;++k) QCOMPARE(d[i*3+k],0.f);
    }
    void colourProcessingDiagnostics() {
        const QString path=qEnvironmentVariable("EDITOR_DIAGNOSE_PROJECT");if (path.isEmpty()) QSKIP("Set EDITOR_DIAGNOSE_PROJECT for colour processing diagnostics.");
        Project p;QString error;QVERIFY2(Project::read(path,&p,&error),qPrintable(error));
        MintFile raw,full,noSkin;QVERIFY(raw.open(p.asset,&error));QVERIFY(full.open(p.asset,&error));QVERIFY(noSkin.open(p.asset,&error));
        MintDespillOptions options;options.strength=p.captureSettings.despillStrength;options.greenGain=p.captureSettings.greenGain;options.viewChromaScale=p.captureSettings.viewChromaScale;
        options.recoverSkinColour=true;QVERIFY2(full.despill(options,{},&error),qPrintable(error));options.recoverSkinColour=false;QVERIFY2(noSkin.despill(options,{},&error),qPrintable(error));
        const auto eye=p.transform.matrix().inverted().map(p.camera.viewMatrix().inverted().map({0,0,0}));
        auto rgb=[&](const MintFrame &frame,size_t row) {
            const auto d=(QVector3D(frame.position[row*3],frame.position[row*3+1],frame.position[row*3+2])-eye).normalized();auto b=basis({d.x(),d.y(),d.z()});std::array<float,3> result;
            for (int channel=0;channel<3;++channel) {double value=frame.colorDc[row*3+channel];for (int k=0;k<15;++k) value+=b[k+1]*frame.shRest[row*45+k*3+channel];result[channel]=float(std::clamp(value,0.,1.));}return result;
        };
        for (double time:{0.,.5}) {
            MintFrame before,after,withoutSkin;QVERIFY(raw.decode(time,&before,true,&error));QVERIFY(full.decode(time,&after,true,&error));QVERIFY(noSkin.decode(time,&withoutSkin,true,&error));
            size_t white=0,redFull=0,redNoSkin=0,skinChanges=0;double fullMaximum=0,noSkinMaximum=0;std::vector<std::pair<float,size_t>> largest;
            for (size_t row=0;row<before.count;++row) {
                if (!before.active[row] || before.opacity[row]<.1f) continue;
                const auto position=p.transform.matrix().map({before.position[row*3],before.position[row*3+1],before.position[row*3+2]});
                if (position.y()<.3 || position.y()>1.6 || !p.crop().contains(position)) continue;
                const auto original=rgb(before,row),processed=rgb(after,row),plain=rgb(withoutSkin,row);
                const float low=std::min({original[0],original[1],original[2]}),high=std::max({original[0],original[1],original[2]});
                if (low<.35f || high-low>.12f) continue;++white;
                const float change=(processed[0]-.5f*(processed[1]+processed[2]))-(original[0]-.5f*(original[1]+original[2]));
                const float changeNoSkin=(plain[0]-.5f*(plain[1]+plain[2]))-(original[0]-.5f*(original[1]+original[2]));
                if (change>.04f) ++redFull;if (changeNoSkin>.04f) ++redNoSkin;
                if (std::abs(processed[0]-plain[0])+std::abs(processed[1]-plain[1])+std::abs(processed[2]-plain[2])>.01f) ++skinChanges;
                fullMaximum=std::max(fullMaximum,double(change));noSkinMaximum=std::max(noSkinMaximum,double(changeNoSkin));largest.push_back({change,row});
            }
            if (QFileInfo(p.asset).fileName()=="THE4DSCANNER_CAPT1_Oussama_Sonia_hablando__0_30.mint" && before.count>144954) {
                const auto protectedColour=rgb(after,144954),withoutRecovery=rgb(withoutSkin,144954);
                for (int c=0;c<3;++c) QVERIFY(std::abs(protectedColour[c]-withoutRecovery[c])<1e-6f);
                QVERIFY(std::max({protectedColour[0],protectedColour[1],protectedColour[2]})-std::min({protectedColour[0],protectedColour[1],protectedColour[2]})<.025f);
                qInfo("Reported crease row 144954: protected RGB %.4f %.4f %.4f",protectedColour[0],protectedColour[1],protectedColour[2]);
            }
            std::sort(largest.begin(),largest.end(),std::greater<std::pair<float,size_t>>());
            qInfo("t=%.2f white=%llu red(full/no skin)=%llu/%llu max=%.5f/%.5f skinChanges=%llu",time,qulonglong(white),qulonglong(redFull),qulonglong(redNoSkin),fullMaximum,noSkinMaximum,qulonglong(skinChanges));
            for (size_t i=0;i<std::min(size_t(5),largest.size());++i) {
                const auto row=largest[i].second;const auto a=rgb(before,row),b=rgb(after,row),c=rgb(withoutSkin,row);
                qInfo("row=%llu xyz=%.5f %.5f %.5f original=%.4f %.4f %.4f despill=%.4f %.4f %.4f noSkin=%.4f %.4f %.4f",qulonglong(row),before.position[row*3],before.position[row*3+1],before.position[row*3+2],a[0],a[1],a[2],b[0],b[1],b[2],c[0],c[1],c[2]);
            }
        }
    }
    void nativeRotationKeepsCovarianceAndSh_data() {
        QTest::addColumn<bool>("reflection");QTest::newRow("rotation")<<false;QTest::newRow("reflection")<<true;
    }
    void nativeRotationKeepsCovarianceAndSh() {
        QFETCH(bool,reflection);auto source=temporalFixture(true);vgs::FrameDecoder original(source);Project p;
        p.transform.position={.2f,.3f,.4f};p.transform.rotation={18,35,-12};p.transform.scale=reflection ? QVector3D(-1.5f,-1.5f,-1.5f) : QVector3D(1.5f,1.5f,1.5f);
        QVERIFY(supportsNativeTransform(p));ExportResult result;
        const auto edited=editNativeChunk(source,{0,0,6},p,&result,{});vgs::FrameDecoder output(edited);
        Eigen::Matrix3d a;auto m=p.transform.matrix();for (int i=0;i<3;++i) for (int j=0;j<3;++j) a(i,j)=m(i,j);
        for (int tick=0;tick<6;++tick) {
            auto before=original.evaluate(tick/6.,true),after=output.evaluate(tick/6.,true);QCOMPARE(after.count,before.count);
            for (size_t row=0;row<before.count;row+=100) {
                auto world=m.map({before.position[row*3],before.position[row*3+1],before.position[row*3+2]});
                QVERIFY((QVector3D(after.position[row*3],after.position[row*3+1],after.position[row*3+2])-world).length()<3e-5f);
                const Eigen::Matrix3d expected=a*covariance(before.rotation.data()+row*4,before.scale.data()+row*3)*a.transpose();
                QVERIFY((covariance(after.rotation.data()+row*4,after.scale.data()+row*3)-expected).norm()<.001);
            }
            for (int direction=0;direction<20;++direction) {
                QVector3D world=QVector3D(std::sin(direction*.7f),std::cos(direction*.3f),std::sin(direction*1.3f)).normalized();auto local=m.inverted().mapVector(world).normalized();
                for (int channel=0;channel<3;++channel) QVERIFY(std::abs(colour(after,{world.x(),world.y(),world.z()},channel)-colour(before,{local.x(),local.y(),local.z()},channel))<1e-4);
            }
        }
        QVERIFY(!result.notes.isEmpty());
    }
    void nativeTemporalCropTrimAndRepeatedVisibility_data() {QTest::addColumn<bool>("residual");QTest::newRow("residual")<<true;QTest::newRow("direct")<<false;}
    void nativeTemporalCropTrimAndRepeatedVisibility() {
        QFETCH(bool,residual);auto source=temporalFixture(residual);vgs::FrameDecoder reference(source);Project project;
        project.transform.position={.25f,0,0};project.crop().enabled=true;project.crop().radius=1;project.crop().height=2;
        for (auto plan:{NativeChunkPlan{0,0,6},NativeChunkPlan{0,1,4}}) {
            ExportResult result;auto edited=editNativeChunk(source,plan,project,&result,{});vgs::FrameDecoder output(edited);
            quint64 kept=0,removed=0;
            for (int tick=0;tick<plan.intervals;++tick) {
                auto original=reference.evaluate((plan.first+tick)/6.,true),actual=output.evaluate(tick/double(plan.intervals),true);
                std::vector<size_t> expectedRows,actualRows;
                for (size_t row=0;row<original.count;++row) if (original.active[row]) {
                    auto world=project.transform.matrix().map({original.position[row*3],original.position[row*3+1],original.position[row*3+2]});
                    if (project.crop().contains(world)) {expectedRows.push_back(row);++kept;} else ++removed;
                }
                for (size_t row=0;row<actual.count;++row) if (actual.active[row]) actualRows.push_back(row);
                QCOMPARE(actualRows.size(),expectedRows.size());
                for (size_t j=0;j<actualRows.size();++j) {
                    const size_t row=actualRows[j],expected=expectedRows[j];const auto world=project.transform.matrix().map({original.position[expected*3],original.position[expected*3+1],original.position[expected*3+2]});
                    QVERIFY((QVector3D(actual.position[row*3],actual.position[row*3+1],actual.position[row*3+2])-world).length()<3e-5f);
                    for (int k=0;k<45;++k) QCOMPARE(actual.shRest[row*45+k],original.shRest[expected*45+k]);
                    for (int k=0;k<3;++k) {QCOMPARE(actual.colorDc[row*3+k],original.colorDc[expected*3+k]);QCOMPARE(actual.scale[row*3+k],original.scale[expected*3+k]);}
                }
            }
            QCOMPARE(result.kept,kept);QCOMPARE(result.removed,removed);
            QVERIFY(edited.groups[1].splats<source.groups[1].splats);QCOMPARE(edited.groups[1].intervals,uint64_t(plan.intervals));
        }
    }
    void nativeRangedCropActsOnItsFramesOnly() {
        auto source=temporalFixture(true);vgs::FrameDecoder reference(source);Project project;
        // A crop keeping the group at x=0, on frames 2 and 3 only: before and after, all stays.
        auto &m=*project.modifier();m.crop.enabled=true;m.crop.transform.position={0,0,0};m.crop.radius=m.crop.radiusZ=1;m.crop.height=2;m.start=2;m.end=3;
        QVERIFY(project.hasTimedRemoval());
        const NativeChunkPlan plan{0,0,6};ExportResult result;auto edited=editNativeChunk(source,plan,project,&result,{},nullptr,nullptr,plan.first);vgs::FrameDecoder output(edited);
        std::vector<size_t> counts;
        for (int tick=0;tick<plan.intervals;++tick) {
            auto original=reference.evaluate(tick/6.,true),actual=output.evaluate(tick/double(plan.intervals),true);
            const CompiledModifiers at(project.modifiersAtFrame(tick));size_t expected=0,actualCount=0;
            for (size_t row=0;row<original.count;++row) if (original.active[row] && at.keepsPosition({original.position[row*3],original.position[row*3+1],original.position[row*3+2]})) ++expected;
            for (size_t row=0;row<actual.count;++row) if (actual.active[row]) ++actualCount;
            QCOMPARE(actualCount,expected);counts.push_back(actualCount);
        }
        QVERIFY(counts[2]<counts[1] && counts[3]<counts[4] && counts[0]==counts[1]);
    }
    void rangedModifiersAreSampledAndTheirSoundFades() {
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,5);
        Project project;project.asset=source;project.in=0;project.out=4./25;project.time=0;project.modifiers.clear();
        Modifier colour;colour.id=Project::newId();colour.name="Grade";colour.type=ModifierType::Colour;colour.colourExposure=1;colour.start=2;colour.fadeIn=2;
        project.modifiers={colour};project.selectedModifier=colour.id;
        const auto result=exportCaptureFile(project,dir.filePath("graded.vgs"));
        QVERIFY2(result.notes.contains("A modifier acts on part of the timeline only, so the export is sampled frame by frame."),qPrintable(result.notes.join('\n')));
        if (ffmpegPath().isEmpty()) QSKIP("No ffmpeg beside the tests (tools/ffmpeg.exe).");
        // A track heard from 0.2 s to 0.6 s, fading in and out: the soundtrack keeps its length.
        writeTone(dir.filePath("tone.wav"),1,440);
        AudioInput input{dir.filePath("tone.wav"),0,1,false};input.from=.2;input.to=.6;input.fadeIn=.1;input.fadeOut=.1;
        const auto mixed=mixAudioAac({input},1.);QVERIFY(std::abs(m4aSeconds(mixed)-1)<.03);
    }
    void nativeAnimatedCropKeepsWhatItContainsAtEachSample() {
        auto source=temporalFixture(true);vgs::FrameDecoder reference(source);Project project;
        auto &m=*project.modifier();m.crop.enabled=true;CropVolume a=m.crop,b=m.crop;
        // The fixture's splats sit at x=0 and x=3: the crop travels from one group to the other.
        a.transform.position={0,0,0};a.radius=a.radiusZ=1;a.height=2;b=a;b.transform.position={3,0,0};
        m.cropAnimation.setKey(0,a);m.cropAnimation.setKey(5,b);m.cropAnimation.animated=true;
        for (auto plan:{NativeChunkPlan{0,0,6},NativeChunkPlan{0,1,4}}) {
            ExportResult result;auto edited=editNativeChunk(source,plan,project,&result,{},nullptr,nullptr,plan.first);vgs::FrameDecoder output(edited);
            std::vector<size_t> firstKept,lastKept;
            for (int tick=0;tick<plan.intervals;++tick) {
                auto original=reference.evaluate((plan.first+tick)/6.,true),actual=output.evaluate(tick/double(plan.intervals),true);
                const CompiledModifiers at(project.modifiersAtFrame(plan.first+tick));std::vector<size_t> expected;size_t actualCount=0;
                for (size_t row=0;row<original.count;++row) if (original.active[row] && at.keepsPosition({original.position[row*3],original.position[row*3+1],original.position[row*3+2]})) expected.push_back(row);
                for (size_t row=0;row<actual.count;++row) if (actual.active[row]) ++actualCount;
                QCOMPARE(actualCount,expected.size());
                if (tick==0) firstKept=expected;
                lastKept=expected;
            }
            // The crop really moved: what it keeps at the first and last sample differs.
            QVERIFY(firstKept!=lastKept);
        }
    }
    void reportedProjectStaysSmallerThanMint() {
        const QString path=qEnvironmentVariable("EDITOR_TEST_PROJECT");if (path.isEmpty()) QSKIP("Set EDITOR_TEST_PROJECT to verify a reported export-size regression.");
        Project project;QString error;QVERIFY2(Project::read(path,&project,&error),qPrintable(error));QVERIFY(supportsNativeTransform(project));
        QTemporaryDir dir;const QString output=dir.filePath("fixed.vgs");ExportResult result;
        try {result=exportCaptureFile(project,output);} catch (const std::exception &e) {QFAIL(e.what());}
        QVERIFY(QFileInfo(output).size()<QFileInfo(project.asset).size());auto verified=vgsdec::Capture::openFile(output.toStdString());
        QCOMPARE(verified.frameCount(),uint64_t(result.frames));QVERIFY(verified.chunkCount()<verified.frameCount());
        MintFile original;QVERIFY2(original.open(project.asset,&error),qPrintable(error));quint64 samples=0;
        if (project.captureSettings.despill) {
            MintDespillOptions options;options.strength=project.captureSettings.despillStrength;options.greenGain=project.captureSettings.greenGain;
            options.viewChromaScale=project.captureSettings.viewChromaScale;options.recoverSkinColour=project.captureSettings.recoverSkin;
            QVERIFY2(original.despill(options,{},&error),qPrintable(error));
        }
        const double fps=original.frameRate();const int first=int(std::round(project.in*fps));
        for (int frame=0;frame<result.frames;++frame) {
            MintFrame reference;QVERIFY2(original.decode((first+frame)/fps,&reference,true,&error),qPrintable(error));std::vector<size_t> expected;
            for (size_t row=0;row<reference.count;++row) if (reference.active[row] && project.crop().contains(project.transform.matrix().map({reference.position[row*3],reference.position[row*3+1],reference.position[row*3+2]}))) expected.push_back(row);
            const auto &actual=verified.setTime(frame/fps,true);QCOMPARE(actual.activeCount,uint64_t(expected.size()));samples+=actual.activeCount;size_t next=0;
            for (size_t row=0;row<actual.splatCount;++row) if (actual.active[row]) {
                const size_t sourceRow=expected[next++];
                const auto position=project.transform.matrix().map({reference.position[sourceRow*3],reference.position[sourceRow*3+1],reference.position[sourceRow*3+2]});
                QVERIFY((QVector3D(actual.positions[row*3],actual.positions[row*3+1],actual.positions[row*3+2])-position).length()<3e-5f);
                if (project.transform.rotation==QVector3D() && project.transform.scale==QVector3D(1,1,1)) {
                    for (int channel=0;channel<3;++channel) QVERIFY(std::abs(actual.colors[row*3+channel]-reference.colorDc[sourceRow*3+channel])<2e-6f);
                    for (int coefficient=0;coefficient<actual.shCoefficients;++coefficient) for (int channel=0;channel<3;++channel)
                        QCOMPARE(actual.sphericalHarmonics[(row*actual.shCoefficients+coefficient)*3+channel],reference.shRest[sourceRow*45+coefficient*3+channel]);
                }
                auto crop=project.crop();crop.radius+=1e-5f;crop.height+=1e-5f;crop.transform.position.setY(crop.transform.position.y()-1e-5f);
                QVERIFY(crop.contains({actual.positions[row*3],actual.positions[row*3+1],actual.positions[row*3+2]}));
            }
        }
        QCOMPARE(samples,result.kept);
    }
    void cropUsesWorldAndKeepsZeroOpacity() {
        auto f=sample();Project p;p.transform.position={-2,0,0};p.crop().enabled=true;p.crop().radius=1.1f;p.crop().height=2;
        auto result=bakeExportFrame(f,p,3);QCOMPARE(result.count,1ull);QCOMPARE(result.opacity.front(),0.f);QCOMPARE(result.position.front(),1.f);
        QCOMPARE(p.crop().transform.position,QVector3D());QCOMPARE(f.count,3ull);QCOMPARE(f.position[0],0.f);
        p.crop().shape=CropShape::Box;p.crop().width=3;p.crop().depth=2;p.crop().transform.rotation={0,45,0};
        result=bakeExportFrame(f,p,3);QCOMPARE(result.count,1ull);
        p.transform.position={0,0,0};result=bakeExportFrame(f,p,3);QCOMPARE(result.count,1ull);QCOMPARE(result.opacity[0],.7f);
    }
    void affineCovarianceAndReflections() {
        auto f=sample();f.active={1,0,0};Project p;p.transform.rotation={35,70,15};p.transform.scale={-2,.5f,3};p.transform.shear={.2f,.3f,-.4f};
        auto baked=bakeExportFrame(f,p,3);auto matrix=p.transform.matrix();Eigen::Matrix3d a;
        for (int i=0;i<3;++i) for (int j=0;j<3;++j) a(i,j)=matrix(i,j);
        Eigen::Matrix3d expected=a*covariance(f.rotation.data(),f.scale.data())*a.transpose();
        QVERIFY((covariance(baked.rotation.data(),baked.scale.data())-expected).norm()<1e-6);
        p.transform.scale={0,1,1};QVERIFY_EXCEPTION_THROWN(bakeExportFrame(f,p,3),std::runtime_error);
    }
    void shRotatesWithCapture() {
        auto f=sample();f.active={1,0,0};Project p;p.transform.rotation={27,-39,84};p.transform.scale={2,2,2};
        auto baked=bakeExportFrame(f,p,3);auto inverse=p.transform.matrix().inverted();
        for (int i=0;i<40;++i) {
            QVector3D world=QVector3D(std::sin(i*.7f),std::cos(i*.3f),std::sin(i*1.3f)).normalized();auto local=inverse.mapVector(world).normalized();
            for (int c=0;c<3;++c) QVERIFY(std::abs(colour(baked,{world.x(),world.y(),world.z()},c)-colour(f,{local.x(),local.y(),local.z()},c))<2e-6);
        }
    }
    void parallelSourceMemoryDiagnostics() {
        const QString source=qEnvironmentVariable("EDITOR_PARALLEL_SOURCE");
        if (source.isEmpty()) QSKIP("Set EDITOR_PARALLEL_SOURCE to inspect chunk memory estimates.");
        MintFile input;QString error;QVERIFY2(input.open(source,&error),qPrintable(error));
        uint64_t smallest=UINT64_MAX,largest=0;
        for (const auto &chunk:input.chunks()) {
            uint64_t bytes=0,splats=0;
            for (const auto &block:chunk.blocks) {
                if (block.type==1) splats+=block.splats;
                for (const auto &array:block.arrays) bytes+=array.size;
            }
            const uint64_t estimate=6*bytes+128*splats+(1ull<<20);
            smallest=std::min(smallest,estimate);largest=std::max(largest,estimate);
        }
        qInfo("chunks=%lld estimated MiB min=%.1f max=%.1f; 1-GiB jobs=%llu 8-GiB jobs=%llu",
              qlonglong(input.chunks().size()),smallest/1048576.,largest/1048576.,
              qulonglong((1ull<<30)/largest),qulonglong((8ull<<30)/largest));
    }
    void parallelEncodingPreservesBytesAndCallbackThread() {
        constexpr size_t count=12;
        vgs::Header header;header.frameCount=header.durationTicks=count;header.timeDenominator=30;header.createdMillis=1234;
        header.chunks.resize(count);for (size_t i=0;i<count;++i) {header.chunks[i].startTick=i;header.chunks[i].intervals=1;}
        const auto caller=std::this_thread::get_id();
        for (int degree:{0,1,2,3}) for (bool raw:{false,true}) {
            header.shDegree=uint32_t(degree);
            // `reuse` keeps what the measuring pass prepared for the writing pass, and
            // `onWorkers` lets the provider answer from the chunk workers. Both change how
            // often and from where it is asked; neither may change a byte of the result,
            // which is what every case below is compared against.
            auto encode=[&](uint32_t threads,uint64_t budget,uint64_t reuse,bool onWorkers) {
                vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=degree;options.chunkThreads=threads;options.chunkMemoryBudget=budget;
                options.compression=raw ? vgs::Compression::None : vgs::Compression::Auto;
                options.preparedCacheBudget=reuse;options.threadSafeProvider=onWorkers;
                vgs::Bytes bytes;int doneBefore=0;
                std::mutex askedMutex;std::vector<size_t> asked;
                auto onCaller=[&] {if (std::this_thread::get_id()!=caller) throw std::runtime_error("Callback moved to worker thread.");};
                vgs::encodeSequence(header,[&](size_t index) {
                    // The sink and the progress callback never leave the caller's thread;
                    // the provider only does when it has said it may.
                    if (!onWorkers) onCaller();
                    {std::lock_guard<std::mutex> guard(askedMutex);asked.push_back(index);}
                    auto frame=sample();frame.colorDc[0]=float(index)*.035f;return packExportFrame(frame,degree);
                },[&](uint64_t offset,const uint8_t *data,size_t size) {
                    onCaller();bytes.resize(std::max(bytes.size(),size_t(offset)+size));std::copy_n(data,size,bytes.data()+offset);
                },options,[&](int done,int total) {
                    onCaller();if (done<doneBefore || total!=2*count) throw std::runtime_error("Progress moved backwards.");doneBefore=done;return true;
                });
                // Every chunk is asked for once per pass that needs it: twice when nothing
                // is kept, once when the writing pass reuses what the measuring pass has.
                const size_t passes=reuse ? 1 : 2;
                if (asked.size()!=passes*count || doneBefore!=2*count) throw std::runtime_error([&]{std::string order;for (size_t i:asked) order+=std::to_string(i)+" ";return "Incomplete callbacks: asked "+order+"("+std::to_string(asked.size())+" of "+std::to_string(passes*count)+"), progress "+std::to_string(doneBefore);}());
                // Chunks are taken in index order even when several are being prepared at
                // once, because that is what decides model selection and file layout.
                if (!onWorkers) for (size_t i=0;i<asked.size();++i)
                    if (asked[i]!=i%count) throw std::runtime_error("Provider order changed.");
                std::vector<size_t> seen=asked;std::sort(seen.begin(),seen.end());
                for (size_t i=0;i<seen.size();++i)
                    if (seen[i]!=i/passes) throw std::runtime_error("A chunk was prepared the wrong number of times.");
                return bytes;
            };
            // What the callbacks throw says which contract broke; let it be read.
            try {
                const auto serial=encode(1,uint64_t(1)<<30,0,false);
                QVERIFY(serial==encode(8,uint64_t(1)<<30,0,false));
                QVERIFY(serial==encode(8,1,0,false)); // a single oversized job still makes progress
                QVERIFY(serial==encode(8,uint64_t(1)<<30,uint64_t(1)<<30,false)); // the writing pass reuses chunks
                QVERIFY(serial==encode(8,uint64_t(1)<<30,uint64_t(1)<<30,true));  // prepared on the workers
                QVERIFY(serial==encode(8,uint64_t(1)<<30,0,true));                // on the workers, nothing kept
            } catch (const std::exception &failure) {QFAIL(failure.what());}
        }
    }
    void parallelEncodingCancelsAndPropagatesFailures() {
        constexpr size_t count=12;vgs::Header header;header.frameCount=header.durationTicks=count;header.chunks.resize(count);
        for (size_t i=0;i<count;++i) {header.chunks[i].startTick=i;header.chunks[i].intervals=1;}
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.chunkThreads=8;
        for (int failure=0;failure<5;++failure) {
            bool signedOutput=false;int writes=0;options.signer.sign=[&](const uint8_t *,size_t) {signedOutput=true;return vgs::Signature{};};
            auto provider=[&](size_t i) {
                if (failure==1 && i==3) throw std::runtime_error("provider failed");
                auto chunk=packExportFrame(sample(),3);
                if (failure==3 && i==2) { // schema accepted by provider; worker rejects coding
                    for (auto &p:chunk.pages) if (p.descriptor.attribute==vgs::Sh0Lut) p.descriptor.attribute=vgs::MotionSamples;
                }
                return chunk;
            };
            auto sink=[&](uint64_t,const uint8_t *,size_t) {if (++writes>1 && failure==2) throw std::runtime_error("sink failed");};
            QVERIFY_EXCEPTION_THROWN(vgs::encodeSequence(header,provider,sink,options,[&](int done,int) {
                return (failure!=0 || done<2) && (failure!=4 || done<int(count)+2);
            }),std::runtime_error);
            QVERIFY(!signedOutput);
        }
    }
    void neutralColourModifierPreservesDespill() {
        // A rare R value must survive a neutral Colour modifier. Rebuilding the
        // shared LUT by frequency drops it and makes this neutral-green boundary
        // splat green, even though every input splat satisfies G <= (R+B)/2.
        auto chunk=temporalFixture(false);
        for (auto &page:chunk.pages) {
            if (page.descriptor.attribute==vgs::Sh0Trajectories || page.descriptor.attribute==vgs::ShStaticBook || page.descriptor.attribute==vgs::ShTemporalBook)
                std::fill(page.bytes.begin(),page.bytes.end(),0);
            if (page.descriptor.attribute==vgs::Sh0Lut) {
                for (size_t i=0;i<page.bytes.size()/2;++i) {
                    const qfloat16 value(i==0 ? -1.f : i==1 ? 0.f : i==2 ? .5f : 1.f);
                    uint16_t bits;std::memcpy(&bits,&value,2);page.bytes[2*i]=uint8_t(bits);page.bytes[2*i+1]=uint8_t(bits>>8);
                }
            }
            if (page.descriptor.attribute==vgs::Sh0Base) {
                for (size_t i=0;i<page.bytes.size()/3;++i) for (int c=0;c<3;++c) page.bytes[3*i+c]=uint8_t(i%3);
                page.bytes[0]=3;page.bytes[1]=1;page.bytes[2]=0;
            }
        }
        Project p;p.modifiers.clear();Modifier colour;colour.id=Project::newId();colour.type=ModifierType::Colour;
        colour.colourDespill=Modifier::DespillOnExport;p.modifiers={colour};
        const auto before=vgs::FrameDecoder(chunk).evaluate(0,true);
        const auto after=vgs::FrameDecoder(editNativeChunk(chunk,{0,0,6},p,nullptr,{})).evaluate(0,true);
        for (size_t i=0;i<before.colorDc.size();++i) QCOMPARE(after.colorDc[i],before.colorDc[i]);
        QVERIFY(after.shRest==before.shRest);
    }
    void despillRoundTripAllShDegrees_data() {
        QTest::addColumn<int>("degree");QTest::addColumn<bool>("sampled");
        for (int degree=0;degree<=3;++degree) for (bool sampled:{false,true})
            QTest::newRow(qPrintable(QString("SH%1-%2").arg(degree).arg(sampled ? "sampled" : "native")))<<degree<<sampled;
    }
    void despillRoundTripAllShDegrees() {
        QFETCH(int,degree);QFETCH(bool,sampled);
        auto chunk=temporalFixture(false);
        // Signed, time-varying SH in both dictionaries: a DC-only test cannot
        // detect angular leaks, especially when a basis term changes sign.
        for (auto &page:chunk.pages) if (page.descriptor.attribute==vgs::ShStaticBook || page.descriptor.attribute==vgs::ShTemporalBook)
            for (size_t i=0;i<page.bytes.size()/2;++i) {
                const qfloat16 value(float(std::sin(double(i)*.71+page.descriptor.attribute)*.7));
                uint16_t bits;std::memcpy(&bits,&value,2);page.bytes[2*i]=uint8_t(bits);page.bytes[2*i+1]=uint8_t(bits>>8);
            }
        QTemporaryDir directory;const QString source=directory.filePath("source.vgs"),output=directory.filePath("output.vgs");
        vgs::Header header;header.frameCount=header.durationTicks=6;header.timeDenominator=30;header.chunks.resize(1);header.chunks[0].intervals=6;
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=3;
        QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));
        vgs::encodeSequence(header,[&](size_t) {return chunk;},[&](uint64_t offset,const uint8_t *bytes,size_t count) {
            if (!file.seek(qint64(offset)) || file.write(reinterpret_cast<const char *>(bytes),qint64(count))!=qint64(count)) throw std::runtime_error("Cannot write fixture.");
        },options);file.close();
        Project project;project.asset=source;project.in=0;project.out=5./30;project.modifiers.clear();project.captureSettings.shDegree=degree;
        if (sampled) project.transform.scale={1,.8f,1};
        Modifier spill;spill.id=Project::newId();spill.type=ModifierType::Colour;spill.colourDespill=Modifier::DespillOnExport;
        project.modifiers={spill};exportCaptureFile(project,output);
        auto capture=vgsdec::Capture::openFile(output.toStdString());QCOMPARE(capture.shDegree(),degree);
        double worst=0;
        for (double sample:{0.,.25,1.5,2.75,4.,5.}) {
            const auto &frame=capture.setTime(sample/30,true);
            for (int x=-1;x<=1;++x) for (int y=-1;y<=1;++y) for (int z=-1;z<=1;++z) if (x || y || z) {
                const auto b=basis(Eigen::Vector3d(x,y,z).normalized());
                for (size_t row=0;row<frame.splatCount;++row) if (frame.active[row] && frame.opacities[row]>.01f) {
                    double rgb[3]={frame.colors[row*3],frame.colors[row*3+1],frame.colors[row*3+2]};
                    for (int k=0;k<frame.shCoefficients;++k) for (int c=0;c<3;++c) rgb[c]+=b[k+1]*frame.sphericalHarmonics[(row*frame.shCoefficients+k)*3+c];
                    worst=std::max(worst,rgb[1]-.5*(rgb[0]+rgb[2]));
                }
            }
        }
        QVERIFY2(worst<.001,qPrintable(QString("Angular green residual: %1").arg(worst,0,'g',9)));
    }
    void despillReportedCaptureDiagnostics() {
        const QString path=qEnvironmentVariable("EDITOR_DESPILL_TASK");
        if (path.isEmpty()) QSKIP("Set EDITOR_DESPILL_TASK to audit a reported export.");
        ExportTask task;QString error;QVERIFY2(readExportTask(path,&task,&error),qPrintable(error));
        QTemporaryDir temporary;
        const QString output=qEnvironmentVariable("EDITOR_DESPILL_OUTPUT",temporary.filePath("corrected.vgs"));
        QVERIFY(QFileInfo(output).absoluteFilePath()!=QFileInfo(task.output).absoluteFilePath());
        exportCaptureFile(task.project,output);
        std::vector<Eigen::Matrix<double,16,1>> directions;
        for (int x=-1;x<=1;++x) for (int y=-1;y<=1;++y) for (int z=-1;z<=1;++z)
            if (x || y || z) directions.push_back(basis(Eigen::Vector3d(x,y,z).normalized()));
        for (const auto &file:{task.output,output}) {
            auto capture=vgsdec::Capture::openFile(file.toStdString());
            size_t tested=0,dcGreen=0,angularGreen=0,angularDominant=0;double worst=0,dcWorst=0;
            for (double fraction:{0.,.17,.34,.51,.68,.85}) {
                const auto &f=capture.setTime(capture.duration()*fraction,true);
                for (size_t row=0;row<f.splatCount;++row) {
                    if (!f.active[row] || f.opacities[row]<.01f) continue;
                    ++tested;const float *dc=f.colors+row*3;
                    const double excess=dc[1]-.5*(dc[0]+dc[2]);dcWorst=std::max(dcWorst,excess);dcGreen+=excess>.001;
                    double peak=-1e10,dominant=-1e10;
                    for (const auto &b:directions) {
                        double rgb[3]={dc[0],dc[1],dc[2]};
                        for (int k=0;k<f.shCoefficients;++k) for (int c=0;c<3;++c)
                            rgb[c]+=b[k+1]*f.sphericalHarmonics[(row*f.shCoefficients+k)*3+c];
                        peak=std::max(peak,rgb[1]-.5*(rgb[0]+rgb[2]));
                        for (double &value:rgb) value=std::clamp(value,0.,1.);
                        dominant=std::max(dominant,rgb[1]-std::max(rgb[0],rgb[2]));
                    }
                    worst=std::max(worst,peak);angularGreen+=peak>.001;angularDominant+=dominant>.001;
                }
            }
            qInfo("%s tested=%llu DC green=%llu angular green=%llu dominant green=%llu DC worst=%.7f angular worst=%.7f",
                  qPrintable(file),qulonglong(tested),qulonglong(dcGreen),qulonglong(angularGreen),qulonglong(angularDominant),dcWorst,worst);
            const CompiledModifiers modifiers(task.project);
            if (file==output && modifiers.despill && modifiers.despillStrength>=1 && modifiers.colour==std::array<float,9>{1,0,0,0,1,0,0,0,1})
                QVERIFY2(worst<.001,"Full despill leaked green after serialization and angular evaluation.");
        }
    }
    void despillActuallyChangesExportColours() {
        auto f=sample();Project p;p.modifiers.clear();Modifier spill;spill.id=Project::newId();spill.name="Despill";spill.type=ModifierType::Colour;spill.colourDespill=Modifier::DespillOnExport;spill.colourRecoverSkin=false;p.modifiers={spill};
        auto processed=bakeExportFrame(f,p,3);QVERIFY(processed.colorDc[1]<f.colorDc[1]);QVERIFY(processed.colorDc[1]<=(processed.colorDc[0]+processed.colorDc[2])*.5f+1e-6f);
        for (int k=0;k<15;++k) QVERIFY(std::abs(processed.shRest[3*k+1]-(processed.shRest[3*k]+processed.shRest[3*k+2])*.5f)<1e-6f);
        p.modifiers[0].colourRecoverSkin=true;QVERIFY(bakeExportFrame(f,p,3).count>0);
        // The export settings no longer despill: only the modifier does.
        Project settingsOnly;settingsOnly.modifiers.clear();settingsOnly.captureSettings.despill=true;QCOMPARE(bakeExportFrame(f,settingsOnly,3).colorDc,bakeExportFrame(f,Project{},3).colorDc);
    }
    void despillAndSkinCachePreservesRgbAndSh() {
        QTemporaryDir dir;const auto source=dir.filePath("colours.vgs");sourceFile(source,5);
        for (bool skin:{false,true}) {
            const auto healthy=[] {using namespace previewmemory;return Snapshot{32*GiB,16*GiB,64*GiB,32*GiB,true,false};};
            CaptureWorker worker(nullptr,healthy);FramePtr shown;
            connect(&worker,&CaptureWorker::decoded,[&](FramePtr f,quint64) {shown=std::move(f);});worker.open(source,1,true);
            Project project;project.modifiers.clear();Modifier colour;colour.type=ModifierType::Colour;
            colour.colourDespill=Modifier::DespillAlways;colour.colourRecoverSkin=skin;project.modifiers={colour};
            worker.decode(0,1,true,project);QVERIFY(shown);QCOMPARE(worker.colourCacheFrames(),size_t(0));
            const auto original=shown;const auto records=shown->records;const auto sh=shown->sh;
            project.previewPlaying=true;worker.decode(0,1,true,project);QVERIFY(!shown->colourFromCache);
            QCOMPARE(worker.colourCacheFrames(),size_t(1));const auto evaluations=worker.despillEvaluations();
            QVERIFY(worker.colourCacheBytes()<records.size()*3*sizeof(float)+1024);
            worker.decode(0,1,true,project);QVERIFY(shown->colourFromCache);QCOMPARE(worker.despillEvaluations(),evaluations);
            QVERIFY(std::memcmp(shown->records.data(),records.data(),records.size()*sizeof(Splat))==0);QVERIFY(shown->sh==sh);
            // Display exposure and the camera do not change the cached despill/skin RGB.
            project.modifiers[0].colourExposure=1;project.camera.target={1,2,3};worker.decode(0,1,true,project);QVERIFY(shown->colourFromCache);
            // Skin classification without SH is a separate result, and subframe times
            // must not accidentally reuse the nearest integer frame's colour.
            worker.decode(0,1,false,project);QVERIFY(!shown->colourFromCache);QVERIFY(shown->sh.empty());
            worker.decode(0,1,true,project);QVERIFY(shown->colourFromCache);QVERIFY(shown->sh==sh);
            worker.decode(.001,1,true,project);QVERIFY(!shown->colourFromCache);
            project.modifiers[0].colourGreenGain=.8;worker.decode(0,1,true,project);QVERIFY(!shown->colourFromCache);QCOMPARE(worker.colourCacheFrames(),size_t(1));
            QVERIFY(original->sh==sh && std::memcmp(original->records.data(),records.data(),records.size()*sizeof(Splat))==0);
            project.modifiers[0].colourDespill=Modifier::DespillOnExport;worker.decode(0,1,true,project);QCOMPARE(worker.colourCacheBytes(),size_t(0));
        }
    }
    void colourCacheEvictsByUseAndShrinksWhenWindowsIsUnderPressure() {
        using namespace previewmemory;
        Snapshot memory{32*GiB,16*GiB,64*GiB,32*GiB,true,false};
        QTemporaryDir dir;const auto source=dir.filePath("memory.vgs");sourceFile(source,5);
        CaptureWorker worker(nullptr,[&] {return memory;});FramePtr shown;
        connect(&worker,&CaptureWorker::decoded,[&](FramePtr f,quint64) {shown=std::move(f);});worker.open(source,1,true);
        Project project;project.modifiers.clear();project.previewPlaying=true;
        Modifier colour;colour.type=ModifierType::Colour;colour.colourDespill=Modifier::DespillAlways;project.modifiers={colour};
        worker.decode(0,1,true,project);const auto bytes=worker.colourCacheBytes();QVERIFY(bytes>0);
        worker.setColourCacheBudget(bytes*2);worker.decode(1/25.,1,true,project);QCOMPARE(worker.colourCacheFrames(),size_t(2));
        worker.decode(0,1,true,project);QVERIFY(shown->colourFromCache); // Touch frame 0.
        worker.decode(2/25.,1,true,project);QCOMPARE(worker.colourCacheFrames(),size_t(2));QVERIFY(worker.colourCacheBytes()<=bytes*2);
        worker.decode(0,1,true,project);QVERIFY(shown->colourFromCache);
        worker.decode(1/25.,1,true,project);QVERIFY(!shown->colourFromCache); // Frame 1 was oldest.
        Modifier purge;purge.type=ModifierType::PurgeIsolated;purge.isolation={4,1200};project.modifiers.append(purge);
        worker.decode(0,1,true,project);QVERIFY(worker.visibilityFrames()>0);const auto held=shown;const auto sh=held->sh;
        // Polling also evicts while paused; no real memory is exhausted in this test.
        memory.physicalAvailable=GiB;
        QTRY_COMPARE_WITH_TIMEOUT(worker.colourCacheBytes(),size_t(0),2000);
        QCOMPARE(worker.visibilityBytes(),size_t(0));QCOMPARE(worker.reusableFrameBytes(),size_t(0));
        worker.decode(0,1,true,project);QVERIFY(!shown->colourFromCache);QVERIFY(shown->sh==sh);QVERIFY(held->sh==sh);
        QCOMPARE(worker.colourCacheBytes(),size_t(0));QCOMPARE(worker.visibilityBytes(),size_t(0));
        memory.physicalAvailable=4*GiB;worker.decode(0,1,true,project);QVERIFY(worker.colourCacheBytes()>0);
        worker.decode(0,1,true,project);QVERIFY(shown->colourFromCache);
        worker.setColourCacheBudget(0);QCOMPARE(worker.colourCacheBytes(),size_t(0));
        worker.decode(0,1,true,project);QVERIFY(!shown->colourFromCache);QCOMPARE(worker.colourCacheBytes(),size_t(0));
        worker.clear();QCOMPARE(worker.colourCacheFrames(),size_t(0));
    }
    void despillAlwaysShowsInThePreview() {
        // Always: the preview's frame carries the export's despilled colour. Only on export: it
        // carries the source's.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,3);
        CaptureWorker worker;FramePtr shown;connect(&worker,&CaptureWorker::decoded,this,[&](FramePtr f,quint64) {shown=f;});
        connect(&worker,&CaptureWorker::opened,this,[&](CaptureInfo,FramePtr,quint64) {});
        worker.open(source,1,true);
        Project project;project.modifiers.clear();Modifier spill;spill.id=Project::newId();spill.name="Despill";spill.type=ModifierType::Colour;spill.colourRecoverSkin=false;
        auto green=[&](int mode) {project.modifiers={spill};project.modifiers[0].colourDespill=mode;shown.reset();worker.decode(0,1,true,project);
            if (!shown) return -1.f;for (size_t i=0;i<shown->records.size();++i) if (shown->active[i] && std::abs(shown->records[i].position[0])<1e-3f) return shown->records[i].color[1];return -1.f;}; // the greenish splat at x=0
        const float source0=green(Modifier::DespillNone),exportOnly=green(Modifier::DespillOnExport),always=green(Modifier::DespillAlways);
        QVERIFY(source0>=0);QCOMPARE(exportOnly,source0);QVERIFY2(always<source0,qPrintable(QString("%1 vs %2").arg(always).arg(source0)));
        // The same despill the export applies.
        vgs::Frame f=sample();CaptureSettings settings;settings.recoverSkin=false;despillFrame(f,settings);QVERIFY(std::abs(always-f.colorDc[1])<2e-3f);
    }
    void colourModifierExportsTheColourItShows() {
        // Half the exposure halves every colour, base and view-dependent, in the native and the
        // sampled export alike.
        QTemporaryDir dir;const auto source=dir.filePath("source.vgs");sourceFile(source,3);
        Project project;project.asset=source;project.in=0;project.out=2./25;project.modifiers.clear();
        const auto plainPath=dir.filePath("plain.vgs");exportCaptureFile(project,plainPath);
        Modifier colour;colour.id=Project::newId();colour.name="Colour";colour.type=ModifierType::Colour;colour.colourExposure=-1;project.modifiers={colour};
        const auto darkPath=dir.filePath("dark.vgs");exportCaptureFile(project,darkPath);
        auto plain=vgsdec::Capture::openFile(plainPath.toStdString()),dark=vgsdec::Capture::openFile(darkPath.toStdString());
        const auto a=copy(plain.setTime(0,true)),b=copy(dark.setTime(0,true));QCOMPARE(b.count,a.count);
        for (size_t i=0;i<a.count;++i) if (a.active[i]) {
            for (int c=0;c<3;++c) QVERIFY2(std::abs(b.colorDc[i*3+c]-a.colorDc[i*3+c]*.5f)<.01f,qPrintable(QString("%1 vs %2").arg(b.colorDc[i*3+c]).arg(a.colorDc[i*3+c]*.5f)));
            for (int k=0;k<a.shCoefficients*3;++k) QVERIFY(std::abs(b.shRest[i*size_t(a.shCoefficients)*3+k]-a.shRest[i*size_t(a.shCoefficients)*3+k]*.5f)<2e-3f);
        }
        const auto f=sample();Project bare;bare.modifiers.clear();const auto base=bakeExportFrame(f,bare,3);Project shaded=bare;shaded.modifiers={colour};const auto halved=bakeExportFrame(f,shaded,3);
        for (size_t i=0;i<base.colorDc.size();++i) QVERIFY(std::abs(halved.colorDc[i]-base.colorDc[i]*.5f)<1e-5f);
        for (size_t i=0;i<base.shRest.size();++i) QVERIFY(std::abs(halved.shRest[i]-base.shRest[i]*.5f)<1e-5f);
        // Despill is the modifier's, with its own settings: export settings that also ask for it
        // change nothing.
        Modifier spill;spill.id=Project::newId();spill.type=ModifierType::Colour;spill.colourDespill=Modifier::DespillOnExport;spill.colourDespillStrength=.6;spill.colourRecoverSkin=false;
        Project modifierOnly=bare;modifierOnly.modifiers={spill};Project both=modifierOnly;both.captureSettings.despill=true;both.captureSettings.despillStrength=.1;both.captureSettings.greenGain=1.5;
        const auto r1=bakeExportFrame(f,modifierOnly,3),r2=bakeExportFrame(f,both,3);
        QCOMPARE(r2.colorDc,r1.colorDc);QCOMPARE(r2.shRest,r1.shRest);QVERIFY(r1.colorDc!=base.colorDc);
        Project gained=bare;Modifier strong=spill;strong.colourGreenGain=1.5;gained.modifiers={strong};QVERIFY(bakeExportFrame(f,gained,3).colorDc!=r1.colorDc);
        // Opacity scales every splat's, at most 1, in both exports.
        Project boosted=bare;Modifier boost;boost.id=Project::newId();boost.name="Boost";boost.type=ModifierType::Colour;boost.colourOpacity=1.5;boosted.modifiers={boost};
        const auto opaque=bakeExportFrame(f,boosted,3);for (size_t i=0;i<base.opacity.size();++i) QVERIFY(std::abs(opaque.opacity[i]-std::min(1.f,base.opacity[i]*1.5f))<1e-6f);
        project.modifiers={boost};const auto boostPath=dir.filePath("boost.vgs");exportCaptureFile(project,boostPath);
        {auto boostedCapture=vgsdec::Capture::openFile(boostPath.toStdString());const auto c=copy(boostedCapture.setTime(0,false)),a0=copy(plain.setTime(0,false));
         for (size_t i=0;i<c.count;++i) if (c.active[i]) QVERIFY2(std::abs(c.opacity[i]-std::min(1.f,a0.opacity[i]*1.5f))<.01f,qPrintable(QString("%1 vs %2").arg(c.opacity[i]).arg(a0.opacity[i])));}
    }
    void compatibleSignedExportTrimMetadataCropAndEmptyFrame() {
        QTemporaryDir dir;QString source=dir.filePath("source.vgs");sourceFile(source);
        Project p;p.asset=source;p.in=1./25;p.out=2./25;p.crop().enabled=true;p.crop().radius=1;p.crop().height=2;
        p.transform.position={.25f,0,0};p.transform.rotation={0,25,0};p.transform.scale={2,1,.5f};
        p.captureSettings.title="Edited metadata";p.captureSettings.extraJson="[1,2,3]";p.captureSettings.uncompressed=true;
        auto destination=dir.filePath("edited.vgs");auto result=exportCaptureFile(p,destination);QCOMPARE(result.frames,2);QCOMPARE(result.kept,1ull);QCOMPARE(result.removed,1ull);
        auto decoded=vgsdec::Capture::openFile(destination.toStdString());QCOMPARE(decoded.frameCount(),2ull);QVERIFY(decoded.isUncompressed());QCOMPARE(decoded.frameRate(),25.);QCOMPARE(decoded.metadata().title,std::string("Edited metadata"));QVERIFY(decoded.hasMetadataJson2());
        QVERIFY(decoded.metadataJson2().find("[1,2,3]")!=std::string::npos);QCOMPARE(decoded.playbackMode(),vgsdec::PlaybackMode::PingPong);
        QCOMPARE(decoded.setTime(0,true).activeCount,0ull);const auto &frame=decoded.setTime(.04,true);QCOMPARE(frame.activeCount,1ull);
        QVERIFY(std::abs(frame.positions[0]-.25f)<2e-5f);QVERIFY(std::abs(frame.positions[1]-1)<2e-5f);
        auto original=vgsdec::Capture::openFile(source.toStdString());auto expected=bakeExportFrame(copy(original.setTime(.08,true)),p,3);
        QVERIFY((covariance(frame.rotations,frame.scales)-covariance(expected.rotation.data(),expected.scale.data())).norm()<.001);
        for (int c=0;c<3;++c) QVERIFY(std::abs(frame.colors[c]-expected.colorDc[c])<.0001f);
        for (int k=0;k<45;++k) QVERIFY(std::abs(frame.sphericalHarmonics[k]-expected.shRest[k])<.0001f);
        QFile file(destination);QVERIFY(file.open(QIODevice::ReadOnly));auto bytes=file.readAll();auto header=vgs::readHeader(reinterpret_cast<const uint8_t *>(bytes.constData()),size_t(bytes.size()));
        QCOMPARE(header.encoding,0u);for (const auto &policy : header.policies) QCOMPARE(policy.codec,uint32_t(vgs::Raw));file.close();
        // The same extension, compressed: chosen by the settings, read back from the header.
        p.captureSettings.uncompressed=false;p.captureSettings.shDegree=1;auto compressed=dir.filePath("edited_compressed.vgs");exportCaptureFile(p,compressed);
        auto compressedCapture=vgsdec::Capture::openFile(compressed.toStdString());QVERIFY(!compressedCapture.isUncompressed());QCOMPARE(compressedCapture.shDegree(),1u);QCOMPARE(compressedCapture.setTime(.04,true).shCoefficients,3);
        QVERIFY(QFileInfo(compressed).size()<QFileInfo(destination).size());
    }
    void realMintExportWithCrop() {
        const QString asset=qEnvironmentVariable("EDITOR_TEST_CAPTURE");if (asset.isEmpty()) QSKIP("Set EDITOR_TEST_CAPTURE to exercise a real MINT capture.");
        MintFile mint;QString error;QVERIFY2(mint.open(asset,&error),qPrintable(error));MintFrame source;QVERIFY2(mint.decode(0,&source,true,&error),qPrintable(error));
        size_t seed=0;while (seed<source.count && (!source.active[seed] || source.opacity[seed]<.5f)) ++seed;QVERIFY(seed<source.count);
        Project p;p.asset=asset;p.out=1/mint.frameRate();p.transform.position={2,3,4};p.transform.rotation={10,20,30};p.transform.scale={1.1f,.8f,1.2f};
        p.crop().enabled=true;p.crop().shape=CropShape::Box;p.crop().width=p.crop().depth=p.crop().height=.08f;
        auto position=p.transform.matrix().map(QVector3D(source.position[3*seed],source.position[3*seed+1],source.position[3*seed+2]));
        p.crop().transform.position=position-QVector3D(0,.04f,0);p.captureSettings.title="Real MINT edited";
        QTemporaryDir dir;auto output=dir.filePath("mint-edited.vgs");ExportResult result;try {result=exportCaptureFile(p,output);} catch (const std::exception &e) {QFAIL(e.what());}QCOMPARE(result.frames,2);QVERIFY(result.kept>0);QVERIFY(result.removed>0);
        auto verified=vgsdec::Capture::openFile(output.toStdString());QCOMPARE(verified.frameRate(),mint.frameRate());QCOMPARE(verified.metadata().title,std::string("Real MINT edited"));
        for (int frame=0;frame<2;++frame) {const auto &f=verified.setTime(frame/mint.frameRate(),true);for (size_t i=0;i<f.splatCount;++i) if (f.active[i]) QVERIFY(p.crop().contains({f.positions[3*i],f.positions[3*i+1],f.positions[3*i+2]}));}
    }
    void largeDictionariesKeepScaleOpacityAndShWithinQuantizationTolerance() {
        auto f=sample();f.count=5000;f.position.resize(15000);f.rotation.resize(20000);f.scale.resize(15000);f.opacity.resize(5000);f.active.assign(5000,1);f.colorDc.resize(15000);f.shRest.resize(5000*45);
        for (size_t i=0;i<f.count;++i) {
            for (int c=0;c<3;++c) {f.position[3*i+c]=float(i)*.0001f;f.scale[3*i+c]=.001f*std::exp(float((i*3+c)%5000)/5000*4);f.colorDc[3*i+c]=.5f+.4f*std::sin(float(i*.12+c));}
            f.rotation[4*i]=f.rotation[4*i+1]=f.rotation[4*i+2]=0;f.rotation[4*i+3]=1;f.opacity[i]=float(i)/5000;
            for (int k=0;k<45;++k) f.shRest[i*45+k]=std::sin(float(i*.4+k))*.3f;
        }
        vgs::FrameDecoder decoder(packExportFrame(f,3));auto decoded=decoder.evaluate(.3,true);QCOMPARE(decoded.count,f.count);
        for (size_t i=0;i<f.count;++i) {
            QVERIFY(std::abs(decoded.opacity[i]-f.opacity[i])<.0006f);
            for (int c=0;c<3;++c) {QVERIFY(std::abs(decoded.scale[3*i+c]/f.scale[3*i+c]-1)<.01f);QVERIFY(std::abs(decoded.colorDc[3*i+c]-f.colorDc[3*i+c])<.002f);}
            for (int k=0;k<45;++k) QVERIFY(std::abs(decoded.shRest[i*45+k]-f.shRest[i*45+k])<.012f);
        }
    }
    void cancellationAndEmptyCropLeaveDestinationUntouched() {
        QTemporaryDir dir;QString source=dir.filePath("source.vgs");sourceFile(source);Project p;p.asset=source;p.out=.08;
        QString output=dir.filePath("output.vgs");QFile file(output);QVERIFY(file.open(QIODevice::WriteOnly));file.write("existing");file.close();
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(p,output,[](int value,const QString &) {return value<95;}),std::runtime_error);
        QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),QByteArray("existing"));file.close();
        p.crop().enabled=true;p.crop().transform.position={100,100,100};
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(p,output),std::runtime_error);QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),QByteArray("existing"));
        QVERIFY_EXCEPTION_THROWN(exportCaptureFile(p,source),std::runtime_error);
    }
    void rangeMarkersDragIndependentlyAtPlaybackBoundaries() {
        RangeSlider slider;slider.resize(660,38);slider.show();slider.setFrameRange(0,100);slider.setRangeValues(0,100);slider.setPlayheadValue(0);
        QSignalSpy range(&slider,&RangeSlider::rangeChanged),seek(&slider,&RangeSlider::playheadChanged);
        // In overlaps the playhead at the beginning; the triangle must win.
        QTest::mousePress(&slider,Qt::LeftButton,Qt::NoModifier,{10,3});QTest::mouseMove(&slider,{138,3});QTest::mouseRelease(&slider,Qt::LeftButton,Qt::NoModifier,{138,3});
        QCOMPARE(slider.startValue(),20);QCOMPARE(slider.endValue(),100);QVERIFY(range.count()>0);QCOMPARE(seek.count(),0);
        QTest::mousePress(&slider,Qt::LeftButton,Qt::NoModifier,{650,34});QTest::mouseMove(&slider,{522,34});QTest::mouseRelease(&slider,Qt::LeftButton,Qt::NoModifier,{522,34});
        QCOMPARE(slider.endValue(),80);slider.setPlayheadValue(50);
        QTest::mousePress(&slider,Qt::LeftButton,Qt::NoModifier,{330,19});QTest::mouseMove(&slider,{394,19});QTest::mouseRelease(&slider,Qt::LeftButton,Qt::NoModifier,{394,19});
        QCOMPARE(slider.playheadValue(),60);QCOMPARE(slider.startValue(),20);QCOMPARE(slider.endValue(),80);QVERIFY(seek.count()>0);
        // A click on the track nearer End than the playhead, off the triangles, only sets the time.
        slider.setPlayheadValue(20);const int ranges=range.count();
        QTest::mousePress(&slider,Qt::LeftButton,Qt::NoModifier,{480,19});QTest::mouseRelease(&slider,Qt::LeftButton,Qt::NoModifier,{480,19});
        QCOMPARE(slider.startValue(),20);QCOMPARE(slider.endValue(),80);QCOMPARE(range.count(),ranges);QVERIFY(slider.playheadValue()>60);
    }
private:
    static vgs::Frame copy(const vgsdec::Frame &f) {
        vgs::Frame out;out.count=f.splatCount;out.seconds=f.seconds;out.shCoefficients=f.shCoefficients;size_t n=f.splatCount;
        out.position.assign(f.positions,f.positions+n*3);out.rotation.assign(f.rotations,f.rotations+n*4);out.scale.assign(f.scales,f.scales+n*3);
        out.opacity.assign(f.opacities,f.opacities+n);out.colorDc.assign(f.colors,f.colors+n*3);out.active.assign(f.active,f.active+n);
        out.shRest.assign(f.sphericalHarmonics,f.sphericalHarmonics+n*f.shCoefficients*3);
        if (f.normals) out.normal.assign(f.normals,f.normals+n*3);
        return out;
    }
};
QTEST_MAIN(ExportTests)
#include "export_tests.moc"

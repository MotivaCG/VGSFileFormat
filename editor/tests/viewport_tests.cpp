// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See ../LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "viewport.h"
#include "viewcube.h"
#include "editortheme.h"
#include "exportcapture.h"
#include "vgsframe.h"
#include "vgssign.h"
#include "mintwriter.h"
#include "project.h"
#include "lightingnormals.h"
#include <QFileInfo>
#include <QFile>
#include <QTemporaryDir>
#include <random>
#include <QApplication>
#include <QImage>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QSurfaceFormat>
#include <QPainterPath>
#include <QLabel>
#include <QQuaternion>
#include <QtTest>
#include <cmath>
#include <memory>
#include <algorithm>

class ViewportTests : public QObject {
    Q_OBJECT
    static void drag(Viewport &viewport,QPoint from,QPoint to,Qt::MouseButton button=Qt::LeftButton) {
        QTest::mousePress(&viewport,button,Qt::NoModifier,from);
        QMouseEvent move(QEvent::MouseMove,QPointF(to),QPointF(viewport.mapToGlobal(to)),Qt::NoButton,button,Qt::NoModifier);
        QApplication::sendEvent(&viewport,&move);
        QTest::mouseRelease(&viewport,button,Qt::NoModifier,to);
    }
    static QPoint colouredHandle(Viewport &viewport,int channel) {
        const QImage image = viewport.grabFramebuffer();
        const double dpr = viewport.devicePixelRatioF();
        const QPointF center(image.width()*0.5,image.height()*0.5);
        double best = 0; QPoint point;
        for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) {
            const auto colour = image.pixelColor(x,y);
            const int values[] = {colour.red(),colour.green(),colour.blue()};
            if (values[channel]<180 || values[(channel+1)%3]>155 || values[(channel+2)%3]>155) continue;
            // The crop wire is pink/red; identify the red gizmo by equal G/B.
            if (channel==0 && std::abs(colour.green()-colour.blue())>12) continue;
            const double distance = QLineF(center,QPointF(x,y)).length();
            if (distance>best) { best = distance; point = QPoint(qRound(x/dpr),qRound(y/dpr)); }
        }
        return point;
    }
    // The viewer's packed playback against the floats path the editor uses: the same capture
    // and instant drawn both ways must give the same image. Each packed frame is drawn as
    // the first after a null one, which the viewport sorts at once rather than on its thread.
    struct Played {CaptureInfo info;std::vector<FramePtr> frames;};
    static Played play(const QString &path,const std::vector<double> &times,bool packed) {
        CaptureWorker worker;worker.setPackedPlayback(packed);Played out;QString error;
        QObject::connect(&worker,&CaptureWorker::opened,[&](CaptureInfo info,FramePtr,quint64) {out.info=info;});
        QObject::connect(&worker,&CaptureWorker::decoded,[&](FramePtr frame,quint64) {out.frames.push_back(frame);});
        QObject::connect(&worker,&CaptureWorker::failed,[&](QString message,quint64,bool) {error=message;});
        worker.open(path,1,true);Project plain;plain.modifiers.clear();
        for (double t:times) worker.decode(t,1,true,plain);
        if (!error.isEmpty()) qWarning("%s",qPrintable(error));
        return out;
    }
    static void comparePacked(const QString &path,const std::vector<double> &times,const char *what) {
        const auto floats=play(path,times,false),packed=play(path,times,true);
        QCOMPARE(floats.frames.size(),times.size());QCOMPARE(packed.frames.size(),times.size());
        Viewport viewport;viewport.resize(480,360);viewport.setGrid(false);viewport.setFrontMarker(false);viewport.setAxes(false);
        viewport.setSplatRendering(true);viewport.setSplatShDegree(-1);viewport.setSplatAntialiasing(floats.info.antialiased);
        viewport.fit(floats.info.minimum,floats.info.maximum);
        viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        for (size_t i=0;i<times.size();++i) {
            QVERIFY2(packed.frames[i]->packed,qPrintable(QString("%1: frame at %2 s did not play packed").arg(what).arg(times[i])));
            QVERIFY(!floats.frames[i]->packed);
            viewport.setFrame(nullptr);viewport.setFrame(floats.frames[i]);const auto reference=viewport.grabFramebuffer();
            viewport.setFrame(nullptr);viewport.setFrame(packed.frames[i]);const auto actual=viewport.grabFramebuffer();
            QCOMPARE(actual.size(),reference.size());
            int worst=0;size_t ink=0,off=0;double total=0;const auto background=reference.pixelColor(0,0);
            auto difference=[](const QColor &a,const QColor &b) {return std::max({std::abs(a.red()-b.red()),std::abs(a.green()-b.green()),std::abs(a.blue()-b.blue())});};
            for (int y=0;y<actual.height();++y) for (int x=0;x<actual.width();++x) {
                const auto a=actual.pixelColor(x,y),b=reference.pixelColor(x,y);
                const int d=difference(a,b);worst=std::max(worst,d);total+=d;off+=d>6;ink+=difference(b,background)>12;
            }
            const double mean=total/(double(actual.width())*actual.height());
            qInfo("%s at %.3f s: %llu splats, %zu ink px, mean %.3f, worst %d, %zu px over 6",what,times[i],qulonglong(packed.frames[i]->total),ink,mean,worst,off);
            QVERIFY2(ink>200,what);
            QVERIFY2(mean<0.25 && off<=std::max<size_t>(3,ink/1000),qPrintable(QString("%1 at %2 s: mean %3, %4 pixels differ by more than 6 (worst %5)").arg(what).arg(times[i]).arg(mean).arg(off).arg(worst)));
        }
    }
    // The editor's packed display (CaptureWorker::setPackedDisplay) against the floats path: a
    // frame decoded while playing, drawn packed - its CPU copy decoded without SH, which the
    // shader takes from the chunk - and the same instant decoded paused, with every SH
    // coefficient, drawn from floats. The two must agree whatever the modifiers.
    static FramePtr playingFrame(CaptureWorker &worker,FramePtr &latest,double time,const Project &project,bool withoutSh) {
        // A chunk is packed on the worker's helper thread: until it is, frames come floats alone,
        // and the one decoded as it got packed still has its SH.
        for (int attempt=0;attempt<300;++attempt) {
            latest.reset();worker.decode(time,1,true,project);
            if (latest && latest->packed && (latest->shOmitted || !withoutSh)) return latest;
            QTest::qWait(20);
        }
        return latest;
    }
    static double compareImages(const QImage &actual,const QImage &reference,const QString &what) {
        if (actual.size()!=reference.size()) {QTest::qFail(qPrintable(what+": sizes differ"),__FILE__,__LINE__);return 0;}
        int worst=0;size_t ink=0,off=0;double total=0;const auto background=reference.pixelColor(0,0);
        auto difference=[](const QColor &a,const QColor &b) {return std::max({std::abs(a.red()-b.red()),std::abs(a.green()-b.green()),std::abs(a.blue()-b.blue())});};
        for (int y=0;y<actual.height();++y) for (int x=0;x<actual.width();++x) {
            const auto a=actual.pixelColor(x,y),b=reference.pixelColor(x,y);
            const int d=difference(a,b);worst=std::max(worst,d);total+=d;off+=d>6;ink+=difference(b,background)>12;
        }
        const double mean=total/(double(actual.width())*actual.height());
        qInfo("%s: %zu ink px, mean %.3f, worst %d, %zu px over 6",qPrintable(what),ink,mean,worst,off);
        if (ink<=200) QTest::qFail(qPrintable(what+": nothing drawn"),__FILE__,__LINE__);
        else if (!(mean<0.25 && off<=std::max<size_t>(3,ink/1000)))
            QTest::qFail(qPrintable(QString("%1: mean %2, %3 pixels differ by more than 6 (worst %4)").arg(what).arg(mean).arg(off).arg(worst)),__FILE__,__LINE__);
        return mean;
    }
    static void compareDisplay(const QString &path,const std::vector<double> &times,const QVector<Modifier> &stack,const QString &what) {
        CaptureWorker worker;worker.setPackedDisplay(true);CaptureInfo info;FramePtr latest;QString error;
        QObject::connect(&worker,&CaptureWorker::opened,[&](CaptureInfo i,FramePtr,quint64) {info=i;});
        QObject::connect(&worker,&CaptureWorker::decoded,[&](FramePtr frame,quint64) {latest=frame;});
        QObject::connect(&worker,&CaptureWorker::failed,[&](QString message,quint64,bool) {error=message;});
        worker.open(path,1,true);QVERIFY2(error.isEmpty(),qPrintable(error));
        Project project;project.asset=path;project.modifiers=stack;project.previewPlaying=true;project.out=info.duration;
        Viewport viewport;viewport.resize(480,360);viewport.setGrid(false);viewport.setFrontMarker(false);viewport.setAxes(false);
        if (const auto *lighting=project.lighting()) {
            LightingNormals bake(project);bake.bake();
            viewport.enableLighting();Viewport::ViewLight light;light.directional=true;light.direction={-.3f,-.5f,-1};light.intensity=2;
            viewport.setLights({light},.25f);viewport.setSelfShadows(lighting->selfShadows);
        }
        viewport.setSplatRendering(true);viewport.setSplatShDegree(-1);viewport.setSplatAntialiasing(info.antialiased);
        viewport.fit(info.minimum,info.maximum);viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        Project paused=project;paused.previewPlaying=false;
        for (double t:times) {
            const auto frame=playingFrame(worker,latest,t,project,info.shDegree>0);
            QVERIFY2(error.isEmpty(),qPrintable(error));
            QVERIFY2(frame && frame->packed,qPrintable(QString("%1 at %2 s: no packed display").arg(what).arg(t)));
            QVERIFY(!frame->records.empty());
            if (project.lighting()) {QVERIFY(frame->normals.empty());QVERIFY(frame->packed->localNormals);QCOMPARE(frame->packed->localNormals->size(),frame->records.size()*3);}
            if (info.shDegree>0) QVERIFY2(frame->shOmitted && frame->sh.empty(),qPrintable(what+": played frame decoded its SH"));
            latest.reset();worker.decode(t,1,true,paused);const auto full=latest;
            QVERIFY(full && !full->packed && !full->shOmitted);
            if (info.shDegree>0) QVERIFY2(full->coefficients>0 && !full->sh.empty(),qPrintable(what+": paused frame without SH"));
            viewport.setModifiers(project.modifiersAtFrame(std::round(frame->seconds*info.fps)));
            viewport.setPlaybackRate(false,30);viewport.setFrame(nullptr);viewport.setFrame(full);
            const auto reference=viewport.grabFramebuffer();QVERIFY(!viewport.lastPaintPacked());
            if (info.shDegree>0) {
                // The control: the same frame without its SH must differ well beyond the
                // tolerance, or this comparison could not tell SH missing from the packed draw.
                viewport.setSplatShDegree(0);viewport.setFrame(nullptr);viewport.setFrame(full);const auto baseOnly=viewport.grabFramebuffer();viewport.setSplatShDegree(-1);
                size_t off=0,ink=0;const auto background=reference.pixelColor(0,0);
                for (int y=0;y<baseOnly.height();++y) for (int x=0;x<baseOnly.width();++x) {
                    const auto a=baseOnly.pixelColor(x,y),b=reference.pixelColor(x,y);
                    off+=std::max({std::abs(a.red()-b.red()),std::abs(a.green()-b.green()),std::abs(a.blue()-b.blue())})>6;
                    ink+=std::max({std::abs(b.red()-background.red()),std::abs(b.green()-background.green()),std::abs(b.blue()-background.blue())})>12;
                }
                const size_t allowed=std::max<size_t>(3,ink/1000);
                qInfo("%s at %.3f s: without SH, %zu px over 6 (the comparison allows %zu)",qPrintable(what),t,off,allowed);
                QVERIFY2(off>allowed*10,qPrintable(what+": SH too faint here to check them"));
            }
            viewport.setPlaybackRate(true,30);viewport.setFrame(nullptr);viewport.setFrame(frame);
            const auto actual=viewport.grabFramebuffer();QVERIFY2(viewport.lastPaintPacked(),qPrintable(what+": not drawn packed"));
            compareImages(actual,reference,QString("%1 at %2 s").arg(what).arg(t));
            if (QTest::currentTestFailed()) return;
        }
        viewport.setPlaybackRate(false,30);
    }
    // A capture both ways, .vgs and .mint, from the same frames: four one-interval chunks of
    // 3000 splats at SH3 with some green ones, moving, turning and dying.
    static QStringList writeDisplayCaptures(const QString &dir,bool normals=false) {
        const int frames=4,count=3000;
        vgs::Header h;h.frameCount=h.durationTicks=frames;h.timeDenominator=25;h.chunks.resize(frames);h.shDegree=3;
        for (int i=0;i<frames;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        auto frameAt=[&](size_t frame) {
            vgs::Frame f;f.count=count;std::mt19937 random(23);std::normal_distribution<float> gauss;std::uniform_real_distribution<float> unit(0,1);
            for (int i=0;i<count;++i) {
                const float t=float(frame)*.05f;
                // A few far from the rest, for Purge isolated to find.
                const float spread=i%97==0 ? 3.f : .4f;
                f.position.insert(f.position.end(),{spread*gauss(random)+t,1+spread*gauss(random),spread*gauss(random)});
                QQuaternion q=QQuaternion::fromEulerAngles(360*unit(random)+40*float(frame),360*unit(random),360*unit(random));
                f.rotation.insert(f.rotation.end(),{q.x(),q.y(),q.z(),q.scalar()});
                if (normals) {const auto n=q.rotatedVector({0,0,1});f.normal.insert(f.normal.end(),{n.x(),n.y(),n.z()});}
                f.scale.insert(f.scale.end(),{.01f+.03f*unit(random),.01f+.03f*unit(random),.003f+.01f*unit(random)});
                f.opacity.push_back(.3f+.7f*unit(random));
                // A third green-tinted, for Remove green and the despill.
                if (i%3==0) f.colorDc.insert(f.colorDc.end(),{.2f*unit(random),.5f+.5f*unit(random),.2f*unit(random)});
                else f.colorDc.insert(f.colorDc.end(),{unit(random),unit(random),unit(random)});
                f.active.push_back((i+int(frame))%7!=0);
            }
            f.shCoefficients=15;f.shRest.resize(size_t(count)*45);
            for (auto &v:f.shRest) v=.2f*gauss(random);
            return packExportFrame(f,3);
        };
        QStringList paths;
        for (const char *suffix:{"vgs","mint"}) {
            const QString path=dir+"/display."+suffix;QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) return {};
            auto sink=[&](uint64_t offset,const uint8_t *bytes,size_t n) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(bytes),qint64(n));};
            if (QString(suffix)=="mint") writeMintSequence(h,frameAt,sink);
            else {vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;options.shDegree=3;vgs::encodeSequence(h,frameAt,sink,options);}
            file.close();paths << path;
        }
        return paths;
    }
    // The modifier stacks the display is checked with.
    static std::vector<std::pair<QString,QVector<Modifier>>> displayStacks() {
        auto make=[](ModifierType type) {Modifier m;m.type=type;m.id=Project::newId();return m;};
        std::vector<std::pair<QString,QVector<Modifier>>> stacks;
        stacks.push_back({"no modifiers",{}});
        stacks.push_back({"purge isolated",{make(ModifierType::PurgeIsolated)}});
        stacks.push_back({"prune",{make(ModifierType::PruneLowContribution)}});
        Modifier erase=make(ModifierType::Erase);
        for (int chunk=0;chunk<4;++chunk) {auto &ids=erase.erased[chunk];for (uint32_t i=0;i<3000;i+=4) ids.push_back(i);}
        stacks.push_back({"erase",{erase}});
        Modifier despill=make(ModifierType::Colour);despill.colourDespill=Modifier::DespillAlways;despill.colourRecoverSkin=true;
        stacks.push_back({"despill",{despill}});
        stacks.push_back({"remove green over a despill",{make(ModifierType::RemoveGreen),despill}});
        Modifier crop=make(ModifierType::Crop);crop.crop.enabled=true;crop.crop.shape=CropShape::Box;crop.crop.width=crop.crop.depth=1.2f;crop.crop.height=3;
        stacks.push_back({"everything",{crop,make(ModifierType::RemoveGreen),make(ModifierType::PruneLowContribution),make(ModifierType::PurgeIsolated),erase,despill}});
        return stacks;
    }
private slots:
    void selfShadowsDarkenReceiversAndSwitchOffCleanly() {
        auto f=std::make_shared<RenderFrame>();f->records.resize(2);f->total=2;f->normals={0,0,1, 0,0,1};
        for (size_t i=0;i<2;++i) {
            auto &r=f->records[i];r.position[0]=i ? .3f : 0;r.position[2]=i ? .5f : 0;r.rotation[3]=1;
            r.scale[0]=r.scale[1]=i ? .10f : .2f;r.scale[2]=.001f;r.color[0]=r.color[1]=r.color[2]=.6f;r.color[3]=.99f;
            PointVertex p{};std::copy_n(r.position,3,p.position);std::copy_n(r.color,3,p.color);p.id=float(i);f->points.push_back(p);
        }
        Viewport viewport;viewport.resize(500,500);viewport.setGrid(false);viewport.setAxes(false);viewport.setFrontMarker(false);viewport.setLightIcons(false);viewport.setSplatRendering(true);viewport.setModifiers({});viewport.setFrame(f);
        Camera camera;camera.target={0,0,0};camera.yaw=camera.pitch=0;camera.distance=2;viewport.setCamera(camera);
        Viewport::ViewLight light;light.position={.6f,0,1};light.intensity=2;viewport.setLights({light},0);viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto shot=[&] {viewport.update();QTest::qWait(40);return viewport.grabFramebuffer();};
        QVERIFY(!shot().isNull()); // Upload first; enabling lighting must restore these buffers.
        viewport.enableLighting();const auto unshadowed=shot();QVERIFY2(viewport.renderError().isEmpty(),qPrintable(viewport.renderError()));
        viewport.setSelfShadows(true);const auto shadowed=shot();const QPoint centre(unshadowed.width()/2,unshadowed.height()/2);
        QVERIFY2(unshadowed.pixelColor(centre).red()-shadowed.pixelColor(centre).red()>20,"The off-camera occluder must shadow the visible receiver.");
        viewport.setSelfShadows(false);const auto restored=shot();QCOMPARE(restored.pixelColor(centre),unshadowed.pixelColor(centre));
        // A subsequent frame keeps its IDs but moves the caster behind the point light.
        f->records[1].position[2]=f->points[1].position[2]=1.5f;viewport.setFrame(f);viewport.setSelfShadows(true);
        const auto moved=shot();QVERIFY(moved.pixelColor(centre).red()-shadowed.pixelColor(centre).red()>20);
    }
    void selfShadowSpatialOrderPreservesBlending() {
        auto f=std::make_shared<RenderFrame>();f->records.resize(19);f->total=19;
        // Uneven leaves, overlapping colours and an axis-parallel light.
        // Source order deliberately differs from both spatial and depth order.
        for (size_t i=0;i<19;++i) {
            auto &r=f->records[i];r.position[0]=.045f*float(int((i*7)%19)-9);r.position[2]=.04f*float((i*5)%9);
            r.rotation[3]=1;r.scale[0]=r.scale[1]=.09f;r.scale[2]=.005f;
            r.color[0]=i%2 ? .8f : .2f;r.color[1]=.3f;r.color[2]=1-r.color[0];r.color[3]=.6f;
            PointVertex p{};std::copy_n(r.position,3,p.position);std::copy_n(r.color,3,p.color);p.id=float(i);
            f->points.push_back(p);f->normals.insert(f->normals.end(),{0,0,1});
        }
        Viewport view;view.resize(400,300);view.setGrid(false);view.setAxes(false);view.setFrontMarker(false);
        view.enableLighting();view.setLightIcons(false);view.setSplatRendering(true);view.setModifiers({});
        Camera camera;camera.target={};camera.yaw=camera.pitch=0;camera.distance=2;view.setCamera(camera);
        Viewport::ViewLight sun;sun.directional=true;sun.direction={0,0,-1};sun.intensity=1;
        view.setLights({sun},0);view.setFrame(f);view.show();QVERIFY(QTest::qWaitForWindowExposed(&view));
        const auto unshadowed=view.grabFramebuffer();view.setSelfShadows(true);
        const auto spatial=view.grabFramebuffer();QVERIFY(spatial!=unshadowed);
        // An extra inactive record forces the unpermuted float path with the
        // same visible points, lights and transparency.
        auto padded=std::make_shared<RenderFrame>(*f);padded->records.emplace_back();++padded->total;
        padded->normals.resize(padded->total*3);view.setFrame(padded);
        compareImages(spatial,view.grabFramebuffer(),"BVH order vs source order");
    }
    void editorPackedDisplayDrawsWhatFloatsDraw() {
        // The same frames as a .vgs and as a .mint, under each modifier: what the worker decides
        // per splat (purge, prune, erase, Remove green over a despill) reaches the packed shader
        // as visibility, a despill as colours and an SH transform; crops stay on the GPU.
        QTemporaryDir dir;const auto paths=writeDisplayCaptures(dir.path());QCOMPARE(paths.size(),2);
        for (const auto &path:paths) for (const auto &[name,stack]:displayStacks()) {
            compareDisplay(path,{0.,.05,.07,.13},stack,QFileInfo(path).suffix()+", "+name);
            if (QTest::currentTestFailed()) return;
        }
    }
    void editorPackedDisplayDrawsWhatFloatsDrawOnACapture() {
        // A real capture adds what only the fitter writes; a .mint is packed from its own arrays.
        const QString path=qEnvironmentVariable("EDITOR_DISPLAY_CAPTURE");
        if (path.isEmpty()) QSKIP("Set EDITOR_DISPLAY_CAPTURE to a .vgs or .mint to compare the editor's packed display on it.");
        for (const auto &[name,stack]:displayStacks()) {
            if (!stack.isEmpty() && stack.front().type==ModifierType::Erase) continue; // its picks are the synthetic capture's
            compareDisplay(path,{0.,.5,.99,1.01,2.37},stack,"capture, "+name);
            if (QTest::currentTestFailed()) return;
        }
    }
    void bakedLightingPackedDisplayMatchesFloats() {
        QTemporaryDir dir;const auto paths=writeDisplayCaptures(dir.path(),true);QCOMPARE(paths.size(),2);
        for (const auto &path:paths) for (bool recalculate:{false,true}) for (bool shadows:{false,true}) {
            Modifier light;light.type=ModifierType::Lighting;light.id=Project::newId();light.lightingPreset=4;light.recalculateNormals=recalculate;light.selfShadows=shadows;
            compareDisplay(path,{0.,.05,.07,.13},{light},QFileInfo(path).suffix()+QString(", recalculate %1, shadows %2").arg(recalculate).arg(shadows));
            if (QTest::currentTestFailed()) return;
        }
    }
    void bakedLightingPackedDisplayKeepsSourceMotion() {
        QTemporaryDir dir;const auto paths=writeDisplayCaptures(dir.path(),true);QVERIFY(!paths.isEmpty());
        Project source;source.asset=paths.front();source.out=3./25;source.modifiers.clear();
        Modifier motion;motion.id=Project::newId();motion.type=ModifierType::AnimateTransform;Transform end;
        end.position={.2f,.1f,0};end.rotation={10,45,20};end.scale={1.2f,1.2f,1.2f};motion.animation.setKey(0,{});motion.animation.setKey(3,end);source.modifiers={motion};
        const auto moving=dir.filePath("moving.vgs");exportCaptureFile(source,moving);
        for (bool recalculate:{false,true}) {
            Modifier light;light.type=ModifierType::Lighting;light.id=Project::newId();light.lightingPreset=4;light.recalculateNormals=recalculate;light.selfShadows=true;
            compareDisplay(moving,{0.,.05,.07,.11},{light},QString("moving, recalculate %1").arg(recalculate));
            if (QTest::currentTestFailed()) return;
        }
    }

    void packedPlaybackDrawsWhatFloatsDraw() {
        // Synthetic: one interval per chunk, so per-sample groups, SH books and lifetimes; at
        // every SH degree, with splats moving, turning and dying from frame to frame.
        QTemporaryDir dir;
        for (int degree=0;degree<=3;++degree) {
            const QString path=dir.filePath(QString("packed%1.vgs").arg(degree));
            const int frames=4,count=3000;const int coefficients=degree==3 ? 15 : degree==2 ? 8 : degree*3;
            vgs::Header h;h.frameCount=h.durationTicks=frames;h.timeDenominator=25;h.chunks.resize(frames);h.shDegree=uint32_t(degree);
            for (int i=0;i<frames;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
            vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.compression=vgs::Compression::None;options.shDegree=uint32_t(degree);
            QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));
            try {vgs::encodeSequence(h,[&](size_t frame) {
                vgs::Frame f;f.count=count;std::mt19937 random(11);std::normal_distribution<float> gauss;std::uniform_real_distribution<float> unit(0,1);
                for (int i=0;i<count;++i) {
                    const float t=float(frame)*.05f;
                    f.position.insert(f.position.end(),{.4f*gauss(random)+t,1+.4f*gauss(random),.4f*gauss(random)});
                    QQuaternion q=QQuaternion::fromEulerAngles(360*unit(random)+40*float(frame),360*unit(random),360*unit(random));
                    f.rotation.insert(f.rotation.end(),{q.x(),q.y(),q.z(),q.scalar()});
                    f.scale.insert(f.scale.end(),{.01f+.03f*unit(random),.01f+.03f*unit(random),.003f+.01f*unit(random)});
                    f.opacity.push_back(.3f+.7f*unit(random));f.colorDc.insert(f.colorDc.end(),{unit(random),unit(random),unit(random)});
                    f.active.push_back((i+int(frame))%7!=0);
                }
                f.shCoefficients=15;f.shRest.resize(size_t(count)*45);
                for (auto &v:f.shRest) v=.2f*gauss(random);
                (void)coefficients;
                return packExportFrame(f,degree);
            },[&](uint64_t offset,const uint8_t *bytes,size_t n) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(bytes),qint64(n));},options);}
            catch (const std::exception &e) {QFAIL(e.what());}
            file.close();
            comparePacked(path,{0.,.05,.07,.13},qPrintable(QString("synthetic SH%1").arg(degree)));
        }
    }
    void packedPlaybackDrawsWhatFloatsDrawOnACapture() {
        // A real capture adds what only the fitter writes: trajectory groups, their residual
        // terms and the integrated rotation deltas.
        const QString path=qEnvironmentVariable("VGS_TEST_CAPTURE");
        if (path.isEmpty()) QSKIP("Set VGS_TEST_CAPTURE to a .vgs to compare packed playback on a real capture.");
        comparePacked(path,{0.,.5,.99,1.01,2.37},"capture");
    }
    void morphShBlendMatchesMaterializedCoefficients() {
        Viewport viewport;viewport.resize(400,300);viewport.setGrid(false);viewport.setFrontMarker(false);viewport.setPointSize(9);
        Camera camera;camera.yaw=camera.pitch=0;camera.distance=3;viewport.setCamera(camera);
        viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        for (int coefficients:{3,8,15}) {
            auto sources=std::make_shared<loopmorph::ShSources>();sources->endCount=1;sources->coefficients=coefficients;sources->values.resize(size_t(coefficients)*6);
            const size_t terms=size_t(coefficients)*3;
            for (size_t k=0;k<terms;++k) {sources->values[k]=.1f*std::sin(float(k)*.7f);sources->values[terms+k]=.15f*std::cos(float(k)*.3f);}
            for (bool splats:{false,true}) for (float fraction:{.2f,.7f}) {
                viewport.setSplatRendering(splats);auto cpu=std::make_shared<RenderFrame>();cpu->total=2;cpu->coefficients=coefficients;cpu->active={1,1};
                cpu->records={{{-.3f,0,0},{0,0,0,1},{.15f,.12f,.08f},{.4f,.4f,.4f,.8f},0},{{.3f,0,0},{0,0,0,1},{.15f,.12f,.08f},{.4f,.4f,.4f,.8f},1}};
                cpu->points={{{-.3f,0,0},{.4f,.4f,.4f},0},{{.3f,0,0},{.4f,.4f,.4f},1}};
                cpu->sh.resize(terms*2);
                for (size_t k=0;k<terms;++k) cpu->sh[k]=cpu->sh[terms+k]=(1-fraction)*sources->values[k]+fraction*sources->values[terms+k];
                viewport.setFrame(cpu);const auto reference=viewport.grabFramebuffer();
                auto gpu=std::make_shared<RenderFrame>(*cpu);gpu->sh.clear();gpu->shBlend.sources=sources;gpu->shBlend.fraction=fraction;
                gpu->shBlend.source=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{0,1});
                gpu->shBlend.partner=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{0,0});
                viewport.setFrame(gpu);const auto actual=viewport.grabFramebuffer();QCOMPARE(actual.size(),reference.size());int difference=0,ink=0;
                for (int y=0;y<actual.height();++y) for (int x=0;x<actual.width();++x) {
                    const auto a=actual.pixelColor(x,y),b=reference.pixelColor(x,y);
                    difference=std::max({difference,std::abs(a.red()-b.red()),std::abs(a.green()-b.green()),std::abs(a.blue()-b.blue())});
                    if (y<actual.height()*.8 && b.red()+b.green()+b.blue()>150) ++ink;
                }
                QVERIFY(ink>20);QVERIFY2(difference<=2,qPrintable(QString("RGB difference %1, SH=%2, splats=%3").arg(difference).arg(coefficients).arg(splats)));
            }
        }
    }
    void cropEditingPicksAndFocusFollowShowRemovedPreview() {
        Viewport viewport;viewport.resize(600,400);auto frame=std::make_shared<RenderFrame>();
        frame->points={{{0,1,0},{1,0,0},0},{{2,1,0},{0,1,0},1}};viewport.setFrame(frame);
        Modifier crop;crop.crop.enabled=true;crop.crop.shape=CropShape::Box;crop.crop.width=crop.crop.depth=2;crop.crop.height=2;
        crop.crop.showRemovedInRed=false;viewport.setModifiers({crop});viewport.setCrop(crop.crop);viewport.setCropEditing(true);
        Camera camera;camera.target={0,1,0};camera.yaw=camera.pitch=0;camera.distance=8;viewport.setCamera(camera);
        QPainterPath region;region.addRect(0,0,600,400);
        QCOMPARE(viewport.recordsInside(region),(std::vector<uint32_t>{0}));
        QCOMPARE(viewport.samplePoints(200,false)["visible_points"].toInt(),1);
        QVERIFY(viewport.focusVisible());QCOMPARE(viewport.camera().target,QVector3D(0,1,0));
        crop.crop.showRemovedInRed=true;viewport.setCrop(crop.crop);viewport.setCamera(camera);
        QCOMPARE(viewport.recordsInside(region),(std::vector<uint32_t>{0,1}));
        QCOMPARE(viewport.samplePoints(200,false)["visible_points"].toInt(),2);
        QVERIFY(viewport.focusVisible());QCOMPARE(viewport.camera().target,QVector3D(1,1,0));
        viewport.setCropEditing(false);viewport.setCamera(camera);
        QCOMPARE(viewport.recordsInside(region),(std::vector<uint32_t>{0}));
    }
    void pointSamplingAndPickingShareVisibilityIncludingDecodedGreenMasks() {
        Viewport viewport;viewport.resize(400,300);auto frame=std::make_shared<RenderFrame>();
        for (int i=0;i<5;++i) {
            PointVertex p{};p.position[0]=(i-2)*.5f;p.position[1]=.5f;p.id=float(i);
            p.color[0]=.5f;p.color[1]=.5f;p.color[2]=.5f;if (i==1) p.modifierVisibility=0;
            if (i==3) {p.color[0]=0;p.color[1]=1;p.color[2]=0;}
            frame->points.push_back(p);
        }
        Camera camera;camera.target={0,.5f,0};camera.yaw=camera.pitch=0;camera.distance=4;viewport.setCamera(camera);
        Modifier crop;crop.type=ModifierType::Crop;crop.crop.enabled=true;crop.crop.shape=CropShape::Box;crop.crop.width=1.5f;
        Modifier isolation;isolation.type=ModifierType::PurgeIsolated;
        Modifier green;green.type=ModifierType::RemoveGreen;
        viewport.setModifiers({crop,isolation,green});viewport.setFrame(frame);
        QPainterPath region;region.addRect(0,0,400,300);
        QCOMPARE(viewport.recordsInside(region),(std::vector<uint32_t>{2}));
        QCOMPARE(viewport.samplePoints(200,false)["visible_points"].toInt(),1);
        QCOMPARE(viewport.samplePoints(200,true)["points"].toArray().size(),5);
        // The worker already tested green before despill; displayed green alone must not
        // cause a second, different rejection in picking or point sampling.
        frame->greensApplied=true;viewport.setFrame(frame);
        QCOMPARE(viewport.recordsInside(region),(std::vector<uint32_t>{2,3}));
        const auto sample=viewport.samplePoints(200,false);QCOMPARE(sample["visible_points"].toInt(),2);
        QCOMPARE(sample["points"].toArray()[0].toObject()["record"].toInt(),2);
        QCOMPARE(sample["points"].toArray()[1].toObject()["record"].toInt(),3);
    }
    void brushAndLassoPickWhatTheyCover() {
        // A row of five points across the view; the camera looks at the middle one.
        Viewport viewport;viewport.resize(400,300);auto frame=std::make_shared<RenderFrame>();
        for (int i=0;i<5;++i) {Splat s{};s.position[0]=(i-2)*.5f;s.rotation[3]=1;s.scale[0]=s.scale[1]=s.scale[2]=.01f;s.color[3]=1;s.id=float(i);frame->records.push_back(s);frame->active.push_back(1);
            PointVertex p{};p.position[0]=s.position[0];p.id=s.id;frame->points.push_back(p);}
        viewport.setFrame(frame);Camera camera;camera.target={0,0,0};camera.yaw=0;camera.pitch=0;camera.distance=4;viewport.setCamera(camera);
        QPointF centre(200,150);
        QPainterPath lasso;lasso.addRect(QRectF(centre.x()-60,centre.y()-20,120,40));QCOMPARE(viewport.recordsInside(lasso),(std::vector<uint32_t>{1,2,3}));
        QPainterPath dab(centre);dab.lineTo(centre);QCOMPARE(viewport.recordsInside(Viewport::brushRegion(dab,10)),(std::vector<uint32_t>{2}));
        QPainterPath sweep(QPointF(10,150));sweep.lineTo(QPointF(390,150));QCOMPARE(viewport.recordsInside(Viewport::brushRegion(sweep,8)),(std::vector<uint32_t>{0,1,2,3,4}));
        // A stroke with the mouse: nothing adds, Ctrl replaces, Alt subtracts.
        viewport.setSelectTool(Viewport::SelectTool::Brush,10);std::vector<uint32_t> got;Viewport::SelectMode mode{};
        connect(&viewport,&Viewport::selectionStroke,this,[&](std::vector<uint32_t> r,Viewport::SelectMode m) {got=std::move(r);mode=m;});
        QTest::mousePress(&viewport,Qt::LeftButton,Qt::ControlModifier,centre.toPoint());QTest::mouseRelease(&viewport,Qt::LeftButton,Qt::ControlModifier,centre.toPoint());
        QCOMPARE(got,(std::vector<uint32_t>{2}));QCOMPARE(mode,Viewport::SelectMode::Replace);
        QTest::mousePress(&viewport,Qt::LeftButton,Qt::AltModifier,centre.toPoint());QTest::mouseRelease(&viewport,Qt::LeftButton,Qt::AltModifier,centre.toPoint());QCOMPARE(mode,Viewport::SelectMode::Subtract);
        QTest::mousePress(&viewport,Qt::LeftButton,Qt::NoModifier,centre.toPoint());QTest::mouseRelease(&viewport,Qt::LeftButton,Qt::NoModifier,centre.toPoint());QCOMPARE(mode,Viewport::SelectMode::Add);
        // Picking does not orbit with the left button; the right one does.
        const auto before=viewport.camera();
        QTest::mousePress(&viewport,Qt::RightButton,Qt::NoModifier,{100,100});
        QMouseEvent move(QEvent::MouseMove,QPointF(150,100),QPointF(viewport.mapToGlobal(QPoint(150,100))),Qt::NoButton,Qt::RightButton,Qt::NoModifier);QApplication::sendEvent(&viewport,&move);
        QTest::mouseRelease(&viewport,Qt::RightButton,Qt::NoModifier,{150,100});QVERIFY(viewport.camera().yaw!=before.yaw);
        viewport.setSelectTool(Viewport::SelectTool::None,10);
    }
    void pickingFollowsTheSplatsOwnShape() {
        Viewport viewport;viewport.resize(400,300);auto frame=std::make_shared<RenderFrame>();
        auto add=[&](QVector3D at,QVector3D scale,QQuaternion q,float opacity) {Splat s{};s.position[0]=at.x();s.position[1]=at.y();s.position[2]=at.z();
            s.rotation[0]=q.x();s.rotation[1]=q.y();s.rotation[2]=q.z();s.rotation[3]=q.scalar();s.scale[0]=scale.x();s.scale[1]=scale.y();s.scale[2]=scale.z();s.color[3]=opacity;s.id=float(frame->records.size());
            frame->records.push_back(s);frame->active.push_back(1);PointVertex p{};std::copy_n(s.position,3,p.position);p.id=s.id;frame->points.push_back(p);};
        // A surface, and in front of it a long thin splat that passes near the cursor without
        // crossing it: it is not under the cursor, however large its longest axis.
        add({0,0,.5f},{.05f,.05f,.05f},QQuaternion(),.9f);
        add({0,.1f,1},{1,.005f,.005f},QQuaternion(),.9f);
        viewport.setFrame(frame);viewport.setSplatRendering(true);
        Camera camera;camera.target={0,0,0};camera.yaw=0;camera.pitch=0;camera.distance=4;viewport.setCamera(camera);
        const QPointF centre(200,150);QVector3D point;
        QVERIFY(viewport.pickPoint(centre,&point));QVERIFY2((point-QVector3D(0,0,.5f)).length()<1e-2f,qPrintable(QString("%1 %2 %3").arg(point.x()).arg(point.y()).arg(point.z())));
        // A marker placed there shows as seen, not as hidden behind the long splat.
        QCOMPARE(viewport.hiddenFromView({point}),std::vector<bool>{false});
        QCOMPARE(viewport.hiddenFromView({QVector3D(0,0,-.5f)}),std::vector<bool>{true});
        // A tilted sheet whose centre is far from the cursor: the point is where the ray
        // crosses it, not at the depth of its centre.
        frame->records.clear();frame->active.clear();frame->points.clear();
        add({.3f,0,-.3f},{.5f,.5f,.01f},QQuaternion::fromAxisAndAngle(0,1,0,45),.9f);
        viewport.setFrame(frame);
        QVERIFY(viewport.pickPoint(centre,&point));QVERIFY2(point.length()<1e-2f,qPrintable(QString("%1 %2 %3").arg(point.x()).arg(point.y()).arg(point.z())));
        // Faint floaters alone stop too little light to be a surface.
        frame->records.clear();frame->active.clear();frame->points.clear();
        add({0,0,.5f},{.05f,.05f,.05f},QQuaternion(),.1f);add({0,0,.3f},{.05f,.05f,.05f},QQuaternion(),.1f);
        viewport.setFrame(frame);QVERIFY(!viewport.pickPoint(centre,&point));
    }
    void doubleClickGlidesThePivotToWhatIsSeen() {
        // Two splats on the line of sight: an opaque one in front and one behind it.
        Viewport viewport;viewport.resize(400,300);auto frame=std::make_shared<RenderFrame>();
        auto add=[&](float z,float opacity) {Splat s{};s.position[2]=z;s.rotation[3]=1;s.scale[0]=s.scale[1]=s.scale[2]=.05f;s.color[3]=opacity;s.id=float(frame->records.size());
            frame->records.push_back(s);frame->active.push_back(1);PointVertex p{};p.position[2]=z;p.id=s.id;frame->points.push_back(p);};
        add(.5f,.9f);add(-.5f,.9f);viewport.setFrame(frame);viewport.setSplatRendering(true);
        Camera camera;camera.target={0,0,0};camera.yaw=0;camera.pitch=0;camera.distance=4;viewport.setCamera(camera);
        const QPointF centre(200,150);QVector3D point;
        QVERIFY(viewport.pickPoint(centre,&point));QVERIFY((point-QVector3D(0,0,.5f)).length()<1e-3f);
        // A faint splat in front lets the eye through to the one behind.
        frame->records[0].color[3]=.05f;QVERIFY(viewport.pickPoint(centre,&point));QVERIFY((point-QVector3D(0,0,-.5f)).length()<1e-3f);
        frame->records[0].color[3]=.9f;
        // Empty space picks nothing.
        QVERIFY(!viewport.pickPoint({10,10},&point));
        // As points: the nearest point under the cursor.
        viewport.setSplatRendering(false);QVERIFY(viewport.pickPoint(centre,&point));QVERIFY((point-QVector3D(0,0,.5f)).length()<1e-3f);viewport.setSplatRendering(true);
        // A double-click glides the pivot there, keeping the angle and the distance; a click on
        // nothing leaves it alone.
        camera.target={.01f,.005f,0};viewport.setCamera(camera);const QPoint below=centre.toPoint();
        QVector3D target;QVERIFY(viewport.pickPoint(below,&target));
        QTest::mouseDClick(&viewport,Qt::LeftButton,Qt::NoModifier,below);QVERIFY(viewport.focusing());
        QTRY_VERIFY_WITH_TIMEOUT(!viewport.focusing(),2000);
        QVERIFY((viewport.camera().target-target).length()<1e-4f);QCOMPARE(viewport.camera().distance,4.f);QCOMPARE(viewport.camera().yaw,0.f);
        const auto before=viewport.camera().target;QTest::mouseDClick(&viewport,Qt::LeftButton,Qt::NoModifier,{5,5});QVERIFY(!viewport.focusing());QCOMPARE(viewport.camera().target,before);
        // Navigating cancels a glide in progress.
        viewport.focusOn({1,1,1});QVERIFY(viewport.focusing());QTest::mousePress(&viewport,Qt::LeftButton,Qt::NoModifier,{5,5});QVERIFY(!viewport.focusing());
        QTest::mouseRelease(&viewport,Qt::LeftButton,Qt::NoModifier,{5,5});
    }
    void focusOnlyIncludesVisibleWorldPointsAndPreservesModes() {
        Viewport viewport;viewport.resize(500,500);auto frame=std::make_shared<RenderFrame>();
        frame->points={{{0,1,0},{1,0,0},0},{{100,1,0},{0,1,0},1},{{-100,1,0},{1,0,0},2,0}};viewport.setFrame(frame);
        Modifier crop;crop.crop.enabled=true;crop.crop.shape=CropShape::Box;crop.crop.width=crop.crop.depth=2;crop.crop.height=2;viewport.setModifiers({crop});viewport.setTransformMode(TransformMode::Scale);
        QVERIFY(viewport.focusVisible());QCOMPARE(viewport.camera().target,QVector3D(0,1,0));QVERIFY(viewport.camera().distance<1);QCOMPARE(viewport.transformMode(),TransformMode::Scale);
        Transform moved;moved.position={2,0,0};viewport.setTransform(moved);const auto camera=viewport.camera();QVERIFY(!viewport.focusVisible());QCOMPARE(viewport.camera().target,camera.target);
        crop.crop.transform.position={2,0,0};viewport.setModifiers({crop});QVERIFY(viewport.focusVisible());QCOMPARE(viewport.camera().target,QVector3D(2,1,0));
        Modifier green;green.type=ModifierType::RemoveGreen;Modifier purge;purge.type=ModifierType::PurgeIsolated;viewport.setModifiers({green,purge});QVERIFY(viewport.focusVisible());QCOMPARE(viewport.camera().target,QVector3D(2,1,0));
        qRegisterMetaType<ViewPreset>();QSignalSpy requested(&viewport,&Viewport::frameRequested);viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));viewport.setFocus();
        QTest::keyClick(&viewport,Qt::Key_Delete,Qt::KeypadModifier);QCOMPARE(requested.size(),1);QTest::keyClick(&viewport,Qt::Key_Period,Qt::KeypadModifier);QCOMPARE(requested.size(),2);QTest::keyClick(&viewport,Qt::Key_Delete);QCOMPARE(requested.size(),2);
    }
    void ghostFreezesWorldPoseAndBlendsOncePerPixel() {
        Viewport viewport;viewport.resize(600,450);viewport.setGrid(false);viewport.setFrontMarker(false);viewport.setPointSize(9);Camera camera;camera.yaw=camera.pitch=0;camera.distance=4;viewport.setCamera(camera);
        auto first=std::make_shared<RenderFrame>();first->seconds=.25;first->points={{{-.7f,0,0},{1,0,0},0},{{-.7f,0,0},{1,0,0},1},{{-.7f,0,0},{1,0,0},2}};viewport.setFrame(first);viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        QVERIFY(!viewport.ghostEnabled());QCOMPARE(viewport.ghostPointCount(),size_t(0));QVERIFY(viewport.setGhost(true));QCOMPARE(viewport.ghostPointCount(),size_t(3));QCOMPARE(viewport.ghostTime(),.25);
        auto second=std::make_shared<RenderFrame>();second->seconds=.75;second->points={{{.7f,0,0},{0,0,1},0}};viewport.setFrame(second);Transform moved;moved.position={.1f,0,0};viewport.setTransform(moved);
        const auto image=viewport.grabFramebuffer();int ghostPixels=0,bluePixels=0;int brightest=0;
        for (int y=int(image.height()*.2);y<int(image.height()*.8);++y) for (int x=int(image.width()*.1);x<int(image.width()*.7);++x) {const auto c=image.pixelColor(x,y);if (c.blue()>200 && c.red()<20 && c.green()<20) ++bluePixels;
            if (x<image.width()/2 && c.red()>35 && std::abs(c.red()-c.green())<6 && std::abs(c.red()-c.blue())<6) {++ghostPixels;brightest=std::max(brightest,c.red());}}
        QVERIFY(ghostPixels>10);QVERIFY(bluePixels>10);QVERIFY2(brightest<140,"Overlapping ghost points must remain translucent rather than accumulating opacity.");QCOMPARE(viewport.ghostTime(),.25);
        QCOMPARE(viewport.ghostOpacity(),.15f);
        auto ghostBrightness=[&] {const auto rendered=viewport.grabFramebuffer();int peak=0;for (int y=int(rendered.height()*.2);y<int(rendered.height()*.8);++y) for (int x=int(rendered.width()*.1);x<rendered.width()/2;++x) peak=std::max(peak,rendered.pixelColor(x,y).red());return peak;};
        viewport.setGhostOpacity(.6f);QVERIFY(ghostBrightness()>brightest+40);QCOMPARE(viewport.ghostTime(),.25);QCOMPARE(viewport.ghostPointCount(),size_t(3));
        // Not brightness: the scene behind the ghost already peaks at 30 here (the axes,
        // antialiased differently at every device pixel ratio), so only its ink answers
        // whether the ghost is gone - the same grey the disabled case counts below.
        auto ghostInk=[&] {const auto rendered=viewport.grabFramebuffer();int found=0;
            for (int y=int(rendered.height()*.2);y<int(rendered.height()*.8);++y) for (int x=int(rendered.width()*.1);x<rendered.width()/2;++x) {
                const auto c=rendered.pixelColor(x,y);
                if (c.red()>35 && std::abs(c.red()-c.green())<6 && std::abs(c.red()-c.blue())<6) ++found;}
            return found;};
        QVERIFY(ghostInk()>10);
        viewport.setGhostOpacity(0);QCOMPARE(ghostInk(),0);QVERIFY(viewport.ghostEnabled());viewport.setGhostOpacity(.15f);
        QVERIFY(viewport.focusVisible());QVERIFY(std::abs(viewport.camera().target.x()-.05f)<1e-5f);
        QVERIFY(!viewport.setGhost(false));QCOMPARE(viewport.ghostPointCount(),size_t(0));QVERIFY(viewport.focusVisible());QVERIFY(std::abs(viewport.camera().target.x()-.8f)<1e-5f);
        const auto disabled=viewport.grabFramebuffer();int grey=0;for (int y=int(disabled.height()*.2);y<int(disabled.height()*.8);++y) for (int x=int(disabled.width()*.1);x<int(disabled.width()*.48);++x) {const auto c=disabled.pixelColor(x,y);if (c.red()>35 && std::abs(c.red()-c.green())<6 && std::abs(c.red()-c.blue())<6) ++grey;}QCOMPARE(grey,0);
        QVERIFY(viewport.setGhost(true));viewport.setFrame({});QVERIFY(!viewport.ghostEnabled());QCOMPARE(viewport.ghostPointCount(),size_t(0));
    }
    void modifierPreviewUsesCropUnionAndOriginalRgb() {
        Viewport viewport;viewport.resize(600,450);viewport.setGrid(false);auto frame=std::make_shared<RenderFrame>();frame->coefficients=0;
        for (int i=0;i<3;++i) {PointVertex point{};point.position[0]=i==0 ? -1.5f : 1.5f;point.position[1]=1;point.color[i]=1;point.id=float(i);frame->points.push_back(point);}
        frame->records.resize(3);viewport.setFrame(frame);Camera camera;camera.target={0,1,0};camera.yaw=camera.pitch=0;camera.distance=6;viewport.setCamera(camera);
        frame->points[1].color[0]=frame->points[1].color[2]=.35f;frame->points[1].color[1]=.6f; // Desaturated sRGB green matches the linear-RGB default.
        Modifier first;first.crop.enabled=true;first.crop.radius=.5f;first.crop.height=2;first.crop.transform.position={-1.5f,0,0};Modifier second=first;second.crop.transform.position={1.5f,0,0};
        Modifier green;green.type=ModifierType::RemoveGreen;viewport.setModifiers({first,second,green});viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto count=[&](int channel) {const auto image=viewport.grabFramebuffer();int n=0;for (int y=160;y<image.height();++y) for (int x=0;x<image.width();++x) {const auto c=image.pixelColor(x,y);const int rgb[3]={c.red(),c.green(),c.blue()};if (rgb[channel]>150 && rgb[(channel+1)%3]<100 && rgb[(channel+2)%3]<100) ++n;}return n;};
        QVERIFY(count(0)>0);QCOMPARE(count(1),0);QVERIFY(count(2)>0);
        first.enabled=false;viewport.setModifiers({first,second,green});QCOMPARE(count(0),0);QVERIFY(count(2)>0);
        second.enabled=false;green.enabled=false;viewport.setModifiers({first,second,green});QVERIFY(count(0)>0);QVERIFY(count(1)>0);
        // A stack shared with its caller, as the editor's project shares it: the viewport keeps
        // the same data, and editing the caller's copy detaches it, so the edit is drawn.
        QVector<Modifier> stack{first,second,green};for (auto &m:stack) m.enabled=true;viewport.setModifiers(stack);QCOMPARE(count(1),0);
        viewport.setModifiers(stack);QCOMPARE(count(1),0);
        stack[2].enabled=false;viewport.setModifiers(stack);QVERIFY(count(1)>0);
        QCOMPARE(frame->points.size(),size_t(3));
    }
    void orthographicBackgroundHasNoColouredAxes() {
        Viewport viewport;viewport.resize(600,450);viewport.setAxes(true);viewport.show();QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto coloured=[&] {const auto image=viewport.grabFramebuffer();int count=0;for (int y=0;y<image.height();++y) for (int x=0;x<400;++x) {const auto c=image.pixelColor(x,y);if (std::max({c.red(),c.green(),c.blue()})-std::min({c.red(),c.green(),c.blue()})>70) ++count;}return count;};
        QVERIFY(coloured()>10);viewport.setViewPreset(ViewPreset::Top,true);QCOMPARE(coloured(),0);viewport.setViewPreset(ViewPreset::Front,true);QCOMPARE(coloured(),0);
    }
    void modeShortcutsAndNavigation() {
        Viewport viewport; viewport.resize(500,500); viewport.setGrid(false);
        viewport.setFrame(std::make_shared<RenderFrame>()); viewport.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewport)); viewport.setFocus();
        for (int group=0;group<3;++group) {
            const auto mode=TransformMode(group+1);const auto key=group==0 ? Qt::Key_G : group==1 ? Qt::Key_R : Qt::Key_S;
            QTest::keyClick(&viewport,key);QCOMPARE(viewport.transformMode(),mode);QCOMPARE(viewport.coordinateSpace(mode),CoordinateSpace::Global);
            QTest::keyClick(&viewport,key);QCOMPARE(viewport.transformMode(),mode);QCOMPARE(viewport.coordinateSpace(mode),CoordinateSpace::Local);
            QTest::keyClick(&viewport,key);QCOMPARE(viewport.transformMode(),mode);QCOMPARE(viewport.coordinateSpace(mode),CoordinateSpace::Global);
            QKeyEvent repeat(QEvent::KeyPress,key,Qt::NoModifier,QString(),true);QApplication::sendEvent(&viewport,&repeat);QCOMPARE(viewport.coordinateSpace(mode),CoordinateSpace::Global);
        }
        QTest::keyClick(&viewport,Qt::Key_Escape); QCOMPARE(viewport.transformMode(),TransformMode::None);
        QTest::keyClick(&viewport,Qt::Key_W);QTest::keyClick(&viewport,Qt::Key_E);QCOMPARE(viewport.transformMode(),TransformMode::None);
        for (auto mode : {TransformMode::Move,TransformMode::Rotate,TransformMode::Scale}) {
            viewport.setTransformMode(mode); const Transform before = viewport.transform();
            const Camera camera = viewport.camera();
            drag(viewport,{25,150},{55,170});
            QVERIFY(viewport.camera().yaw!=camera.yaw); QCOMPARE(viewport.transformMode(),mode);
            QCOMPARE(viewport.transform().position,before.position); QCOMPARE(viewport.transform().rotation,before.rotation);
            QCOMPARE(viewport.transform().scale,before.scale);
            const auto target = viewport.camera().target;
            drag(viewport,{25,150},{45,160},Qt::RightButton); QVERIFY(viewport.camera().target!=target);
            const float distance = viewport.camera().distance;
            QWheelEvent wheel(QPointF(25,150),QPointF(viewport.mapToGlobal(QPoint(25,150))),QPoint(),QPoint(0,120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
            QApplication::sendEvent(&viewport,&wheel); QVERIFY(viewport.camera().distance<distance);
            QCOMPARE(viewport.transform().position,before.position); QCOMPARE(viewport.transform().rotation,before.rotation);
            QCOMPARE(viewport.transform().scale,before.scale);
        }
    }
    void viewCubeAndNumpadViews() {
        Viewport viewport; viewport.resize(600,500); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto *cube = viewport.findChild<ViewCube *>(); QVERIFY(cube);
        const ViewPreset presets[] = {ViewPreset::Front,ViewPreset::Back,ViewPreset::Left,ViewPreset::Right,ViewPreset::Top,ViewPreset::Bottom};
        // Aim a free camera at each face, then click the cube centre: that face is the one under it.
        const float aims[][2] = {{0,0},{180,0},{-90,0},{90,0},{0,80},{0,-80}};
        const QPoint centre(cube->width()/2,45);
        for (int i=0; i<6; ++i) {
            Camera camera = viewport.camera(); camera.preset = ViewPreset::Free; camera.orthographic = false;
            camera.yaw = aims[i][0]; camera.pitch = aims[i][1]; viewport.setCamera(camera);
            QTest::mouseClick(cube,Qt::LeftButton,Qt::NoModifier,centre);
            QCOMPARE(viewport.camera().preset,presets[i]); QVERIFY(viewport.camera().orthographic);
            const auto view = viewport.camera().viewMatrix();
            for (int row=0; row<4; ++row) for (int col=0; col<4; ++col) QVERIFY(std::isfinite(view(row,col)));
        }
        QTest::keyClick(&viewport,Qt::Key_1,Qt::KeypadModifier); QCOMPARE(viewport.camera().preset,ViewPreset::Front);
        QTest::keyClick(&viewport,Qt::Key_End,Qt::KeypadModifier); QCOMPARE(viewport.camera().preset,ViewPreset::Front);
        QTest::keyClick(&viewport,Qt::Key_3,Qt::ControlModifier | Qt::KeypadModifier); QCOMPARE(viewport.camera().preset,ViewPreset::Left);
        QTest::keyClick(&viewport,Qt::Key_7,Qt::KeypadModifier); QCOMPARE(viewport.camera().preset,ViewPreset::Top);
        QTest::keyClick(&viewport,Qt::Key_9,Qt::KeypadModifier); QCOMPARE(viewport.camera().preset,ViewPreset::Bottom);
        QTest::keyClick(&viewport,Qt::Key_5,Qt::KeypadModifier); QVERIFY(!viewport.camera().orthographic);
        QTest::keyClick(&viewport,Qt::Key_5,Qt::KeypadModifier); QVERIFY(viewport.camera().orthographic);
        drag(viewport,{20,220},{50,240});
        QCOMPARE(viewport.camera().preset,ViewPreset::Free); QVERIFY(!viewport.camera().orthographic);
        QTest::keyClick(&viewport,Qt::Key_5,Qt::KeypadModifier); QVERIFY(!viewport.camera().orthographic);
        viewport.setViewPreset(ViewPreset::Front);
        QTest::keyClick(&viewport,Qt::Key_6,Qt::KeypadModifier); QCOMPARE(viewport.camera().preset,ViewPreset::Free); QVERIFY(!viewport.camera().orthographic);
        QVERIFY(!viewport.handleViewKey(Qt::Key_1,Qt::NoModifier));
    }
    void walkingSlidesTheFloorInASeamlessLoop() {
        Viewport viewport; viewport.resize(600,500); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto grab = [&](bool walking, double distance) { viewport.setFloorScroll(walking, distance); return viewport.grabFramebuffer(); };
        const auto still = grab(false, 0), start = grab(true, 0);
        QVERIFY(start != still); // the quarter-metre grid appears
        QCOMPARE(grab(true, 5), start); // one major period later the floor looks the same
        QVERIFY(grab(true, 1.3) != start);
        QCOMPARE(grab(false, 2), still); // and it goes away again
    }
    void backgroundToggleIsDisplayOnly() {
        Viewport viewport; viewport.resize(600,500); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto *cube = viewport.findChild<ViewCube *>(); QVERIFY(cube); QVERIFY(!viewport.lightBackground());
        auto corner = [&] { return viewport.grabFramebuffer().pixelColor(4,viewport.height()/2).lightness(); };
        QVERIFY(corner()<60);
        QTest::mouseClick(cube,Qt::LeftButton,Qt::NoModifier,{120,100}); QVERIFY(viewport.lightBackground()); QVERIFY(corner()>150);
        QTest::mouseClick(cube,Qt::LeftButton,Qt::NoModifier,{40,100}); QVERIFY(!viewport.lightBackground()); QVERIFY(corner()<60);
    }
    void viewCubeHoverClearsWhenOrbitingAway() {
        Viewport viewport; viewport.resize(600,500); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto *cube = viewport.findChild<ViewCube *>(); QVERIFY(cube);
        // Sample the front face below its label.
        const QPoint face(cube->width()/2,60);
        auto background = [&] { const auto image = cube->grab().toImage(); const double dpr = cube->devicePixelRatioF(); return image.pixelColor(qRound(face.x()*dpr),qRound(face.y()*dpr)); };
        viewport.setViewPreset(ViewPreset::Front);
        QTest::mouseMove(cube,face); auto selected = background(); QVERIFY(selected.green()>selected.red()+20);
        QEvent leave(QEvent::Leave); QApplication::sendEvent(cube,&leave);
        drag(viewport,{20,220},{50,240}); QCOMPARE(viewport.camera().preset,ViewPreset::Free);
        auto free = background(); QCOMPARE(free,EditorTheme::panelBorder());
        QMouseEvent hover(QEvent::MouseMove,QPointF(face),QPointF(cube->mapToGlobal(face)),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(cube,&hover); auto hovered = background(); QVERIFY(hovered.green()>hovered.red());
        QCOMPARE(viewport.camera().preset,ViewPreset::Free); QApplication::sendEvent(cube,&leave);
        free = background(); QCOMPARE(free,EditorTheme::panelBorder());
    }
    void localMoveAndCropTargetIsolation() {
        Viewport viewport; viewport.resize(500,500); viewport.setGrid(false); viewport.setFrame(std::make_shared<RenderFrame>());
        Camera camera; camera.yaw = 30; camera.pitch = 20; viewport.setCamera(camera);
        viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        Transform rotated; rotated.rotation.setZ(90); viewport.setTransform(rotated); viewport.setTransformMode(TransformMode::Move);
        QCOMPARE(viewport.coordinateSpace(TransformMode::Move),CoordinateSpace::Global);
        QPoint globalHandle = colouredHandle(viewport,0);
        QPoint globalOutward = globalHandle-QPoint(250,250); globalOutward = QPoint(qRound(globalOutward.x()*0.4),qRound(globalOutward.y()*0.4));
        drag(viewport,globalHandle,globalHandle+globalOutward);
        QVERIFY(viewport.transform().position.x()>0.01f); QVERIFY(std::abs(viewport.transform().position.y())<1e-5f);
        viewport.setTransform(rotated);
        viewport.setCoordinateSpace(TransformMode::Move,CoordinateSpace::Local);
        QPoint handle = colouredHandle(viewport,0); QVERIFY(!handle.isNull());
        QPoint outward = handle-QPoint(250,250); outward = QPoint(qRound(outward.x()*0.4),qRound(outward.y()*0.4));
        drag(viewport,handle,handle+outward);
        QVERIFY(viewport.transform().position.y()>0.01f); QVERIFY(std::abs(viewport.transform().position.x())<1e-5f);
        viewport.setTransform({}); CropVolume crop; crop.enabled = true; crop.radius = crop.radiusZ = 0.4f; crop.height = 1;
        viewport.setCrop(crop); viewport.setCropEditing(true);
        qRegisterMetaType<CropVolume>(); QSignalSpy edited(&viewport,&Viewport::cropEdited);
        handle = colouredHandle(viewport,0); outward = handle-QPoint(250,250); outward = QPoint(qRound(outward.x()*0.4),qRound(outward.y()*0.4));
        drag(viewport,handle,handle+outward);
        QVERIFY(viewport.crop().transform.position.length()>0.01f); QCOMPARE(viewport.transform().position,QVector3D()); QVERIFY(!edited.isEmpty());
        viewport.setCropEditing(false); QCOMPARE(viewport.crop().enabled,true);
    }
    void cropEditingIsLocalAndScalingResizes() {
        Viewport viewport; viewport.resize(500,500); viewport.setGrid(false);
        Camera camera; camera.yaw = 30; camera.pitch = 20; camera.distance = 4; viewport.setCamera(camera);
        Transform capture; capture.position = {0.5f,0.3f,-0.2f}; capture.rotation = {15,20,25}; capture.scale = {1.2f,0.9f,1.4f};
        viewport.setTransform(capture);
        auto frame = std::make_shared<RenderFrame>(); frame->records.push_back(Splat{}); viewport.setFrame(frame);
        CropVolume crop; crop.enabled = true; crop.radius = 0.5f; crop.radiusZ = 0.8f; crop.height = 1.5f;
        viewport.setCrop(crop); viewport.setCropEditing(true);
        viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        // Scale is always local while editing a crop, whatever the scene chose; Rotate keeps it.
        viewport.setCoordinateSpace(TransformMode::Scale,CoordinateSpace::Global);
        QCOMPARE(viewport.coordinateSpace(TransformMode::Scale),CoordinateSpace::Local);
        QCOMPARE(viewport.chosenCoordinateSpace(TransformMode::Scale),CoordinateSpace::Global);
        QCOMPARE(viewport.coordinateSpace(TransformMode::Rotate),CoordinateSpace::Global);
        viewport.setDisplayedComponent(1,0,36);
        QVERIFY(std::abs(viewport.crop().transform.rotation.x()-36)<0.001f);
        QCOMPARE(viewport.crop().transform.position,crop.transform.position); // the base stays put
        viewport.setDisplayedComponent(1,0,0);
        // Scaling with the gizmo resizes the volume and leaves its scale at 1.
        viewport.setTransformMode(TransformMode::Scale);
        drag(viewport,{250,250},{285,220});
        const auto resized = viewport.crop();
        QVERIFY(resized.radius>crop.radius*1.5f);
        QVERIFY(std::abs(resized.radiusZ/resized.radius-crop.radiusZ/crop.radius)<1e-4f);
        QVERIFY(std::abs(resized.height/resized.radius-crop.height/crop.radius)<1e-4f);
        QCOMPARE(resized.transform.scale,QVector3D(1,1,1));
        QCOMPARE(viewport.transform().position,capture.position); QCOMPARE(viewport.transform().scale,capture.scale);
    }
    void movingCaptureLeavesCropFixedAndChangesWorldMembership() {
        Viewport viewport; viewport.resize(600,400); viewport.setGrid(false); viewport.setPointSize(10);
        Camera camera; camera.yaw = camera.pitch = 0; viewport.setCamera(camera);
        auto frame = std::make_shared<RenderFrame>(); frame->points = {{{0,0.3f,0},{1,0,0},0}}; viewport.setFrame(frame);
        CropVolume crop; crop.enabled = true; crop.radius = crop.radiusZ = 0.4f; crop.height = 1; viewport.setCrop(crop);
        viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto redPixels = [&] { const auto image = viewport.grabFramebuffer(); int count = 0;
            for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) { const auto c = image.pixelColor(x,y); if (c.red()>240 && c.green()<10 && c.blue()<10) ++count; } return count;
        };
        // Reddish: the red point itself, or what editing tints red because a crop removes it.
        auto reddish = [&] { const auto image = viewport.grabFramebuffer(); int count = 0;
            for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) { const auto c = image.pixelColor(x,y); if (c.red()>220 && c.green()<60 && c.blue()<80) ++count; } return count;
        };
        QVERIFY(redPixels()>30); Transform capture; capture.position = {1,0,0}; viewport.setTransform(capture);
        QCOMPARE(viewport.crop().transform.position,crop.transform.position); QCOMPARE(reddish(),0);
        // Editing shows what the crops would remove, in red, by default.
        viewport.setCropEditing(true); QVERIFY(reddish()>30); QCOMPARE(redPixels(),0); QCOMPARE(viewport.transform().position,capture.position);
    }
    void cropClipsOnlyWhenNotEditing() {
        Viewport viewport; viewport.resize(600,400); viewport.setGrid(false); viewport.setPointSize(10);
        Camera camera; camera.yaw = camera.pitch = 0; viewport.setCamera(camera);
        auto frame = std::make_shared<RenderFrame>(); frame->total = 2;
        frame->points = {{{0,0,0},{0,1,0},0},{{0.9f,0,0},{1,0,0},1}}; viewport.setFrame(frame);
        CropVolume crop; crop.enabled = true; crop.radius = crop.radiusZ = 0.4f; crop.height = 1;
        viewport.setCrop(crop); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto countRed = [&] {
            const QImage image = viewport.grabFramebuffer(); int red = 0;
            for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) {
                const auto c = image.pixelColor(x,y); if (c.red()>240 && c.green()<10 && c.blue()<10) ++red;
            }
            return red;
        };
        auto reddish = [&] { const auto image = viewport.grabFramebuffer(); int count = 0;
            for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) { const auto c = image.pixelColor(x,y); if (c.red()>220 && c.green()<60 && c.blue()<80) ++count; } return count;
        };
        // Outside editing what a crop removes is hidden; while editing it is shown in red, or
        // hidden when the crop asks for that. The normal view never changes with it.
        QCOMPARE(reddish(),0); viewport.setCropEditing(true); QVERIFY(reddish()>30);
        crop.showRemovedInRed = false; viewport.setCrop(crop); QCOMPARE(reddish(),0);
        viewport.setCropEditing(false); QCOMPARE(reddish(),0);
        crop.showRemovedInRed = true; viewport.setCrop(crop); QCOMPARE(reddish(),0);
        crop.enabled = false; viewport.setCrop(crop); QVERIFY(countRed()>30);
        QCOMPARE(frame->points.size(),size_t(2)); // Crop preview never removes source points.
    }
    void statisticsCountTheSplatsDrawnInAll() {
        // Source points are the frame's; visible, those a crop or modifier leaves, on screen or not.
        Viewport viewport; viewport.resize(600,400); viewport.setGrid(false);
        auto frame = std::make_shared<RenderFrame>(); frame->total = 3;
        frame->points = {{{0,0,0},{0,1,0},0},{{0.9f,0,0},{1,0,0},1},{{50,0,0},{1,0,0},2}}; viewport.setFrame(frame);
        viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto *label = viewport.findChild<QLabel *>("viewportStatistics"); QVERIFY(label);
        QTRY_VERIFY(label->text().startsWith("3 source points   \u00b7   3 visible"));
        CropVolume crop; crop.enabled = true; crop.radius = crop.radiusZ = 0.4f; crop.height = 1; viewport.setCrop(crop);
        QTRY_VERIFY(label->text().startsWith("3 source points   \u00b7   1 visible"));
        // Edited, the crop shows what it removes in red: still removed.
        viewport.setCropEditing(true); viewport.update();
        QTRY_VERIFY(label->text().startsWith("3 source points   \u00b7   1 visible"));
        crop.enabled = false; viewport.setCrop(crop);
        QTRY_VERIFY(label->text().startsWith("3 source points   \u00b7   3 visible"));
    }
    void boxAndCylinderUseTheirOwnGpuBoundary() {
        Viewport viewport; viewport.resize(600,400); viewport.setGrid(false); viewport.setPointSize(10);
        Camera camera; camera.yaw = camera.pitch = 0; viewport.setCamera(camera);
        auto frame = std::make_shared<RenderFrame>(); frame->points = {{{0.35f,0,0.35f},{1,0,0},0}}; viewport.setFrame(frame);
        CropVolume crop; crop.enabled = true; crop.radius = crop.radiusZ = 0.4f; crop.height = 1; crop.width = crop.depth = 0.8f;
        viewport.setCrop(crop); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto redPixels = [&] { const auto image = viewport.grabFramebuffer(); int count = 0;
            for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) { const auto c = image.pixelColor(x,y); if (c.red()>240 && c.green()<10 && c.blue()<10) ++count; } return count;
        };
        QCOMPARE(redPixels(),0); crop.shape = CropShape::Box; viewport.setCrop(crop); QVERIFY(redPixels()>30);
        // While editing, the colour code lightens what is kept half way to white.
        auto lightened = [&] { const auto image = viewport.grabFramebuffer(); int count = 0;
            for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) { const auto c = image.pixelColor(x,y); if (c.red()>240 && c.green()>100 && c.green()<160 && std::abs(c.green()-c.blue())<12) ++count; } return count; };
        viewport.setCropEditing(true); QVERIFY(lightened()>30); QCOMPARE(redPixels(),0); QCOMPARE(frame->points.size(),size_t(1));
    }
    void movePlaneHandlesMoveAlongTwoAxes() {
        Viewport viewport; viewport.resize(500,500); viewport.setGrid(false);
        Camera camera; camera.yaw = 30; camera.pitch = 35; camera.distance = 4; viewport.setCamera(camera);
        auto frame = std::make_shared<RenderFrame>(); frame->records.push_back(Splat{});
        viewport.setFrame(frame); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        viewport.setTransformMode(TransformMode::Move);
        // The square normal to Y is drawn in the Y arrow's green at 70%: find its middle.
        const QImage image = viewport.grabFramebuffer(); const double dpr = viewport.devicePixelRatioF();
        double sx = 0, sy = 0; int n = 0;
        for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) {
            const auto c = image.pixelColor(x,y);
            if (std::abs(c.red()-54)<6 && std::abs(c.green()-161)<6 && std::abs(c.blue()-54)<6) { sx += x; sy += y; ++n; }
        }
        QVERIFY(n>20);
        const QPoint square(qRound(sx/n/dpr),qRound(sy/n/dpr));
        drag(viewport,square,square+QPoint(40,25));
        const auto p = viewport.transform().position;
        QVERIFY(std::abs(p.x())>0.01f); QVERIFY(std::abs(p.z())>0.01f); QCOMPARE(p.y(),0.0f);
    }
    void gizmoChangesTransformsAndEscapeCancelsDrag() {
        qRegisterMetaType<Transform>();
        Viewport viewport; viewport.resize(500,500); viewport.setGrid(false);
        Camera camera; camera.yaw = 30; camera.pitch = 20; camera.distance = 4; viewport.setCamera(camera);
        auto frame = std::make_shared<RenderFrame>();
        Splat source{}; source.scale[0] = 0.123f; frame->records.push_back(source);
        viewport.setFrame(frame); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        QSignalSpy edited(&viewport,&Viewport::transformEdited);
        viewport.setTransformMode(TransformMode::Move);
        QPoint handle = colouredHandle(viewport,0); QVERIFY(!handle.isNull());
        QPoint outward = handle-QPoint(250,250); outward = QPoint(qRound(outward.x()*0.4),qRound(outward.y()*0.4));
        drag(viewport,handle,handle+outward);
        QVERIFY(viewport.transform().position.x()>0.01f); QCOMPARE(viewport.transform().position.y(),0.0f);
        QCOMPARE(viewport.transform().position.z(),0.0f); QVERIFY(!edited.isEmpty());
        QCOMPARE(viewport.camera().yaw,camera.yaw); QCOMPARE(viewport.camera().pitch,camera.pitch);

        viewport.setTransform({}); viewport.setTransformMode(TransformMode::Rotate);
        handle = colouredHandle(viewport,2); QVERIFY(!handle.isNull());
        const QPointF offset = handle-QPoint(250,250); const double angle = 0.45;
        const QPoint end = QPoint(250,250)+QPoint(qRound(offset.x()*std::cos(angle)-offset.y()*std::sin(angle)),qRound(offset.x()*std::sin(angle)+offset.y()*std::cos(angle)));
        drag(viewport,handle,end); QVERIFY(viewport.transform().rotation.length()>5);
        QCOMPARE(viewport.transform().position,QVector3D()); QCOMPARE(viewport.transform().scale,QVector3D(1,1,1));

        viewport.setTransform({}); viewport.setTransformMode(TransformMode::Scale);
        drag(viewport,{250,250},{285,220});
        QVERIFY(viewport.transform().scale.x()>1.5f);
        QCOMPARE(viewport.transform().scale.x(),viewport.transform().scale.y());
        QCOMPARE(viewport.transform().scale.x(),viewport.transform().scale.z());
        QCOMPARE(frame->records[0].scale[0],0.123f); // Scene manipulation preserves source Gaussian data.

        viewport.setTransform({}); viewport.setTransformMode(TransformMode::Move);
        handle = colouredHandle(viewport,0); QTest::mousePress(&viewport,Qt::LeftButton,Qt::NoModifier,handle);
        QMouseEvent move(QEvent::MouseMove,QPointF(handle+outward),QPointF(viewport.mapToGlobal(handle+outward)),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&viewport,&move); QVERIFY(viewport.transform().position.length()>0.01f);
        QTest::keyClick(&viewport,Qt::Key_Escape);
        QCOMPARE(viewport.transformMode(),TransformMode::None); QCOMPARE(viewport.transform().position,QVector3D());
        QTest::mouseRelease(&viewport,Qt::LeftButton,Qt::NoModifier,handle+outward);
    }
    void splatsFollowTheirCovarianceAndOpacity() {
        Viewport viewport; viewport.resize(500,500); viewport.setGrid(false);
        Camera camera; camera.target = {0,0,0}; camera.yaw = camera.pitch = 0; camera.distance = 3; viewport.setCamera(camera);
        auto make = [&](float qz,float qw,float opacity) {
            auto frame = std::make_shared<RenderFrame>(); frame->total = 1;
            Splat s{{0,0,0},{0,0,qz,qw},{0.3f,0.02f,0.02f},{1,0,0,opacity},0};
            frame->records = {s}; frame->active = {1}; frame->points = {{{0,0,0},{1,0,0},0}}; return frame; };
        // Width and height of the reddish footprint, and its brightest red.
        auto footprint = [&] { const auto image = viewport.grabFramebuffer(); int left=image.width(),right=-1,top=image.height(),bottom=-1,peak=0;
            for (int y=0;y<image.height();++y) for (int x=0;x<image.width();++x) { const auto c = image.pixelColor(x,y);
                if (c.red()>c.green()+40) {left=std::min(left,x);right=std::max(right,x);top=std::min(top,y);bottom=std::max(bottom,y);peak=std::max(peak,c.red());} }
            return std::array<int,3>{right-left+1,bottom-top+1,peak}; };
        viewport.setFrame(make(0,1,1)); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        const auto point = footprint(); QVERIFY(point[0]<20 && point[1]<20);
        viewport.setSplatRendering(true); QVERIFY(viewport.splatRendering());
        const auto along = footprint(); QVERIFY2(along[0]>8*along[1], qPrintable(QString("%1x%2").arg(along[0]).arg(along[1]))); QVERIFY(along[2]>200);
        // A quarter turn about Z stands it up; half the opacity halves its strength.
        viewport.setFrame(make(std::sqrt(0.5f),std::sqrt(0.5f),1)); const auto upright = footprint(); QVERIFY(upright[1]>8*upright[0]);
        viewport.setFrame(make(0,1,0.5f)); const auto faint = footprint(); QVERIFY(faint[2]<along[2]-60);
        viewport.setSplatRendering(false); const auto back = footprint(); QVERIFY(back[0]<20 && back[1]<20);
    }
    void needleSplatsFadeWithTheirFootprint() {
        // A red needle far thinner than a pixel, on black: with the anti-aliasing compensation
        // it is a faint trace, not the solid line it would be at full opacity.
        Viewport viewport; viewport.resize(400,400); viewport.setGrid(false);
        Camera camera; camera.target = {0,0,0}; camera.yaw = camera.pitch = 0; camera.distance = 3; viewport.setCamera(camera);
        auto frame = std::make_shared<RenderFrame>(); frame->total = 1;
        frame->records = {Splat{{0,0,0},{0,0,0,1},{0.0001f,0.4f,0.0001f},{1,0,0,1},0}}; frame->active = {1}; frame->points = {{{0,0,0},{1,0,0},0}};
        viewport.setFrame(frame); viewport.setSplatRendering(true); viewport.show(); QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        auto peak = [&] { const auto image = viewport.grabFramebuffer(); int best = 0;
            for (int y=0;y<image.height();++y) for (int x=0;x<image.width();++x) best = std::max(best,image.pixelColor(x,y).red()-image.pixelColor(x,y).green());
            return best; };
        // A capture without the hint is plain 3DGS: the needle is drawn at full strength.
        QVERIFY(!viewport.splatAntialiasing()); const int plain = peak(); QVERIFY2(plain>150, qPrintable(QString::number(plain)));
        viewport.setSplatAntialiasing(true); const int faint = peak(); QVERIFY2(faint>0 && faint<80, qPrintable(QString::number(faint)));
        // Baked for plain renderers, the needle fades by itself and the compensation is off.
        Modifier bake; bake.id = Project::newId(); bake.type = ModifierType::BakeAntialiasing; bake.bakeDistance = 3; bake.bakeScreenHeight = 400;
        viewport.setModifiers({bake}); const int baked = peak(); QVERIFY2(baked>0 && baked<80, qPrintable(QString::number(baked)));
        viewport.setSplatAntialiasing(false); QCOMPARE(peak(), baked);
    }
    void splatOrderFollowsTheCameraFromTheSortingThread() {
        // Red in front of blue seen from one side; from the other, blue must end up in front once
        // the background sort lands. Every paint in between draws a valid (older) order.
        auto viewport = std::make_unique<Viewport>(); viewport->resize(300,300); viewport->setGrid(false);
        Camera camera; camera.target = {0,0,0}; camera.yaw = camera.pitch = 0; camera.distance = 4; viewport->setCamera(camera);
        // Along the line of sight: red nearer the camera, blue behind it.
        const auto v = camera.viewMatrix(); const QVector3D near = QVector3D(v(2,0),v(2,1),v(2,2)).normalized()*0.3f;
        auto frame = std::make_shared<RenderFrame>(); frame->total = 2;
        const Splat red{{near.x(),near.y(),near.z()},{0,0,0,1},{0.2f,0.2f,0.2f},{1,0,0,0.95f},0}, blue{{-near.x(),-near.y(),-near.z()},{0,0,0,1},{0.2f,0.2f,0.2f},{0,0,1,0.95f},1};
        frame->records = {red,blue}; frame->active = {1,1};
        frame->points = {{{red.position[0],red.position[1],red.position[2]},{1,0,0},0},{{blue.position[0],blue.position[1],blue.position[2]},{0,0,1},1}};
        viewport->setSplatRendering(true); viewport->setFrame(frame); viewport->show(); QVERIFY(QTest::qWaitForWindowExposed(viewport.get()));
        auto centre = [&] { const auto image = viewport->grabFramebuffer(); return image.pixelColor(image.width()/2,image.height()/2); };
        const auto first = centre(); const bool redFirst = first.red()>first.blue(); QVERIFY(redFirst);
        QVERIFY(std::abs(first.red()-first.blue())>100);
        camera.yaw = 180; viewport->setCamera(camera);
        QTRY_VERIFY_WITH_TIMEOUT([&] { const auto c = centre(); return (c.red()>c.blue())!=redFirst && std::abs(c.red()-c.blue())>100; }(), 3000);
        // Destroying it with a sort just requested must neither crash nor hang.
        camera.yaw = 90; viewport->setCamera(camera); centre(); viewport.reset();
    }
    void opaquePointsAndFixedSize() {
        Viewport viewport; viewport.resize(400,400); viewport.setGrid(false); viewport.setPointSize(10);
        Camera camera; camera.yaw = camera.pitch = 0; camera.distance = 4; viewport.setCamera(camera);
        auto frame = std::make_shared<RenderFrame>(); frame->total = 2;
        Splat transparent{}; transparent.position[0] = -0.4f; transparent.color[0] = 1;
        transparent.color[3] = 0; transparent.scale[0] = 1000; transparent.scale[1] = 0.01f; transparent.scale[2] = 1;
        Splat small{}; small.position[0] = 0.4f; small.color[1] = small.color[3] = 1;
        small.scale[0] = small.scale[1] = small.scale[2] = 0.0001f; small.id = 1;
        frame->records = {transparent,small}; frame->active = {1,1};
        frame->points = {{{-0.4f,0,0},{1,0,0},0},{{0.4f,0,0},{0,1,0},1}};
        viewport.setFrame(frame); viewport.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewport));
        QTest::qWait(100);
        QVERIFY2(viewport.renderError().isEmpty(),qPrintable(viewport.renderError()));
        const QImage image = viewport.grabFramebuffer(); QVERIFY(!image.isNull());
        int red = 0, green = 0;
        for (int y=0; y<image.height(); ++y) for (int x=0; x<image.width(); ++x) {
            const auto pixel = image.pixelColor(x,y);
            if (pixel.red()>240 && pixel.green()<10 && pixel.blue()<10) ++red;
            if (pixel.green()>240 && pixel.red()<10 && pixel.blue()<10) ++green;
        }
        QVERIFY2(red>30,"A source record with zero opacity must still draw an opaque point.");
        QVERIFY(green>30); QVERIFY(std::abs(red-green)<=10); // Equal footprint despite different Gaussian scales.
        QCOMPARE(frame->records[0].color[3],0.0f); QCOMPARE(frame->records[0].scale[0],1000.0f);
    }
};
int main(int argc, char **argv) {
    QSurfaceFormat format; format.setVersion(3,3); format.setProfile(QSurfaceFormat::CoreProfile); format.setDepthBufferSize(24);
    QSurfaceFormat::setDefaultFormat(format); QApplication app(argc,argv);
    ViewportTests test; return QTest::qExec(&test,argc,argv);
}
#include "viewport_tests.moc"

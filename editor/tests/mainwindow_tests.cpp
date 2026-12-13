// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See ../LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "mainwindow.h"
#include "playbackcheck.h"
#include "viewport.h"
#include "viewcube.h"
#include "rangeslider.h"
#include "taskqueuedialog.h"
#include "exporttask.h"
#include <QProgressBar>
#include "modifierpanel.h"
#include "exportcapture.h"
#include "lightingnormals.h"
#include "vgssign.h"
#include "editortheme.h"
#include "capturesettingsdialog.h"
#include "audiomix.h"
#include "mintwriter.h"
#include <QAudioOutput>
#include <QMediaPlayer>
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
#include <QAudioBufferOutput>
#include <QAudioBuffer>
#endif
#include <random>
#include <optional>
#include <QAbstractButton>
#include <QApplication>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QPushButton>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QFile>
#include <QComboBox>
#include <QInputDialog>
#include <QLineEdit>
#include <QTimer>
#include <QTreeWidget>
#include <QSplitter>
#include <QHBoxLayout>
#include <QListWidget>
#include <QToolBar>
#include <QToolButton>
#include <QMenu>
#include <QToolButton>
#include <QMenu>
#include <QMenuBar>
#include <QGroupBox>
#include <QCheckBox>
#include <QTableWidget>
#include <QLabel>
#include <QMessageBox>
#include <QProgressDialog>
#include <QScrollArea>
#include <QScrollBar>
#include <QFormLayout>
#include <QSlider>
#include <QWheelEvent>
#include <QPainter>
#include <QtTest>

// Playback decodes ahead of the clock (PlaybackAhead). These play a small capture and
// check every frame put on screen against the playhead at that moment.
struct PlaybackFixture {
    QTemporaryDir dir;
    std::unique_ptr<MainWindow> window;
    Viewport *viewport=nullptr;RangeSlider *slider=nullptr;
    // A capture of `frames` frames; with `purge`, opened as a project with a Purge isolated.
    bool open(int frames,bool purge=false,int degree=0) {
        if (!dir.isValid()) return false;
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        QString path=dir.filePath("play.vgs");
        if (!playbackcheck::writeCapture(path,frames,degree).isEmpty()) return false;
        if (purge) {
            Project project;project.asset=path;project.out=(frames-1)/playbackcheck::Fps;Modifier m;m.type=ModifierType::PurgeIsolated;m.id=Project::newId();m.name="Purge";project.modifiers={m};
            path=dir.filePath("play.vgsproj");QString error;if (!project.write(path,&error)) return false;
        }
        window=std::make_unique<MainWindow>(nullptr,dir.filePath("presets"));window->resize(1200,800);window->show();
        if (!QTest::qWaitForWindowExposed(window.get())) return false;
        viewport=window->findChild<Viewport *>();slider=window->findChild<RangeSlider *>();
        if (!viewport || !slider) return false;
        window->openPath(path);
        if (!QTest::qWaitFor([&] {return viewport->frame()!=nullptr;},30000)) return false;
        // Opening settles first: a project puts its playhead back, which stops playback.
        QTest::qWait(500);return true;
    }
    int shown() const {return viewport->frame() ? int(std::lround(viewport->frame()->seconds*playbackcheck::Fps)) : -1;}
    // The button: a shortcut depends on where the focus is.
    void play() {if (auto *button=window->findChild<QAbstractButton *>("playPause")) button->click();else QFAIL("No play button.");}
    ~PlaybackFixture() {if (window) window->setWindowModified(false);}
};
// A slow decode for the scope: the worker falls behind the clock.
struct DecodeDelay {
    explicit DecodeDelay(int ms) {qputenv("VGS_TEST_DECODE_DELAY_MS",QByteArray::number(ms));}
    ~DecodeDelay() {qunsetenv("VGS_TEST_DECODE_DELAY_MS");}
};

class MainWindowTests : public QObject {
    Q_OBJECT
private slots:
    void lightingOnRealCapture() {
        const auto asset=qEnvironmentVariable("VGS_LIGHTING_CAPTURE");if (asset.isEmpty()) QSKIP("Set VGS_LIGHTING_CAPTURE for the manual capture inspection.");
        const auto output=qEnvironmentVariable("VGS_LIGHTING_OUTPUT",QDir::tempPath());QVERIFY(QDir().mkpath(output));QTemporaryDir settings;
        if (qEnvironmentVariableIsSet("VGS_LIGHTING_APP_CACHE")) {QCoreApplication::setOrganizationName("VGS");QCoreApplication::setApplicationName("VGS Editor");}
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,settings.path());
        const bool cold=qEnvironmentVariableIsSet("VGS_LIGHTING_COLD");
        Project p;p.asset=asset;p.modifiers.clear();
        if (QFileInfo(asset).suffix().compare("mint",Qt::CaseInsensitive)==0) {
            MintFile mint;QString error;
            QVERIFY2(mint.openReadOnly(asset,&error),qPrintable(error));
            p.out=mint.duration()-1/mint.frameRate();
        } else {
            auto capture=vgsdec::Capture::openFile(asset.toStdString());
            p.out=capture.duration()-1/capture.frameRate();
        }
        Modifier m;m.id=Project::newId();m.name="Lighting";m.type=ModifierType::Lighting;p.modifiers.append(m);p.selectedModifier=m.id;
        if (cold || qEnvironmentVariableIsSet("VGS_LIGHTING_RECALCULATE")) {
            p.modifiers.back().recalculateNormals=true;
            if (cold) {
                p.modifiers.back().normalRadius=.0431;
                QCOMPARE(LightingNormals::bakedChunks(p),0);
            }
        }
        p.camera.target={0,1,0};p.camera.yaw=0;p.camera.pitch=5;p.camera.distance=3;QString error;const auto project=output+"/lighting-demo.vgsproj";QVERIFY2(p.write(project,&error),qPrintable(error));
        MainWindow window(nullptr,settings.filePath("presets"));window.resize(1400,950);window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));window.openPath(project);
        auto *viewport=window.findChild<Viewport *>();QVERIFY(viewport);QTRY_VERIFY_WITH_TIMEOUT(viewport->frame() && (cold || !viewport->frame()->normals.empty()),30000);
        viewport->setSplatRendering(true);QVERIFY(viewport->focusVisible());
        auto *preset=window.findChild<QComboBox *>("lightingPreset");auto *shadows=window.findChild<QComboBox *>("selfShadows");QVERIFY(preset);QVERIFY(shadows);
        for (int i=0;i<5;++i) {
            preset->setCurrentIndex(i);QMetaObject::invokeMethod(preset,"activated",Q_ARG(int,i));QTest::qWait(150);
            QVERIFY2(viewport->renderError().isEmpty(),qPrintable(viewport->renderError()));QVERIFY(viewport->cleanImage(768).save(output+QString("/lighting-%1.png").arg(i)));
        }
        if (qEnvironmentVariableIsSet("VGS_LIGHTING_PRESET")) {
            const int index=qEnvironmentVariableIntValue("VGS_LIGHTING_PRESET");
            QVERIFY(index>0 && index<preset->count());
            preset->setCurrentIndex(index);QMetaObject::invokeMethod(preset,"activated",Q_ARG(int,index));
        }
        qInfo("Playback preset: %s",qPrintable(preset->currentText()));
        if (qEnvironmentVariableIsSet("VGS_LIGHTING_BAKE")) {
            auto *normals=window.findChild<QComboBox *>("recalculateNormals");auto *bake=window.findChild<QPushButton *>("bakeLightingNormals");QVERIFY(normals && bake);
            normals->setCurrentIndex(1);QElapsedTimer bakeTime;bakeTime.start();bake->click();QTRY_VERIFY_WITH_TIMEOUT(bake->isEnabled(),600000);
            auto *state=window.findChild<QLabel *>("normalBakeStatus");QVERIFY(state);QCOMPARE(state->text(),QString("Baked normals ready"));
            qInfo("Real capture normal bake completed in %.1f s",bakeTime.elapsed()/1000.);
        }
        auto *play=window.findChild<QAbstractButton *>("playPause");QVERIFY(play);QElapsedTimer playing;playing.start();const auto beforePlay=viewport->frameRevision();
        play->click();QTest::qWait(3000);
        qInfo("Frame at %.3f s, chunk %llu, packed %d",viewport->frame()->seconds,qulonglong(viewport->frame()->chunkIndex),viewport->lastPaintPacked());
        if (!cold && QFileInfo(asset).suffix().compare("mint",Qt::CaseInsensitive)!=0) {
            QVERIFY(viewport->lastPaintPacked());
            QVERIFY(viewport->frame()->packed && viewport->frame()->packed->localNormals);
        }
        qInfo("Lit playback without self shadows: %.1f updates/s",double(viewport->frameRevision()-beforePlay)*1e9/playing.nsecsElapsed());
        play->click();QVERIFY(viewport->frame()->seconds>0);
        if (cold) {
            QVERIFY(viewport->frame()->chunkIndex>0);
            QCOMPARE(LightingNormals::bakedChunks(p),0);
            window.setWindowModified(false);
            return;
        }
        const double seconds=viewport->frame()->seconds;QElapsedTimer elapsed;elapsed.start();shadows->setCurrentIndex(1);QVERIFY(viewport->cleanImage(768).save(output+"/lighting-self-shadows.png"));
        qInfo("Real capture: %llu splats; self-shadow update and capture %.1f ms at %.3f s",qulonglong(viewport->frame()->records.size()),elapsed.nsecsElapsed()/1e6,seconds);
        const auto revision=viewport->frameRevision();elapsed.restart();play->click();QTest::qWait(3000);play->click();
        qInfo("Self-shadow playback: %.1f updates/s",double(viewport->frameRevision()-revision)*1e9/elapsed.nsecsElapsed());
        QVERIFY(viewport->frameRevision()>revision);
        auto *tools=window.findChild<QScrollArea *>("toolsScrollArea");QVERIFY(tools);QCOMPARE(tools->horizontalScrollBar()->maximum(),0);
        QVERIFY(window.grab().save(output+"/lighting-panel.png"));shadows->setCurrentIndex(0);QVERIFY2(window.saveTo(project,&error),qPrintable(error));window.setWindowModified(false);
    }
    void lightingModifierControlsPreviewAndBakesNormals() {
        PlaybackFixture f;QVERIFY(f.open(6));auto *panel=f.window->findChild<ModifierPanel *>();QVERIFY(panel);
        panel->addModifierOfType(ModifierType::Lighting);
        auto *preset=f.window->findChild<QComboBox *>("lightingPreset");auto *amount=f.window->findChild<QDoubleSpinBox *>("selfIllumination");
        auto *properties=f.window->findChild<QGroupBox *>("lightingModifierProperties");auto *bake=f.window->findChild<QPushButton *>("bakeLightingNormals");
        QVERIFY(preset);QVERIFY(amount);QVERIFY(properties);QVERIFY(bake);QVERIFY(properties->isVisible());QCOMPARE(preset->count(),5);QCOMPARE(preset->currentIndex(),1);
        QVERIFY(f.viewport->lit());QVERIFY(amount->isEnabled());QCOMPARE(f.viewport->lights().size(),3);
        preset->setCurrentIndex(0);QMetaObject::invokeMethod(preset,"activated",Q_ARG(int,0));
        QVERIFY(!f.viewport->lit());QVERIFY(!amount->isEnabled());
        preset->setCurrentIndex(4);QMetaObject::invokeMethod(preset,"activated",Q_ARG(int,4));
        QVERIFY(f.viewport->lit());QCOMPARE(f.viewport->lights().size(),2);
        QVERIFY(f.viewport->lightIcons());QVERIFY(!amount->keyboardTracking());QCOMPARE(amount->buttonSymbols(),QAbstractSpinBox::NoButtons);
        amount->setValue(0);QCOMPARE(f.viewport->selfIllumination(),0.f);amount->setValue(100);QCOMPARE(f.viewport->selfIllumination(),1.f);
        auto *shadows=f.window->findChild<QComboBox *>("selfShadows");QVERIFY(shadows);QCOMPARE(shadows->count(),2);QCOMPARE(shadows->currentIndex(),0);shadows->setCurrentIndex(1);QVERIFY(f.viewport->selfShadows());
        auto *normals=f.window->findChild<QComboBox *>("recalculateNormals");QVERIFY(normals);QCOMPARE(normals->count(),2);
        normals->setCurrentIndex(1);bake->click();QTRY_VERIFY_WITH_TIMEOUT(bake->isEnabled(),15000);
        auto *bakeStatus=f.window->findChild<QLabel *>("normalBakeStatus");QVERIFY(bakeStatus);QCOMPARE(bakeStatus->text(),QString("Baked normals ready"));
        preset->setCurrentIndex(0);QMetaObject::invokeMethod(preset,"activated",Q_ARG(int,0));QVERIFY(!f.viewport->lit());QVERIFY(!amount->isEnabled());
        QString error;const auto path=f.dir.filePath("lighting.vgsproj");QVERIFY2(f.window->saveTo(path,&error),qPrintable(error));Project saved;QVERIFY2(Project::read(path,&saved,&error),qPrintable(error));
        QVERIFY(saved.lighting());QCOMPARE(saved.lighting()->lightingPreset,0);QCOMPARE(saved.lighting()->selfIllumination,1.);
        QVERIFY(saved.lighting()->selfShadows);
    }
    void playbackUsesOnlyAvailableNormalsAndTimelineBakeSuppliesTheRest() {
        PlaybackFixture f;
        QVERIFY(f.open(30));
        auto *panel=f.window->findChild<ModifierPanel *>();
        auto *normals=f.window->findChild<QComboBox *>("recalculateNormals");
        auto *bake=f.window->findChild<QAction *>("precalculateCache");
        auto *status=f.window->findChild<QLabel *>("normalBakeStatus");
        QVERIFY(panel && normals && bake && status);
        panel->addModifierOfType(ModifierType::Lighting);
        normals->setCurrentIndex(1);
        f.play();
        QTRY_VERIFY(f.shown()>=10);
        f.play();

        Project project;
        QString error;
        const auto path=f.dir.filePath("lighting-cache.vgsproj");
        QVERIFY2(f.window->saveTo(path,&error),qPrintable(error));
        QVERIFY2(Project::read(path,&project,&error),qPrintable(error));
        QCOMPARE(LightingNormals::bakedChunks(project),0);

        QTRY_VERIFY(bake->isEnabled());
        bake->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(status->text(),QString("Baked normals ready"),20000);
        QTRY_VERIFY(!f.window->findChild<QProgressDialog *>("precalculateCacheProgress"));
        QCOMPARE(LightingNormals::bakedChunks(project),30);
        QTRY_VERIFY(f.viewport->frame() && !f.viewport->frame()->normals.empty());
    }
    void lightingTurnsIndependentlyAndKeepsItsPoseWhenPaused() {
        PlaybackFixture f;QVERIFY(f.open(6));auto *panel=f.window->findChild<ModifierPanel *>();QVERIFY(panel);panel->addModifierOfType(ModifierType::Lighting);
        auto *preset=f.window->findChild<QComboBox *>("lightingPreset");auto *speed=f.window->findChild<QDoubleSpinBox *>("lightingTurn");auto *direction=f.window->findChild<QComboBox *>("lightingDirection");
        auto *play=f.window->findChild<QPushButton *>("lightingTurnPlay");auto *reset=f.window->findChild<QPushButton *>("lightingTurnReset");QVERIFY(preset && speed && direction && play && reset);
        QCOMPARE(speed->value(),10.);QCOMPARE(direction->count(),2);QVERIFY(play->isEnabled());
        QVERIFY(play->text().isEmpty() && reset->text().isEmpty());QVERIFY(!play->icon().isNull() && !reset->icon().isNull());
        preset->setCurrentIndex(4);QMetaObject::invokeMethod(preset,"activated",Q_ARG(int,4));
        speed->setValue(2);const auto original=f.viewport->lights()[0].direction;const double frame=f.viewport->frame()->seconds;
        play->click();QTRY_VERIFY((f.viewport->lights()[0].direction-original).length()>.05f);play->click();
        const auto forward=f.viewport->lights()[0].direction;QTest::qWait(80);QCOMPARE(f.viewport->lights()[0].direction,forward);QCOMPARE(f.viewport->frame()->seconds,frame);
        reset->click();QVERIFY((f.viewport->lights()[0].direction-original).length()<1e-6f);
        // The animation timer must leave partially typed decimals alone until Enter.
        play->click();auto *form=qobject_cast<QFormLayout *>(speed->parentWidget()->layout());QVERIFY(form);auto *label=form->labelForField(speed);QVERIFY(label);
        QTest::mouseClick(label,Qt::LeftButton);auto *edit=speed->findChild<QLineEdit *>();QVERIFY(edit);QVERIFY(!edit->selectedText().isEmpty());
        const auto decimal=speed->locale().decimalPoint();QTest::keyClicks(speed,"1"+decimal+"5");QTest::qWait(80);QCOMPARE(speed->value(),2.);QVERIFY(edit->text().startsWith("1"+decimal+"5"));
        QTest::keyClick(speed,Qt::Key_Return);QCOMPARE(speed->value(),1.5);play->click();reset->click();
        speed->setValue(.5);play->click();QTRY_VERIFY((f.viewport->lights()[0].direction-original).length()>.8f);
        const auto beforeSpeedChange=f.viewport->lights()[0].direction;speed->setValue(2);
        QVERIFY((f.viewport->lights()[0].direction-beforeSpeedChange).length()<.4f);play->click();reset->click();
        direction->setCurrentIndex(1);play->click();QTRY_VERIFY((f.viewport->lights()[0].direction-original).length()>.05f);play->click();
        QVERIFY(QVector3D::dotProduct(forward-original,f.viewport->lights()[0].direction-original)<0);
        speed->setValue(0);QVERIFY(!play->isEnabled());speed->setValue(2);
        QString error;const auto path=f.dir.filePath("turning.vgsproj");QVERIFY2(f.window->saveTo(path,&error),qPrintable(error));Project saved;QVERIFY2(Project::read(path,&saved,&error),qPrintable(error));
        QCOMPARE(saved.lighting()->lightTurnSeconds,2.);QVERIFY(saved.lighting()->lightClockwise);
    }
    void audioSourcesPlayAndKeepTheirLayers_data() {
        QTest::addColumn<QString>("format");QTest::addColumn<bool>("external");QTest::addColumn<bool>("mp3");
        QTest::newRow("embedded-vgs")<<QString("vgs")<<false<<false;
        QTest::newRow("embedded-mint")<<QString("mint")<<false<<false;
        QTest::newRow("external-wav")<<QString("vgs")<<true<<false;
        QTest::newRow("external-mp3")<<QString("vgs")<<true<<true;
    }
    void audioSourcesPlayAndKeepTheirLayers() {
        QFETCH(QString,format);QFETCH(bool,external);QFETCH(bool,mp3);
        QTemporaryDir dir;QVERIFY(dir.isValid());QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        const int rate=24000,samples=rate*3;QByteArray pcm(samples*2,0);
        for (int i=0;i<samples;++i) {const qint16 value=qint16(4000*std::sin(2*3.14159265358979*440*i/rate));pcm[i*2]=char(value);pcm[i*2+1]=char(value>>8);}
        auto u32=[](QByteArray &b,quint32 value) {for (int i=0;i<4;++i) b.append(char(value>>(8*i)));};
        auto u16=[](QByteArray &b,quint16 value) {b.append(char(value));b.append(char(value>>8));};
        QByteArray wav("RIFF");u32(wav,36+pcm.size());wav+="WAVEfmt ";u32(wav,16);u16(wav,1);u16(wav,1);u32(wav,rate);u32(wav,rate*2);u16(wav,2);u16(wav,16);wav+="data";u32(wav,pcm.size());wav+=pcm;
        QString sound=dir.filePath("external.wav");QFile track(sound);QVERIFY(track.open(QIODevice::WriteOnly));QCOMPARE(track.write(wav),wav.size());track.close();
        QByteArray embedded=wav;
        if (format=="mint" || mp3) {if (ffmpegPath().isEmpty()) QSKIP("ffmpeg is needed to create the MP3 fixture.");embedded=mixAudioMp3({{sound,0,1,false}},3);}
        if (mp3) {sound=dir.filePath("external.mp3");QFile encoded(sound);QVERIFY(encoded.open(QIODevice::WriteOnly));QCOMPARE(encoded.write(embedded),embedded.size());}
        vgs::Frame frame;frame.count=1;frame.active={1};frame.position={0,1,0};frame.rotation={0,0,0,1};frame.scale={.01f,.02f,.03f};frame.colorDc={.5f,.5f,.5f};frame.opacity={1};
        vgs::Header h;h.shDegree=0;h.timeDenominator=25;h.frameCount=h.durationTicks=100;h.chunks.resize(100);
        for (size_t i=0;i<h.chunks.size();++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        const auto capture=dir.filePath("source."+format);QFile file(capture);QVERIFY(file.open(QIODevice::WriteOnly));
        auto provider=[&](size_t) {return packExportFrame(frame,0);};
        auto sink=[&](uint64_t at,const uint8_t *data,size_t count) {if (!file.seek(qint64(at)) || file.write(reinterpret_cast<const char *>(data),qint64(count))!=qint64(count)) throw std::runtime_error("Cannot create audio fixture.");};
        if (format=="mint") writeMintSequence(h,provider,sink,{},vgs::Bytes(embedded.begin(),embedded.end()));
        else {vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
            if (!external) options.extras.push_back({vgs::AudioExtra,vgs::Wav,vgs::Bytes(embedded.begin(),embedded.end())});vgs::encodeSequence(h,provider,sink,options);}
        file.close();QString input=capture,error;
        if (external) {Project project;project.asset=capture;project.out=99/25.;Modifier audio;audio.id=Project::newId();audio.type=ModifierType::Audio;audio.name="Music";audio.audioFile=sound;project.modifiers.append(audio);
            input=dir.filePath("external.vgsproj");QVERIFY2(project.write(input,&error),qPrintable(error));}
        MainWindow window(nullptr,dir.filePath("presets"));window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));window.openPath(input);
        auto *viewport=window.findChild<Viewport *>();auto *tree=window.findChild<QTreeWidget *>("modifierTree");QVERIFY(viewport && tree);
        QTRY_VERIFY_WITH_TIMEOUT(!window.findChildren<QMediaPlayer *>().isEmpty(),10000);
        auto *player=window.findChild<QMediaPlayer *>();QVERIFY(player);QTRY_VERIFY_WITH_TIMEOUT(player->hasAudio(),5000);QCOMPARE(player->error(),QMediaPlayer::NoError);
        QVERIFY(player->audioOutput());QCOMPARE(player->audioOutput()->volume(),1.f);QVERIFY(!player->audioOutput()->isMuted());player->audioOutput()->setMuted(true);
        QTreeWidgetItem *audioItem=nullptr;for (int i=0;i<tree->topLevelItemCount();++i) if (tree->topLevelItem(i)->text(1)=="Audio") {QVERIFY(!audioItem);audioItem=tree->topLevelItem(i);}
        QVERIFY(audioItem);tree->setCurrentItem(audioItem);
        auto *source=window.findChild<QComboBox *>("audioSourceType");auto *label=window.findChild<QLabel *>("audioSource");QVERIFY(source && label);QVERIFY(source->isVisible());QCOMPARE(source->currentIndex(),external ? 1 : 0);
        QVERIFY(label->text().contains(external ? QFileInfo(sound).fileName() : QString("capture's own track")));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        auto buffers=std::make_unique<QAudioBufferOutput>();player->setAudioBufferOutput(buffers.get());bool heard=false;
        connect(buffers.get(),&QAudioBufferOutput::audioBufferReceived,&window,[&](const QAudioBuffer &b) {if (b.isValid()) {const auto *data=b.constData<char>();heard |= std::any_of(data,data+b.byteCount(),[](char c) {return c!=0;});}});
#endif
        window.activateWindow();QApplication::setActiveWindow(&window);viewport->setFocus();QTest::keyClick(viewport,Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(player->playbackState(),QMediaPlayer::PlayingState,5000);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        QTRY_VERIFY_WITH_TIMEOUT(heard,5000);buffers.reset();
#endif
        QTest::keyClick(viewport,Qt::Key_Space);QTRY_VERIFY(player->playbackState()!=QMediaPlayer::PlayingState);
        auto *slider=window.findChild<RangeSlider *>();QVERIFY(slider);emit slider->playheadChanged(25);QTRY_VERIFY(std::abs(player->position()-1000)<100);
        const auto saved=dir.filePath("saved.vgsproj");QVERIFY2(window.saveTo(saved,&error),qPrintable(error));Project restored;QVERIFY2(Project::read(saved,&restored,&error),qPrintable(error));
        QCOMPARE(restored.audioModifiers().size(),1);QCOMPARE(restored.audioModifiers().front()->audioFile,external ? sound : QString());
        if (external) {
            source->setCurrentIndex(0);QVERIFY(QMetaObject::invokeMethod(source,"activated",Qt::DirectConnection,Q_ARG(int,0)));
            QCOMPARE(source->currentIndex(),0);QTRY_COMPARE(window.findChildren<QMediaPlayer *>().size(),1);QVERIFY(!window.findChild<QMediaPlayer *>()->hasAudio());
            auto *undo=window.findChild<QAction *>("editUndo");
            QVERIFY(undo && undo->isEnabled());undo->trigger();QCOMPARE(source->currentIndex(),1);QTRY_VERIFY(window.findChild<QMediaPlayer *>()->hasAudio());
        }
        audioItem->setCheckState(0,Qt::Unchecked);QTRY_VERIFY(window.findChildren<QMediaPlayer *>().isEmpty());
        QVERIFY2(window.saveTo(saved,&error),qPrintable(error));const auto revision=viewport->frameRevision();window.openPath(saved);QTRY_VERIFY(viewport->frameRevision()>revision);
        QTRY_VERIFY(tree->isEnabled());QCOMPARE(window.findChildren<QMediaPlayer *>().size(),0);QVERIFY2(window.saveTo(saved,&error),qPrintable(error));QVERIFY(Project::read(saved,&restored,&error));
        int audioCount=0;for (const auto &m:restored.modifiers) if (m.type==ModifierType::Audio) {++audioCount;QVERIFY(!m.enabled);}QCOMPARE(audioCount,1);
        window.setWindowModified(false);
    }
    void cacheMenuPrecalculatesAndShowsPerLayerIndicators() {
        QTemporaryDir dir;QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        const auto source=dir.filePath("cache.vgs");vgs::Frame f;
        for (int i=0;i<16;++i) {f.position.insert(f.position.end(),{.05f*(i%4),1+.05f*(i/4),0});f.rotation.insert(f.rotation.end(),{0,0,0,1});f.scale.insert(f.scale.end(),{.02f,.02f,.02f});f.colorDc.insert(f.colorDc.end(),{.7f,.8f,.3f});f.opacity.push_back(.8f);f.active.push_back(1);}
        f.count=16;vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=6;h.timeDenominator=25;h.chunks.resize(6);for (int i=0;i<6;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
        QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,0);},[&](uint64_t offset,const uint8_t *bytes,size_t count) {if (!file.seek(qint64(offset)) || file.write(reinterpret_cast<const char *>(bytes),qint64(count))!=qint64(count)) throw std::runtime_error("Cannot create fixture.");},options);file.close();
        Project project;project.asset=source;project.in=0;project.out=5/25.;project.modifiers.clear();
        Modifier purge;purge.id=Project::newId();purge.name="Purge";purge.type=ModifierType::PurgeIsolated;purge.isolation={4,1200};
        Modifier colour;colour.id=Project::newId();colour.name="Color";colour.type=ModifierType::Colour;colour.colourDespill=Modifier::DespillAlways;colour.colourRecoverSkin=false;
        Modifier morph;morph.id=Project::newId();morph.name="Morph";morph.type=ModifierType::LoopMorph;morph.morphSeconds=.08;
        project.modifiers={purge,colour,morph};project.selectedModifier=purge.id;QString error;const auto path=dir.filePath("cache.vgsproj");QVERIFY(project.write(path,&error));
        MainWindow window(nullptr,dir.filePath("presets"));window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));window.openPath(path);
        auto *viewport=window.findChild<Viewport *>();auto *tree=window.findChild<QTreeWidget *>("modifierTree");auto *action=window.findChild<QAction *>("precalculateCache");QVERIFY(viewport && tree && action);
        auto *info=window.findChild<QAction *>("cacheInfo");QVERIFY(info);QVERIFY(!info->isEnabled());
        auto *bake=window.findChild<QToolButton *>("bakeCacheButton");QVERIFY(bake);QCOMPARE(bake->defaultAction(),action);QCOMPARE(action->text(),QString("Bake cache"));QVERIFY(!bake->icon().isNull());
        QTRY_VERIFY_WITH_TIMEOUT(viewport->frame() && viewport->frame()->cache.revision>0,10000);QVERIFY(action->isEnabled());QVERIFY(info->isEnabled());
        const auto menus=window.menuBar()->actions();QCOMPARE(menus[1]->text(),QString("Edit"));QCOMPARE(menus[2]->text(),QString("Cache"));QCOMPARE(menus[2]->menu()->actions().size(),3);
        auto *enable=window.findChild<QAction *>("enableCache");QVERIFY(enable && enable->isCheckable() && enable->isChecked());QCOMPARE(menus[2]->menu()->actions().first(),enable);
        QCOMPARE(action->shortcut(),QKeySequence("Ctrl+B"));QCOMPARE(enable->shortcut(),QKeySequence("Ctrl+Alt+B"));
        auto cacheKey=[&](Qt::KeyboardModifiers modifiers) {window.activateWindow();QApplication::setActiveWindow(&window);viewport->setFocus();QTest::keyClick(viewport,Qt::Key_B,modifiers);};
        const auto serial=viewport->frameRevision();const double seconds=viewport->frame()->seconds;const bool modified=window.isWindowModified();
        auto *transport=window.findChild<QWidget *>("timelinePlaybackControls");QVERIFY(transport);auto *lastPlaybackButton=transport->layout()->itemAt(4)->widget();
        QTRY_VERIFY(bake->geometry().left()-lastPlaybackButton->geometry().right()-1>=10);QVERIFY(bake->isEnabled());
        QTest::mouseClick(bake,Qt::LeftButton);QVERIFY(!viewport->updatesEnabled());QVERIFY(!action->isEnabled());QVERIFY(!bake->isEnabled());QVERIFY(!info->isEnabled());
        auto *progress=window.findChild<QProgressDialog *>("precalculateCacheProgress");QVERIFY(progress);QCOMPARE(progress->windowTitle(),QString("Bake cache"));
        QTRY_VERIFY_WITH_TIMEOUT(viewport->updatesEnabled() && action->isEnabled(),15000);
        QTRY_VERIFY(viewport->frame()->visibilityFromCache && viewport->frame()->colourFromCache);
        QCOMPARE(viewport->frame()->seconds,seconds);QVERIFY(viewport->frameRevision()<=serial+2);QCOMPARE(window.isWindowModified(),modified);
        QTRY_COMPARE(tree->topLevelItem(0)->data(0,Qt::UserRole+20).toInt(),2);QCOMPARE(tree->topLevelItem(1)->data(0,Qt::UserRole+20).toInt(),2);
        QVERIFY(tree->topLevelItem(0)->toolTip(0).contains("cached",Qt::CaseInsensitive));QVERIFY(viewport->frame()->cache.visibility && viewport->frame()->cache.colour);
        QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole+20).toInt(),2); // Morph stays red outside its interval when fully cached.
        QVERIFY(info->isEnabled());QVERIFY(!info->icon().isNull());QCOMPARE(info->shortcut(),QKeySequence("Ctrl+Shift+B"));
        cacheKey(Qt::ControlModifier|Qt::ShiftModifier);
        auto *dialog=window.findChild<QDialog *>("cacheInfoDialog");QVERIFY(dialog);
        auto *cacheTable=dialog->findChild<QTableWidget *>("cacheInfoLayers");QVERIFY(cacheTable);QCOMPARE(cacheTable->rowCount(),3);
        QCOMPARE(cacheTable->item(0,1)->text(),QString("Cached"));QCOMPARE(cacheTable->item(0,2)->text(),QString("6 / 6"));
        QCOMPARE(cacheTable->item(2,2)->text(),QString("2 / 2"));QVERIFY(cacheTable->item(1,4)->text().contains("despill RGB"));dialog->close();
        QTRY_VERIFY(!window.findChild<QDialog *>("cacheInfoDialog"));
        QSignalSpy keyBake(action,&QAction::triggered);const auto keyBakeRevision=viewport->frameRevision();
        cacheKey(Qt::ControlModifier);QCOMPARE(keyBake.count(),1);
        QTRY_VERIFY(viewport->updatesEnabled() && action->isEnabled() && viewport->frameRevision()>keyBakeRevision);
        const auto cachedRevision=viewport->frame()->cache.revision;tree->setCurrentItem(tree->topLevelItem(1));
        QTest::qWait(50);QCOMPARE(viewport->frame()->cache.revision,cachedRevision);
        cacheKey(Qt::ControlModifier|Qt::AltModifier);QVERIFY(!enable->isChecked());QVERIFY(!action->isEnabled());QVERIFY(!bake->isEnabled());QVERIFY(!info->isEnabled());
        QTRY_VERIFY(!viewport->frame()->cache.enabled);QCOMPARE(viewport->frame()->cache.visibilityBytes,size_t(0));QCOMPARE(viewport->frame()->cache.colourBytes,size_t(0));QCOMPARE(viewport->frame()->cache.morphBytes,size_t(0));
        for (int i=0;i<tree->topLevelItemCount();++i) QCOMPARE(tree->topLevelItem(i)->data(0,Qt::UserRole+20).toInt(),5);
        cacheKey(Qt::ControlModifier);QCOMPARE(keyBake.count(),1); // Disabled Bake has no active shortcut.
        cacheKey(Qt::ControlModifier|Qt::ShiftModifier);QVERIFY(!window.findChild<QDialog *>("cacheInfoDialog"));
        cacheKey(Qt::ControlModifier|Qt::AltModifier);QVERIFY(enable->isChecked());QTRY_VERIFY(viewport->frame()->cache.enabled);QVERIFY(action->isEnabled());QVERIFY(bake->isEnabled());QVERIFY(info->isEnabled());
        // Normal Play must fill the cache too, without using the menu again.
        viewport->setFocus();QTest::keyClick(viewport,Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(viewport->frame()->cache.visibilityStageFrames[0]==6 && viewport->frame()->cache.colourFrames>=6 && viewport->frame()->cache.morphFrames==2,5000);
        int maskHits=0,colourHits=0,shapeHits=0;quint64 playedRevision=viewport->frameRevision();
        connect(viewport,&QOpenGLWidget::frameSwapped,&window,[&] {
            if (viewport->frameRevision()==playedRevision) return;playedRevision=viewport->frameRevision();
            maskHits+=viewport->frame()->visibilityFromCache;colourHits+=viewport->frame()->colourFromCache;shapeHits+=viewport->frame()->morphShapeFromCache;
        });
        QTest::qWait(1000);QVERIFY(maskHits>=6);QVERIFY(colourHits>=6);QVERIFY(shapeHits>=2);
        QTest::keyClick(viewport,Qt::Key_Space);
        window.setWindowModified(false);
    }
    void timelineBorderGivesTheBarsRoom() {
        QTemporaryDir dir;MainWindow window(nullptr,dir.filePath("presets"));window.resize(1400,900);window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *split=window.findChild<QSplitter *>("timelineSplit");auto *tree=window.findChild<QTreeWidget *>("modifierTree");QVERIFY(split && tree);
        // The border between the viewport and the timeline dragged up: the modifier list grows with it.
        const int before=tree->height();const auto sizes=split->sizes();QCOMPARE(sizes.size(),2);
        split->setSizes({sizes[0]-200,sizes[1]+200});QTRY_VERIFY(tree->height()>=before+150);
        if (const auto shot=qEnvironmentVariable("VGS_WINDOW_SHOT");!shot.isEmpty()) window.grab().save(shot);
    }
    void severalModifiersAreRemovedAtOnce() {
        ModifierPanel panel;Project project;project.modifiers.clear();
        for (auto type:{ModifierType::Crop,ModifierType::Colour,ModifierType::Audio,ModifierType::Walk}) {Modifier m;m.type=type;m.id=Project::newId();m.name="M";m.crop.enabled=true;project.modifiers.append(m);}
        project.selectedModifier=project.modifiers[0].id;
        panel.resize(900,300);panel.show();panel.setProject(project);panel.setTimeline(0,99);QApplication::processEvents();
        QSignalSpy changed(&panel,&ModifierPanel::stackChanged);
        QObject::connect(&panel,&ModifierPanel::stackChanged,&panel,[&] {panel.setProject(panel.project());});
        auto *tree=panel.findChild<QTreeWidget *>("modifierTree");QVERIFY(tree);auto *view=tree->viewport();
        auto name=[&](int row) {return tree->visualItemRect(tree->topLevelItem(row)).center()-QPoint(tree->visualItemRect(tree->topLevelItem(row)).width()/2-60,0);};
        // A click on the first row, Ctrl+click on the third: two rows; Del removes both, once.
        QTest::mouseClick(view,Qt::LeftButton,{},name(0));QTest::mouseClick(view,Qt::LeftButton,Qt::ControlModifier,name(2));
        QCOMPARE(tree->selectedItems().size(),2);
        tree->setFocus();QTest::keyClick(tree,Qt::Key_Delete);
        QCOMPARE(changed.count(),1);QCOMPARE(panel.project().modifiers.size(),2);
        QCOMPARE(panel.project().modifiers[0].type,ModifierType::Colour);QCOMPARE(panel.project().modifiers[1].type,ModifierType::Walk);
        // Shift+click selects a span; Duplicate copies each.
        QTest::mouseClick(view,Qt::LeftButton,{},name(0));QTest::mouseClick(view,Qt::LeftButton,Qt::ShiftModifier,name(1));
        QCOMPARE(tree->selectedItems().size(),2);
        panel.findChild<QToolButton *>("duplicateModifier")->click();QCOMPARE(panel.project().modifiers.size(),4);
    }
    void sameKindFillsTheGapOnItsTrack() {
        ModifierPanel panel;Project project;project.modifiers.clear();
        Modifier crop;crop.type=ModifierType::Crop;crop.id=Project::newId();crop.name="Crop";crop.crop.enabled=true;crop.end=39;
        project.modifiers={crop};project.selectedModifier=crop.id;
        panel.resize(900,300);panel.show();panel.setProject(project);panel.setTimeline(60,99);panel.setView(-0.5,99.5);QApplication::processEvents();
        auto *tree=panel.findChild<QTreeWidget *>("modifierTree");QVERIFY(tree);QCOMPARE(tree->topLevelItemCount(),1);
        auto clipsIn=[&](int row) {return tree->topLevelItem(row)->data(2,Qt::UserRole+9).toList().size();};
        // A crop at frame 60, past the first one's end: a clip from there on, on the same track.
        panel.addModifierOfType(ModifierType::Crop);auto p=panel.project();panel.setProject(p);QApplication::processEvents();
        QCOMPARE(p.modifiers.size(),2);QCOMPARE(p.modifiers[1].trackId(),p.modifiers[0].trackId());QCOMPARE(p.modifiers[1].start,60);QCOMPARE(p.modifiers[1].end,-1);
        QCOMPARE(tree->topLevelItemCount(),1);QCOMPARE(clipsIn(0),2);QCOMPARE(p.selectedModifier,p.modifiers[1].id);
        // No gap left at the time: a track of its own; another kind too.
        panel.addModifierOfType(ModifierType::Crop);p=panel.project();QCOMPARE(p.modifiers.size(),3);QVERIFY(p.modifiers[2].trackId()!=p.modifiers[0].trackId());
        panel.addModifierOfType(ModifierType::Colour);p=panel.project();panel.setProject(p);QApplication::processEvents();QCOMPARE(tree->topLevelItemCount(),3);
        // A clip's end dragged right stops just before the next clip on its track (at 60).
        auto *view=tree->viewport();
        auto x=[&](double frame) {const auto [left,width]=panel.trackSpan();return view->mapFromGlobal(QPoint(int(std::lround(left+width*(frame+0.5)/100.)),0)).x();};
        const int y=tree->visualItemRect(tree->topLevelItem(0)).center().y();
        QTest::mousePress(view,Qt::LeftButton,{},QPoint(x(39.5)-1,y));
        for (int i=1;i<=6;++i) {const QPoint at(x(39.5)-1+(x(80)-x(39.5))*i/6,y);QMouseEvent move(QEvent::MouseMove,at,view->mapToGlobal(at),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(view,&move);}
        QTest::mouseRelease(view,Qt::LeftButton,{},QPoint(x(80),y));
        p=panel.project();QCOMPARE(p.modifiers[0].end,59);QCOMPARE(p.selectedModifier,p.modifiers[0].id);
        if (const auto shot=qEnvironmentVariable("VGS_TRACK_SHOT");!shot.isEmpty()) {panel.setProject(panel.project());QApplication::processEvents();panel.grab().save(shot);}
        // The track is kept by a save and a load.
        QTemporaryDir dir;p.asset=dir.filePath("source.mint");Project restored;QString error;
        QVERIFY2(Project::fromJson(p.json(dir.filePath("scene.vgsproj")),dir.path(),&restored,&error),qPrintable(error));
        QCOMPARE(restored.modifiers[1].trackId(),restored.modifiers[0].trackId());QVERIFY(restored.modifiers[2].trackId()!=restored.modifiers[0].trackId());
        // Down the left side: a group's menu adds its kinds.
        QToolBar bar;panel.fillToolbar(&bar);auto *cleaning=bar.findChild<QToolButton *>("modifierGroup0");QVERIFY(cleaning && cleaning->menu());
        if (const auto shot=qEnvironmentVariable("VGS_BAR_SHOT");!shot.isEmpty()) {
            bar.setOrientation(Qt::Vertical);bar.setIconSize({32,32});bar.show();QApplication::processEvents();bar.grab().save(shot);
            QWidget menus;auto *row=new QHBoxLayout(&menus);
            for (auto *button:bar.findChildren<QToolButton *>()) if (button->menu()) {auto *list=new QListWidget;for (auto *action:button->menu()->actions()) list->addItem(new QListWidgetItem(action->icon(),action->text().section(QChar(9),0,0)));list->setIconSize({32,32});row->addWidget(list);}
            menus.resize(900,200);menus.show();QApplication::processEvents();menus.grab().save(QString(shot).replace(".png","_menus.png"));
        }
        QCOMPARE(cleaning->menu()->actions().size(),4);QVERIFY(cleaning->menu()->actions().last()->text().startsWith("Eraser"));
        cleaning->menu()->actions().last()->trigger();QCOMPARE(panel.project().modifiers.last().type,ModifierType::Erase);
        auto *colour=bar.findChild<QAction *>("addModifier9");QVERIFY(colour);const auto count=panel.project().modifiers.size();colour->trigger();QCOMPARE(panel.project().modifiers.size(),count+1);
    }
    void barsTrimMoveAndFadeModifiers() {
        ModifierPanel panel;Project project;project.modifiers.clear();
        for (auto type:{ModifierType::Crop,ModifierType::Colour,ModifierType::Walk}) {Modifier m;m.type=type;m.id=Project::newId();m.name="M";m.crop.enabled=true;project.modifiers.append(m);}
        panel.resize(900,300);panel.show();panel.setProject(project);panel.setTimeline(0,99);panel.setView(-0.5,99.5);QApplication::processEvents();
        auto *tree=panel.findChild<QTreeWidget *>("modifierTree");QVERIFY(tree);QSignalSpy changed(&panel,&ModifierPanel::stackChanged);
        auto *view=tree->viewport();
        // The x of a frame boundary, and the middle of a row, in the tree's viewport (the bars
        // as they are now: the names column settles after the first paint).
        auto x=[&](double frame) {const auto [left,width]=panel.trackSpan();return view->mapFromGlobal(QPoint(int(std::lround(left+width*(frame+0.5)/100.)),0)).x();};
        auto y=[&](int row,int dy=0) {return tree->visualItemRect(tree->topLevelItem(row)).center().y()+dy;};
        auto drag=[&](QPoint from,QPoint to) {
            QTest::mousePress(view,Qt::LeftButton,{},from);
            for (int i=1;i<=6;++i) {const QPoint at=from+(to-from)*i/6;QMouseEvent move(QEvent::MouseMove,at,view->mapToGlobal(at),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(view,&move);}
            QTest::mouseRelease(view,Qt::LeftButton,{},to);QApplication::processEvents();
        };
        auto at=[&](int row) {return panel.project().modifiers[row];};
        // Its end dragged in, then its start: the crop acts on frames 20 to 59 only.
        drag({x(99.5)-1,y(0)},{x(59.5),y(0)});QCOMPARE(at(0).start,-1);QVERIFY(std::abs(at(0).end-59)<=1);
        drag({x(-0.5)+1,y(0)},{x(19.5),y(0)});QVERIFY(std::abs(at(0).start-20)<=1);QCOMPARE(changed.count(),2);
        // The bar moved keeps its length.
        const int length=at(0).end-at(0).start;drag({x(40),y(0)},{x(50),y(0)});
        QCOMPARE(at(0).end-at(0).start,length);QVERIFY(std::abs(at(0).start-30)<=1);QCOMPARE(at(0).fadeIn,0);
        // Color's handle on its top left corner fades it in over ten frames.
        drag({x(-0.5)+1,y(1,-5)},{x(9.5),y(1,-5)});QVERIFY(std::abs(at(1).fadeIn-10)<=1);QCOMPARE(at(1).start,-1);
        // Del on the list removes the selected modifier.
        tree->setFocus();tree->setCurrentItem(tree->topLevelItem(2));QApplication::processEvents();const int before=int(panel.project().modifiers.size());
        QTest::keyClick(tree,Qt::Key_Delete);QCOMPARE(int(panel.project().modifiers.size()),before-1);
        project=panel.project();project.modifiers.append(Modifier{});project.modifiers.back().type=ModifierType::Walk;project.modifiers.back().id=Project::newId();project.modifiers.back().name="M";
        panel.setProject(project);QApplication::processEvents();
        // Walk acts on all of the timeline whatever is dragged.
        drag({x(99.5)-1,y(2)},{x(50),y(2)});QCOMPARE(at(2).end,-1);QVERIFY(!at(2).ranged());
        if (const auto shot=qEnvironmentVariable("VGS_PANEL_SHOT");!shot.isEmpty()) {panel.setTimeline(45,99);QApplication::processEvents();panel.grab().save(shot);}
    }
    void cacheIndicatorsDistinguishGpuWorkAndPartialMorphCoverage() {
        ModifierPanel panel;Project project;project.modifiers.clear();
        for (auto type:{ModifierType::Crop,ModifierType::RemoveGreen,ModifierType::PurgeIsolated,ModifierType::Colour,ModifierType::LoopMorph}) {Modifier m;m.type=type;m.id=Project::newId();m.crop.enabled=true;project.modifiers.append(m);}
        panel.setProject(project);auto *tree=panel.findChild<QTreeWidget *>("modifierTree");QVERIFY(tree);
        PreviewCacheState state;state.visibility=true;state.timelineFrames=20;state.visibilityStageFrames[0]=5;state.morphTotalFrames=10;state.morphFrames=4;panel.setCacheState(state);
        for (int i:{0,1}) {QCOMPARE(tree->topLevelItem(i)->data(0,Qt::UserRole+20).toInt(),6);QVERIFY(tree->topLevelItem(i)->toolTip(0).contains("No duplicate cache"));}
        QCOMPARE(tree->topLevelItem(3)->data(0,Qt::UserRole+20).toInt(),5);QVERIFY(tree->topLevelItem(3)->toolTip(0).contains("GPU"));
        // A cached displayed frame does not imply complete timeline coverage.
        QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole+20).toInt(),4);QCOMPARE(tree->topLevelItem(4)->data(0,Qt::UserRole+20).toInt(),4);
        state.visibility=false;panel.setCacheState(state);QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole+20).toInt(),4);
        panel.setCacheWorking(1);QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole+20).toInt(),3);QCOMPARE(tree->topLevelItem(0)->data(0,Qt::UserRole+20).toInt(),6);
        state.morphFrames=10;panel.setCacheState(state);QCOMPARE(tree->topLevelItem(4)->data(0,Qt::UserRole+20).toInt(),2);
        state.visibilityStageFrames[0]=10;
        // Consecutive misses remain readable instead of alternating amber/green
        // for every newly retained frame. The pulse settles after the burst.
        panel.setCacheWorking(1);panel.setCacheState(state);QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole+20).toInt(),3);
        QTest::qWait(200);panel.setCacheWorking(1);panel.setCacheState(state);QCOMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole+20).toInt(),3);
        QTRY_COMPARE(tree->topLevelItem(2)->data(0,Qt::UserRole+20).toInt(),2);
        state.timelineFrames=20;state.visibilityStageFrames={10,2,0};state.visibilityStageBytes={1000,200,0};panel.setCacheState(state);
        auto layers=panel.cacheLayers();QCOMPARE(layers[0].status,QString("Included in ")+project.modifiers[2].name);QCOMPARE(layers[0].bytes,size_t(0));
        QCOMPARE(layers[2].bytes,size_t(1200));QCOMPARE(layers[2].frames,QString("10 / 10"));QCOMPARE(layers[3].bytes,size_t(0));
        project.modifiers[3].colourDespill=Modifier::DespillAlways;
        Modifier later;later.type=ModifierType::Colour;later.id=Project::newId();later.colourDespill=Modifier::DespillOnExport;project.modifiers.append(later);
        panel.setProject(project);state.colour=true;panel.setCacheState(state);QCOMPARE(tree->topLevelItem(3)->data(0,Qt::UserRole+20).toInt(),5);
        project.modifiers.back().colourDespill=Modifier::DespillAlways;panel.setProject(project);state.colourFrames=4;panel.setCacheState(state);
        QCOMPARE(tree->topLevelItem(3)->data(0,Qt::UserRole+20).toInt(),6);QCOMPARE(tree->topLevelItem(5)->data(0,Qt::UserRole+20).toInt(),4);
        state.colourFrames=10;panel.setCacheState(state);QCOMPARE(tree->topLevelItem(5)->data(0,Qt::UserRole+20).toInt(),2);
    }
    void playbackShowsEachFrameOnTime() {
        PlaybackFixture f;QVERIFY(f.open(120));
        playbackcheck::Watch watch(f.viewport,f.slider);
        f.play();QTest::qWait(300);watch.clear();QTest::qWait(2500);
        const auto shown=watch.shown;f.play();
        playbackcheck::checkOnTime(shown,0,119,2,1,0.9);
        QVERIFY2(shown.size()>=60,qPrintable(QString("%1 frames in 2.5 s").arg(shown.size())));
        // Played packed, but for frames whose chunk was not packed yet.
        if (!qEnvironmentVariableIsSet("VGS_EDITOR_FLOATS")) QVERIFY2(watch.packed*10>=shown.size()*8,qPrintable(QString("%1 of %2 frames drawn packed").arg(watch.packed).arg(shown.size())));
        // Stopped: the frame at the playhead is the one on screen, and stays; drawn from its
        // floats, which picking and editing read.
        QTRY_COMPARE(f.shown(),f.slider->playheadValue());
        QTRY_VERIFY(!f.viewport->lastPaintPacked());
        QTest::qWait(200);QCOMPARE(f.shown(),f.slider->playheadValue());
    }
    void playbackAimsAheadWhenDecodingIsSlow() {
        PlaybackFixture f;QVERIFY(f.open(200));
        DecodeDelay delay(70); // a frame lasts 33 ms
        playbackcheck::Watch watch(f.viewport,f.slider);
        f.play();QTest::qWait(600);watch.clear();QTest::qWait(3000);
        const auto shown=watch.shown;f.play();
        // Fewer frames, each in time: decoded for when the clock gets there, not after.
        playbackcheck::checkOnTime(shown,0,199,2,3,0.0);
        QVERIFY2(shown.size()>=18 && shown.size()<=50,qPrintable(QString("%1 frames in 3 s").arg(shown.size())));
        int onTime=0;for (const auto &s:shown) if (s.frame==s.playhead) ++onTime;
        QVERIFY2(onTime*10>=int(shown.size())*6,qPrintable(QString("%1 of %2 frames on time").arg(onTime).arg(shown.size())));
        QTRY_COMPARE_WITH_TIMEOUT(f.shown(),f.slider->playheadValue(),3000);
    }
    void stoppingShowsTheFrameAtThePlayhead() {
        PlaybackFixture f;QVERIFY(f.open(300));
        std::mt19937 random(7);
        for (int delay:{0,70}) {
            std::optional<DecodeDelay> slow;if (delay) slow.emplace(delay);
            for (int i=0;i<8;++i) {
                // Stopped at any moment, a frame decoded ahead or one still with the worker
                // included: what remains on screen is the playhead's frame.
                f.play();QTest::qWait(40+int(random()%400));f.play();
                QTRY_COMPARE_WITH_TIMEOUT(f.shown(),f.slider->playheadValue(),3000);
                QTest::qWait(150);QCOMPARE(f.shown(),f.slider->playheadValue());
            }
        }
    }
    void stoppingRestoresTheFrameWithItsSh() {
        // Played packed, a frame's CPU copy is decoded without its SH: the shader takes them from
        // the chunk. Stopped, the frame left on screen is the one with them, drawn from floats,
        // as picking and editing read it.
        PlaybackFixture f;QVERIFY(f.open(120,false,3));
        for (int i=0;i<4;++i) {
            playbackcheck::Watch watch(f.viewport,f.slider);
            f.play();QTest::qWait(400+150*i);
            if (!qEnvironmentVariableIsSet("VGS_EDITOR_FLOATS")) QVERIFY2(watch.packed>0,"Nothing drawn packed.");
            f.play();
            QTRY_VERIFY_WITH_TIMEOUT(f.viewport->frame() && !f.viewport->frame()->shOmitted && !f.viewport->lastPaintPacked(),3000);
            QCOMPARE(f.shown(),f.slider->playheadValue());
            QVERIFY(f.viewport->frame()->coefficients>0);QVERIFY(!f.viewport->frame()->sh.empty());
        }
    }
    void seekingWhilePlayingShowsTheFrameAskedFor() {
        PlaybackFixture f;QVERIFY(f.open(120));
        for (int target:{45,3,100}) {
            f.play();QTest::qWait(500);
            emit f.slider->playheadChanged(target);
            QTRY_COMPARE_WITH_TIMEOUT(f.shown(),target,3000);
            QTest::qWait(200);QCOMPARE(f.shown(),target);QCOMPARE(f.slider->playheadValue(),target);
        }
    }
    void fastAndLoopedPlaybackKeepsToTheRange() {
        PlaybackFixture f;QVERIFY(f.open(120));
        auto *loop=f.window->findChild<QCheckBox *>("playbackLoop");auto *speed=f.window->findChild<QDoubleSpinBox *>("playbackSpeed");QVERIFY(loop && speed);
        loop->setChecked(true);emit f.slider->rangeChanged(20,40,20);
        for (double rate:{1.0,2.0,4.0}) {
            speed->setValue(rate);
            playbackcheck::Watch watch(f.viewport,f.slider);
            f.play();QTest::qWait(300);watch.clear();QTest::qWait(2000);
            const auto shown=watch.shown;f.play();
            // Each frame in turn up to twice the speed; at four, one a refresh of the display.
            playbackcheck::checkOnTime(shown,20,40,rate>2 ? 4 : 2,rate>2 ? 2 : 1,rate>2 ? 0.5 : 0.8);
            int wraps=0;for (size_t i=1;i<shown.size();++i) if (shown[i].frame<shown[i-1].frame) ++wraps;
            QVERIFY2(wraps>=int(rate*2)-1,qPrintable(QString("%1 loops at %2x").arg(wraps).arg(rate)));
            QTRY_COMPARE(f.shown(),f.slider->playheadValue());
        }
    }
    void editingWhilePlayingDropsFramesDecodedAhead() {
        PlaybackFixture f;QVERIFY(f.open(200,true));
        auto *tree=f.window->findChild<QTreeWidget *>("modifierTree");QVERIFY(tree && tree->topLevelItemCount()==1);
        playbackcheck::Watch watch(f.viewport,f.slider);
        f.play();QTest::qWait(800);
        QVERIFY(!watch.shown.empty());const quint64 before=watch.shown.back().revision;
        // Turning the modifier off while frames are held ahead: from the next frame on, every
        // one shown is the new state's, never one decoded before.
        const qint64 edited=watch.now();tree->topLevelItem(0)->setCheckState(0,Qt::Unchecked);
        QTest::qWait(1000);const auto shown=watch.shown;f.play();
        std::vector<playbackcheck::Shown> after;for (const auto &s:shown) if (s.ms>edited+50) after.push_back(s);
        QVERIFY(after.size()>=15);
        const quint64 now=after.back().revision;QVERIFY(now>before);
        for (const auto &s:after) QVERIFY2(s.revision==now,qPrintable(QString("Frame %1 from before the edit shown after it.").arg(s.frame)));
        QTRY_COMPARE(f.shown(),f.slider->playheadValue());
    }
    void playbackTimingOnARealCapture() {
        const QString capture=qEnvironmentVariable("EDITOR_PLAYBACK_CAPTURE");
        if (capture.isEmpty()) QSKIP("Set EDITOR_PLAYBACK_CAPTURE to measure presented playback frames.");
        QTemporaryDir dir;QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        // EDITOR_PLAYBACK_WINDOW=WIDTHxHEIGHT measures a larger viewport.
        const auto size=qEnvironmentVariable("EDITOR_PLAYBACK_WINDOW","1400x900").split('x');
        MainWindow window(nullptr,dir.filePath("presets"));window.resize(size.value(0).toInt(),size.value(1).toInt());window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *viewport=window.findChild<Viewport *>();auto *tree=window.findChild<QTreeWidget *>("modifierTree");
        auto *remove=window.findChild<QToolButton *>("removeModifier");QVERIFY(viewport && tree && remove);
        window.openPath(capture);QTRY_VERIFY_WITH_TIMEOUT(viewport->frame()!=nullptr,30000);
        const bool keepModifiers=qEnvironmentVariableIsSet("EDITOR_PLAYBACK_KEEP_MODIFIERS");
        if (!keepModifiers) while (tree->topLevelItemCount()) {tree->setCurrentItem(tree->topLevelItem(0));remove->click();}
        if (qEnvironmentVariableIsSet("EDITOR_PLAYBACK_BAKE")) {
            // Plays a baked cache: modifiers come from it rather than being evaluated.
            auto *bake=window.findChild<QAction *>("precalculateCache");QVERIFY(bake);QTRY_VERIFY_WITH_TIMEOUT(bake->isEnabled(),30000);
            bake->trigger();QTRY_VERIFY_WITH_TIMEOUT(!window.findChild<QProgressDialog *>("precalculateCacheProgress"),900000);
            QTRY_VERIFY_WITH_TIMEOUT(bake->isEnabled(),30000);
        }
        auto *style=window.findChild<QComboBox *>("displayRenderStyle");QVERIFY(style);style->setCurrentIndex(1);
        // EDITOR_PLAYBACK_SPEED=2: twice the frames to show, to see how much room is left.
        if (qEnvironmentVariableIsSet("EDITOR_PLAYBACK_SPEED")) {auto *speed=window.findChild<QDoubleSpinBox *>("playbackSpeed");QVERIFY(speed);speed->setValue(qEnvironmentVariable("EDITOR_PLAYBACK_SPEED").toDouble());}
        viewport->setSplatShDegree(-1);viewport->setFocus();
        quint64 serial=viewport->frameRevision();int presented=0;double workerMs=0;
        connect(viewport,&QOpenGLWidget::frameSwapped,&window,[&] {
            if (viewport->frame() && serial!=viewport->frameRevision()) {serial=viewport->frameRevision();++presented;workerMs+=viewport->frame()->decodeMs;}
        });
        QTest::keyClick(viewport,Qt::Key_Space,keepModifiers ? Qt::ControlModifier : Qt::NoModifier);
        QTest::qWait(5000);presented=0;workerMs=0; // measure warm playback separately from fitting/cache fill
        QElapsedTimer clock;clock.start();QTest::qWait(6000);QTest::keyClick(viewport,Qt::Key_Space);
        const double elapsed=clock.nsecsElapsed()/1e6;
        qInfo("playback: %d presented frames, %.2f fps, worker %.2f ms, viewport %dx%d, full SH, modifiers=%d",presented,presented*1000/elapsed,workerMs/std::max(1,presented),viewport->width(),viewport->height(),keepModifiers);
        QVERIFY(presented>0);window.setWindowModified(false);
    }
    void cropSwitchesBetweenStaticAndAnimatedKeepingKeys() {
        QTemporaryDir dir;QVERIFY(dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        QString capture=dir.filePath("source.vgs");
        vgs::Frame f;f.count=1;f.active={1};f.position={0,1,0};f.rotation={0,0,0,1};f.scale={.01f,.02f,.03f};f.colorDc={.5f,.5f,.5f};f.opacity={1};
        vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=5;h.chunks.resize(5);
        for (size_t i=0;i<5;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
        QFile file(capture);QVERIFY(file.open(QIODevice::WriteOnly));
        vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,0);},[&](uint64_t offset,const uint8_t *data,size_t count) {
            if (!file.seek(qint64(offset)) || file.write(reinterpret_cast<const char *>(data),qint64(count))!=qint64(count)) throw std::runtime_error("Cannot create fixture.");
        },options);file.close();
        MainWindow window(nullptr,dir.filePath("presets"));window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
        window.openPath(capture);
        auto *edit=window.findChild<QPushButton *>("editCropVolume");QVERIFY(edit);QTRY_VERIFY_WITH_TIMEOUT(edit->isEnabled(),5000);
        auto *animation=window.findChild<QComboBox *>("cropAnimation");auto *keys=window.findChild<QWidget *>("cropKeys");auto *table=window.findChild<QTableWidget *>("cropKeyTable");
        auto *radius=window.findChild<QDoubleSpinBox *>("cropRadiusX");auto *slider=window.findChild<RangeSlider *>();auto *tree=window.findChild<QTreeWidget *>("modifierTree");
        QVERIFY(animation && keys && table && radius && slider && tree);
        auto choose=[&](int mode) {animation->setCurrentIndex(animation->findData(mode));QVERIFY(QMetaObject::invokeMethod(animation,"activated",Qt::DirectConnection,Q_ARG(int,animation->currentIndex())));};
        auto treeKeys=[&] {return tree->topLevelItem(0)->data(2,Qt::UserRole+4).toList().size();};
        QCOMPARE(animation->currentData().toInt(),0);QVERIFY(!keys->isVisible());QCOMPARE(treeKeys(),0);
        const double still=radius->value();
        // Animated starts from where the crop is, without a key: Set key or an edit adds the first.
        choose(1);QVERIFY(keys->isVisible());QCOMPARE(table->rowCount(),0);QCOMPARE(treeKeys(),0);QCOMPARE(radius->value(),still);
        auto *setKey=window.findChild<QPushButton *>("setCropKey");QVERIFY(setKey);setKey->click();QCOMPARE(table->rowCount(),1);QCOMPARE(treeKeys(),1);
        // Editing at another frame sets a key there; going back shows the first pose.
        emit slider->playheadChanged(4);radius->setValue(still+0.5);QCOMPARE(table->rowCount(),2);QCOMPARE(table->item(1,0)->text(),QString("4"));QCOMPARE(treeKeys(),2);
        emit slider->playheadChanged(0);QCOMPARE(radius->value(),still);
        emit slider->playheadChanged(2);QVERIFY(std::abs(radius->value()-(still+0.25))<1e-4);
        // Static hides the keys and restores the static size, at any frame; the keys survive.
        choose(0);QVERIFY(!keys->isVisible());QCOMPARE(radius->value(),still);QCOMPARE(treeKeys(),0);
        radius->setValue(still+2);emit slider->playheadChanged(4);QCOMPARE(radius->value(),still+2);
        choose(1);QVERIFY(keys->isVisible());QCOMPARE(table->rowCount(),2);QCOMPARE(radius->value(),still+0.5);
        choose(0);QCOMPARE(radius->value(),still+2);
        // The timeline's track lies exactly over the modifier bars, also after a resize.
        auto *panel=window.findChild<ModifierPanel *>();QVERIFY(panel);
        auto aligned=[&] {const auto span=panel->trackSpan();const auto track=slider->trackRect();
            return slider->mapToGlobal(track.topLeft()).x()==span.first && track.width()==span.second;};
        QTRY_VERIFY(aligned());window.resize(window.width()-120,window.height());QTRY_VERIFY(aligned());
        // Its name, Capture, starts where the modifier names do.
        QCOMPARE(slider->label(),QString("Capture"));QCOMPARE(slider->mapToGlobal(QPoint(slider->labelX(),0)).x(),panel->nameLeft());
        QVERIFY(slider->labelX()>0 && slider->labelX()<slider->trackRect().left());
        // Whole, not elided, even when every modifier name is shorter.
        QVERIFY(slider->trackRect().left()-12-slider->labelX()>=slider->fontMetrics().horizontalAdvance("Capture"));
        // Zoom and pan: one view for the timeline and the bars, never past the capture.
        QCOMPARE(slider->zoom(),1.);QCOMPARE(panel->view(),qMakePair(0.,4.));
        slider->zoomAt(10,slider->trackRect().left());QCOMPARE(slider->zoom(),2.);QCOMPARE(panel->view(),qMakePair(0.,2.));
        slider->panByPixels(-slider->trackRect().width()/2.);QCOMPARE(panel->view(),qMakePair(1.,3.));
        slider->panByPixels(-10000);QCOMPARE(panel->view(),qMakePair(2.,4.));
        // Over the bars Ctrl+wheel zooms, the plain wheel does not.
        auto wheel=[&](Qt::KeyboardModifiers modifiers,int delta) {auto *target=tree->viewport();const QPointF at=target->rect().center();
            QWheelEvent event(at,target->mapToGlobal(at),{},{0,delta},Qt::NoButton,modifiers,Qt::NoScrollPhase,false);QApplication::sendEvent(target,&event);};
        wheel(Qt::NoModifier,-120);QCOMPARE(slider->zoom(),2.);wheel(Qt::ControlModifier,-120*4);QVERIFY(slider->zoom()<2.);
        // The view pages to keep the playhead in sight; a double-click on Capture, or reopening, shows it whole.
        slider->zoomAt(10,slider->trackRect().left());QCOMPARE(panel->view(),qMakePair(0.,2.));
        emit slider->playheadChanged(1);QCOMPARE(panel->view(),qMakePair(0.,2.));emit slider->playheadChanged(4);QVERIFY(panel->view().second>=4.);
        QTest::mouseDClick(slider,Qt::LeftButton,{},QPoint(slider->labelX()+2,slider->height()/2));QCOMPARE(slider->zoom(),1.);
        slider->zoomAt(10,slider->trackRect().left());QCOMPARE(slider->zoom(),2.);
        choose(1);emit slider->playheadChanged(2);
        choose(0);
        // 1 and 2 on the main keyboard pick 3D points / Gaussian; the numpad keeps its views,
        // and a digit typed into a field stays in the field.
        auto *style=window.findChild<QComboBox *>("displayRenderStyle");auto *sh=window.findChild<QComboBox *>("displaySplatSh");auto *viewport=window.findChild<Viewport *>();
        QVERIFY(style && sh && viewport);QCOMPARE(style->itemText(0),QString("3D points"));QCOMPARE(style->itemText(1),QString("Gaussian"));
        QCOMPARE(sh->itemText(sh->count()-1),QString("All"));QCOMPARE(sh->currentText(),QString("All"));QCOMPARE(style->currentText(),QString("Gaussian"));QVERIFY(viewport->splatRendering());QCOMPARE(viewport->splatShDegree(),-1);
        sh->setCurrentIndex(sh->findData(2));QCOMPARE(viewport->splatShDegree(),2);sh->setCurrentIndex(sh->findData(-1));
        // Closed, each reads "Label: value" (also its accessible name); the open list keeps the plain choices.
        QCOMPARE(sh->accessibleName(),QString("SH: All"));QCOMPARE(sh->itemText(2),QString("SH2"));
        sh->setCurrentIndex(sh->findData(2));QCOMPARE(sh->accessibleName(),QString("SH: 2"));sh->setCurrentIndex(sh->findData(-1));
        QCOMPARE(style->accessibleName(),QString("Render: ")+style->currentText());
        viewport->setFocus();QTRY_VERIFY(viewport->hasFocus());
        QTest::keyClick(viewport,Qt::Key_2);QCOMPARE(style->currentIndex(),1);QVERIFY(viewport->splatRendering());
        QTest::keyClick(viewport,Qt::Key_1,Qt::KeypadModifier);QCOMPARE(style->currentIndex(),1);QCOMPARE(viewport->camera().preset,ViewPreset::Front);
        QTest::keyClick(viewport,Qt::Key_1);QCOMPARE(style->currentIndex(),0);QVERIFY(!viewport->splatRendering());
        radius->setFocus();QTRY_VERIFY(radius->hasFocus());radius->selectAll();QTest::keyClick(radius,Qt::Key_2);QCOMPARE(style->currentIndex(),0);
        QTest::keyClick(radius,Qt::Key_2,Qt::KeypadModifier);QCOMPARE(style->currentIndex(),0);
        // Reopening shows the timeline whole again: the zoom is not saved.
        slider->zoomAt(10,slider->trackRect().left());QCOMPARE(slider->zoom(),2.);window.setWindowModified(false);
        window.openPath(capture);QTRY_COMPARE(slider->zoom(),1.);QTRY_VERIFY(edit->isEnabled());QCOMPARE(panel->view(),qMakePair(0.,4.));
    }
    void undoRestoresEditsButNotTheView() {
        QTemporaryDir dir;QVERIFY(dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        vgs::Frame f;f.count=1;f.active={1};f.position={0,1,0};f.rotation={0,0,0,1};f.scale={.01f,.02f,.03f};f.colorDc={.5f,.5f,.5f};f.opacity={1};
        vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=5;h.chunks.resize(5);for (size_t i=0;i<5;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
        const QString capture=dir.filePath("source.vgs");QFile file(capture);QVERIFY(file.open(QIODevice::WriteOnly));
        vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,0);},[&](uint64_t offset,const uint8_t *data,size_t count) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(data),qint64(count));},options);file.close();
        MainWindow window(nullptr,dir.filePath("presets"));window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
        // While it opens, the overlay says so and neither the timeline nor the tools take input; it goes once it is open.
        auto *overlay=window.findChild<QWidget *>("loadingOverlay");auto *timeline=window.findChild<QWidget *>("timeline");auto *edit=window.findChild<QPushButton *>("editCropVolume");
        QVERIFY(overlay && timeline && edit);
        window.openPath(capture);QVERIFY(overlay->property("loading").toBool());QVERIFY(!timeline->isEnabled());QVERIFY(!edit->isEnabled());QCOMPARE(QApplication::overrideCursor()->shape(),Qt::BusyCursor);
        QTRY_VERIFY_WITH_TIMEOUT(edit->isEnabled(),5000);
        QVERIFY(!overlay->property("loading").toBool());QVERIFY(!overlay->isVisible());QVERIFY(!QApplication::overrideCursor());
        auto *undo=window.findChild<QAction *>("editUndo");auto *redo=window.findChild<QAction *>("editRedo");auto *radius=window.findChild<QDoubleSpinBox *>("cropRadiusX");
        auto *tree=window.findChild<QTreeWidget *>("modifierTree");auto *add=window.findChild<QToolButton *>("addModifier");auto *slider=window.findChild<RangeSlider *>();
        auto *pointSize=window.findChild<QDoubleSpinBox *>("displayPointSize");
        QVERIFY(undo && redo && radius && tree && add && slider && pointSize);
        // Opening is where the history starts.
        QVERIFY(!undo->isEnabled() && !redo->isEnabled());
        QCOMPARE(redo->shortcuts(),(QList<QKeySequence>{QKeySequence("Ctrl+Y"),QKeySequence("Ctrl+Shift+Z")}));QCOMPARE(undo->shortcut(),QKeySequence("Ctrl+Z"));
        // The playhead and display options are not edits.
        emit slider->playheadChanged(3);pointSize->setValue(8);QVERIFY(!undo->isEnabled());
        const double start=radius->value();
        // Each action below is its own step once the event loop has run, as it does between clicks.
        radius->setValue(start+1);QVERIFY(undo->isEnabled());QCoreApplication::processEvents();
        add->click();QCOMPARE(tree->topLevelItemCount(),2);QCoreApplication::processEvents();
        undo->trigger();QCOMPARE(tree->topLevelItemCount(),1);QCOMPARE(radius->value(),start+1);QVERIFY(redo->isEnabled());
        undo->trigger();QCOMPARE(radius->value(),start);QVERIFY(!undo->isEnabled());
        // The view stays where it was.
        QCOMPARE(slider->playheadValue(),3);QCOMPARE(pointSize->value(),8.);
        redo->trigger();QCOMPARE(radius->value(),start+1);redo->trigger();QCOMPARE(tree->topLevelItemCount(),2);QVERIFY(!redo->isEnabled());
        // A new edit drops what could be redone.
        undo->trigger();QVERIFY(redo->isEnabled());radius->setValue(start+3);QVERIFY(!redo->isEnabled());QCoreApplication::processEvents();
        // Typing in one field without pausing is one step, and Ctrl+Z there undoes the edit, not the text.
        undo->trigger();QCOMPARE(radius->value(),start+1);
        QCoreApplication::processEvents();radius->setFocus();QTRY_VERIFY(radius->hasFocus());radius->selectAll();
        auto *radiusText=radius->findChild<QLineEdit *>();QVERIFY(radiusText);
        QTest::keyClicks(radiusText,"2");QCOMPARE(radius->value(),start+1); // typing is committed by Enter, Tab or focus-out
        QTest::keyClick(radiusText,Qt::Key_Return);QCOMPARE(radius->value(),2.);QCoreApplication::processEvents();QTest::keyClick(radius,Qt::Key_Up);QCOMPARE(radius->value(),2.05);
        QTest::keyClick(radius,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(radius->value(),start+1);
        QTest::keyClick(radius,Qt::Key_Z,Qt::ControlModifier|Qt::ShiftModifier);QCOMPARE(radius->value(),2.05);
        // Erase: strokes replace, add to or subtract from the picks of the chunk on screen.
        {auto *kinds=window.findChild<QComboBox *>("newModifierType");QVERIFY(kinds);kinds->setCurrentIndex(kinds->findData(10));add->click();auto *viewport=window.findChild<Viewport *>();QVERIFY(viewport);
         QCOMPARE(viewport->selectTool(),Viewport::SelectTool::Brush);
         emit viewport->selectionStroke({0},Viewport::SelectMode::Replace);
         auto *status=window.findChild<QLabel *>("eraseStatus");QVERIFY(status);QVERIFY2(status->text().startsWith("This chunk: 1 splats picked."),qPrintable(status->text()));
         QCoreApplication::processEvents();emit viewport->selectionStroke({0},Viewport::SelectMode::Subtract);QVERIFY(status->text().startsWith("This chunk: 0 splats picked."));
         undo->trigger();QVERIFY(status->text().startsWith("This chunk: 1 splats picked."));
         tree->setCurrentItem(tree->topLevelItem(0));QCOMPARE(viewport->selectTool(),Viewport::SelectTool::None);}
        // Prune low contribution says what it did to the chunk on screen.
        auto *type=window.findChild<QComboBox *>("newModifierType");auto *status=window.findChild<QLabel *>("pruneStatus");QVERIFY(type && status);
        type->setCurrentIndex(type->findData(7));add->click();QCOMPARE(tree->topLevelItemCount(),3);
        QTRY_VERIFY2_WITH_TIMEOUT(status->text().startsWith("This chunk:"),
            qPrintable(status->text()+QString("; selected=%1, frame prune stats=%2").arg(tree->currentItem()->text(1)).arg(window.findChild<Viewport *>()->frame()->prune.size())),10000);
        // F4 adds an Eraser, selected, its tools on.
        {const int before=tree->topLevelItemCount();QTest::keyClick(&window,Qt::Key_F4);QCOMPARE(tree->topLevelItemCount(),before+1);
         QCOMPARE(window.findChild<Viewport *>()->selectTool(),Viewport::SelectTool::Brush);}
        window.setWindowModified(false);
    }
    void autosaveIsRecoveredAsUnsavedChanges() {
        QTemporaryDir dir;QVERIFY(dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        vgs::Frame f;f.count=1;f.active={1};f.position={0,1,0};f.rotation={0,0,0,1};f.scale={.01f,.02f,.03f};f.colorDc={.5f,.5f,.5f};f.opacity={1};
        vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=5;h.chunks.resize(5);for (size_t i=0;i<5;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
        const QString capture=dir.filePath("source.vgs");QFile file(capture);QVERIFY(file.open(QIODevice::WriteOnly));
        vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,0);},[&](uint64_t offset,const uint8_t *data,size_t count) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(data),qint64(count));},options);file.close();
        const QString autosaves=dir.filePath("autosave");
        double edited=0;QString copy;
        {
            MainWindow window(nullptr,dir.filePath("presets"));window.setAutosaveDirectory(autosaves);window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
            window.openPath(capture);auto *edit=window.findChild<QPushButton *>("editCropVolume");QTRY_VERIFY_WITH_TIMEOUT(edit->isEnabled(),5000);
            // Nothing to keep until something changes.
            window.setWindowModified(false);window.autosaveNow();QVERIFY(!QFileInfo::exists(window.autosaveFile()));
            auto *radius=window.findChild<QDoubleSpinBox *>("cropRadiusX");edited=radius->value()+0.75;radius->setValue(edited);
            window.autosaveNow();copy=window.autosaveFile();QVERIFY(QFileInfo::exists(copy));QVERIFY(QFileInfo::exists(copy+".json"));
            // As another session would leave it.
            QFile::copy(copy,autosaves+"/recovery-0.vgsproj");QFile::copy(copy+".json",autosaves+"/recovery-0.vgsproj.json");
            window.setWindowModified(false);
        }
        // Another session finds it and opens it as unsaved changes.
        MainWindow window(nullptr,dir.filePath("presets"));window.setAutosaveDirectory(autosaves);window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(window.recover(autosaves+"/recovery-0.vgsproj"));
        auto *radius=window.findChild<QDoubleSpinBox *>("cropRadiusX");auto *edit=window.findChild<QPushButton *>("editCropVolume");
        QTRY_VERIFY_WITH_TIMEOUT(edit->isEnabled(),5000);QCOMPARE(radius->value(),edited);QVERIFY(window.isWindowModified());
        QVERIFY(!QFileInfo::exists(autosaves+"/recovery-0.vgsproj"));QVERIFY(!window.windowTitle().contains("recovery"));
        window.setWindowModified(false);
    }
    void taskQueueRunsWhatItCanAndReportsTheRest() {
        QTemporaryDir dir;QVERIFY(dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        vgs::Frame f;f.count=1;f.active={1};f.position={0,1,0};f.rotation={0,0,0,1};f.scale={.01f,.02f,.03f};f.colorDc={.5f,.5f,.5f};f.opacity={1};
        vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=5;h.chunks.resize(5);for (size_t i=0;i<5;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
        QFile file(dir.filePath("source.vgs"));QVERIFY(file.open(QIODevice::WriteOnly));
        vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,0);},[&](uint64_t offset,const uint8_t *data,size_t count) {file.seek(qint64(offset));file.write(reinterpret_cast<const char *>(data),qint64(count));},options);file.close();
        Project project;project.asset=dir.filePath("source.vgs");project.in=0;project.out=4.0/30;
        ExportTask good;good.project=project;good.output=dir.filePath("good.vgs");good.path=dir.filePath("good.vgstask");good.frames=5;
        ExportTask broken=good;broken.project.asset=dir.filePath("gone.vgs");broken.output=dir.filePath("broken.vgs");broken.path=dir.filePath("broken.vgstask");
        QString error;QVERIFY(writeExportTask(good,&error));QVERIFY(writeExportTask(broken,&error));
        TaskQueueDialog queue;queue.show();queue.addTasks({good.path,broken.path,good.path});QCOMPARE(queue.list()->topLevelItemCount(),2); // no duplicates
        queue.start();QTRY_VERIFY_WITH_TIMEOUT(!queue.running(),20000);
        QVERIFY2(queue.list()->topLevelItem(0)->text(3).startsWith("Done"),qPrintable(queue.list()->topLevelItem(0)->text(3)));
        QVERIFY(queue.list()->topLevelItem(1)->text(3).startsWith("Skipped"));QVERIFY(queue.list()->topLevelItem(1)->text(3).contains("missing"));
        QVERIFY(QFile::exists(good.output));auto *total=queue.findChild<QProgressBar *>("totalProgress");QCOMPARE(total->value(),total->maximum());
        QVERIFY(!QDir(dir.path()).entryList({"vgstasks-*.log"}).isEmpty());
    }
    void timelineTicksFollowDurationAndZoom() {
        // Ticks every second or every few as the zoom allows, long where a label goes; one per
        // frame halfway to the track's green when zoomed in; none closer than a few pixels.
        RangeSlider slider;slider.resize(640,38);slider.setTrackInsets(20,20);slider.setFrameRate(30);
        const QColor second(198,236,180),frame(165,222,140);
        auto count=[&](const QColor &colour) {
            const QImage image=slider.grab().toImage();const qreal ratio=image.devicePixelRatio();const int y=qRound(slider.trackRect().center().y()*ratio);
            int columns=0;bool inside=false;
            for (int x=0;x<image.width();++x) {const bool match=image.pixelColor(x,y)==colour;if (match && !inside) ++columns;inside=match;}
            return columns;
        };
        slider.setFrameRange(0,299);slider.setRangeValues(0,299);slider.setPlayheadValue(15); // off the ticks
        if (const auto shot=qEnvironmentVariable("VGS_RULER_SHOT");!shot.isEmpty()) {
            RangeSlider banded;banded.resize(900,46);banded.setTrackInsets(20,20);banded.setFrameRate(30);banded.setFrameRange(0,899);banded.setRangeValues(60,840);
            banded.setChunkBoundaries({30,61,95,150,210,262,330,400,455,520,600,650,720,800,860});banded.show();QApplication::processEvents();banded.grab().save(shot);
        }
        QCOMPARE(count(second),10);QCOMPARE(count(frame),0);          // 10 s: seconds only
        slider.zoomAt(4,slider.trackRect().left());QVERIFY(count(frame)>40);QVERIFY(count(second)>=2); // zoomed: frames too
        // Seconds named under them: a regular step, apart enough to read, none at the ends.
        slider.resetView();auto labels=slider.labelledSeconds();QVERIFY(labels.size()>=2);
        const int step=labels[1]-labels[0];for (int i=1;i<labels.size();++i) QCOMPARE(labels[i]-labels[i-1],step);
        QVERIFY((QList<int>{1,2,5,10,15,30,60}).contains(step));QVERIFY(labels.first()>0);QVERIFY(labels.last()<10);
        QCOMPARE(slider.secondLabel(2),QString("60"));slider.setLabelsInSeconds(true);QCOMPARE(slider.secondLabel(2),QString("2 s"));QCOMPARE(slider.secondLabel(75),QString("1:15"));
        slider.zoomAt(4,slider.trackRect().left());const auto zoomed=slider.labelledSeconds();QVERIFY(zoomed.size()>=2);QVERIFY(zoomed[1]-zoomed[0]<=step);
        // 1000 s: no frame ticks, and the long ticks and labels every few minutes, not smeared.
        slider.setFrameRange(0,29999);const int sparse=count(second);QVERIFY(sparse>=2 && sparse<=12);QCOMPARE(count(frame),0);
        const auto far=slider.labelledSeconds();QVERIFY(far.size()>=2);QVERIFY(far[1]-far[0]>=60);
    }
    void tabTogglesCropFromViewportAndFields() {
        QTemporaryDir dir;QVERIFY(dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
        QString capture=dir.filePath("source.vgs");
        vgs::Frame f;f.count=1;f.active={1};f.position={0,1,0};f.rotation={0,0,0,1};f.scale={.01f,.02f,.03f};f.colorDc={.5f,.5f,.5f};f.opacity={1};
        vgs::Header h;h.shDegree=0;h.frameCount=h.durationTicks=5;h.chunks.resize(5);
        for (size_t i=0;i<5;++i) {h.chunks[i].startTick=i;h.chunks[i].intervals=1;}
        vgs::EncodeOptions options;options.signer=vgs::authoringSigner();options.shDegree=0;options.compression=vgs::Compression::None;
        QFile file(capture);QVERIFY(file.open(QIODevice::WriteOnly));
        vgs::encodeSequence(h,[&](size_t) {return packExportFrame(f,0);},[&](uint64_t offset,const uint8_t *data,size_t count) {
            if (!file.seek(qint64(offset)) || file.write(reinterpret_cast<const char *>(data),qint64(count))!=qint64(count)) throw std::runtime_error("Cannot create fixture.");
        },options);file.close();
        // Wide enough for the timeline's side groups to leave the transport centred: at the
        // default 1400 px the side panel leaves too little and it sits in the gap.
        MainWindow window(nullptr,dir.filePath("presets"));window.resize(1700,900);window.show();QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *emptyTree=window.findChild<QTreeWidget *>("modifierTree");QVERIFY(emptyTree);QVERIFY(!emptyTree->isEnabled());QVERIFY(emptyTree->isColumnHidden(1));
        auto *startupDisplay=window.findChild<QWidget *>("viewportDisplayControls");QVERIFY(startupDisplay);QVERIFY(startupDisplay->isEnabled());
        const auto emptyImage=emptyTree->viewport()->grab().toImage();const auto rowRect=emptyTree->visualItemRect(emptyTree->topLevelItem(0));
        const auto inactiveColour=emptyImage.pixelColor(qRound(emptyTree->viewport()->width()*.8*emptyImage.devicePixelRatio()),qRound(rowRect.center().y()*emptyImage.devicePixelRatio()));
        QVERIFY(std::max({inactiveColour.red(),inactiveColour.green(),inactiveColour.blue()})-std::min({inactiveColour.red(),inactiveColour.green(),inactiveColour.blue()})<20);
        window.openPath(capture);
        auto *transformGroup=window.findChild<QGroupBox *>("transformProperties");QVERIFY(transformGroup);QCOMPARE(transformGroup->title(),QString::fromUtf8("Transform · Capture"));
        auto *button=window.findChild<QPushButton *>("editCropVolume");QVERIFY(button);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(),5000);
        auto *modifiers=window.findChild<QTreeWidget *>("modifierTree");QVERIFY(modifiers);QCOMPARE(modifiers->topLevelItemCount(),1);QCOMPARE(modifiers->topLevelItem(0)->childCount(),0);
        QCOMPARE(modifiers->topLevelItem(0)->checkState(0),Qt::Checked);QVERIFY(modifiers->visualItemRect(modifiers->topLevelItem(0)).height()>=30);
        const QPoint firstEye(18,modifiers->visualItemRect(modifiers->topLevelItem(0)).center().y());
        QTest::mouseClick(modifiers->viewport(),Qt::LeftButton,Qt::NoModifier,firstEye);QCOMPARE(modifiers->topLevelItem(0)->checkState(0),Qt::Unchecked);
        QTest::mouseClick(modifiers->viewport(),Qt::LeftButton,Qt::NoModifier,firstEye);QCOMPARE(modifiers->topLevelItem(0)->checkState(0),Qt::Checked);
        QCOMPARE(modifiers->topLevelItem(0)->text(2),QString());
        auto *add=window.findChild<QToolButton *>("addModifier"),*remove=window.findChild<QToolButton *>("removeModifier"),*duplicate=window.findChild<QToolButton *>("duplicateModifier");QVERIFY(add);QVERIFY(remove);QVERIFY(duplicate);
        auto *newType=window.findChild<QComboBox *>("newModifierType");QVERIFY(newType);QCOMPARE(newType->findData(1),-1);
        for (int i=0;i<newType->count();++i) if (newType->itemData(i).isValid()) QVERIFY2(newType->itemData(i,Qt::ToolTipRole).toString().size()>40,qPrintable(newType->itemText(i)));
        // Twelve kinds, F1 to F12, keeping the existing shortcuts; the Loop morph with
        // the motion, after Walk.
        {int kinds=0,separators=0;for (int i=0;i<newType->count();++i) (newType->itemData(i).isValid() ? kinds : separators)++;QCOMPARE(kinds,12);QCOMPARE(separators,5);
         QCOMPARE(newType->itemText(0),QString("Crop  (F1)"));QCOMPARE(newType->itemText(newType->findData(11)),QString("Loop morph  (F8)"));QCOMPARE(newType->itemText(newType->findData(6)),QString("Bake anti-aliasing  (F11)"));QCOMPARE(newType->itemText(newType->count()-1),QString("Lighting  (F12)"));}newType->setCurrentIndex(newType->findData(0));QCOMPARE(newType->currentText(),QString("Crop  (F1)"));add->click();
        QCOMPARE(modifiers->topLevelItem(0)->text(0),QString("Crop"));QCOMPARE(modifiers->topLevelItemCount(),2);QCOMPARE(modifiers->currentItem()->text(1),QString("Crop cylinder"));QCOMPARE(modifiers->currentItem()->text(0),QString("Crop 2"));
        auto *shape=window.findChild<QComboBox *>("cropShape");QVERIFY(shape);shape->setCurrentIndex(shape->findData(int(CropShape::Box)));
        QVERIFY(QMetaObject::invokeMethod(shape,"activated",Qt::DirectConnection,Q_ARG(int,shape->currentIndex())));QCOMPARE(modifiers->currentItem()->text(1),QString("Crop box"));
        {   // Modifier parameters scrub from their labels too: the box crop's Width.
            QLabel *widthLabel=nullptr;for (auto *label:window.findChildren<QLabel *>()) if (label->text()=="Width" && label->isVisible()) widthLabel=label;
            QVERIFY(widthLabel);QCOMPARE(widthLabel->cursor().shape(),Qt::SizeHorCursor);
            auto *form=qobject_cast<QFormLayout *>(widthLabel->parentWidget()->layout());QVERIFY(form);
            auto *width=qobject_cast<QDoubleSpinBox *>(form->itemAt(form->indexOf(widthLabel)+1)->widget());QVERIFY(width);
            const double before=width->value();const QPoint start=widthLabel->rect().center();
            QTest::mousePress(widthLabel,Qt::LeftButton,{},start);QTest::mouseMove(widthLabel,start+QPoint(20,0));QTest::mouseRelease(widthLabel,Qt::LeftButton,{},start+QPoint(20,0));
            QVERIFY(std::abs(width->value()-(before+0.1))<1e-6);
            width->setValue(before);
        }
        {   // Walk shows its speed in m/s or km/h; the value it keeps does not change.
            newType->setCurrentIndex(newType->findData(5));add->click();
            auto *speed=window.findChild<QDoubleSpinBox *>("walkSpeed");auto *units=window.findChild<QToolButton *>("walkUnits");QVERIFY(speed && units);
            speed->setValue(2);units->click();QVERIFY(units->isChecked());QCOMPARE(speed->suffix(),QString(" km/h"));QVERIFY(std::abs(speed->value()-7.2)<1e-9);
            units->click();QCOMPARE(speed->suffix(),QString(" m/s"));QVERIFY(std::abs(speed->value()-2)<1e-9);
            remove->click();
        }
        window.activateWindow();QApplication::setActiveWindow(&window);QVERIFY(QTest::qWaitForWindowActive(&window)); // popups only open in the active window
        for (auto *combo:{shape,newType}) { // Popups must show every item uncut despite the themed item padding.
            combo->showPopup();auto *view=combo->view();QTRY_VERIFY(view->isVisible());QTest::qWait(300); // let the popup settle its final size
            {const QRect comboRect(combo->mapToGlobal(QPoint(0,0)),combo->size());const QRect popupRect=view->window()->frameGeometry();
             QVERIFY2(!popupRect.intersects(comboRect),qPrintable(combo->objectName()+" popup covers the combo"));
             QCOMPARE(popupRect.left(),comboRect.left());QCOMPARE(popupRect.width(),comboRect.width());}
            for (int row=0;row<combo->count();++row) {const auto r=view->visualRect(view->model()->index(row,0));QVERIFY2(r.isValid() && view->viewport()->rect().contains(r),qPrintable(combo->objectName()+" row "+QString::number(row)));}
            combo->hidePopup();
        }
        duplicate->click();QCOMPARE(modifiers->topLevelItemCount(),3);remove->click();QCOMPARE(modifiers->topLevelItemCount(),2);
        const auto rowPosition=modifiers->visualItemRect(modifiers->currentItem()).center();bool menuSeen=false;
        QTimer::singleShot(0,&window,[&] {
            auto *menu=qobject_cast<QMenu *>(QApplication::activePopupWidget());if (!menu) return;
            for (auto *action:menu->actions()) if (action->text()=="Disable temporarily") {menuSeen=true;action->trigger();menu->close();break;}
        });
        QVERIFY(QMetaObject::invokeMethod(modifiers,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,rowPosition)));QVERIFY(menuSeen);
        QCOMPARE(modifiers->currentItem()->checkState(0),Qt::Unchecked);remove->click();QCOMPARE(modifiers->topLevelItemCount(),1);
        auto *sliderControl=window.findChild<RangeSlider *>("captureRangeSlider");QVERIFY(sliderControl);
        QVERIFY(modifiers->mapTo(&window,QPoint(0,0)).y()>sliderControl->mapTo(&window,QPoint(0,0)).y());
        auto *viewport=window.findChild<Viewport *>();QVERIFY(viewport);viewport->setFocus();
        auto *display=window.findChild<QWidget *>("viewportDisplayControls");QVERIFY(display);
        auto *cube=window.findChild<QWidget *>("viewCube");QVERIFY(cube);QCOMPARE(display->parentWidget(),cube);QVERIFY(cube->rect().contains(display->geometry()));
        auto *pointSize=window.findChild<QDoubleSpinBox *>("displayPointSize");QVERIFY(pointSize);QCOMPARE(pointSize->value(),5.);QCOMPARE(pointSize->prefix(),QString("Point size  "));QTRY_COMPARE(pointSize->height(),ViewCube::rowHeight);
        auto *ghost=window.findChild<QToolButton *>("ghostComparison");QVERIFY(ghost);QVERIFY(!ghost->isChecked());QVERIFY(!viewport->ghostEnabled());
        auto *opacity=window.findChild<QSlider *>("ghostOpacity");QVERIFY(opacity);QCOMPARE(opacity->value(),15);QVERIFY(!opacity->isEnabled());QVERIFY(std::abs(viewport->ghostOpacity()-.15f)<1e-6);
        QVERIFY(std::abs(ghost->mapTo(display,QPoint(ghost->width()/2,0)).x()-display->width()/2)<=1);
        const auto ghostOff=ghost->icon().pixmap({24,24},QIcon::Normal,QIcon::Off).toImage();
        ghost->click();QVERIFY(ghost->isChecked());QVERIFY(viewport->ghostEnabled());QVERIFY(opacity->isEnabled());QVERIFY(ghost->icon().pixmap({24,24},QIcon::Normal,QIcon::On).toImage()!=ghostOff);
        opacity->setValue(65);QVERIFY(std::abs(viewport->ghostOpacity()-.65f)<1e-6);
        ghost->click();QVERIFY(!viewport->ghostEnabled());QVERIFY(!ghost->isChecked());QVERIFY(!opacity->isEnabled());opacity->setValue(15);
        auto *frameField=window.findChild<QDoubleSpinBox *>("timelineFrame"),*inField=window.findChild<QDoubleSpinBox *>("timelineIn"),*outField=window.findChild<QDoubleSpinBox *>("timelineOut");
        auto *secondsButton=window.findChild<QToolButton *>("timelineSeconds");QVERIFY(frameField);QVERIFY(inField);QVERIFY(outField);QVERIFY(secondsButton);QVERIFY(!secondsButton->isChecked());
        QCOMPARE(frameField->prefix(),QString("Frame "));QCOMPARE(frameField->suffix(),QString(" of 5"));QCOMPARE(frameField->maximum(),4.);
        auto *transport=window.findChild<QWidget *>("timelinePlaybackControls");auto *fields=window.findChild<QWidget *>("timelineFrameControls");auto *speedControls=window.findChild<QWidget *>("timelineSpeedControls");QVERIFY(transport);QVERIFY(fields);QVERIFY(speedControls);
        QVERIFY(transport->mapTo(&window,QPoint()).y()<sliderControl->mapTo(&window,QPoint()).y());
        QVERIFY(fields->geometry().right()<transport->geometry().left());QVERIFY(transport->geometry().right()<speedControls->geometry().left());
        QVERIFY2(std::abs(transport->geometry().center().x()-transport->parentWidget()->width()/2)<=1,qPrintable(QString("Transport %1-%2 in %3; fields end at %4, speed starts at %5.").arg(transport->geometry().left()).arg(transport->geometry().right()).arg(transport->parentWidget()->width()).arg(fields->geometry().right()).arg(speedControls->geometry().left())));
        for (auto *label:transport->parentWidget()->findChildren<QLabel *>()) QVERIFY(label->text()!="TIMELINE");
        auto enter=[&](QDoubleSpinBox *field,double value) {field->setFocus();field->selectAll();QTest::keyClicks(field,field->locale().toString(value,'f',3));QTest::keyClick(field,Qt::Key_Return);};
        secondsButton->click();QVERIFY(secondsButton->isChecked());QCOMPARE(frameField->prefix(),QString("Time "));QCOMPARE(frameField->suffix(),QString(" of 0.167 s"));
        QTRY_VERIFY(frameField->width()>=frameField->sizeHint().width());QVERIFY(inField->width()>=inField->sizeHint().width());QVERIFY(outField->width()>=outField->sizeHint().width());
        QVERIFY(secondsButton->geometry().right()<inField->geometry().left());QVERIFY(inField->geometry().right()<frameField->geometry().left());QVERIFY(frameField->geometry().right()<outField->geometry().left());
        enter(frameField,.045);QCOMPARE(sliderControl->playheadValue(),1);QCOMPARE(frameField->value(),.033);
        enter(frameField,.044);QCOMPARE(sliderControl->playheadValue(),1);QCOMPARE(frameField->value(),.033);
        enter(frameField,.061);QCOMPARE(sliderControl->playheadValue(),2);QCOMPARE(frameField->value(),.067);
        enter(inField,.025);enter(outField,.112);QCOMPARE(sliderControl->startValue(),1);QCOMPARE(sliderControl->endValue(),3);QCOMPARE(inField->value(),.033);QCOMPARE(outField->value(),.1);
        enter(inField,.125);QCOMPARE(sliderControl->startValue(),4);QCOMPARE(sliderControl->endValue(),4);QCOMPARE(sliderControl->playheadValue(),4);
        enter(outField,.021);QCOMPARE(sliderControl->startValue(),1);QCOMPARE(sliderControl->endValue(),1);QCOMPARE(sliderControl->playheadValue(),1);
        // Unlocked, the time leaves the range; locked, it stays within it and Start/End cannot be edited.
        enter(frameField,.09);QCOMPARE(frameField->value(),.1);QCOMPARE(sliderControl->playheadValue(),3);
        auto *lock=window.findChild<QToolButton *>("timelineRangeLock");QVERIFY(lock);lock->click();QVERIFY(sliderControl->rangeLocked());QVERIFY(!inField->isEnabled());QVERIFY(!outField->isEnabled());QCOMPARE(sliderControl->playheadValue(),1);
        enter(frameField,.09);QCOMPARE(frameField->value(),.033);QCOMPARE(sliderControl->playheadValue(),1);lock->click();QVERIFY(inField->isEnabled());
        secondsButton->click();QVERIFY(!secondsButton->isChecked());QCOMPARE(frameField->value(),1.);QCOMPARE(inField->value(),1.);QCOMPARE(outField->value(),1.);
        inField->setValue(0);outField->setValue(4);frameField->setValue(0);QCOMPARE(sliderControl->startValue(),0);QCOMPARE(sliderControl->endValue(),4);
        viewport->grabFramebuffer();auto *stats=viewport->findChild<QLabel *>("viewportStatistics");QVERIFY(stats);// Its own line, not the last one: the overlay grew a playback and a viewport line
        // under the time after this was written.
        QVERIFY(stats->text().contains("\n0.000 s / 0.167 s\n"));
        viewport->setFocus();
        QTest::keyClick(viewport,Qt::Key_Tab);QTRY_VERIFY(button->isChecked());QVERIFY(viewport->cropEditing());
        auto crop=viewport->crop();auto captureTransform=viewport->transform();
        QTest::keyClick(viewport,Qt::Key_Tab);QTRY_VERIFY(!button->isChecked());QVERIFY(!viewport->cropEditing());
        QCOMPARE(viewport->crop().transform.position,crop.transform.position);QCOMPARE(viewport->transform().position,captureTransform.position);
        // Mouse and keyboard operations share the viewport state, including target changes.
        QTest::mouseClick(button,Qt::LeftButton);QVERIFY(button->isChecked());QVERIFY(viewport->cropEditing());
        QTest::mouseClick(button,Qt::LeftButton);QVERIFY(!button->isChecked());QVERIFY(!viewport->cropEditing());
        for (int mode=0;mode<3;++mode) {
            auto *modeButton=window.findChild<QToolButton *>(QString("transformMode_%1").arg(mode));auto *referenceSpace=window.findChild<QToolButton *>(QString("coordinateSpace_%1").arg(mode));QVERIFY(modeButton);QVERIFY(referenceSpace);
            QTest::mouseClick(modeButton,Qt::LeftButton);QCOMPARE(viewport->transformMode(),TransformMode(mode+1));QVERIFY(modeButton->isChecked());QVERIFY(referenceSpace->isEnabled());
            QTest::mouseClick(referenceSpace,Qt::LeftButton);QCOMPARE(viewport->coordinateSpace(TransformMode(mode+1)),CoordinateSpace::Local);
            QTest::mouseClick(modeButton,Qt::LeftButton);QCOMPARE(viewport->transformMode(),TransformMode::None);QVERIFY(!modeButton->isChecked());QVERIFY(!referenceSpace->isEnabled());
            const auto key=mode==0 ? Qt::Key_G : mode==1 ? Qt::Key_R : Qt::Key_S;
            QTest::keyClick(viewport,key);QVERIFY(modeButton->isChecked());QCOMPARE(viewport->coordinateSpace(TransformMode(mode+1)),CoordinateSpace::Local);
            QTest::keyClick(viewport,key);QVERIFY(modeButton->isChecked());QCOMPARE(viewport->transformMode(),TransformMode(mode+1));QCOMPARE(viewport->coordinateSpace(TransformMode(mode+1)),CoordinateSpace::Global);QCOMPARE(referenceSpace->accessibleName(),QString("Global reference space"));
            QTest::keyClick(viewport,key);QVERIFY(modeButton->isChecked());QCOMPARE(viewport->coordinateSpace(TransformMode(mode+1)),CoordinateSpace::Local);QCOMPARE(referenceSpace->accessibleName(),QString("Local reference space"));
            QTest::keyClick(viewport,Qt::Key_Escape);QVERIFY(!modeButton->isChecked());QVERIFY(!referenceSpace->isEnabled());
        }
        QVERIFY(!display->findChild<QCheckBox *>()); // the grid toggle lives in the View menu, not the view-cube panel
        auto *grid=window.findChild<QAction *>("showGrid");QVERIFY(grid);QVERIFY(grid->isCheckable());const bool gridBefore=grid->isChecked();
        QTest::keyClick(viewport,Qt::Key_G);QCOMPARE(grid->isChecked(),gridBefore);QTest::keyClick(viewport,Qt::Key_Escape);
        QTest::keyClick(viewport,Qt::Key_G,Qt::ShiftModifier);QCOMPARE(grid->isChecked(),!gridBefore);QTest::keyClick(viewport,Qt::Key_G,Qt::ShiftModifier);QCOMPARE(grid->isChecked(),gridBefore);
        const auto moveBefore=viewport->coordinateSpace(TransformMode::Move),scaleBefore=viewport->coordinateSpace(TransformMode::Scale);
        QTest::keyClick(viewport,Qt::Key_Tab);QVERIFY(viewport->cropEditing());const auto sourceBefore=viewport->transform();const auto cropBefore=viewport->crop();
        // Move and Rotate keep the capture's reference space while a crop is edited; Scale is
        // always local there, with no space toggle and no scale fields (its size is its dimensions).
        QTest::keyClick(viewport,Qt::Key_S);QVERIFY(viewport->cropEditing());QCOMPARE(viewport->coordinateSpace(TransformMode::Scale),CoordinateSpace::Local);
        QVERIFY(!window.findChild<QToolButton *>("coordinateSpace_2")->isEnabled());QVERIFY(!window.findChild<QDoubleSpinBox *>("transform_2_0")->isEnabled());
        QTest::keyClick(viewport,Qt::Key_S);QCOMPARE(viewport->coordinateSpace(TransformMode::Scale),CoordinateSpace::Local);
        QTest::keyClick(viewport,Qt::Key_G);QCOMPARE(viewport->transformMode(),TransformMode::Move);QVERIFY(viewport->cropEditing());QCOMPARE(viewport->coordinateSpace(TransformMode::Move),moveBefore);
        QTest::keyClick(viewport,Qt::Key_G);QVERIFY(viewport->coordinateSpace(TransformMode::Move)!=moveBefore);QCOMPARE(viewport->transform().position,sourceBefore.position);QCOMPARE(viewport->crop().transform.position,cropBefore.transform.position);QTest::keyClick(viewport,Qt::Key_Tab);
        // Leaving the crop gives Scale back the capture's own space, untouched by the forced Local.
        QCOMPARE(viewport->coordinateSpace(TransformMode::Scale),scaleBefore);
        QTest::keyClick(viewport,Qt::Key_Tab);QVERIFY(button->isChecked());duplicate->click();QCOMPARE(modifiers->topLevelItemCount(),2);QVERIFY(!button->isChecked());QVERIFY(!viewport->cropEditing());QCOMPARE(viewport->transformMode(),TransformMode::None);
        QTest::keyClick(viewport,Qt::Key_Tab);QVERIFY(button->isChecked());modifiers->setCurrentItem(modifiers->topLevelItem(0));QVERIFY(!button->isChecked());QVERIFY(!viewport->cropEditing());
        modifiers->setCurrentItem(modifiers->topLevelItem(1));remove->click();
        auto *position=window.findChild<QDoubleSpinBox *>("transform_0_0");QVERIFY(position);
        auto *axisLabel=window.findChild<QLabel *>("transformAxis_0_0");QVERIFY(axisLabel);QCOMPARE(axisLabel->cursor().shape(),Qt::SizeHorCursor);
        {
            const double before=position->value();const QPoint start=axisLabel->rect().center();
            QTest::mousePress(axisLabel,Qt::LeftButton,{},start);QTest::mouseMove(axisLabel,start+QPoint(20,0));
            QTest::mouseRelease(axisLabel,Qt::LeftButton,{},start+QPoint(20,0));
            QVERIFY(std::abs(position->value()-(before+0.1))<1e-6);
            QTest::mousePress(axisLabel,Qt::LeftButton,{},start);QTest::mouseMove(axisLabel,start+QPoint(40,0));
            QTest::keyClick(axisLabel,Qt::Key_Escape);QVERIFY(std::abs(position->value()-(before+0.1))<1e-6);
            QTest::mouseRelease(axisLabel,Qt::LeftButton,{},start+QPoint(40,0));
            position->setValue(before);
        }
        position->setFocus();
        QTest::keyClick(position,Qt::Key_Tab);QTRY_VERIFY(button->isChecked());QVERIFY(viewport->cropEditing());
        auto *slider=window.findChild<RangeSlider *>("captureRangeSlider");QVERIFY(slider);slider->setRangeValues(1,3);
        QCOMPARE(slider->startValue(),1);QCOMPARE(slider->endValue(),3);

        PresetStore presets(dir.filePath("presets")); Project setup;
        setup.transform.position={2,3,4}; setup.captureSettings.title="Template title";setup.captureSettings.catalogueId="template-id";
        setup.captureSettings.author="Template author";
        QString editorPath,metadataPath,error;
        QVERIFY(presets.save("Shared name",setup,&editorPath,&error,PresetScope::Editor));
        QVERIFY(presets.save("Other metadata",setup,&metadataPath,&error,PresetScope::Metadata));
        QFile editorFile(editorPath);QVERIFY(editorFile.open(QIODevice::ReadOnly));const auto editorBytes=editorFile.readAll();editorFile.close();
        Project current;current.captureSettings.title="Capture title";current.captureSettings.catalogueId="capture-id";
        CaptureSettingsDialog dialog(current,presets,&window);dialog.setWindowModality(Qt::WindowModal);dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));dialog.activateWindow();QApplication::setActiveWindow(&dialog);
        auto *metadataCombo=dialog.findChild<QComboBox *>("metadataPresetCombo");QVERIFY(metadataCombo);
        QCOMPARE(metadataCombo->count(),2);QCOMPARE(metadataCombo->findData(editorPath),-1);
        auto *title=dialog.findChild<QLineEdit *>("title"),*id=dialog.findChild<QLineEdit *>("catalogueId");QVERIFY(title);QVERIFY(id);
        title->setText("Edited capture title");id->setText("edited-capture-id");
        metadataCombo->setCurrentIndex(metadataCombo->findData(metadataPath));
        QVERIFY(QMetaObject::invokeMethod(metadataCombo,"activated",Qt::DirectConnection,Q_ARG(int,metadataCombo->currentIndex())));
        QCOMPARE(dialog.settings().title,QString("Edited capture title"));QCOMPARE(dialog.settings().catalogueId,QString("edited-capture-id"));
        QCOMPARE(dialog.settings().author,QString("Template author"));
        title->setFocus();bool nameDialogSeen=false;
        QTimer::singleShot(0,&dialog,[&] {
            auto *input=qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            if (!input) return;
            nameDialogSeen=input->windowTitle()=="Save metadata preset";
            if (nameDialogSeen) {input->setTextValue("Shared name");input->accept();} else input->reject();
        });
        QTest::keyClick(title,Qt::Key_P,Qt::ControlModifier|Qt::ShiftModifier);
        QVERIFY(nameDialogSeen);
        QCOMPARE(presets.list(PresetScope::Editor).size(),1);QCOMPARE(presets.list(PresetScope::Metadata).size(),2);
        QVERIFY(editorFile.open(QIODevice::ReadOnly));QCOMPARE(editorFile.readAll(),editorBytes);editorFile.close();
        const QString saved=metadataCombo->currentData().toString();QVERIFY(saved.endsWith(".presetmetadata"));
        EditorPreset metadata;QVERIFY(presets.read(saved,PresetScope::Metadata,&metadata,&error));
        QCOMPARE(metadata.name,QString("Shared name"));QCOMPARE(metadata.settings.transform.position,QVector3D());
        dialog.close();window.activateWindow();QApplication::setActiveWindow(&window);
        auto *editorCombo=window.findChild<QComboBox *>("savedPresetCombo");QVERIFY(editorCombo);
        QTRY_COMPARE(editorCombo->count(),2);QCOMPARE(editorCombo->findData(saved),-1);
        Camera camera=viewport->camera();camera.target={4,5,6};camera.yaw=57;camera.pitch=23;camera.distance=8;viewport->setCamera(camera);
        pointSize->setValue(7);grid->setChecked(false);ghost->click();QVERIFY(ghost->isChecked());opacity->setValue(62);const auto ghostCount=viewport->ghostPointCount();const double ghostTime=viewport->ghostTime();
        editorCombo->setCurrentIndex(editorCombo->findData(editorPath));
        QVERIFY(QMetaObject::invokeMethod(editorCombo,"activated",Qt::DirectConnection,Q_ARG(int,editorCombo->currentIndex())));
        QCOMPARE(viewport->transform().position,setup.transform.position);
        // Loading a preset frames what it restored: the camera looks at the capture where the
        // preset put it, from the angle the user was already using.
        QCOMPARE(viewport->camera().yaw,camera.yaw);QCOMPARE(viewport->camera().pitch,camera.pitch);
        QVERIFY(viewport->camera().target!=camera.target);QVERIFY(viewport->camera().distance!=camera.distance);
        {Camera framed=viewport->camera();viewport->focusVisible();
         QCOMPARE(viewport->camera().target,framed.target);QCOMPARE(viewport->camera().distance,framed.distance);}
        QCOMPARE(pointSize->value(),7.);QVERIFY(!grid->isChecked());QVERIFY(ghost->isChecked());QVERIFY(opacity->isEnabled());QCOMPARE(opacity->value(),62);QVERIFY(std::abs(viewport->ghostOpacity()-.62f)<1e-6);
        QCOMPARE(viewport->ghostPointCount(),ghostCount);QCOMPARE(viewport->ghostTime(),ghostTime);ghost->click();QVERIFY(!opacity->isEnabled());
        newType->setCurrentIndex(newType->findData(2));add->click();QCOMPARE(modifiers->topLevelItemCount(),2);
        auto *saturation=window.findChild<QDoubleSpinBox *>("greenMinimumSaturation");QVERIFY(saturation);QVERIFY(saturation->isVisible());QCOMPARE(saturation->value(),50.);
        QVERIFY(!button->isVisible());
        for (int i=0;i<20;++i) {const QPoint eye(18,modifiers->visualItemRect(modifiers->currentItem()).center().y());QTest::mouseClick(modifiers->viewport(),Qt::LeftButton,Qt::NoModifier,eye);QCOMPARE(modifiers->currentItem()->checkState(0),i%2 ? Qt::Checked : Qt::Unchecked);QCOMPARE(modifiers->topLevelItemCount(),2);}
        modifiers->currentItem()->setText(0,"Renamed green filter");QCOMPARE(modifiers->currentItem()->text(0),QString("Renamed green filter"));
        newType->setCurrentIndex(newType->findData(3));add->click();QCOMPARE(modifiers->topLevelItemCount(),3);QCOMPARE(modifiers->currentItem()->text(1),QString("Animate transform"));
        auto *keyTable=window.findChild<QTableWidget *>("transformKeyTable");auto *setKey=window.findChild<QPushButton *>("setTransformKey");auto *removeKey=window.findChild<QPushButton *>("removeTransformKey");QVERIFY(keyTable);QVERIFY(setKey);QVERIFY(removeKey);QVERIFY(keyTable->isVisible());
        sliderControl->setRangeValues(0,4);
        QMetaObject::invokeMethod(sliderControl,"rangeChanged",Qt::DirectConnection,Q_ARG(int,0),Q_ARG(int,4),Q_ARG(int,0));
        auto seek=[&](int frame) {QMetaObject::invokeMethod(sliderControl,"playheadChanged",Qt::DirectConnection,Q_ARG(int,frame));};
        seek(0);setKey->click();QCOMPARE(keyTable->rowCount(),1);QCOMPARE(keyTable->item(0,0)->text(),QString("0"));
        const auto reference=viewport->transform();seek(4);position->setValue(reference.position.x()+4);QCOMPARE(keyTable->rowCount(),2);QCOMPARE(keyTable->item(1,0)->text(),QString("4"));
        seek(2);QVERIFY(std::abs(viewport->transform().position.x()-reference.position.x()-2)<1e-4);position->setValue(reference.position.x()+3);QCOMPARE(keyTable->rowCount(),3);
        keyTable->item(1,1)->setText("6, 0, 0");QVERIFY(std::abs(viewport->transform().position.x()-reference.position.x()-6)<1e-4);
        keyTable->item(1,0)->setText("3");QCOMPARE(keyTable->item(1,0)->text(),QString("3"));seek(3);QVERIFY(std::abs(viewport->transform().position.x()-reference.position.x()-6)<1e-4);
        QCOMPARE(modifiers->currentItem()->data(2,Qt::UserRole+4).toList(),QVariantList({0,3,4}));
        removeKey->click();QCOMPARE(keyTable->rowCount(),2);seek(2);QVERIFY(std::abs(viewport->transform().position.x()-reference.position.x()-2)<1e-4);
        modifiers->currentItem()->setCheckState(0,Qt::Unchecked);QVERIFY((viewport->transform().position-reference.position).length()<1e-4);QCOMPARE(keyTable->rowCount(),2);QTest::keyClick(viewport,Qt::Key_G);QCOMPARE(viewport->transformMode(),TransformMode::None);
        modifiers->currentItem()->setCheckState(0,Qt::Checked);QVERIFY(std::abs(viewport->transform().position.x()-reference.position.x()-2)<1e-4);
        const int keyX=modifiers->columnViewportPosition(2)+8,keyY=modifiers->visualItemRect(modifiers->currentItem()).center().y();QTest::mouseClick(modifiers->viewport(),Qt::LeftButton,Qt::NoModifier,{keyX,keyY});QVERIFY((viewport->transform().position-reference.position).length()<1e-4);
        seek(0);QVERIFY((viewport->transform().position-reference.position).length()<1e-4);
        newType->setCurrentIndex(newType->findData(4));add->click();QCOMPARE(modifiers->topLevelItemCount(),4);QCOMPARE(modifiers->currentItem()->text(1),QString("Purge Isolated"));
        auto *isolation=window.findChild<QGroupBox *>("isolationModifierProperties");QVERIFY(isolation);QVERIFY(isolation->isVisible());QVERIFY(!saturation->isVisible());QVERIFY(!button->isVisible());QVERIFY(!keyTable->isVisible());
        auto *neighbour=window.findChild<QSpinBox *>("isolationNeighbour");auto *percent=window.findChild<QDoubleSpinBox *>("isolationMedianPercent");QVERIFY(neighbour);QVERIFY(percent);QCOMPARE(neighbour->value(),4);QCOMPARE(percent->value(),700.);
        QVERIFY(modifiers->viewport()->rect().contains(modifiers->visualItemRect(modifiers->topLevelItem(0))));
        QVERIFY(modifiers->viewport()->rect().contains(modifiers->visualItemRect(modifiers->topLevelItem(3))));
        remove->click();remove->click();modifiers->setCurrentItem(modifiers->topLevelItem(1));
        remove->click();QCOMPARE(modifiers->topLevelItemCount(),1);QVERIFY(button->isVisible());
        window.setWindowModified(false);
    }
};
int main(int argc,char **argv) {
    QSurfaceFormat format;format.setVersion(3,3);format.setProfile(QSurfaceFormat::CoreProfile);format.setDepthBufferSize(24);QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc,argv);EditorTheme::install();QCoreApplication::setOrganizationName("Editor Tests");QCoreApplication::setApplicationName("MainWindow Tests");
    MainWindowTests tests;return QTest::qExec(&tests,argc,argv);
}
#include "mainwindow_tests.moc"

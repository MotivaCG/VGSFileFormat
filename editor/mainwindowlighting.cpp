// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#include "mainwindow.h"
#include "viewport.h"
#include "lightingnormals.h"
#include "lightpresets.h"
#include "spinscrubber.h"
#include "editortransport.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <QThread>
#include <QQuaternion>
#include <QVBoxLayout>
#include <atomic>
#include <cmath>

void MainWindow::buildLightingUi(QVBoxLayout *side) {
    lightingProperties_=new QGroupBox(tr("Lighting"));lightingProperties_->setObjectName("lightingModifierProperties");
    auto *form=new QFormLayout(lightingProperties_);
    lightingTimer_=new QTimer(this);lightingTimer_->setInterval(16);lightingTimer_->setTimerType(Qt::PreciseTimer);
    connect(lightingTimer_,&QTimer::timeout,this,&MainWindow::syncLighting);
    lightingPreset_=new QComboBox;lightingPreset_->setObjectName("lightingPreset");lightingPreset_->addItems(inspectionPresetNames());form->addRow(tr("Preset"),lightingPreset_);
    selfIllumination_=new QDoubleSpinBox;selfIllumination_->setObjectName("selfIllumination");selfIllumination_->setRange(0,100);selfIllumination_->setDecimals(1);selfIllumination_->setSuffix(tr(" %"));
    selfIllumination_->setToolTip(tr("0%: fully lit by the preset. 100%: original captured colour. Original adds no lights at any percentage."));form->addRow(tr("Self-illumination"),selfIllumination_);
    selfShadows_=new QComboBox;selfShadows_->setObjectName("selfShadows");selfShadows_->addItem(tr("Off"),false);selfShadows_->addItem(tr("On"),true);selfShadows_->setToolTip(tr("Let the capture's Gaussians cast shadows on each other. This costs additional playback time. Preview only."));form->addRow(tr("Self shadows"),selfShadows_);
    lightingTurn_=new QDoubleSpinBox;lightingTurn_->setObjectName("lightingTurn");lightingTurn_->setRange(0,3600);lightingTurn_->setDecimals(1);lightingTurn_->setSingleStep(1);lightingTurn_->setSuffix(tr(" s"));lightingTurn_->setSpecialValueText(tr("Still"));
    lightingTurn_->setToolTip(tr("Seconds per full turn, as in PGS Editor. The lights have their own clock and can turn while the capture is paused."));
    lightingDirection_=new QComboBox;lightingDirection_->setObjectName("lightingDirection");lightingDirection_->addItem(tr("Counterclockwise"),false);lightingDirection_->addItem(tr("Clockwise"),true);
    form->addRow(tr("Turn every"),lightingTurn_);form->addRow(tr("Direction"),lightingDirection_);
    auto *clockRow=new QWidget;auto *clockLayout=new QHBoxLayout(clockRow);clockLayout->setContentsMargins(0,0,0,0);
    lightingPlay_=new QPushButton;lightingPlay_->setObjectName("lightingTurnPlay");lightingPlay_->setToolTip(tr("Play or pause the lights independently of capture playback."));lightingPlay_->setAccessibleName(tr("Play lights"));lightingPlay_->setIconSize({22,22});lightingPlay_->setFixedSize(34,30);
    lightingReset_=new QPushButton;lightingReset_->setObjectName("lightingTurnReset");lightingReset_->setIcon(transportIcon(style(),QStyle::SP_MediaStop));lightingReset_->setToolTip(tr("Stop the lights and return to their starting positions."));lightingReset_->setAccessibleName(tr("Stop lights"));lightingReset_->setIconSize({22,22});lightingReset_->setFixedSize(34,30);lightingTimeLabel_=new QLabel;
    clockLayout->addWidget(lightingPlay_);clockLayout->addWidget(lightingReset_);clockLayout->addWidget(lightingTimeLabel_);clockLayout->addStretch();form->addRow(tr("Lights"),clockRow);
    connect(lightingPlay_,&QPushButton::clicked,this,[this] {setLightingTurning(!lightingTimer_->isActive());});
    connect(lightingReset_,&QPushButton::clicked,this,[this] {setLightingTurning(false);lightingAngle_=lightingFromAngle_=lightingTime_=lightingFromTime_=0;syncLighting();});
    recalculateNormals_=new QComboBox;recalculateNormals_->setObjectName("recalculateNormals");recalculateNormals_->addItem(tr("Use stored"),false);recalculateNormals_->addItem(tr("Recalculate"),true);
    recalculateNormals_->setToolTip(tr("Choose which normals to bake. Recalculate uses Fine quality and keeps continuity between chunks. Bake normals or Bake cache prepares missing normals before playback."));form->addRow(tr("Normals"),recalculateNormals_);
    normalRadius_=new QDoubleSpinBox;normalRadius_->setObjectName("normalRadius");normalRadius_->setRange(.1,100);normalRadius_->setDecimals(1);normalRadius_->setSuffix(tr(" cm"));form->addRow(tr("Smoothing radius"),normalRadius_);
    normalPasses_=new QSpinBox;normalPasses_->setObjectName("normalPasses");normalPasses_->setRange(0,100);form->addRow(tr("Smoothing passes"),normalPasses_);
    bakeNormals_=new QPushButton(tr("Bake normals"));bakeNormals_->setObjectName("bakeLightingNormals");
    bakeNormals_->setToolTip(tr("Calculate and save the entire source's normal field for playback and export. Completed chunks survive cancellation and are reused when reopening the project."));form->addRow(bakeNormals_);
    normalBakeStatus_=new QLabel;normalBakeStatus_->setObjectName("normalBakeStatus");normalBakeStatus_->setWordWrap(true);form->addRow(normalBakeStatus_);
    for (auto *spin:{selfIllumination_,lightingTurn_,normalRadius_}) {spin->setButtonSymbols(QAbstractSpinBox::NoButtons);spin->setKeyboardTracking(false);}
    normalPasses_->setButtonSymbols(QAbstractSpinBox::NoButtons);normalPasses_->setKeyboardTracking(false);
    SpinScrubber::attachFormLabel(selfIllumination_,.5);SpinScrubber::attachFormLabel(lightingTurn_,.05);SpinScrubber::attachFormLabel(normalRadius_,.01);SpinScrubber::attachFormLabel(normalPasses_,.1);
    auto *note=new QLabel(tr("Lights are a preview. Normals are shared with VGS and PLY exports when Write normals is enabled. Changing the preset or percentage keeps the bake. The last enabled Lighting modifier supplies the rig."));note->setWordWrap(true);form->addRow(note);side->addWidget(lightingProperties_);
    auto changed=[this] {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Lighting) return;
        updateLightingClock();lightingFromAngle_=lightingAngle_;lightingFromTime_=lightingTime_;if (lightingTimer_->isActive()) lightingClock_.restart();
        m->lightingPreset=lightingPreset_->currentIndex();m->selfIllumination=selfIllumination_->value()/100;
        m->lightTurnSeconds=lightingTurn_->value();m->lightClockwise=lightingDirection_->currentData().toBool();
        m->recalculateNormals=recalculateNormals_->currentData().toBool();m->normalRadius=normalRadius_->value()/100;m->normalPasses=normalPasses_->value();syncUi();dirty();
    };
    connect(lightingPreset_,&QComboBox::activated,this,[changed](int) {changed();});
    connect(selfIllumination_,&QDoubleSpinBox::valueChanged,this,[changed](double) {changed();});
    connect(lightingTurn_,&QDoubleSpinBox::valueChanged,this,[changed](double) {changed();});
    connect(lightingDirection_,&QComboBox::currentIndexChanged,this,[changed](int) {changed();});
    connect(recalculateNormals_,&QComboBox::currentIndexChanged,this,[changed](int) {changed();});
    connect(selfShadows_,&QComboBox::currentIndexChanged,this,[this](int) {auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Lighting) return;m->selfShadows=selfShadows_->currentData().toBool();syncLighting();dirty();});
    connect(normalRadius_,&QDoubleSpinBox::valueChanged,this,[this,changed](double) {if (!syncing_) recalculateNormals_->setCurrentIndex(1);changed();});
    connect(normalPasses_,&QSpinBox::valueChanged,this,[this,changed](int) {if (!syncing_) recalculateNormals_->setCurrentIndex(1);changed();});
    connect(bakeNormals_,&QPushButton::clicked,this,&MainWindow::bakeLightingNormals);
}
void MainWindow::syncLighting() {
    if (!lightingProperties_) return;
    const QScopedValueRollback<bool> guard(syncing_,true);
    const auto *l=project_.lighting();
    if (lightingRigId_!=(l ? l->id : QString()) || loading_) {
        lightingTimer_->stop();lightingRigId_=l ? l->id : QString();lightingAngle_=lightingFromAngle_=lightingTime_=lightingFromTime_=0;
    } else updateLightingClock();
    if (!l || l->lightingPreset==0 || l->lightTurnSeconds<=0 || normalsBaking_) lightingTimer_->stop();
    const auto *selected=std::as_const(project_).modifier();const bool shown=selected && selected->type==ModifierType::Lighting;
    lightingProperties_->setVisible(shown);
    if (shown) {
        lightingProperties_->setTitle(tr("Lighting: %1").arg(selected->name));lightingPreset_->setCurrentIndex(selected->lightingPreset);if (!selfIllumination_->hasFocus()) selfIllumination_->setValue(selected->selfIllumination*100);
        selfIllumination_->setEnabled(selected->lightingPreset!=0);recalculateNormals_->setCurrentIndex(selected->recalculateNormals ? 1 : 0);
        selfShadows_->setCurrentIndex(selected->selfShadows ? 1 : 0);selfShadows_->setEnabled(selected->lightingPreset!=0);
        if (!lightingTurn_->hasFocus()) lightingTurn_->setValue(selected->lightTurnSeconds);lightingDirection_->setCurrentIndex(selected->lightClockwise ? 1 : 0);
        const bool rig=selected==l && loaded_ && !loading_ && !normalsBaking_;
        lightingPlay_->setEnabled(rig && selected->lightingPreset!=0 && selected->lightTurnSeconds>0);lightingReset_->setEnabled(rig);
        lightingPlay_->setIcon(transportIcon(style(),lightingTimer_->isActive() ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));lightingPlay_->setAccessibleName(lightingTimer_->isActive() ? tr("Pause lights") : tr("Play lights"));lightingTimeLabel_->setText(tr("%1 s").arg(lightingTime_,0,'f',1));
        if (!normalRadius_->hasFocus()) normalRadius_->setValue(selected->normalRadius*100);if (!normalPasses_->hasFocus()) normalPasses_->setValue(selected->normalPasses);
        const auto signature=project_.asset.toUtf8()+":"+QByteArray::number(selected->normalRadius,'g',17)+":"+QByteArray::number(selected->normalPasses)+":"+QByteArray::number(selected->recalculateNormals);
        if (signature!=lightingBakeStateSignature_) {lightingBakeStateSignature_=signature;lightingBakedChunks_=l ? LightingNormals::bakedChunks(project_) : 0;}
        const int chunks=info_.chunkBoundaries.size()+1;
        normalBakeStatus_->setText(normalsBaking_ ? tr("Baking normals...") : lightingBakedChunks_>=chunks ? tr("Baked normals ready") :
            lightingBakedChunks_>0 ? tr("Normal bake incomplete (%1/%2). Other chunks use stored normals or captured colour.").arg(lightingBakedChunks_).arg(chunks) :
            !selected->recalculateNormals && info_.normals.startsWith("Yes") ? tr("Using stored normals") : tr("Use Bake normals or Bake cache to prepare this lighting."));
        bakeNormals_->setEnabled(loaded_ && !loading_ && !normalsBaking_ && selected==project_.lighting());
    }
    QVector<Viewport::ViewLight> lights;
    if (l && l->lightingPreset!=0) {
        viewport_->enableLighting();viewport_->setLightIcons(true);
        const auto model=project_.transform.matrix();const auto centre=model.map((info_.minimum+info_.maximum)*.5f);
        const float size=(model.mapVector(info_.maximum-info_.minimum)).length();
        const auto turn=QQuaternion::fromAxisAndAngle({0,1,0},float(std::remainder(lightingAngle_,360.)));
        for (const auto &preset:inspectionPreset(l->lightingPreset,centre,size)) {
            Viewport::ViewLight light;light.directional=preset.directional;light.position=centre+turn.rotatedVector(preset.position-centre);light.direction=turn.rotatedVector(preset.direction);
            light.colour={float(preset.colour.redF()),float(preset.colour.greenF()),float(preset.colour.blueF())};light.intensity=preset.intensity;light.range=preset.range;lights.append(light);
        }
    }
    viewport_->setLights(lights,l ? float(l->selfIllumination) : 1.f);
    viewport_->setSelfShadows(l && l->selfShadows);
}
void MainWindow::updateLightingClock() {
    if (!lightingTimer_ || !lightingTimer_->isActive()) return;
    const auto *l=project_.lighting();if (!l || l->id!=lightingRigId_) return;
    const double seconds=lightingClock_.nsecsElapsed()/1e9;
    lightingTime_=lightingFromTime_+seconds;
    lightingAngle_=lightingFromAngle_+(l->lightTurnSeconds>0 ? seconds*360/l->lightTurnSeconds*(l->lightClockwise ? -1 : 1) : 0);
}
void MainWindow::setLightingTurning(bool play) {
    if (play==lightingTimer_->isActive()) return;
    updateLightingClock();
    const auto *l=project_.lighting();
    if (play) {
        if (!l || l->lightingPreset==0 || l->lightTurnSeconds<=0 || !loaded_ || loading_ || normalsBaking_) return;
        lightingFromAngle_=lightingAngle_;lightingFromTime_=lightingTime_;lightingClock_.start();lightingTimer_->start();
    } else lightingTimer_->stop();
    syncLighting();
}
void MainWindow::bakeLightingNormals() {
    if (normalsBaking_ || cachePreparing_ || !loaded_ || loading_ || !project_.lighting()) return;
    play(false);normalsBaking_=true;syncLighting();
    const Project snapshot=project_;auto cancelled=std::make_shared<std::atomic_bool>(false);
    auto *dialog=new QProgressDialog(tr("Preparing normal bake"),tr("Cancel"),0,100,this);dialog->setObjectName("normalBakeProgress");dialog->setWindowTitle(tr("Bake normals"));dialog->setWindowModality(Qt::WindowModal);dialog->setMinimumDuration(0);dialog->setAutoClose(false);dialog->setAutoReset(false);dialog->show();
    connect(dialog,&QProgressDialog::canceled,this,[cancelled] {cancelled->store(true);});
    connect(this,&QObject::destroyed,[cancelled] {cancelled->store(true);});
    const QPointer<MainWindow> window(this);const QPointer<QProgressDialog> progress(dialog);
    auto *job=QThread::create([window,progress,cancelled,snapshot] {
        QString error;
        int previousPercent=-1;
        QString previousMessage;
        try {LightingNormals bake(snapshot);bake.bake([&](int percent,const QString &message) {
            if (cancelled->load()) return false;
            if (percent==previousPercent && message==previousMessage) return true;
            previousPercent=percent;
            previousMessage=message;
            if (progress) QMetaObject::invokeMethod(progress,[progress,percent,message] {if (progress) {progress->setLabelText(message);progress->setValue(percent);}},Qt::QueuedConnection);
            return true;
        });} catch (const std::exception &e) {error=QString::fromUtf8(e.what());}
        if (window) QMetaObject::invokeMethod(window,[window,progress,cancelled,error] {
            if (!window) return;if (progress) progress->deleteLater();window->normalsBaking_=false;window->lightingBakeStateSignature_.clear();window->syncLighting();window->requestFrame();
            if (!error.isEmpty() && !cancelled->load()) QMessageBox::warning(window,window->tr("Bake normals"),error);
            else window->statusBar()->showMessage(cancelled->load() ? window->tr("Normal bake cancelled; completed chunks are retained.") : window->tr("Normals baked for playback and export."),6000);
        },Qt::QueuedConnection);
    });
    connect(job,&QThread::finished,job,&QObject::deleteLater);job->start();
}

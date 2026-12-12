// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#include "mainwindow.h"
#include "viewport.h"
#include "lightingnormals.h"
#include "lightpresets.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <QThread>
#include <QVBoxLayout>
#include <atomic>

void MainWindow::buildLightingUi(QVBoxLayout *side) {
    lightingProperties_=new QGroupBox(tr("Lighting"));lightingProperties_->setObjectName("lightingModifierProperties");
    auto *form=new QFormLayout(lightingProperties_);
    lightingPreset_=new QComboBox;lightingPreset_->setObjectName("lightingPreset");lightingPreset_->addItems(inspectionPresetNames());form->addRow(tr("Preset"),lightingPreset_);
    selfIllumination_=new QDoubleSpinBox;selfIllumination_->setObjectName("selfIllumination");selfIllumination_->setRange(0,100);selfIllumination_->setDecimals(1);selfIllumination_->setSuffix(tr(" %"));
    selfIllumination_->setToolTip(tr("0%: fully lit by the preset. 100%: original captured colour. Original adds no lights at any percentage."));form->addRow(tr("Self-illumination"),selfIllumination_);
    selfShadows_=new QCheckBox(tr("Self shadows"));selfShadows_->setObjectName("selfShadows");selfShadows_->setToolTip(tr("Let the capture's Gaussians cast shadows on each other. This costs additional playback time. Preview only."));form->addRow(selfShadows_);
    recalculateNormals_=new QCheckBox(tr("Recalculate normals"));recalculateNormals_->setObjectName("recalculateNormals");
    recalculateNormals_->setToolTip(tr("Use the capture's normals when off. Missing normals are calculated automatically. Recalculation uses Fine quality and keeps continuity between chunks."));form->addRow(recalculateNormals_);
    normalRadius_=new QDoubleSpinBox;normalRadius_->setObjectName("normalRadius");normalRadius_->setRange(.1,100);normalRadius_->setDecimals(1);normalRadius_->setSuffix(tr(" cm"));form->addRow(tr("Smoothing radius"),normalRadius_);
    normalPasses_=new QSpinBox;normalPasses_->setObjectName("normalPasses");normalPasses_->setRange(0,100);form->addRow(tr("Smoothing passes"),normalPasses_);
    bakeNormals_=new QPushButton(tr("Bake normals"));bakeNormals_->setObjectName("bakeLightingNormals");
    bakeNormals_->setToolTip(tr("Calculate and save the entire source's normal field for playback and export. Completed chunks survive cancellation and are reused when reopening the project."));form->addRow(bakeNormals_);
    auto *note=new QLabel(tr("Lights are a preview. Normals are shared with VGS and PLY exports when Write normals is enabled. Changing the preset or percentage keeps the bake. The last enabled Lighting modifier supplies the rig."));note->setWordWrap(true);form->addRow(note);side->addWidget(lightingProperties_);
    auto changed=[this] {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Lighting) return;
        m->lightingPreset=lightingPreset_->currentIndex();m->selfIllumination=selfIllumination_->value()/100;
        m->recalculateNormals=recalculateNormals_->isChecked();m->normalRadius=normalRadius_->value()/100;m->normalPasses=normalPasses_->value();syncUi();dirty();
    };
    connect(lightingPreset_,&QComboBox::activated,this,[changed](int) {changed();});
    connect(selfIllumination_,&QDoubleSpinBox::valueChanged,this,[changed](double) {changed();});
    connect(recalculateNormals_,&QCheckBox::toggled,this,[changed](bool) {changed();});
    connect(selfShadows_,&QCheckBox::toggled,this,[this](bool on) {auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Lighting) return;m->selfShadows=on;syncLighting();dirty();});
    connect(normalRadius_,&QDoubleSpinBox::valueChanged,this,[this,changed](double) {if (!syncing_) recalculateNormals_->setChecked(true);changed();});
    connect(normalPasses_,&QSpinBox::valueChanged,this,[this,changed](int) {if (!syncing_) recalculateNormals_->setChecked(true);changed();});
    connect(bakeNormals_,&QPushButton::clicked,this,&MainWindow::bakeLightingNormals);
}
void MainWindow::syncLighting() {
    if (!lightingProperties_) return;
    const QScopedValueRollback<bool> guard(syncing_,true);
    const auto *selected=std::as_const(project_).modifier();const bool shown=selected && selected->type==ModifierType::Lighting;
    lightingProperties_->setVisible(shown);
    if (shown) {
        lightingProperties_->setTitle(tr("Lighting: %1").arg(selected->name));lightingPreset_->setCurrentIndex(selected->lightingPreset);selfIllumination_->setValue(selected->selfIllumination*100);
        selfIllumination_->setEnabled(selected->lightingPreset!=0);recalculateNormals_->setChecked(selected->recalculateNormals);
        selfShadows_->setChecked(selected->selfShadows);selfShadows_->setEnabled(selected->lightingPreset!=0);
        normalRadius_->setValue(selected->normalRadius*100);normalPasses_->setValue(selected->normalPasses);
        bakeNormals_->setEnabled(loaded_ && !loading_ && !normalsBaking_ && selected==project_.lighting());
    }
    QVector<Viewport::ViewLight> lights;const auto *l=project_.lighting();
    if (l && l->lightingPreset!=0) {
        viewport_->enableLighting();viewport_->setLightIcons(false);
        const auto model=project_.transform.matrix();const auto centre=model.map((info_.minimum+info_.maximum)*.5f);
        const float size=(model.mapVector(info_.maximum-info_.minimum)).length();
        for (const auto &preset:inspectionPreset(l->lightingPreset,centre,size)) {
            Viewport::ViewLight light;light.directional=preset.directional;light.position=preset.position;light.direction=preset.direction;
            light.colour={float(preset.colour.redF()),float(preset.colour.greenF()),float(preset.colour.blueF())};light.intensity=preset.intensity;light.range=preset.range;lights.append(light);
        }
    }
    viewport_->setLights(lights,l ? float(l->selfIllumination) : 1.f);
    viewport_->setSelfShadows(l && l->selfShadows);
}
void MainWindow::bakeLightingNormals() {
    if (normalsBaking_ || !loaded_ || loading_ || !project_.lighting()) return;
    play(false);normalsBaking_=true;syncLighting();
    const Project snapshot=project_;auto cancelled=std::make_shared<std::atomic_bool>(false);
    auto *dialog=new QProgressDialog(tr("Preparing normal bake"),tr("Cancel"),0,100,this);dialog->setObjectName("normalBakeProgress");dialog->setWindowTitle(tr("Bake normals"));dialog->setWindowModality(Qt::WindowModal);dialog->setMinimumDuration(0);dialog->setAutoClose(false);dialog->show();
    connect(dialog,&QProgressDialog::canceled,this,[cancelled] {cancelled->store(true);});
    connect(this,&QObject::destroyed,[cancelled] {cancelled->store(true);});
    const QPointer<MainWindow> window(this);const QPointer<QProgressDialog> progress(dialog);
    auto *job=QThread::create([window,progress,cancelled,snapshot] {
        QString error;
        try {LightingNormals bake(snapshot);bake.bake([&](int percent,const QString &message) {
            if (cancelled->load()) return false;
            if (progress) QMetaObject::invokeMethod(progress,[progress,percent,message] {if (progress) {progress->setLabelText(message);progress->setValue(percent);}},Qt::QueuedConnection);
            return true;
        });} catch (const std::exception &e) {error=QString::fromUtf8(e.what());}
        if (window) QMetaObject::invokeMethod(window,[window,progress,cancelled,error] {
            if (!window) return;if (progress) progress->deleteLater();window->normalsBaking_=false;window->syncLighting();window->requestFrame();
            if (!error.isEmpty() && !cancelled->load()) QMessageBox::warning(window,window->tr("Bake normals"),error);
            else window->statusBar()->showMessage(cancelled->load() ? window->tr("Normal bake cancelled; completed chunks are retained.") : window->tr("Normals baked for playback and export."),6000);
        },Qt::QueuedConnection);
    });
    connect(job,&QThread::finished,job,&QObject::deleteLater);job->start();
}

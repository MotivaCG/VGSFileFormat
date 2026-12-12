// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#pragma once
#include <QColor>
#include <QStringList>
#include <QVector>
#include <QVector3D>

// Shared by the two editors. These are inspection rigs, never baked into RGB.
struct PresetLight {
    QString name;
    bool directional=false;
    QVector3D position,direction{0,-1,0};
    QColor colour=Qt::white;
    float intensity=1,range=0;
};
QStringList inspectionPresetNames();
QVector<PresetLight> inspectionPreset(int preset,const QVector3D &centre,float size);

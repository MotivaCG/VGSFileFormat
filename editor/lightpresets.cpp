// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#include "lightpresets.h"
#include <QtMath>
#include <algorithm>
#include <cmath>

QStringList inspectionPresetNames() {
    return {QStringLiteral("Original"),QStringLiteral("Drive 1: sodium and teal"),QStringLiteral("Drive 2: magenta and blue"),QStringLiteral("Horror: green from below"),QStringLiteral("Daylight sun")};
}
QVector<PresetLight> inspectionPreset(int preset,const QVector3D &centre,float size) {
    const float d=std::max(size,.5f)*.6f;
    auto light=[&](const QString &name,QColor colour,float azimuth,float elevation,float intensity,float distance,bool sun=false) {
        const float a=qDegreesToRadians(azimuth),e=qDegreesToRadians(elevation);
        const QVector3D from(std::cos(e)*std::sin(a),std::sin(e),std::cos(e)*std::cos(a));
        PresetLight l;l.name=name;l.colour=colour;l.directional=sun;l.direction=-from;
        l.position=centre+from*d*distance;l.intensity=sun ? intensity : intensity*(l.position-centre).lengthSquared();l.range=sun ? 0 : 4*d;
        return l;
    };
    switch (preset) {
    case 1:return {light("Sodium key",QColor(255,150,60),-60,20,2,1.1f),light("Teal fill",QColor(30,150,200),55,10,2.2f,1.2f),light("Teal rim",QColor(50,175,215),155,30,4,1)};
    case 2:return {light("Magenta rim",QColor(255,30,200),-105,15,6,1),light("Blue rim",QColor(30,90,255),105,15,8,1),light("Violet fill",QColor(120,70,255),0,10,.35f,1.4f)};
    case 3:return {light("Green from below",QColor(80,255,100),0,-55,3.5f,.8f),light("Blue back",QColor(50,80,255),180,30,2,1)};
    case 4:return {light("Sun",QColor(255,244,229),-35,55,2.5f,1.3f,true),light("Sky",QColor(150,190,255),145,35,.6f,1.3f,true)};
    default:return {};
    }
}

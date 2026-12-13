// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "project.h"
#include <utility>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QUuid>
#include <QSet>
#include <algorithm>
#include <iterator>
#include <cmath>
#include <stdexcept>
#include <QQuaternion>

// Position, scale and shear linearly; rotation along the shortest quaternion path.
static Transform interpolate(const Transform &a,const Transform &b,float alpha) {
    Transform result;result.position=a.position*(1-alpha)+b.position*alpha;result.scale=a.scale*(1-alpha)+b.scale*alpha;result.shear=a.shear*(1-alpha)+b.shear*alpha;
    const auto rotation=QQuaternion::slerp(QQuaternion::fromRotationMatrix(a.rotationMatrix().normalMatrix()),QQuaternion::fromRotationMatrix(b.rotationMatrix().normalMatrix()),alpha);
    QMatrix4x4 matrix;matrix.rotate(rotation);result.rotation=Transform::fromMatrix(matrix).rotation;return result;
}
Transform TransformAnimation::evaluate(double frame) const {
    if (keys.isEmpty()) return {};
    if (frame<=keys.front().frame) return keys.front().offset;
    if (frame>=keys.back().frame) return keys.back().offset;
    const auto after=std::upper_bound(keys.begin(),keys.end(),frame,[](double time,const TransformKeyframe &key) {return time<key.frame;});
    const float alpha=float((frame-(after-1)->frame)/(after->frame-(after-1)->frame));
    return interpolate((after-1)->offset,after->offset,alpha);
}
CropVolume CropAnimation::evaluate(const CropVolume &base,double frame) const {
    if (keys.isEmpty()) return base;
    auto pose=[&](const CropKeyframe &key) {CropVolume c=base;c.transform=key.transform;c.radius=key.radius;c.radiusZ=key.radiusZ;c.height=key.height;c.width=key.width;c.depth=key.depth;return c;};
    if (frame<=keys.front().frame) return pose(keys.front());
    if (frame>=keys.back().frame) return pose(keys.back());
    const auto after=std::upper_bound(keys.begin(),keys.end(),frame,[](double time,const CropKeyframe &key) {return time<key.frame;});
    const auto &a=*(after-1),&b=*after;const float alpha=float((frame-a.frame)/(b.frame-a.frame));
    auto mix=[&](float x,float y) {return x*(1-alpha)+y*alpha;};
    CropVolume c=base;c.transform=interpolate(a.transform,b.transform,alpha);
    c.radius=mix(a.radius,b.radius);c.radiusZ=mix(a.radiusZ,b.radiusZ);c.height=mix(a.height,b.height);c.width=mix(a.width,b.width);c.depth=mix(a.depth,b.depth);
    return c;
}
void CropAnimation::setKey(int frame,const CropVolume &crop) {
    const CropKeyframe value{frame,crop.transform,crop.radius,crop.radiusZ,crop.height,crop.width,crop.depth};
    auto key=std::lower_bound(keys.begin(),keys.end(),frame,[](const CropKeyframe &key,int f) {return key.frame<f;});
    if (key!=keys.end() && key->frame==frame) *key=value;
    else keys.insert(key,value);
}
void CropAnimation::removeKey(int frame) {keys.erase(std::remove_if(keys.begin(),keys.end(),[&](const auto &key) {return key.frame==frame;}),keys.end());}
QJsonArray CropAnimation::json() const {
    auto vector=[](QVector3D v) {return QJsonArray{v.x(),v.y(),v.z()};};QJsonArray result;
    for (const auto &key:keys) result.append(QJsonObject{{"frame",key.frame},{"position",vector(key.transform.position)},{"rotation",vector(key.transform.rotation)},
        {"scale",vector(key.transform.scale)},{"shear",vector(key.transform.shear)},{"radius",key.radius},{"radiusZ",key.radiusZ},{"height",key.height},{"width",key.width},{"depth",key.depth}});
    return result;
}
CropVolume Modifier::staticCrop() const {
    if (!cropAnimation.animated) return crop;
    CropVolume c=crop;const auto &s=cropAnimation.still;c.transform=s.transform;
    c.radius=s.radius;c.radiusZ=s.radiusZ;c.height=s.height;c.width=s.width;c.depth=s.depth;return c;
}
bool Modifier::covers(double frame) const {
    return !timed(type) || ((start<0 || frame>=start-1e-6) && (end<0 || frame<=end+1e-6));
}
double Modifier::weightAt(double frame) const {
    if (!covers(frame)) return 0;
    if (!fades(type)) return 1;
    // Ramps over whole frames: the first frame of a fade-in already shows a little of it.
    double weight=1;
    if (fadeIn>0) weight=std::min(weight,(frame-std::max(0,start)+1)/double(fadeIn+1));
    if (fadeOut>0 && end>=0) weight=std::min(weight,(end-frame+1)/double(fadeOut+1));
    return std::clamp(weight,0.,1.);
}
QVector<Modifier> Project::modifiersAtFrame(double frame) const {
    auto result=modifiers;
    // A mutable range-for detaches the whole stack, including every Erase pick,
    // even when no crop is animated.
    for (qsizetype i=0;i<modifiers.size();++i) {
        const auto &source=modifiers[i];
        if (source.type==ModifierType::Crop && source.cropAnimation.active()) {auto &m=result[i];m.crop=m.cropAnimation.evaluate(m.crop,frame);}
        if (!source.ranged() && !(Modifier::fades(source.type) && source.fadeIn>0)) continue;
        const double weight=source.weightAt(frame);
        // Out of its range it is not there; disabled, so the stack keeps its order.
        if (weight<=0) {auto &m=result[i];m.enabled=false;if (m.type==ModifierType::Crop) m.crop.enabled=false;continue;}
        if (weight<1 && source.type==ModifierType::Colour) {
            // Fading: each adjustment part of the way from none to its own.
            auto &m=result[i];m.colourExposure*=weight;m.colourTemperature*=weight;m.colourTint*=weight;
            m.colourSaturation=1+(m.colourSaturation-1)*weight;m.colourOpacity=1+(m.colourOpacity-1)*weight;
        }
    }
    return result;
}
void Project::groupTracks() {
    QVector<Modifier> grouped;grouped.reserve(modifiers.size());QSet<QString> done;
    for (qsizetype i=0;i<modifiers.size();++i) {
        const QString track=modifiers[i].trackId();if (done.contains(track)) continue;done.insert(track);
        const qsizetype first=grouped.size();
        for (qsizetype j=i;j<modifiers.size();++j) if (modifiers[j].trackId()==track) grouped.append(modifiers[j]);
        std::stable_sort(grouped.begin()+first,grouped.end(),[](const Modifier &a,const Modifier &b) {return std::max(0,a.start)<std::max(0,b.start);});
    }
    modifiers=std::move(grouped);
}
bool Project::hasTimedRemoval() const {
    for (const auto &m:modifiers) if (m.active() && (removesSplats(m.type) || m.type==ModifierType::Crop) && (m.ranged() || (m.type==ModifierType::Crop && m.cropAnimation.active()))) return true;
    return false;
}
bool Project::hasRangedModifiers() const {
    for (const auto &m:modifiers) if (m.active() && (m.ranged() || (Modifier::fades(m.type) && m.fadeIn>0))) return true;
    return false;
}
bool Project::hasAnimatedCrop() const {for (const auto &m:modifiers) if (m.active() && m.type==ModifierType::Crop && m.cropAnimation.active()) return true;return false;}
void Project::showCropsAtFrame(double frame) {
    const auto &stack=std::as_const(modifiers);
    for (qsizetype i=0;i<stack.size();++i) if (stack[i].type==ModifierType::Crop && stack[i].cropAnimation.active()) {
        auto &m=modifiers[i];m.crop=m.cropAnimation.evaluate(m.crop,frame);
    }
}
void TransformAnimation::setKey(int frame,const Transform &offset) {
    auto key=std::lower_bound(keys.begin(),keys.end(),frame,[](const TransformKeyframe &key,int f) {return key.frame<f;});
    if (key!=keys.end() && key->frame==frame) key->offset=offset;
    else keys.insert(key,{frame,offset});
}
void TransformAnimation::removeKey(int frame) {keys.erase(std::remove_if(keys.begin(),keys.end(),[&](const auto &key) {return key.frame==frame;}),keys.end());}
QJsonArray TransformAnimation::json() const {
    auto vector=[](QVector3D v) {return QJsonArray{v.x(),v.y(),v.z()};};QJsonArray result;
    for (const auto &key:keys) result.append(QJsonObject{{"frame",key.frame},{"position",vector(key.offset.position)},{"rotation",vector(key.offset.rotation)},{"scale",vector(key.offset.scale)},{"shear",vector(key.offset.shear)}});
    return result;
}
QMatrix4x4 Project::animationMatrix(double frame) const {
    QMatrix4x4 result;for (const auto &modifier:modifiers) if (modifier.active() && modifier.type==ModifierType::AnimateTransform && modifier.covers(frame)) result*=modifier.animation.evaluate(frame).matrix();return result;
}
Transform Project::transformAtFrame(double frame) const {return hasAnimation() ? Transform::fromMatrix(transform.matrix()*animationMatrix(frame)) : transform;}
double Modifier::bakeSize() const {
    const double pixel=bakeDistance*2*std::tan(22.5*3.14159265358979323846/180)/std::max(1,bakeScreenHeight);
    return std::sqrt(0.3)*pixel;
}
double Project::antialiasingBake() const {
    double size=0;for (const auto &m:modifiers) if (m.active() && m.type==ModifierType::BakeAntialiasing) size=std::max(size,m.bakeSize());return size;
}
const Modifier *Project::lighting() const {
    for (auto i=modifiers.crbegin();i!=modifiers.crend();++i) if (i->active() && i->type==ModifierType::Lighting) return &*i;
    return nullptr;
}
bool CompiledModifiers::erases(int chunk,uint32_t record) const {
    const auto it=erased.find(chunk);return it!=erased.end() && std::binary_search(it->second.begin(),it->second.end(),record);
}
std::vector<uint8_t> CompiledModifiers::eraseKeep(int chunk,size_t records) const {
    std::vector<uint8_t> keep(records,1);const auto it=erased.find(chunk);
    if (it!=erased.end()) for (uint32_t r:it->second) if (r<records) keep[r]=0;
    return keep;
}
// Sorted record indices as runs (start, length) of u32, little-endian, in base64: a stroke
// over a body part picks long runs, so the project stays small.
static QString packRecords(const std::vector<uint32_t> &records) {
    QByteArray bytes;auto put=[&](uint32_t v) {for (int i=0;i<4;++i) bytes.append(char((v>>(8*i))&255));};
    for (size_t i=0;i<records.size();) {size_t j=i+1;while (j<records.size() && records[j]==records[j-1]+1) ++j;put(records[i]);put(uint32_t(j-i));i=j;}
    return QString::fromLatin1(bytes.toBase64());
}
bool unpackRecords(const QString &text,std::vector<uint32_t> *records) {
    const QByteArray bytes=QByteArray::fromBase64(text.toLatin1());if (bytes.size()%8) return false;
    auto get=[&](qsizetype at) {uint32_t v=0;for (int i=0;i<4;++i) v|=uint32_t(uint8_t(bytes[at+i]))<<(8*i);return v;};
    records->clear();
    for (qsizetype at=0;at<bytes.size();at+=8) {const uint32_t start=get(at),length=get(at+4);
        if (!length || length>10000000 || (!records->empty() && start<=records->back())) return false;
        for (uint32_t k=0;k<length;++k) records->push_back(start+k);}
    return true;
}
std::array<float,9> Modifier::colourMatrix() const {
    // White balance as per-channel gains, saturation about Rec.709 luminance, exposure last.
    const double gain=std::exp2(colourExposure),warm=std::exp2(0.25*colourTemperature),green=std::exp2(0.25*colourTint);
    const double balance[3]={warm,green,1/warm},luma[3]={0.2126,0.7152,0.0722},s=colourSaturation;
    std::array<float,9> m{};
    for (int r=0;r<3;++r) for (int c=0;c<3;++c) m[r*3+c]=float(gain*((r==c ? s : 0)+(1-s)*luma[c])*balance[c]);
    return m;
}
bool removesSplats(ModifierType type) {
    return type==ModifierType::Crop || type==ModifierType::RemoveGreen || type==ModifierType::PurgeIsolated || type==ModifierType::Erase || type==ModifierType::PruneLowContribution;
}
const Modifier *Project::loopMorph() const {for (const auto &m:modifiers) if (m.active() && m.type==ModifierType::LoopMorph) return &m;return nullptr;}
bool Project::morphOverlaps() const {const auto *m=loopMorph();return m && m->morphSeconds<0;}
int Project::morphFrames(double fps) const {
    const auto *m=loopMorph();if (!m || !(fps>0)) return 0;
    const int frames=std::max(1,int(std::lround(std::abs(m->morphSeconds)*fps)));
    if (m->morphSeconds>=0) return frames;
    const int first=int(std::lround(in*fps)),last=int(std::lround(out*fps));
    return std::clamp(frames,0,std::max(0,last-first-1));
}
int Project::morphTail(double fps) const {return morphOverlaps() ? 0 : morphFrames(fps);}
double Project::playbackEnd(double fps) const {
    if (!(fps>0)) return out;
    const int frames=morphFrames(fps);
    return morphOverlaps() ? (frames ? out-1/fps : out) : out+frames/fps;
}
double Project::timelineEnd(double fps) const {return std::max(out,playbackEnd(fps));}
double Project::morphStart(double fps) const {return fps>0 ? (morphOverlaps() ? out-morphFrames(fps)/fps : out+1/fps) : out;}
bool Project::inMorph(double seconds,double fps,double *fraction,int *source) const {
    const int frames=morphFrames(fps);if (!frames) return false;
    const int frame=int(std::lround(seconds*fps)),last=int(std::lround(out*fps)),overlaps=morphOverlaps();
    const int k=overlaps ? frame-(last-frames-1) : frame-last;if (k<1 || k>frames) return false;
    if (fraction) *fraction=double(k)/double(frames+1);
    if (source) *source=overlaps ? frame : last;
    return true;
}
bool Project::morphLeadsIn(double fps) const {
    const auto *m=loopMorph();const int frames=morphFrames(fps);
    return m && m->morphSeconds<0 && m->morphLeadIn && frames>0 && int(std::lround(in*fps))-frames>=0;
}
// The Loop morph splits only what removes splats; the stack is otherwise the same both ways.
static QVector<Modifier> splitAtMorph(const QVector<Modifier> &stack,bool above) {
    int at=-1;for (int i=0;i<stack.size();++i) if (stack[i].active() && stack[i].type==ModifierType::LoopMorph) {at=i;break;}
    QVector<Modifier> result;
    for (int i=0;i<stack.size();++i) {
        if (stack[i].type==ModifierType::LoopMorph) continue;
        if (at>=0 && removesSplats(stack[i].type) && (above ? i>at : i<at)) continue;
        result.append(stack[i]);
    }
    return result;
}
QVector<Modifier> Project::modifiersAboveMorph(double frame) const {return splitAtMorph(modifiersAtFrame(frame),true);}
QVector<Modifier> Project::modifiersBelowMorph(double frame) const {return splitAtMorph(modifiersAtFrame(frame),false);}
void Project::updatePreviewCacheKeys() {
    const auto digest=[](const QJsonObject &value) {return QCryptographicHash::hash(QJsonDocument(value).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256);};
    const auto v=[](const QVector3D &x) {return QJsonArray{x.x(),x.y(),x.z()};};
    const QJsonObject model{{"position",v(transform.position)},{"rotation",v(transform.rotation)},{"scale",v(transform.scale)},{"shear",v(transform.shear)}};
    QJsonArray all,above,below;QVector<Modifier> allColour,aboveColour,belowColour;QJsonObject morph;bool before=true;
    const auto serialized=modifierJson();
    for (int i=0;i<modifiers.size();++i) {
        const auto &m=modifiers[i];if (!m.active()) continue;
        auto item=serialized[i].toObject();item.remove("id");item.remove("name");
        if (m.type==ModifierType::LoopMorph) {if (morph.isEmpty()) {morph=item;before=false;}continue;}
        if (!removesSplats(m.type) && m.type!=ModifierType::Colour && m.type!=ModifierType::AnimateTransform) continue;
        if (m.type==ModifierType::Colour || m.type==ModifierType::RemoveGreen) {
            allColour.append(m);if (before || !removesSplats(m.type)) aboveColour.append(m);if (!before || !removesSplats(m.type)) belowColour.append(m);
        }
        if (m.type!=ModifierType::Colour) {
            all.append(item);
            if (before || !removesSplats(m.type)) above.append(item);
            if (!before || !removesSplats(m.type)) below.append(item);
        }
    }
    const auto rgb=[](const CompiledModifiers &c) {
        return c.despillPreview ? QJsonObject{{"enabled",true},{"strength",c.despillStrength},{"gain",c.greenGain},{"chroma",c.viewChroma},{"skin",c.recoverSkin},{"fringe",c.removeFringe}} : QJsonObject{{"enabled",false}};
    };
    const auto colourVisibility=[&](const CompiledModifiers &c) {
        if (!c.greensAfterColour()) return QJsonObject{};
        QJsonArray matrix;for (float value:c.colour) matrix.append(value);
        return QJsonObject{{"matrix",matrix},{"rgb",rgb(c)}};
    };
    const CompiledModifiers cAll(allColour),cAbove(aboveColour),cBelow(belowColour);
    const QJsonObject source=plySequence.empty() ? QJsonObject{} : QJsonObject{{"ply",plySequence.json({})},{"fps",captureSettings.plyFps},{"offset",captureSettings.plyRowOffset}};
    previewVisibilityKeys[0]=digest({{"stack",all},{"model",model},{"colour",colourVisibility(cAll)},{"source",source}});
    previewVisibilityKeys[1]=digest({{"stack",above},{"model",model},{"colour",colourVisibility(cAbove)},{"source",source}});
    previewMorphKey=digest({{"source",QString::fromLatin1(previewVisibilityKeys[1].toHex())},{"rgb",rgb(cAbove)},{"morph",morph},{"in",in},{"out",out}});
    previewVisibilityKeys[2]=digest({{"morph",QString::fromLatin1(previewMorphKey.toHex())},{"stack",below},{"model",model},{"colour",colourVisibility(cBelow)}});
    previewColourKey=digest(rgb(cAll));
}
QVector<Project::MorphPair> Project::morphPairs(double fps) const {
    QVector<MorphPair> pairs;const auto *m=loopMorph();if (!m) return pairs;
    const int first=int(std::lround(in*fps)),last=int(std::lround(out*fps));
    for (const auto &marker:m->morphMarkers) if (marker.hasEnd && marker.hasStart && marker.endFrame==last && marker.startFrame==first) pairs.append({marker.number,marker.end,marker.start});
    return pairs;
}
QVector<const Modifier *> Project::audioModifiers() const {
    QVector<const Modifier *> found;for (const auto &m:modifiers) if (m.active() && m.type==ModifierType::Audio) found.append(&m);return found;
}
double Project::walkSpeed() const {double speed=0;for (const auto &m:modifiers) if (m.active() && m.type==ModifierType::Walk) speed+=m.walkSpeed;return speed;}
double Project::walkDistance(double seconds) const {return walkSpeed()*(seconds-in);}
bool Project::hasAnimation() const {for (const auto &m:modifiers) if (m.active() && m.type==ModifierType::AnimateTransform && !m.animation.keys.isEmpty()) return true;return false;}
bool Project::hasAnimatedMotion() const {
    for (const auto &m:modifiers) if (m.active() && m.type==ModifierType::AnimateTransform && m.animation.keys.size()>1) {
        const auto first=m.animation.keys.front().offset.matrix();for (const auto &key:m.animation.keys) {const auto next=key.offset.matrix();for (int i=0;i<16;++i) if (std::abs(first.constData()[i]-next.constData()[i])>1e-6f) return true;}
    }return false;
}
void Project::setAnimatedPose(int frame,const Transform &pose) {
    auto *selected=modifier();if (!selected || selected->type!=ModifierType::AnimateTransform) return;
    QMatrix4x4 prefix=transform.matrix(),suffix;bool after=false;
    for (const auto &m:modifiers) {
        if (m.id==selectedModifier) {after=true;continue;}
        if (m.active() && m.type==ModifierType::AnimateTransform) {if (after) suffix*=m.animation.evaluate(frame).matrix();else prefix*=m.animation.evaluate(frame).matrix();}
    }
    selected->animation.setKey(frame,Transform::fromMatrix(prefix.inverted()*pose.matrix()*suffix.inverted()));
}

QString Project::newId() {return QUuid::createUuid().toString(QUuid::WithoutBraces);}
Project::Project() {
    Modifier m;m.id=newId();m.name="Crop";modifiers.append(m);selectedModifier=m.id;
}
Modifier *Project::modifier() {
    const auto &stack=std::as_const(modifiers);
    for (qsizetype i=0;i<stack.size();++i) if (stack[i].id==selectedModifier) return &modifiers[i];return nullptr;
}
const Modifier *Project::modifier() const {for (const auto &m:modifiers) if (m.id==selectedModifier) return &m;return nullptr;}
CropVolume &Project::crop() {auto *m=modifier();return m && m->type==ModifierType::Crop ? m->crop : inactiveCrop_;}
const CropVolume &Project::crop() const {const auto *m=modifier();return m && m->type==ModifierType::Crop ? m->crop : inactiveCrop_;}
bool GreenFilter::matches(const QVector3D &rgb) const {
    auto channel=[&](float v) {v=std::clamp(v,0.f,1.f);return linearRgb ? (v<=.04045f ? v/12.92f : std::pow((v+.055f)/1.055f,2.4f)) : v;};
    const float r=channel(rgb.x()),g=channel(rgb.y()),b=channel(rgb.z());
    const float maximum=std::max({r,g,b}),minimum=std::min({r,g,b}),chroma=maximum-minimum;
    if (chroma<=0 || maximum<=0 || chroma/maximum<minimumSaturation) return false;
    float hue=maximum==r ? (g-b)/chroma : maximum==g ? 2+(b-r)/chroma : 4+(r-g)/chroma;
    hue*=60;if (hue<0) hue+=360;
    const float distance=std::abs(hue-120);
    return std::min(distance,360-distance)<=hueTolerance;
}
CompiledModifiers::CompiledModifiers(const Project &project):CompiledModifiers(project.modifiers) {}
CompiledModifiers::CompiledModifiers(const QVector<Modifier> &modifiers) {
    bool colourAbove=false; // the stack runs top to bottom
    for (const auto &modifier:modifiers) if (modifier.active()) {
        if (modifier.type==ModifierType::RemoveGreen) {greens.append(modifier.green);greens.back().afterColour=colourAbove;}
        else if (modifier.type==ModifierType::PurgeIsolated) isolations.append(modifier.isolation);
        else if (modifier.type==ModifierType::PruneLowContribution) prunes.append(modifier.prune);
        else if (modifier.type==ModifierType::Erase) {
            showErased|=modifier.showErased;
            for (const auto &[chunk,records]:modifier.erased) {
                auto &merged=erased[chunk];std::vector<uint32_t> both;both.reserve(merged.size()+records.size());
                std::set_union(merged.begin(),merged.end(),records.begin(),records.end(),std::back_inserter(both));merged=std::move(both);
            }
        }
        else if (modifier.type==ModifierType::Colour) {
            colourAbove=true;const auto m=modifier.colourMatrix();std::array<float,9> product{};
            for (int r=0;r<3;++r) for (int c=0;c<3;++c) for (int k=0;k<3;++k) product[r*3+c]+=m[r*3+k]*colour[k*3+c];
            colour=product;colourChanges=true;opacity*=float(modifier.colourOpacity);
            if (modifier.colourDespill!=Modifier::DespillNone) {despill=true;despillPreview=modifier.colourDespill==Modifier::DespillAlways;despillStrength=modifier.colourDespillStrength;greenGain=modifier.colourGreenGain;viewChroma=modifier.colourViewChroma;recoverSkin=modifier.colourRecoverSkin;removeFringe=modifier.colourRemoveFringe;}
        }
        else if (modifier.type==ModifierType::Crop) {
            bool valid=false;auto inverse=modifier.crop.transform.matrix().inverted(&valid);
            if (!valid) throw std::runtime_error("A crop modifier has a singular transform.");
            crops.append({inverse,modifier.crop});
        }
    }
}
// Kept when inside some Keep crop (or when there is none) and inside no Remove crop:
// removing wins where the two overlap.
bool CompiledModifiers::keepsPosition(const QVector3D &world) const {
    bool anyKeep=false,insideKeep=false;
    for (const auto &crop:crops) {
        const auto p=crop.inverse.map(world);const auto &c=crop.volume;
        const bool inside=p.y()>=0 && p.y()<=c.height && (c.shape==CropShape::Box ? std::abs(p.x())<=c.width*.5f && std::abs(p.z())<=c.depth*.5f : c.insideEllipse(p.x(),p.z()));
        if (c.remove) {if (inside) return false;}
        else {anyKeep=true;insideKeep|=inside;}
    }
    return !anyKeep || insideKeep;
}
QVector3D CompiledModifiers::coloured(const QVector3D &rgb) const {
    QVector3D out;for (int r=0;r<3;++r) out[r]=colour[r*3]*rgb.x()+colour[r*3+1]*rgb.y()+colour[r*3+2]*rgb.z();return out;
}
bool CompiledModifiers::removesColour(const QVector3D &source,const QVector3D &processed) const {
    for (const auto &filter:greens) if (filter.matches(filter.afterColour ? coloured(processed) : source)) return true;
    return false;
}
QJsonArray Project::modifierJson() const {
    auto vector=[](const QVector3D &v) {return QJsonArray{v.x(),v.y(),v.z()};};QJsonArray result;
    for (const auto &m:modifiers) {
            const char *type="crop";
            switch (m.type) {
            case ModifierType::Crop: break;
            case ModifierType::RemoveGreen: type="remove-green";break;
            case ModifierType::AnimateTransform: type="animate-transform";break;
            case ModifierType::PurgeIsolated: type="purge-isolated";break;
            case ModifierType::Walk: type="walk";break;
            case ModifierType::BakeAntialiasing: type="bake-antialiasing";break;
            case ModifierType::Lighting: type="lighting";break;
            case ModifierType::PruneLowContribution: type="prune-low-contribution";break;
            case ModifierType::Audio: type="audio";break;
            case ModifierType::Colour: type="colour";break;
            case ModifierType::Erase: type="erase";break;
            case ModifierType::LoopMorph: type="loop-morph";break;
            }
            QJsonObject item{{"id",m.id},{"name",m.name},{"enabled",m.active()},{"type",type},{"timeline","full"}};
            if (!m.track.isEmpty() && m.track!=m.id) item["track"]=m.track;
            // Part of the timeline: its first and last frames (null: open), and the fades.
            if (m.ranged() || (Modifier::fades(m.type) && (m.fadeIn>0 || m.fadeOut>0))) {
                QJsonObject range{{"start",m.start>=0 ? QJsonValue(m.start) : QJsonValue()},{"end",m.end>=0 ? QJsonValue(m.end) : QJsonValue()}};
                if (Modifier::fades(m.type)) {range["fadeIn"]=m.fadeIn;range["fadeOut"]=m.fadeOut;}
                item["timeline"]=range;
            }
            if (m.type==ModifierType::Crop) {const auto c=m.staticCrop();item["crop"]=QJsonObject{{"space","world"},{"shape",c.shape==CropShape::Box ? "box" : "cylinder"},
                {"radius",c.radius},{"radiusZ",c.radiusZ},{"height",c.height},{"width",c.width},{"depth",c.depth},{"position",vector(c.transform.position)},
                {"rotation",vector(c.transform.rotation)},{"scale",vector(c.transform.scale)},{"shear",vector(c.transform.shear)},
                {"mode",c.remove ? "remove" : "keep"},{"editPreview",c.showRemovedInRed ? "red" : "hide"}};
                // Kept while static too, so switching back to animated loses nothing.
                if (m.cropAnimation.animated || !m.cropAnimation.keys.isEmpty()) {auto crop=item["crop"].toObject();
                    crop["animation"]=QJsonObject{{"mode",m.cropAnimation.animated ? "animated" : "static"},{"interpolation","linear-slerp"},{"keys",m.cropAnimation.json()}};item["crop"]=crop;}}
            else if (m.type==ModifierType::RemoveGreen) item["green"]=QJsonObject{{"minimumSaturation",m.green.minimumSaturation},{"hueTolerance",m.green.hueTolerance},{"targetHue",120},{"colourSource","dc"},{"colourSpace",m.green.linearRgb ? "linear-rgb" : "srgb"}};
            else if (m.type==ModifierType::AnimateTransform) item["animation"]=QJsonObject{{"space","reference-offset"},{"interpolation","linear-slerp"},{"keys",m.animation.json()}};
            else if (m.type==ModifierType::Walk) item["walk"]=QJsonObject{{"speed",m.walkSpeed},{"axis","+z"},{"units","m/s"},{"display",m.walkKmh ? "km/h" : "m/s"}};
            else if (m.type==ModifierType::BakeAntialiasing) item["bake"]=QJsonObject{{"distance",m.bakeDistance},{"screenHeight",m.bakeScreenHeight},{"verticalFov",45}};
            else if (m.type==ModifierType::Erase) {
                QJsonArray chunks;for (const auto &[chunk,records]:m.erased) if (!records.empty()) chunks.append(QJsonObject{{"chunk",chunk},{"records",packRecords(records)}});
                item["erase"]=QJsonObject{{"identity","source-chunk-record"},{"chunks",chunks}};
            }
            else if (m.type==ModifierType::Lighting) item["lighting"]=QJsonObject{{"preset",m.lightingPreset},{"selfIllumination",m.selfIllumination},{"normalRadius",m.normalRadius},{"normalPasses",m.normalPasses},{"recalculateNormals",m.recalculateNormals},{"selfShadows",m.selfShadows},{"turnSeconds",m.lightTurnSeconds},{"clockwise",m.lightClockwise}};
            else if (m.type==ModifierType::Colour) item["colour"]=QJsonObject{{"opacity",m.colourOpacity},{"exposure",m.colourExposure},{"temperature",m.colourTemperature},{"tint",m.colourTint},{"saturation",m.colourSaturation},
                {"despill",m.colourDespill!=Modifier::DespillNone},{"despillMode",m.colourDespill==Modifier::DespillAlways ? "always" : m.colourDespill==Modifier::DespillOnExport ? "export" : "none"},{"despillStrength",m.colourDespillStrength},{"greenGain",m.colourGreenGain},{"viewChroma",m.colourViewChroma},{"recoverSkin",m.colourRecoverSkin},{"removeFringe",m.colourRemoveFringe}};
            else if (m.type==ModifierType::Audio) item["audio"]=QJsonObject{{"source",m.audioFile.isEmpty() ? "capture" : "file"},{"file",m.audioFile},{"offset",m.audioOffset},{"volume",m.audioVolume},{"loop",m.audioLoop}};
            else if (m.type==ModifierType::PruneLowContribution) item["prune"]=QJsonObject{{"percent",m.prune.percent},{"protectAbove",m.prune.protectAbove},{"protectUnit","px-1080p-mean"}};
            else if (m.type==ModifierType::LoopMorph) {
                QJsonArray markers;
                for (const auto &marker:m.morphMarkers) {
                    QJsonObject entry{{"number",marker.number}};
                    if (marker.hasEnd) {entry["end"]=vector(marker.end);entry["endFrame"]=marker.endFrame;}
                    if (marker.hasStart) {entry["start"]=vector(marker.start);entry["startFrame"]=marker.startFrame;}
                    markers.append(entry);
                }
                item["morph"]=QJsonObject{{"seconds",m.morphSeconds},{"leadIn",m.morphLeadIn},{"space","capture-local"},{"markers",markers}};
            }
            else if (m.type==ModifierType::PurgeIsolated) item["isolation"]=QJsonObject{{"neighbour",m.isolation.neighbour},{"medianPercent",m.isolation.medianPercent}};
            result.append(item);
    }
    return result;
}

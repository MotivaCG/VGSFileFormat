// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#include "lightingnormals.h"
#include "nativeexport.h"
#include "captureworker.h"
#include "plyexport.h"
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QQuaternion>
#include <QDateTime>
#include <QJsonDocument>
#include <cstring>

namespace {
void report(const ExportProgress &p,int percent,const QString &message) {
    if (p && !p(percent,message)) throw std::runtime_error("Normal bake cancelled.");
}
const vgs::Bytes *page(const vgs::DecodedChunk &c,uint32_t attribute,uint32_t group) {
    for (const auto &p:c.pages) if (p.descriptor.attribute==attribute && p.descriptor.group==group) return &p.bytes;
    return nullptr;
}
struct Field {std::vector<float> local;NormalsChain::Boundary boundary;};
void floats(QDataStream &s,std::vector<float> &v,bool writing) {
    quint64 size=v.size();if (writing) s<<size;else {s>>size;if (size>30000000) throw std::runtime_error("Invalid normal bake.");v.resize(size_t(size));}
    const int bytes=int(size*sizeof(float));
    if (writing) s.writeRawData(reinterpret_cast<const char *>(v.data()),bytes);
    else if (s.readRawData(reinterpret_cast<char *>(v.data()),bytes)!=bytes) throw std::runtime_error("Incomplete normal bake.");
}
}

QByteArray LightingNormals::key(const Project &p) {
    const auto *l=p.lighting();if (!l) return {};
    if (p.plySequence.empty() && QFileInfo(p.asset).suffix().compare("ply",Qt::CaseInsensitive)==0) {
        Project resolved=p;PlySequence source(p.asset,p.plySequence,p.captureSettings.plyFps);resolved.plySequence=source.spec();return key(resolved);
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto file=[&](const QString &path) {const QFileInfo f(path);hash.addData(f.absoluteFilePath().toUtf8());hash.addData(QByteArray(1,'\0'));hash.addData(QByteArray::number(f.size()));hash.addData(QByteArray(1,'\0'));hash.addData(QByteArray::number(f.lastModified().toMSecsSinceEpoch()));hash.addData(QByteArray(1,'\0'));};
    file(p.asset);
    // PLY sequences include all frames, their birth events and row offset.
    if (!p.plySequence.empty()) {
        hash.addData(QJsonDocument(p.plySequence.json({})).toJson(QJsonDocument::Compact));
        for (const auto &path:p.plySequence.files) file(path);
        if (!p.plySequence.births.isEmpty()) file(p.plySequence.births);
    }
    hash.addData(QJsonDocument(QJsonObject{{"version",gaussiannormals::kNormalsVersion},{"radius",l->normalRadius},{"passes",l->normalPasses},{"recalculate",l->recalculateNormals},{"rowOffset",p.captureSettings.plyRowOffset}}).toJson(QJsonDocument::Compact));
    return hash.result().toHex();
}
int LightingNormals::bakedChunks(const Project &p) {
    const QDir directory(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)+"/normal-bakes/"+QString::fromLatin1(key(p)));
    int ready=0;for (const auto &file:directory.entryInfoList({"*.normals"},QDir::Files)) {bool numeric=false;file.completeBaseName().toULongLong(&numeric);if (numeric && file.size()>=36) ++ready;}
    return ready;
}

struct LightingNormals::State {
    Project project;
    QString directory;
    QFile file;
    vgs::Header header;
    std::unique_ptr<MintFile> mint;
    std::unique_ptr<vgs::MintLogicalSource> logicalMint;
    std::unique_ptr<PlySequence> ply;
    NormalsChain chain;
    size_t prepared=0,current=size_t(-1);
    Field field;
    size_t localIndex=size_t(-1);
    std::shared_ptr<const std::vector<float>> local;
    bool localBaked=false;
    size_t prefetchedIndex=size_t(-1);
    std::shared_ptr<const std::vector<float>> prefetchedNormals;
    std::mutex mutex;
    bool opened=false;
    explicit State(const Project &p):project(p) {
        if (QFileInfo(p.asset).suffix().compare("ply",Qt::CaseInsensitive)==0 && p.plySequence.empty()) open();
        directory=QStandardPaths::writableLocation(QStandardPaths::CacheLocation)+"/normal-bakes/"+QString::fromLatin1(LightingNormals::key(project));
    }
    void open() {
        if (opened) return;
        const auto suffix=QFileInfo(project.asset).suffix();
        if (suffix.compare("ply",Qt::CaseInsensitive)==0) {
            auto spec=project.plySequence;spec.rowOffset=project.captureSettings.plyRowOffset;
            ply=std::make_unique<PlySequence>(project.asset,spec,project.captureSettings.plyFps);header=plySequenceHeader(*ply);project.plySequence=ply->spec();
        } else if (suffix.compare("mint",Qt::CaseInsensitive)==0) {
            mint=std::make_unique<MintFile>();QString error;if (!mint->openReadOnly(project.asset,&error)) throw std::runtime_error(error.toStdString());
            const auto &bytes=mint->bytes();logicalMint=std::make_unique<vgs::MintLogicalSource>(reinterpret_cast<const uint8_t *>(bytes.constData()),size_t(bytes.size()),unsigned(std::max(0,mint->shDegree())));header=logicalMint->header();
        } else {
            file.setFileName(project.asset);if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error(file.errorString().toStdString());
            const auto prefix=file.read(vgs::FixedHeaderSize);const auto size=vgs::structuralSize(reinterpret_cast<const uint8_t *>(prefix.data()),size_t(prefix.size()));
            file.seek(0);const auto bytes=file.read(qint64(size));header=vgs::readHeader(reinterpret_cast<const uint8_t *>(bytes.data()),size_t(bytes.size()));
            if (header.encoding==3) throw std::runtime_error("Recalculating normals requires a native VGS, MINT or PLY source. This lossy capture can use its stored normals.");
        }
        opened=true;
    }
    vgs::DecodedChunk chunk(size_t index,std::vector<uint32_t> &order,const ExportProgress &progress) {
        if (ply) return packPlySequenceChunk(*ply,index,0,progress,&order);
        if (logicalMint) return logicalMint->chunk(index);
        const auto &entry=header.chunks.at(index);file.seek(qint64(entry.offset));const auto bytes=file.read(qint64(entry.size));
        if (uint64_t(bytes.size())!=entry.size) throw std::runtime_error("Cannot read source for normal bake.");
        return assembleNativeChunk(vgs::decodeChunk(header,index,reinterpret_cast<const uint8_t *>(bytes.data()),size_t(bytes.size())));
    }
    QString path(size_t index) const {return directory+QStringLiteral("/%1.normals").arg(qulonglong(index));}
    bool load(size_t index,Field &out) {
        QFile f(path(index));if (!f.open(QIODevice::ReadOnly)) return false;
        try {
            QDataStream stream(&f);quint32 magic;stream>>magic;if (magic!=0x564e4231) return false;
            floats(stream,out.local,false);floats(stream,out.boundary.position,false);floats(stream,out.boundary.normal,false);floats(stream,out.boundary.opacity,false);
            return stream.status()==QDataStream::Ok && f.atEnd() && out.local.size()%3==0 && out.boundary.position.size()==out.boundary.normal.size() && out.boundary.normal.size()==out.boundary.opacity.size()*3;
        } catch (const std::exception &) {out={};return false;}
    }
    bool loadLocal(size_t index,std::vector<float> &normals) {
        QFile file(path(index));
        if (!file.open(QIODevice::ReadOnly)) return false;
        try {
            QDataStream stream(&file);
            quint32 magic=0;
            stream>>magic;
            if (magic!=0x564e4231) return false;
            floats(stream,normals,false);
            return stream.status()==QDataStream::Ok && normals.size()%3==0 && file.bytesAvailable()>=24;
        } catch (const std::exception &) {
            return false;
        }
    }
    void save(size_t index,Field &out) {
        if (!QDir().mkpath(directory)) throw std::runtime_error("Cannot create normal bake folder.");
        QSaveFile f(path(index));if (!f.open(QIODevice::WriteOnly)) throw std::runtime_error(f.errorString().toStdString());
        QDataStream stream(&f);stream<<quint32(0x564e4231);floats(stream,out.local,true);floats(stream,out.boundary.position,true);floats(stream,out.boundary.normal,true);floats(stream,out.boundary.opacity,true);
        if (stream.status()!=QDataStream::Ok || !f.commit()) throw std::runtime_error("Cannot save normal bake.");
    }
    Field compute(size_t index,const ExportProgress &progress) {
        std::vector<uint32_t> order;auto c=chunk(index,order,progress);const auto &l=*project.lighting();
        if (ply && !l.recalculateNormals) {
            // PLY may already carry artist-supplied normals. Select one observation per
            // stable record, just as a VGS normal remains constant in that splat's frame.
            const auto identities=ply->records(index);const auto &part=ply->chunks().at(qsizetype(index));
            Field stored;stored.local.assign(identities.size()*3,0.f);bool complete=true;
            std::map<int,std::vector<size_t>> samples;
            for (size_t i=0;i<identities.size();++i) samples[std::clamp(part.first+part.frames/2,identities[i].first,identities[i].last)].push_back(i);
            for (const auto &[at,which]:samples) {
                const auto f=ply->frame((at+.1)/ply->fps(),false);if (f.normal.size()!=f.count*3) {complete=false;break;}
                for (const size_t i:which) {
                    const QVector3D n(f.normal[i*3],f.normal[i*3+1],f.normal[i*3+2]);if (n.lengthSquared()<1e-12f) {complete=false;break;}
                    const auto *q=f.rotation.data()+i*4;const auto local=QQuaternion(q[3],q[0],q[1],q[2]).conjugated().rotatedVector(n);
                    stored.local[i*3]=local.x();stored.local[i*3+1]=local.y();stored.local[i*3+2]=local.z();
                }
                if (!complete) break;
            }
            if (complete) {
                const auto last=ply->frame((part.first+part.frames-.9)/ply->fps(),false);
                for (size_t i=0;i<last.count;++i) if (last.active[i] && last.opacity[i]>=.05f) {
                    const auto *q=last.rotation.data()+i*4;const auto normal=QQuaternion(q[3],q[0],q[1],q[2]).rotatedVector({stored.local[i*3],stored.local[i*3+1],stored.local[i*3+2]});
                    stored.boundary.position.insert(stored.boundary.position.end(),last.position.begin()+ptrdiff_t(i*3),last.position.begin()+ptrdiff_t(i*3+3));
                    stored.boundary.normal.insert(stored.boundary.normal.end(),{normal.x(),normal.y(),normal.z()});stored.boundary.opacity.push_back(last.opacity[i]);
                }
                return stored;
            }
        }
        bool present=true;for (uint32_t group=1;group<c.groups.size();++group) present &= page(c,vgs::Normals,group)!=nullptr;
        if (l.recalculateNormals || !present) addNormals(c,gaussiannormals::kFineVisibility,progress,&chain,index,float(l.normalRadius),l.normalPasses);
        Field out;size_t records=0;for (size_t g=1;g<c.groups.size();++g) records+=size_t(c.groups[g].splats);
        const size_t count=ply ? ply->chunks().at(qsizetype(index)).records : records;out.local.assign(count*3,0.f);
        size_t record=0;
        for (uint32_t g=1;g<c.groups.size();++g) {
            const auto *codes=page(c,vgs::Normals,g),*scales=page(c,vgs::ScaleIndices,g);
            if (!codes || !scales || codes->size()!=c.groups[g].splats*2 || scales->size()!=c.groups[g].splats*3) throw std::runtime_error("Invalid normals in baked chunk.");
            for (size_t row=0;row<c.groups[g].splats;++row,++record) {
                const size_t source=order.empty() ? record : order.at(record);
                if (source<count) vgs::decodeNormal(codes->data()+row*2,scales->data()+row*3,out.local.data()+source*3);
            }
        }
        if (auto found=chain.last.find(index);found!=chain.last.end()) out.boundary=*found->second;
        else {
            const auto end=vgs::FrameDecoder(c).evaluate(1.-1e-7,false);
            for (size_t i=0;i<end.count;++i) if ((end.active.empty() || end.active[i]) && end.opacity[i]>=.05f) {
                out.boundary.position.insert(out.boundary.position.end(),end.position.begin()+ptrdiff_t(i*3),end.position.begin()+ptrdiff_t(i*3+3));
                out.boundary.normal.insert(out.boundary.normal.end(),end.normal.begin()+ptrdiff_t(i*3),end.normal.begin()+ptrdiff_t(i*3+3));out.boundary.opacity.push_back(end.opacity[i]);
            }
        }
        return out;
    }
    const Field &get(size_t index,const ExportProgress &progress) {
        if (current==index) return field;
        open();if (index>=header.chunks.size()) throw std::runtime_error("Normal bake: source chunk out of range.");
        // A complete cached field needs no predecessor work. Only a missing chunk needs
        // the source-order chain below, which reconstructs its anchors before computing it.
        if (load(index,field)) {current=index;return field;}
        // Build/load the prefix in source order. A seek and sequential playback therefore
        // use exactly the same boundary anchors, including when a bake is resumed.
        while (prepared<=index) {
            const size_t next=prepared;Field value;
            const int percent=int(next*100/header.chunks.size());
            const auto part=QStringLiteral("Normals: chunk %1 / %2").arg(next+1).arg(header.chunks.size());
            report(progress,percent,part);
            if (!load(next,value)) {
                const ExportProgress step=[&](int,const QString &message) {
                    return !progress || progress(percent,part+QStringLiteral("\n")+message);
                };
                value=compute(next,step);
                save(next,value);
            }
            publishNormals(chain,next,value.boundary);
            if (next>0) chain.last.erase(next-1);
            field=std::move(value);current=next;++prepared;
        }
        if (current!=index) {if (!load(index,field)) throw std::runtime_error("The normal bake was removed. Rebuild normals to continue.");current=index;}
        return field;
    }
};
LightingNormals::LightingNormals(const Project &p):d(std::make_unique<State>(p)) {}
LightingNormals::~LightingNormals()=default;
std::shared_ptr<const std::vector<float>> LightingNormals::previewLocal(size_t index,const PackedChunk *stored) {
    std::lock_guard<std::mutex> guard(d->mutex);
    if (d->localIndex!=index) {
        d->localIndex=index;
        d->local.reset();
        d->localBaked=false;
    }
    if (d->localBaked) return d->local;
    if (d->prefetchedIndex==index && d->prefetchedNormals &&
        (!stored || d->prefetchedNormals->size()==size_t(stored->splats)*3)) {
        d->local=std::move(d->prefetchedNormals);
        d->localBaked=true;
        return d->local;
    }

    // A bake runs independently and atomically publishes each finished chunk.
    std::vector<float> cached;
    if (d->loadLocal(index,cached) && (!stored || cached.size()==size_t(stored->splats)*3)) {
        d->local=std::make_shared<const std::vector<float>>(std::move(cached));
        d->localBaked=true;
        return d->local;
    }
    if (d->local || !stored || stored->normals.size()!=stored->splats ||
        std::none_of(stored->normals.begin(),stored->normals.end(),[](uint32_t word) {return (word&0x10000u)!=0;})) return d->local;

    auto normals=std::make_shared<std::vector<float>>(size_t(stored->splats)*3);
    for (size_t i=0;i<stored->splats;++i) {
        const uint32_t word=stored->normals[i];
        if (!(word&0x10000u)) continue;
        const uint32_t scale=stored->splatA[i*4+3];
        const uint8_t code[2]={uint8_t(word),uint8_t(word>>8)},axes[3]={uint8_t(scale),uint8_t(scale>>8),uint8_t(scale>>16)};
        vgs::decodeNormal(code,axes,normals->data()+i*3);
    }
    d->local=std::move(normals);
    return d->local;
}
void LightingNormals::prefetchBaked(size_t index) {
    std::lock_guard<std::mutex> guard(d->mutex);
    if (d->prefetchedIndex==index || d->localIndex==index) return;
    d->prefetchedIndex=index;
    d->prefetchedNormals.reset();
    std::vector<float> normals;
    if (d->loadLocal(index,normals))
        d->prefetchedNormals=std::make_shared<const std::vector<float>>(std::move(normals));
}
void LightingNormals::applyPreview(RenderFrame &f) {
    if (!d->project.lighting()->recalculateNormals && !f.normals.empty() && QFileInfo(d->project.asset).suffix().compare("ply",Qt::CaseInsensitive)!=0) return;
    const auto normals=previewLocal(f.chunkIndex);
    if (!normals || normals->size()!=f.records.size()*3) return;
    f.normals.resize(normals->size());
    for (size_t i=0;i<f.records.size();++i) {
        const auto *q=f.records[i].rotation;const QVector3D local((*normals)[i*3],(*normals)[i*3+1],(*normals)[i*3+2]);
        const auto n=QQuaternion(q[3],q[0],q[1],q[2]).normalized().rotatedVector(local);
        f.normals[i*3]=n.x();f.normals[i*3+1]=n.y();f.normals[i*3+2]=n.z();
    }
}
void LightingNormals::apply(vgs::DecodedChunk &c,size_t index,const std::vector<uint32_t> *order,const ExportProgress &progress) {
    std::lock_guard<std::mutex> guard(d->mutex);const auto &field=d->get(index,progress);
    c.pages.erase(std::remove_if(c.pages.begin(),c.pages.end(),[](const auto &p) {return p.descriptor.attribute==vgs::Normals;}),c.pages.end());
    size_t record=0;
    for (uint32_t g=1;g<c.groups.size();++g) {
        const auto *scales=page(c,vgs::ScaleIndices,g);if (!scales) throw std::runtime_error("Normal bake: missing scales.");
        vgs::DecodedPage normals;normals.descriptor.attribute=vgs::Normals;normals.descriptor.group=g;normals.bytes.resize(size_t(c.groups[g].splats)*2);
        for (size_t row=0;row<c.groups[g].splats;++row,++record) {
            const size_t source=order && !order->empty() ? order->at(record) : record;
            if (source*3+2>=field.local.size()) throw std::runtime_error("Normal bake does not match the source chunk.");
            vgs::encodeNormal(field.local.data()+source*3,scales->data()+row*3,normals.bytes.data()+row*2);
        }
        auto &descriptor=normals.descriptor;descriptor.totalRows=c.groups[g].splats;descriptor.decodedSize=normals.bytes.size();
        descriptor.spec.kind=1;descriptor.spec.family=3;descriptor.spec.fields={0,0};descriptor.spec.rows=c.groups[g].splats;
        c.pages.push_back(std::move(normals));
    }
}
void LightingNormals::apply(vgs::Frame &f,size_t index,const ExportProgress &progress) {
    if (!d->project.lighting()->recalculateNormals && !f.normal.empty() && QFileInfo(d->project.asset).suffix().compare("ply",Qt::CaseInsensitive)!=0) return;
    std::lock_guard<std::mutex> guard(d->mutex);const auto &field=d->get(index,progress);
    if (field.local.size()!=f.count*3) throw std::runtime_error("Normal bake does not match the source frame.");
    f.normal.resize(field.local.size());
    for (size_t i=0;i<f.count;++i) {
        const auto *q=f.rotation.data()+i*4;const auto n=QQuaternion(q[3],q[0],q[1],q[2]).normalized().rotatedVector({field.local[i*3],field.local[i*3+1],field.local[i*3+2]});
        f.normal[i*3]=n.x();f.normal[i*3+1]=n.y();f.normal[i*3+2]=n.z();
    }
}
void LightingNormals::bake(const ExportProgress &progress) {
    std::lock_guard<std::mutex> guard(d->mutex);d->open();for (size_t i=0;i<d->header.chunks.size();++i) d->get(i,progress);
    report(progress,100,QStringLiteral("Normals baked"));
}

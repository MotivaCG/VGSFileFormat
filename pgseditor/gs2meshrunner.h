// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Part of PGS Editor, under the VGS Editor licence (editor/LICENSE.md).

#pragma once
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <memory>
#include <mutex>

// What gs2mesh is asked to make (gs2mesh.h, gs2m_config): its defaults, as its own sample runs.
struct MeshSettings {
    int triangles = 200000;          // the main mesh
    QVector<int> lods{40000, 3000};  // lower LODs sharing its textures; the last is the "low" one
    int textureSize = 4096;
    bool normalMap = true;
    float voxelMm = 2;               // TSDF voxel
    int virtualResolution = 1024;    // the virtual views rendered from the splats
    bool denoise = false;
    QJsonObject json() const;
    static MeshSettings fromJson(const QJsonObject &);
    bool operator==(const MeshSettings &o) const { return json()==o.json(); }
    QString summary() const;     // the main mesh: "200k triangles, 4096 texture"
    QString lodsSummary() const; // "LODs of 40k and 3k triangles"
};

// gs2mesh, loaded when first used (gs2mesh.dll and its CUDA and ONNX libraries): the editor
// runs without it, and only mesh generation needs an NVIDIA GPU.
class Gs2Mesh : public QObject {
    Q_OBJECT
public:
    struct Job {
        QString ply, outputDir, name;
        QString sparse, images;          // COLMAP; both empty: from the splats alone
        QString stereoModel, mogeModel;  // optional ONNX models, used with photos only
        QString engineCache;
        MeshSettings settings;
        // Only the lower LODs of a main mesh made before: its .obj and the _dense.ply beside it.
        QString lodsFrom, lodsDense;
        // lodsFrom was edited since gs2mesh made it: its normal map is baked again too, written
        // with it under `name` (gs2m_run_lods_ex, GS2M_LODS_REBAKE_MAIN).
        bool rebakeMain = false;
    };
    explicit Gs2Mesh(QObject *parent = nullptr);
    ~Gs2Mesh() override;
    // Whether gs2mesh can be loaded, and if not why; its version when it can.
    static bool available(QString *why = nullptr, QString *version = nullptr);
    // Whether this gs2mesh makes LODs of a mesh made before (gs2m_run_lods).
    static bool makesLods();
    // Whether it also bakes the normal map of an edited main mesh again (gs2m_run_lods_ex).
    static bool rebakesMain();
    // Where it was found or would be looked for.
    static QStringList searchPaths();
    // The ONNX models gs2mesh uses with photos: a models folder beside gs2mesh.dll (the deployed
    // editor's), else where this build was told they are (PGS_STEREO_MODEL, PGS_MOGE_MODEL);
    // empty when there is none.
    enum class Model { Stereo, MoGe };
    static QString defaultModel(Model);
    // The photos' models as chosen on this machine (settings Models/Stereo, Models/MoGe; else
    // defaultModel) and the TensorRT engine cache, into a job that uses photos.
    static void usePhotoModels(Job &job);
    // Runs it on a thread of its own. One job at a time.
    bool start(const Job &job);
    void cancel();
    bool running() const { return running_; }
signals:
    // stage: gs2mesh's ("render", "fusion", "bake"...); fractions 0..1.
    void progress(QString stage, double stageProgress, double totalProgress);
    void logged(int level, QString message);
    // The files written, main mesh (.obj) first; or why it failed.
    void finished(bool ok, QString error, QStringList files);
private:
    struct Library;
    static std::shared_ptr<Library> library(QString *why);
    // running_: a job is under way, false again before finished() is sent, so its handlers see
    // the runner idle. threads_: job threads not yet gone (they still send finished()); the
    // destructor waits for them.
    std::atomic<bool> running_{false};
    std::atomic<int> threads_{0};
    // The running job's gs2mesh context, under contextMutex_: cancel() never reaches one being
    // destroyed. cancelled_: Cancel came before the context existed.
    std::mutex contextMutex_;
    void *context_ = nullptr;
    bool cancelled_ = false;
    std::shared_ptr<Library> lib_;
};

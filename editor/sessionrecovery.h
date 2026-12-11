// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#pragma once
// Copies of unsaved work, shared by the VGS and PGS editors. While a session has unsaved
// changes it keeps a copy of its project in a file of its own, held by a lock file for as long
// as the session runs; saving, opening something else or closing removes both. A copy whose
// lock nobody holds is from a session that ended without closing (a crash, a killed process,
// a power cut) and is offered at the next start:
// - all such copies in one question, never one per start;
// - Recover opens the chosen one as unsaved changes and discards the others, Discard all
//   removes every one, Not now keeps them for the next start;
// - a copy another session still running holds is neither offered nor touched;
// - a copy older than 30 days is removed without asking, and one that cannot be opened is set
//   aside (renamed unrecovered-*), so it is not offered again.
#include <QCoreApplication>
#include <algorithm>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QLockFile>
#include <QPushButton>
#include <QSaveFile>
#include <QVBoxLayout>
#include <memory>
#include <optional>

class SessionRecovery {
public:
    struct Copy {
        QString file;    // the copy of the project
        QString project; // the project it came from; empty when it was never saved
        QString source;  // the capture it was made from
        QDateTime saved;
        QString name() const { return QFileInfo(!project.isEmpty() ? project : source).fileName(); }
    };
    static constexpr int MaxAgeDays = 30;

    // `suffix`: the project files' extension, ".vgsproj" or ".pgsproj".
    SessionRecovery(const QString &directory, const QString &suffix) : directory_(directory), suffix_(suffix) {}
    ~SessionRecovery() { lock_.reset(); }
    void setDirectory(const QString &directory) { discard(); directory_ = directory; }
    QString directory() const { return directory_; }

    // This session's copy: the process and when it started, so a later process given the same
    // id does not take an older session's copy for its own.
    QString file() const {
        if (directory_.isEmpty()) return {};
        return directory_ + QStringLiteral("/recovery-%1-%2%3").arg(QCoreApplication::applicationPid()).arg(started_).arg(suffix_);
    }
    // Writes the session's copy: the project's bytes, and what the question names it by.
    bool write(const QByteArray &project, const QString &projectPath, const QString &source, QString *error = nullptr) {
        if (directory_.isEmpty()) return false;
        QDir().mkpath(directory_);
        if (!lock_) {
            auto lock = std::make_unique<QLockFile>(file() + ".lock");
            lock->setStaleLockTime(0);
            if (!lock->tryLock(0)) { if (error) *error = QStringLiteral("cannot lock %1").arg(lock->fileName()); return false; }
            lock_ = std::move(lock);
        }
        QSaveFile copy(file());
        if (!copy.open(QIODevice::WriteOnly) || copy.write(project) < 0 || !copy.commit()) { if (error) *error = copy.errorString(); return false; }
        QSaveFile about(file() + ".json");
        if (about.open(QIODevice::WriteOnly)) {
            about.write(QJsonDocument(QJsonObject{{"project", projectPath}, {"source", source}, {"asset", source},
                                                  {"saved", QDateTime::currentDateTime().toString(Qt::ISODate)}}).toJson());
            about.commit();
        }
        return true;
    }
    bool hasCopy() const { return lock_ && QFileInfo::exists(file()); }
    // Removes the session's copy: saved, replaced or closed without saving.
    void discard() {
        if (!lock_) return;
        remove(file());
        lock_.reset(); // QLockFile removes its file
    }

    // Copies of sessions that are no longer running, newest first. Those past MaxAgeDays go.
    QList<Copy> orphans() const {
        QList<Copy> copies;
        if (directory_.isEmpty()) return copies;
        const QDateTime oldest = QDateTime::currentDateTime().addDays(-MaxAgeDays);
        for (const auto &info : QDir(directory_).entryInfoList({QStringLiteral("recovery-*") + suffix_}, QDir::Files, QDir::Time)) {
            const QString path = info.absoluteFilePath();
            if (lock_ && path == QFileInfo(file()).absoluteFilePath()) continue;
            if (running(path)) continue;
            Copy copy{path, {}, {}, info.lastModified()};
            QFile aboutFile(path + ".json");
            if (aboutFile.open(QIODevice::ReadOnly)) {
                const auto about = QJsonDocument::fromJson(aboutFile.readAll()).object();
                copy.project = about["project"].toString();
                copy.source = about.contains("source") ? about["source"].toString() : about["asset"].toString();
                const auto saved = QDateTime::fromString(about["saved"].toString(), Qt::ISODate);
                if (saved.isValid()) copy.saved = saved;
            }
            if (copy.saved < oldest) { remove(path); continue; }
            copies.push_back(copy);
        }
        std::stable_sort(copies.begin(), copies.end(), [](const Copy &a, const Copy &b) { return a.saved > b.saved; });
        return copies;
    }

    enum class Answer { Recover, DiscardAll, NotNow };
    // What the answer does to the copies; the one to recover, for Recover.
    static std::optional<Copy> settle(Answer answer, const QList<Copy> &copies, int chosen) {
        if (answer == Answer::NotNow || copies.isEmpty()) return std::nullopt;
        if (answer == Answer::DiscardAll) { for (const auto &c : copies) remove(c.file); return std::nullopt; }
        chosen = std::clamp(chosen, 0, int(copies.size()) - 1);
        for (int i = 0; i < copies.size(); ++i) if (i != chosen) remove(copies[i].file);
        return copies[chosen];
    }
    // One question about every copy left; the copy to recover, if any.
    std::optional<Copy> ask(QWidget *parent, const QString &application) const {
        const auto copies = orphans();
        if (copies.isEmpty()) return std::nullopt;
        QDialog dialog(parent);
        dialog.setObjectName("sessionRecoveryDialog");
        dialog.setWindowTitle(QCoreApplication::translate("SessionRecovery", "Recover unsaved changes"));
        auto *layout = new QVBoxLayout(&dialog);
        const auto when = [](const Copy &c) { return QLocale().toString(c.saved, QLocale::ShortFormat); };
        const auto name = [](const Copy &c) { return c.name().isEmpty() ? QCoreApplication::translate("SessionRecovery", "a project") : c.name(); };
        auto *text = new QLabel(copies.size() == 1
            ? QCoreApplication::translate("SessionRecovery", "%1 closed without saving %2. A copy was kept at %3.").arg(application, name(copies[0]), when(copies[0]))
            : QCoreApplication::translate("SessionRecovery", "%1 closed without saving %2 times. Choose the copy to recover:").arg(application).arg(copies.size()));
        text->setWordWrap(true);
        layout->addWidget(text);
        auto *list = new QListWidget;
        list->setObjectName("sessionRecoveryCopies");
        for (const auto &c : copies) {
            auto *item = new QListWidgetItem(QStringLiteral("%1   ·   %2").arg(name(c), when(c)), list);
            item->setToolTip(QDir::toNativeSeparators(!c.project.isEmpty() ? c.project : c.source));
        }
        list->setCurrentRow(0);
        list->setVisible(copies.size() > 1);
        layout->addWidget(list);
        auto *note = new QLabel(copies.size() == 1
            ? QCoreApplication::translate("SessionRecovery", "Recover opens it as unsaved changes. Not now keeps it for the next start.")
            : QCoreApplication::translate("SessionRecovery", "Recover opens the chosen copy as unsaved changes and discards the others. Not now keeps them all for the next start."));
        note->setWordWrap(true);
        layout->addWidget(note);
        auto *buttons = new QDialogButtonBox;
        auto *recover = buttons->addButton(QCoreApplication::translate("SessionRecovery", "Recover"), QDialogButtonBox::AcceptRole);
        auto *discardAll = buttons->addButton(copies.size() == 1 ? QCoreApplication::translate("SessionRecovery", "Discard")
                                                                 : QCoreApplication::translate("SessionRecovery", "Discard all"), QDialogButtonBox::DestructiveRole);
        buttons->addButton(QCoreApplication::translate("SessionRecovery", "Not now"), QDialogButtonBox::RejectRole);
        recover->setDefault(true);
        Answer answer = Answer::NotNow;
        QObject::connect(recover, &QPushButton::clicked, &dialog, [&] { answer = Answer::Recover; dialog.accept(); });
        QObject::connect(discardAll, &QPushButton::clicked, &dialog, [&] { answer = Answer::DiscardAll; dialog.accept(); });
        QObject::connect(list, &QListWidget::itemDoubleClicked, &dialog, [&] { answer = Answer::Recover; dialog.accept(); });
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog.resize(520, copies.size() > 1 ? 340 : 160);
        dialog.exec();
        return settle(answer, copies, list->currentRow());
    }

    static void remove(const QString &copy) { QFile::remove(copy); QFile::remove(copy + ".json"); QFile::remove(copy + ".lock"); }
    // A copy that could not be opened: kept, under a name that is not offered again.
    static void setAside(const QString &copy) {
        const QFileInfo info(copy);
        const QString aside = info.absolutePath() + "/un" + info.fileName();
        QFile::remove(aside); QFile::remove(aside + ".json");
        QFile::rename(copy, aside); QFile::rename(copy + ".json", aside + ".json");
    }

private:
    // Whether a session still running holds the copy: its lock is held. A copy without a lock is
    // from an editor before locks, or one whose lock went with the session that ended.
    static bool running(const QString &copy) {
        if (!QFileInfo::exists(copy + ".lock")) return false;
        QLockFile probe(copy + ".lock");
        probe.setStaleLockTime(0);
        if (!probe.tryLock(0)) return true;
        probe.unlock();
        return false;
    }
    QString directory_, suffix_;
    qint64 started_ = QDateTime::currentMSecsSinceEpoch();
    std::unique_ptr<QLockFile> lock_;
};

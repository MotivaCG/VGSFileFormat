// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "mainwindow.h"
#include "editorautomation.h"
#include "licensemanagement.h"
#include "exportcapture.h"
#include "exporttask.h"
#include <QDir>
#include "displayscaling.h"
#include "editortheme.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QPalette>
#include <QIcon>
#include <QLocale>
#include <QSettings>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <QFileInfo>
#include <QScreen>
#include <QWindow>

int main(int argc, char *argv[])
{
    QSurfaceFormat format;
    format.setVersion(3, 3); format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24); format.setSwapInterval(1);
    QSurfaceFormat::setDefaultFormat(format);
    QApplication::setDesktopSettingsAware(false);
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedKingdom));
    QApplication a(argc, argv);
    a.setApplicationName("VGS Editor"); a.setOrganizationName("VGS");
    a.setApplicationVersion(QStringLiteral(VERSION_NAME).mid(1)); // "v1.0.0" -> "1.0.0"
    a.setWindowIcon(QIcon(":/icons/logo_vgs.png")); // the VGS editor's green logo
    EditorTheme::install();
    QCommandLineParser parser; parser.addHelpOption();
    parser.addPositionalArgument("capture", "A .vgs, .pgs, .mint, .ply or .vgsproj file.");
    QCommandLineOption smoke("smoke-test", "Open, seek, verify a project and save a PNG preview.", "output");
    QCommandLineOption playbackReport("playback-report", "Measure actual editor playback and write a JSON report.", "output");
    QCommandLineOption smokeScreen("smoke-screen", "Maximize an automated preview on the specified screen index.", "index");
    QCommandLineOption exportOption("export-capture", "Export a .vgsproj to VGS or MINT without opening the editor window.", "output");
    QCommandLineOption uncompressedOption("uncompressed", "With --export-capture to a .vgs: store its pages uncompressed (quicker to read, larger).");
    QCommandLineOption lossyOption("lossy", "With --export-capture to a .vgs: save it lossy, bones and tracks (under half the size, small visible loss).");
    QCommandLineOption tasksOption("process-tasks", "Export the .vgstask files given, one after another, without opening the editor window.");
    QCommandLineOption noMcp("no-mcp", "Start with MCP disabled, overriding the saved preference.");
    QCommandLineOption mcpDirectory("mcp-session-dir", "Directory for local MCP session discovery.", "directory");
    parser.addOption(smoke);parser.addOption(playbackReport);parser.addOption(smokeScreen); parser.addOption(exportOption); parser.addOption(uncompressedOption); parser.addOption(lossyOption); parser.addOption(tasksOption);
    parser.addOption(noMcp);parser.addOption(mcpDirectory);parser.process(a);
    if (parser.isSet(tasksOption)) {
        const auto paths=parser.positionalArguments();
        if (paths.isEmpty()) {std::fprintf(stderr,"Give one or more .vgstask files.\n");return 2;}
        StayAwake awake;int done=0,failed=0;
        for (int i=0;i<paths.size();++i) {
            ExportTask task;QString error;
            std::fprintf(stderr,"[%d/%d] %s\n",i+1,int(paths.size()),qPrintable(QDir::toNativeSeparators(paths[i])));
            if (!readExportTask(paths[i],&task,&error)) {std::fprintf(stderr,"  failed: %s\n",qPrintable(error));++failed;continue;}
            try {
                int last=-1;const auto result=runExportTask(task,[&](int percent,const QString &message) {
                    if (percent!=last) {std::fprintf(stderr,"  %3d%% %s\n",percent,qPrintable(message));std::fflush(stderr);last=percent;}return true;
                });
                std::fprintf(stderr,"  done: %d frames to %s, %lld bytes\n",result.frames,qPrintable(QDir::toNativeSeparators(task.output)),static_cast<long long>(QFileInfo(task.output).size()));++done;
            } catch (const std::exception &e) {std::fprintf(stderr,"  failed: %s\n",e.what());++failed;}
        }
        std::fprintf(stderr,"%d done, %d failed.\n",done,failed);return failed ? 1 : 0;
    }
    if (parser.isSet(exportOption)) {
        const auto paths=parser.positionalArguments();Project project;QString error;
        if (paths.size()!=1 || !Project::read(paths.first(),&project,&error)) {
            std::fprintf(stderr,"%s\n",paths.size()!=1 ? "Provide one .vgsproj file." : qPrintable(error));return 2;
        }
        const QString output=parser.value(exportOption),extension=QFileInfo(output).suffix().toLower();
        if (extension!="vgs" && extension!="mint") {std::fprintf(stderr,"Choose a .vgs or .mint output.\n");return 2;}
        project.captureSettings.uncompressed=parser.isSet(uncompressedOption);
        project.captureSettings.lossy=parser.isSet(lossyOption);
        try {
            int last=-1;QString lastMessage;const auto result=exportCaptureFile(project,output,[&](int percent,const QString &message) {
                if (percent!=last || message!=lastMessage) {std::fprintf(stderr,"%d%% %s\n",percent,qPrintable(message));std::fflush(stderr);last=percent;lastMessage=message;}return true;
            });
            std::fprintf(stderr,"Exported %d frames, %llu kept samples, %llu removed; %lld bytes.\n",result.frames,
                static_cast<unsigned long long>(result.kept),static_cast<unsigned long long>(result.removed),static_cast<long long>(QFileInfo(output).size()));
            for (const auto &note:result.notes) std::fprintf(stderr,"%s\n",qPrintable(note));return 0;
        } catch (const std::exception &e) {std::fprintf(stderr,"Export failed: %s\n",e.what());return 2;}
    }
    // Automated previews must not overwrite the user's registry history/preferences.
    std::unique_ptr<QTemporaryDir> smokeSettings;
    if (parser.isSet(smoke) || parser.isSet(playbackReport)) {
        smokeSettings = std::make_unique<QTemporaryDir>();
        if (!smokeSettings->isValid()) return 2;
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,smokeSettings->path());
    }
    if (parser.isSet(smoke)) qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &message) {
        const auto bytes = message.toUtf8(); std::fprintf(stderr,"%s\n",bytes.constData()); std::fflush(stderr);
    });
    // Built-in presets ship in `presets` beside the program; the smoke run keeps to its own.
    MainWindow w(nullptr,smokeSettings ? smokeSettings->path()+"/presets" : QString(),smokeSettings ? QString() : QCoreApplication::applicationDirPath()+"/presets");
    std::unique_ptr<EditorAutomation> automation;
    if (!parser.isSet(smoke)) {
        automation=std::make_unique<EditorAutomation>(&w,parser.value(mcpDirectory));QString error;
        if (!parser.isSet(noMcp) && w.mcpPreferredEnabled() && automation->adapterInstalled() && !automation->start(&error)) qWarning("MCP connection: %s",qPrintable(error));
    }
    w.show();
    if (parser.isSet(playbackReport)) {w.resize(1400,900);if (qEnvironmentVariableIsSet("VGS_PLAYBACK_MAXIMIZE")) w.showMaximized();}
    if (parser.isSet(smoke) && parser.isSet(smokeScreen)) {
        bool valid=false;const int index=parser.value(smokeScreen).toInt(&valid);const auto screens=QGuiApplication::screens();
        if (!valid || index<0 || index>=screens.size()) {std::fprintf(stderr,"Invalid smoke screen index.\n");return 2;}
        auto *screen=screens[index];w.windowHandle()->setScreen(screen);w.move(screen->availableGeometry().topLeft()+QPoint(10,10));w.showMaximized();
        qInfo("Preview screen: %s, logical %dx%d, DPR %.2f",qPrintable(screen->name()),screen->size().width(),screen->size().height(),screen->devicePixelRatio());
    }
    const auto paths = parser.positionalArguments();
    if (parser.isSet(playbackReport)) {
        if (paths.size()!=1) parser.showHelp(1);
        QTimer::singleShot(0,&w,[&] {w.benchmarkPlayback(paths.first(),parser.value(playbackReport));});
    } else if (parser.isSet(smoke)) {
        if (paths.size() != 1) parser.showHelp(1);
        QTimer::singleShot(0,&w,[&] { w.smokeTest(paths.first(),parser.value(smoke)); });
    } else if (!paths.isEmpty()) QTimer::singleShot(0,&w,[&] { w.openPath(paths.first()); });
    else QTimer::singleShot(0,&w,[&] { w.offerRecovery(); }); // what a session that ended unexpectedly left
    return a.exec();
}

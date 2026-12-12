#pragma once

// ============================================================================
// SyncSelfTest - Run one real sync from the command line (debug builds)
// ============================================================================
// `--webdav-selftest <url> <user> <password>` runs the engine against a real
// server using the user's actual notebook library, with all sync state kept in
// SPEEDYNOTE_SYNC_HOME. It exists so a sync problem can be reproduced and
// reported without clicking through the UI.
// ============================================================================

#include "SyncTypes.h"
#include "WebDavClient.h"
#include "WebDavSyncEngine.h"

#include <QCoreApplication>
#include <QDebug>
#include <QEventLoop>
#include <QTimer>
#include <QUrl>

namespace SyncSelfTest {

using Sync::WebDavClient;
using Sync::WebDavSyncEngine;

inline int run(const QString& urlText, const QString& user, const QString& password,
               int timeoutMs = 10 * 60 * 1000)
{
    WebDavClient::Config config;
    QString urlError;
    config.baseUrl = WebDavClient::normaliseBaseUrl(QUrl(urlText), &urlError);
    if (!config.baseUrl.isValid()) {
        qWarning().noquote() << urlError;
        return 2;
    }
    config.username = user;
    config.password = password;
    config.allowInsecure = config.baseUrl.scheme() == QLatin1String("http");

    qInfo().noquote() << "sync home :" << QFileInfo(Sync::stateFilePath()).absolutePath();
    qInfo().noquote() << "server    :" << config.baseUrl.toString();
    qInfo().noquote() << "log       :" << Sync::logFilePath();

    Sync::WebDavSyncEngine engine;
    QEventLoop loop;
    int exitCode = 1;

    QObject::connect(&engine, &Sync::WebDavSyncEngine::progress, &loop,
                     [](const Sync::SyncProgress& progress) {
                         if (!progress.detail.isEmpty()) {
                             qInfo().noquote() << "  [" << progress.stage << "]" << progress.detail;
                         }
                     });
    QObject::connect(&engine, &Sync::WebDavSyncEngine::conflictsDetected, &loop,
                     [&engine](const QVector<Sync::SyncConflict>& conflicts) {
                         qInfo() << "conflicts detected:" << conflicts.size();
                         for (const Sync::SyncConflict& conflict : conflicts) {
                             qInfo().noquote()
                                 << "  " << conflict.notebookName
                                 << Sync::conflictReasonText(conflict.reason)
                                 << "localNewer=" << conflict.localNewer;
                         }
                         // Keep the local copy; a self test must never overwrite
                         // user data on a hunch.
                         QVector<Sync::ConflictResolution> resolutions;
                         for (const Sync::SyncConflict& conflict : conflicts) {
                             Sync::ConflictResolution resolution;
                             resolution.documentId = conflict.documentId;
                             resolution.choice = Sync::ConflictChoice::KeepLocal;
                             resolutions.append(resolution);
                         }
                         engine.resolveConflicts(resolutions);
                     });
    QObject::connect(&engine, &Sync::WebDavSyncEngine::finished, &loop,
                     [&exitCode, &loop](const Sync::SyncSummary& summary) {
                         qInfo() << "finished:"
                                 << "success=" << summary.success
                                 << "cancelled=" << summary.cancelled
                                 << "error=" << summary.error;
                         qInfo() << "  notebooks:" << summary.localNotebooks << "local /"
                                 << summary.remoteNotebooks << "remote";
                         qInfo() << "  files: up=" << summary.uploaded
                                 << "down=" << summary.downloaded
                                 << "delRemote=" << summary.deletedRemote
                                 << "delLocal=" << summary.deletedLocal;
                         qInfo() << "  pdfs: up=" << summary.pdfsUploaded
                                 << "down=" << summary.pdfsDownloaded;
                         for (const QString& warning : summary.warnings) {
                             qInfo().noquote() << "  warning:" << warning;
                         }
                         exitCode = summary.success ? 0 : 1;
                         loop.quit();
                     });

    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&engine, &loop]() {
        qWarning() << "timed out, cancelling";
        engine.cancel();
        loop.quit();
    });
    timeout.start(timeoutMs);

    engine.start(config, Sync::Trigger::Manual);
    loop.exec();
    return exitCode;
}

}  // namespace SyncSelfTest

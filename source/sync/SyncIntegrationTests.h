#pragma once

// ============================================================================
// SyncIntegrationTests - End-to-end WebDAV sync tests against a local server
// ============================================================================
// These tests drive WebDavSyncEngine and WebDavClient through an in-process
// WebDAV server (WebDavTestServer.h), so they need no external service and are
// repeatable in CI. App data is redirected with QStandardPaths test mode.
// ============================================================================

#include "PdfLibrary.h"
#include "SyncPlanner.h"
#include "SyncTypes.h"
#include "WebDavClient.h"
#include "WebDavSyncEngine.h"
#include "WebDavSyncManager.h"
#include "WebDavTestServer.h"
#include "CloudPdfFetcher.h"
#include "../core/NotebookLibrary.h"
#include "WebDavSyncManager.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxyFactory>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#include <functional>

namespace SyncIntegrationTests {

using namespace Sync;

inline bool check(bool condition, const QString& message)
{
    if (!condition) {
        qWarning() << "FAIL:" << message;
    }
    return condition;
}

inline bool writeFile(const QString& path, const QByteArray& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    return file.write(data) == data.size();
}

inline QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

inline QJsonObject readJson(const QString& path)
{
    const QJsonDocument doc = QJsonDocument::fromJson(readFile(path));
    return doc.isObject() ? doc.object() : QJsonObject();
}

inline void resetLocalData()
{
    QDir(notebooksDir()).removeRecursively();
    QDir(pdfsDir()).removeRecursively();
    QFile::remove(stateFilePath());
    // The folder-layout cache would otherwise make a "new device" inherit the
    // previous device's view of which folders were deleted.
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
         + QStringLiteral("/.sync-folders")).removeRecursively();
    // Drop the in-memory copy too: a "new device" must not remember the folders,
    // deletions, or assignments of the previous test.
    NotebookLibrary::instance()->load();
    QDir().mkpath(notebooksDir());
    QDir().mkpath(pdfsDir());
}

inline QString makeBundle(const QString& displayName, const QString& documentId,
                          const QString& pdfPath = QString())
{
    const QString bundlePath =
        QDir(notebooksDir()).absoluteFilePath(sanitizeFileName(displayName) + QStringLiteral(".snb"));
    QDir(bundlePath).removeRecursively();
    if (!QDir().mkpath(bundlePath)) {
        return QString();
    }

    QJsonObject doc;
    doc[QStringLiteral("name")] = displayName;
    doc[QStringLiteral("notebook_id")] = documentId;
    doc[QStringLiteral("mode")] = QStringLiteral("paged");
    if (!pdfPath.isEmpty()) {
        doc[QStringLiteral("pdf_path")] = pdfPath;
        doc[QStringLiteral("pdf_size")] = double(QFileInfo(pdfPath).size());
        const QString hash = pdfIdentityHash(pdfPath);
        if (!hash.isEmpty()) {
            doc[QStringLiteral("pdf_hash")] = hash;
        }
    }
    writeFile(bundlePath + QStringLiteral("/document.json"),
              QJsonDocument(doc).toJson(QJsonDocument::Indented));
    writeFile(bundlePath + QStringLiteral("/pages/page-1.json"),
              QByteArray("{\"page\":1,\"strokes\":[]}"));
    // Non-ASCII names exercise percent-encoding in both directions.
    writeFile(bundlePath + QStringLiteral("/pages/\u7b14\u8bb0 2.json"),
              QByteArray("{\"page\":2,\"strokes\":[]}"));
    return bundlePath;
}

inline QStringList localBundles()
{
    QDir dir(notebooksDir());
    QStringList result = dir.entryList({QStringLiteral("*.snb")}, QDir::Dirs | QDir::NoDotAndDotDot);
    result.sort();
    return result;
}

inline QString bundleWithId(const QString& documentId)
{
    const QDir dir(notebooksDir());
    for (const QString& entry : localBundles()) {
        const QString path = dir.absoluteFilePath(entry);
        if (readJson(path + QStringLiteral("/document.json"))
                .value(QStringLiteral("notebook_id"))
                .toString()
            == documentId) {
            return path;
        }
    }
    return QString();
}

inline WebDavClient::Config configFor(const SyncTest::WebDavTestServer& server,
                                      const QString& user = QStringLiteral("alice"),
                                      const QString& password = QStringLiteral("secret"))
{
    WebDavClient::Config config;
    config.baseUrl = server.baseUrl();
    config.username = user;
    config.password = password;
    config.allowInsecure = true;  // plain HTTP against the loopback test server
    return config;
}

struct RunResult {
    bool finished = false;
    bool timedOut = false;
    SyncSummary summary;
    QVector<SyncConflict> conflicts;
    QVector<SyncProgress> progress;
};

using Resolver = std::function<QVector<ConflictResolution>(const QVector<SyncConflict>&)>;

inline Resolver chooseAll(ConflictChoice choice)
{
    return [choice](const QVector<SyncConflict>& conflicts) {
        QVector<ConflictResolution> result;
        for (const SyncConflict& conflict : conflicts) {
            ConflictResolution resolution;
            resolution.documentId = conflict.documentId;
            resolution.choice = choice;
            result.append(resolution);
        }
        return result;
    };
}

inline RunResult runSync(const WebDavClient::Config& config, const Resolver& resolver = Resolver(),
                         int timeoutMs = 20000)
{
    RunResult result;
    WebDavSyncEngine engine;
    QEventLoop loop;

    QObject::connect(&engine, &WebDavSyncEngine::finished, &loop,
                     [&result, &loop](const SyncSummary& summary) {
                         result.summary = summary;
                         result.finished = true;
                         loop.quit();
                     });
    QObject::connect(&engine, &WebDavSyncEngine::progress, &loop,
                     [&result](const SyncProgress& progress) {
                         result.progress.append(progress);
                     });
    QObject::connect(&engine, &WebDavSyncEngine::conflictsDetected, &loop,
                     [&engine, &result, &resolver](const QVector<SyncConflict>& conflicts) {
                         result.conflicts += conflicts;
                         if (!resolver) {
                             engine.cancel();
                             return;
                         }
                         engine.resolveConflicts(resolver(conflicts));
                     });

    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&engine, &result, &loop]() {
        result.timedOut = true;
        engine.cancel();
        loop.quit();
    });
    timeout.start(timeoutMs);

    engine.start(config, Trigger::Manual);
    if (!result.finished) {
        loop.exec();
    }
    return result;
}

inline bool testNotebookOutsideManagedFolder()
{
    qDebug() << "=== Integration: notebook stored outside the managed folder ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    // A notebook the user saved elsewhere, tracked by the library only. This is
    // how SpeedyNote actually works when the user picks a folder.
    QTemporaryDir externalRoot;
    const QString documentId = QStringLiteral("eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee");
    const QString bundlePath = externalRoot.filePath(QStringLiteral("Outside.snb"));
    QDir().mkpath(bundlePath);
    writeFile(bundlePath + QStringLiteral("/document.json"),
              QByteArray("{\"name\":\"Outside\",\"notebook_id\":\"")
                  + documentId.toUtf8()
                  + QByteArray("\",\"mode\":\"paged\"}"));
    writeFile(bundlePath + QStringLiteral("/pages/page-1.json"),
              QByteArray("{\"page\":1}"));

    bool ok = check(QDir(notebooksDir()).entryList(QStringList(), QDir::Dirs).isEmpty()
                        || localBundles().isEmpty(),
                    QStringLiteral("managed folder starts empty"));
    NotebookLibrary::instance()->addToRecent(bundlePath);

    const RunResult result = runSync(configFor(server));
    ok &= check(result.summary.success,
                QStringLiteral("sync succeeded: ") + result.summary.error);
    ok &= check(result.summary.localNotebooks == 1,
                QStringLiteral("the library notebook was scanned"));
    ok &= check(server.has(QStringLiteral("notes/") + documentId
                           + QStringLiteral("/document.json")),
                QStringLiteral("library notebook uploaded from its own folder"));
    ok &= check(server.has(QStringLiteral("notes/") + documentId
                           + QStringLiteral("/pages/page-1.json")),
                QStringLiteral("page file uploaded from its own folder"));
    ok &= check(!server.has(QStringLiteral("notes/") + documentId
                            + QStringLiteral("/sync.json")),
                QStringLiteral("no PDF manifest written for a notebook without a PDF"));
    ok &= check(result.summary.warnings.isEmpty(),
                QStringLiteral("no warnings for a notebook without a PDF: ")
                    + result.summary.warnings.join(QStringLiteral(" | ")));

    // A second run must not upload anything again.
    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success && second.summary.uploaded == 0,
                QStringLiteral("rerun is a no-op"));

    NotebookLibrary::instance()->removeFromRecent(bundlePath);
    return ok;
}

inline bool testRelocatedNotebook()
{
    qDebug() << "=== Integration: notebook moved to a new container path ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    // What iOS leaves behind after an app update: the library remembers the old
    // container, while the bundle now lives under the current Documents dir.
    const QString documentId = QStringLiteral("dadadada-dada-dada-dada-dadadadadada");
    const QString documents =
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString current =
        QDir(documents).absoluteFilePath(QStringLiteral("SpeedyNote/Relocated.snb"));

    QTemporaryDir oldContainer;
    const QString stale = oldContainer.filePath(
        QStringLiteral("OLD-UUID/Documents/SpeedyNote/Relocated.snb"));
    QDir().mkpath(stale);
    writeFile(stale + QStringLiteral("/document.json"),
              QByteArray("{\"name\":\"Relocated\",\"notebook_id\":\"")
                  + documentId.toUtf8() + QByteArray("\",\"mode\":\"paged\"}"));
    writeFile(stale + QStringLiteral("/pages/page-1.json"), QByteArray("{\"page\":1}"));
    NotebookLibrary::instance()->addToRecent(stale);

    // Move the bundle to the current container and drop the old one.
    QDir().mkpath(QFileInfo(current).absolutePath());
    QDir(current).removeRecursively();
    bool moved = QDir().rename(stale, current);
    QDir(oldContainer.filePath(QStringLiteral("OLD-UUID"))).removeRecursively();
    bool ok = check(moved || QDir(current).exists(),
                    QStringLiteral("bundle moved to the current container"));
    ok &= check(!QDir(stale).exists(), QStringLiteral("old container path is gone"));

    const RunResult result = runSync(configFor(server));
    ok &= check(result.summary.success,
                QStringLiteral("sync succeeded: ") + result.summary.error);
    ok &= check(server.has(QStringLiteral("notes/") + documentId
                           + QStringLiteral("/document.json")),
                QStringLiteral("relocated notebook was uploaded"));

    bool tracked = false;
    for (const NotebookInfo& info : NotebookLibrary::instance()->recentNotebooks()) {
        if (QFileInfo(info.bundlePath).absoluteFilePath()
            == QFileInfo(current).absoluteFilePath()) {
            tracked = true;
        }
    }
    ok &= check(tracked, QStringLiteral("library now tracks the relocated path"));

    QDir(current).removeRecursively();
    return ok;
}

inline bool testLegacyBundleGetsId()
{
    qDebug() << "=== Integration: legacy bundle without a notebook id ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    QTemporaryDir externalRoot;
    const QString bundlePath = externalRoot.filePath(QStringLiteral("Legacy.snb"));
    QDir().mkpath(bundlePath);
    // Written by an old version: no notebook_id.
    writeFile(bundlePath + QStringLiteral("/document.json"),
              QByteArray("{\"name\":\"Legacy\",\"mode\":\"paged\"}"));
    writeFile(bundlePath + QStringLiteral("/pages/page-1.json"), QByteArray("{\"page\":1}"));
    NotebookLibrary::instance()->addToRecent(bundlePath);

    const RunResult result = runSync(configFor(server));
    bool ok = check(result.summary.success,
                    QStringLiteral("sync succeeded: ") + result.summary.error);
    ok &= check(result.summary.localNotebooks == 1,
                QStringLiteral("legacy notebook was scanned"));

    const QJsonObject manifest = readJson(bundlePath + QStringLiteral("/document.json"));
    const QString assignedId = manifest.value(QStringLiteral("notebook_id")).toString();
    ok &= check(assignedId.size() == 36, QStringLiteral("a notebook id was written back"));
    ok &= check(server.has(QStringLiteral("notes/") + assignedId
                           + QStringLiteral("/document.json")),
                QStringLiteral("legacy notebook uploaded under the new id"));

    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success && second.summary.uploaded == 0,
                QStringLiteral("the assigned id is stable across runs"));
    NotebookLibrary::instance()->removeFromRecent(bundlePath);
    return ok;
}

inline bool testTemporaryBundlesIgnored()
{
    qDebug() << "=== Integration: temporary bundles are not synced ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    // Mirrors what a half-finished conflict download leaves behind.
    const QString scratch = QDir(notebooksDir()).absoluteFilePath(
        QStringLiteral(".sync-12121212-1212-1212-1212-121212121212"));
    QDir().mkpath(scratch);
    writeFile(scratch + QStringLiteral("/document.json"),
              QByteArray("{\"name\":\"Scratch\",\"notebook_id\":\""
                         "12121212-1212-1212-1212-121212121212\"}"));
    NotebookLibrary::instance()->addToRecent(scratch);

    const RunResult result = runSync(configFor(server));
    bool ok = check(result.summary.success,
                    QStringLiteral("sync succeeded: ") + result.summary.error);
    ok &= check(result.summary.localNotebooks == 0,
                QStringLiteral("temporary bundle skipped"));
    ok &= check(server.filesUnder(QStringLiteral("notes")).isEmpty(),
                QStringLiteral("nothing uploaded for the temporary bundle"));
    NotebookLibrary::instance()->removeFromRecent(scratch);
    return ok;
}

inline bool testSharedPdf()
{
    qDebug() << "=== Integration: one PDF shared by two notebooks ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    // The UI only shows the latest progress detail. Without a PDF event the
    // last notebook file stays on screen while a large PDF transfers, which
    // reads as a hang.
    auto sawPdfProgress = [](const RunResult& run, const QString& prefix) {
        for (const SyncProgress& progress : run.progress) {
            if (progress.stage == QLatin1String("pdf")
                && progress.detail.startsWith(prefix)) {
                return true;
            }
        }
        return false;
    };

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("shared.pdf"));
    writeFile(pdfPath, QByteArray("%PDF-1.4\nshared by two notebooks\n%%EOF\n"));

    const QString idA = QStringLiteral("abababab-abab-abab-abab-abababababab");
    const QString idB = QStringLiteral("cdcdcdcd-cdcd-cdcd-cdcd-cdcdcdcdcdcd");
    makeBundle(QStringLiteral("SharedA"), idA, pdfPath);
    makeBundle(QStringLiteral("SharedB"), idB, pdfPath);

    const RunResult first = runSync(configFor(server));
    bool ok = check(first.summary.success,
                    QStringLiteral("upload succeeded: ") + first.summary.error);
    ok &= check(first.summary.pdfsUploaded == 1,
                QStringLiteral("the shared PDF is uploaded once"));
    ok &= check(sawPdfProgress(first, QStringLiteral("Uploading PDF")),
                QStringLiteral("PDF upload reports its own progress"));
    ok &= check(server.filesUnder(QStringLiteral("pdfs")).size() == 1,
                QStringLiteral("only one content-addressed PDF on the server"));

    const QString nameA = QJsonDocument::fromJson(
                              server.data(QStringLiteral("notes/") + idA
                                          + QStringLiteral("/sync.json")))
                              .object()
                              .value(QStringLiteral("pdfs"))
                              .toObject()
                              .value(QStringLiteral("primary"))
                              .toObject()
                              .value(QStringLiteral("remote_name"))
                              .toString();
    const QString nameB = QJsonDocument::fromJson(
                              server.data(QStringLiteral("notes/") + idB
                                          + QStringLiteral("/sync.json")))
                              .object()
                              .value(QStringLiteral("pdfs"))
                              .toObject()
                              .value(QStringLiteral("primary"))
                              .toObject()
                              .value(QStringLiteral("remote_name"))
                              .toString();
    ok &= check(!nameA.isEmpty() && nameA == nameB,
                QStringLiteral("both notebooks reference the same remote PDF"));

    resetLocalData();
    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success,
                QStringLiteral("download succeeded: ") + second.summary.error);
    ok &= check(second.summary.pdfsDownloaded == 1,
                QStringLiteral("the shared PDF is downloaded once"));
    ok &= check(sawPdfProgress(second, QStringLiteral("Downloading PDF")),
                QStringLiteral("PDF download reports its own progress"));
    const QString downloadedA = bundleWithId(idA);
    const QString downloadedB = bundleWithId(idB);
    ok &= check(!downloadedA.isEmpty() && !downloadedB.isEmpty(),
                QStringLiteral("both notebooks downloaded"));
    const QString pathA =
        readJson(downloadedA + QStringLiteral("/document.json"))
            .value(QStringLiteral("pdf_path")).toString();
    const QString pathB =
        readJson(downloadedB + QStringLiteral("/document.json"))
            .value(QStringLiteral("pdf_path")).toString();
    ok &= check(!pathA.isEmpty() && pathA == pathB,
                QStringLiteral("both notebooks point at the same local PDF"));
    return ok;
}

inline bool testUploadDownloadRoundtrip()
{
    qDebug() << "=== Integration: upload, new-device download, stable rerun ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    server.requireAuth(QStringLiteral("alice"), QStringLiteral("secret"));
    resetLocalData();

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("paper.pdf"));
    writeFile(pdfPath, QByteArray("%PDF-1.4\nroundtrip test\n%%EOF\n"));

    const QString documentId = QStringLiteral("11111111-1111-1111-1111-111111111111");
    const QString bundlePath = makeBundle(QStringLiteral("Roundtrip"), documentId, pdfPath);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));

    const RunResult first = runSync(configFor(server));
    ok &= check(first.finished && !first.timedOut, QStringLiteral("first sync finished"));
    ok &= check(first.summary.success, QStringLiteral("first sync succeeded: ") + first.summary.error);
    ok &= check(first.summary.uploaded >= 4, QStringLiteral("notebook files uploaded"));
    ok &= check(first.summary.pdfsUploaded == 1, QStringLiteral("PDF uploaded once"));
    ok &= check(first.summary.warnings.isEmpty(),
                QStringLiteral("no warnings on the first sync: ")
                    + first.summary.warnings.join(QStringLiteral(" | ")));
    ok &= check(server.has(QStringLiteral("notes/") + documentId + QStringLiteral("/document.json")),
                QStringLiteral("document.json on the server"));
    ok &= check(server.has(QStringLiteral("notes/") + documentId + QStringLiteral("/pages/page-1.json")),
                QStringLiteral("page file on the server"));
    ok &= check(server.has(QStringLiteral("notes/") + documentId + QStringLiteral("/sync.json")),
                QStringLiteral("sync manifest on the server"));

    const QStringList remotePdfs = server.filesUnder(QStringLiteral("pdfs"));
    ok &= check(remotePdfs.size() == 1, QStringLiteral("exactly one remote PDF"));
    const QString remotePdfName =
        remotePdfs.isEmpty() ? QString() : QFileInfo(remotePdfs.first()).fileName();
    ok &= check(remotePdfName.endsWith(QStringLiteral("_paper.pdf")),
                QStringLiteral("remote PDF keeps its name: ") + remotePdfName);
    const QJsonObject remoteManifest =
        QJsonDocument::fromJson(server.data(QStringLiteral("notes/") + documentId
                                            + QStringLiteral("/sync.json")))
            .object();
    ok &= check(remoteManifest.value(QStringLiteral("pdfs"))
                    .toObject()
                    .value(QStringLiteral("primary"))
                    .toObject()
                    .value(QStringLiteral("remote_name"))
                    .toString()
                == remotePdfName,
                QStringLiteral("manifest maps the PDF source to the uploaded file"));

    // Fresh device: same server, no local notebooks, no sync baseline.
    resetLocalData();
    const RunResult second = runSync(configFor(server));
    ok &= check(second.finished && !second.timedOut, QStringLiteral("download sync finished"));
    ok &= check(second.summary.success,
                QStringLiteral("download sync succeeded: ") + second.summary.error);
    ok &= check(second.summary.downloaded >= 4, QStringLiteral("notebook files downloaded"));
    ok &= check(second.summary.pdfsDownloaded == 1, QStringLiteral("PDF downloaded once"));

    const QString downloaded = bundleWithId(documentId);
    ok &= check(!downloaded.isEmpty(), QStringLiteral("notebook downloaded into the library"));

    const QJsonObject downloadedDoc = readJson(downloaded + QStringLiteral("/document.json"));
    ok &= check(downloadedDoc.value(QStringLiteral("name")).toString() == QStringLiteral("Roundtrip"),
                QStringLiteral("notebook name preserved"));
    const QString localPdfPath = downloadedDoc.value(QStringLiteral("pdf_path")).toString();
    ok &= check(QFileInfo::exists(localPdfPath), QStringLiteral("PDF path patched to a local file"));
    ok &= check(QFileInfo(localPdfPath).absolutePath() == QDir(pdfsDir()).absolutePath(),
                QStringLiteral("PDF stored in the pdfs folder"));
    ok &= check(downloadedDoc.value(QStringLiteral("pdf_hash")).toString().startsWith(
                    QStringLiteral("sha256:")),
                QStringLiteral("PDF identity hash restored"));
    ok &= check(readFile(downloaded + QStringLiteral("/pages/page-1.json"))
                == QByteArray("{\"page\":1,\"strokes\":[]}"),
                QStringLiteral("page content downloaded"));
    ok &= check(QFileInfo::exists(downloaded + QStringLiteral("/pages/\u7b14\u8bb0 2.json")),
                QStringLiteral("non-ASCII file name round-trips"));

    const RunResult third = runSync(configFor(server));
    ok &= check(third.summary.success,
                QStringLiteral("third sync succeeded: ") + third.summary.error);
    ok &= check(third.summary.uploaded == 0 && third.summary.downloaded == 0,
                QStringLiteral("third sync is a no-op"));
    ok &= check(third.summary.pdfsUploaded == 0 && third.summary.pdfsDownloaded == 0,
                QStringLiteral("no PDF traffic on the stable rerun"));
    return ok;
}


inline bool testManyFilesTransfer()
{
    qDebug() << "=== Integration: many files in one bundle ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    // A small think time makes overlapping requests observable: without
    // parallelism only one can ever be in flight.
    server.setResponseDelayMs(20);

    const QString documentId = QStringLiteral("99999999-9999-9999-9999-999999999999");
    const QString bundlePath = makeBundle(QStringLiteral("ManyPages"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    QStringList expected = {QStringLiteral("document.json"),
                            QStringLiteral("pages/page-1.json"),
                            QStringLiteral("pages/\u7b14\u8bb0 2.json")};
    for (int page = 3; page <= 14; ++page) {
        const QString name = QStringLiteral("pages/page-%1.json").arg(page);
        writeFile(bundlePath + QLatin1Char('/') + name,
                  QByteArray("{\"page\":") + QByteArray::number(page)
                      + QByteArray(",\"strokes\":[]}"));
        expected.append(name);
    }

    // Transfers run several at a time; every file must still arrive, and each
    // one must be counted exactly once.
    const RunResult first = runSync(configFor(server));
    ok &= check(first.summary.success,
                QStringLiteral("upload succeeded: ") + first.summary.error);
    ok &= check(first.summary.uploaded == expected.size(),
                QStringLiteral("every file uploaded once: %1 of %2")
                    .arg(first.summary.uploaded)
                    .arg(expected.size()));
    for (const QString& name : expected) {
        ok &= check(server.has(QStringLiteral("notes/") + documentId + QLatin1Char('/') + name),
                    QStringLiteral("uploaded ") + name);
    }

    ok &= check(server.peakConcurrentRequests() >= 2,
                QStringLiteral("transfers run in parallel (peak %1)")
                    .arg(server.peakConcurrentRequests()));

    // The listing already proves the folders exist, so a rerun must not send
    // another MKCOL for each of them.
    const int mkcolBefore = server.mkcolCount();
    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success && second.summary.uploaded == 0,
                QStringLiteral("rerun is a no-op"));
    ok &= check(server.mkcolCount() == mkcolBefore,
                QStringLiteral("rerun issues no MKCOL for existing folders"));

    resetLocalData();
    const RunResult third = runSync(configFor(server));
    ok &= check(third.summary.success,
                QStringLiteral("download succeeded: ") + third.summary.error);
    ok &= check(third.summary.downloaded == expected.size(),
                QStringLiteral("every file downloaded once: %1 of %2")
                    .arg(third.summary.downloaded)
                    .arg(expected.size()));
    const QString downloaded = bundleWithId(documentId);
    ok &= check(!downloaded.isEmpty(), QStringLiteral("notebook downloaded"));
    for (const QString& name : expected) {
        ok &= check(QFileInfo::exists(downloaded + QLatin1Char('/') + name),
                    QStringLiteral("downloaded ") + name);
    }
    return ok;
}


inline bool testPdfStaysAvailableAfterRoundtrip()
{
    qDebug() << "=== Integration: PDF survives a trip to another device ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("paper.pdf"));
    writeFile(pdfPath, QByteArray("%PDF-1.4\nsurvives the roundtrip\n%%EOF\n"));

    const QString documentId = QStringLiteral("77777777-7777-7777-7777-777777777777");
    const QString bundlePath = makeBundle(QStringLiteral("Portable"), documentId, pdfPath);

    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));

    // The notebook must reference a managed copy, not the user's folder, so the
    // path keeps working when another device rewrites document.json.
    const QString managedPath =
        readJson(bundlePath + QStringLiteral("/document.json"))
            .value(QStringLiteral("pdf_path")).toString();
    ok &= check(QFileInfo(managedPath).absolutePath() == QDir(pdfsDir()).absolutePath(),
                QStringLiteral("pdf_path moved into the managed folder: ") + managedPath);
    ok &= check(QFileInfo::exists(managedPath),
                QStringLiteral("managed PDF copy exists"));

    // Another device syncs its own copy and pushes its absolute path.
    QJsonObject otherDoc = readJson(bundlePath + QStringLiteral("/document.json"));
    otherDoc[QStringLiteral("pdf_path")] =
        QStringLiteral("/storage/emulated/0/SpeedyNote/pdfs/paper.pdf");
    server.putFixture(QStringLiteral("notes/") + documentId
                          + QStringLiteral("/document.json"),
                      QJsonDocument(otherDoc).toJson());

    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success,
                QStringLiteral("second sync succeeded: ") + second.summary.error);
    const QString repaired =
        readJson(bundlePath + QStringLiteral("/document.json"))
            .value(QStringLiteral("pdf_path")).toString();
    ok &= check(repaired != otherDoc.value(QStringLiteral("pdf_path")).toString(),
                QStringLiteral("the other device's path was replaced"));
    ok &= check(QFileInfo::exists(repaired),
                QStringLiteral("repaired pdf_path points at a real file: ") + repaired);

    // Losing the managed copy must re-download it rather than leave the
    // notebook with a dangling reference.
    QFile::remove(repaired);
    const RunResult third = runSync(configFor(server));
    ok &= check(third.summary.success,
                QStringLiteral("third sync succeeded: ") + third.summary.error);
    const QString restored =
        readJson(bundlePath + QStringLiteral("/document.json"))
            .value(QStringLiteral("pdf_path")).toString();
    ok &= check(QFileInfo::exists(restored),
                QStringLiteral("PDF restored from the server: ") + restored);
    ok &= check(third.summary.pdfsDownloaded >= 1,
                QStringLiteral("the missing PDF was downloaded again"));
    return ok;
}


inline bool testCloudPdfFetchRestoresMissingPdf()
{
    qDebug() << "=== Integration: on-demand cloud PDF fetch restores a missing PDF ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("cloud.pdf"));
    const QByteArray pdfBytes("%PDF-1.4\non-demand cloud fetch payload\n%%EOF\n");
    writeFile(pdfPath, pdfBytes);

    const QString documentId = QStringLiteral("99999999-9999-9999-9999-999999999999");
    const QString bundlePath = makeBundle(QStringLiteral("CloudFetch"), documentId, pdfPath);

    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("seed sync succeeded"));
    const QString managedPath =
        readJson(bundlePath + QStringLiteral("/document.json"))
            .value(QStringLiteral("pdf_path")).toString();
    ok &= check(QFileInfo::exists(managedPath),
                QStringLiteral("managed PDF exists after seed sync"));

    const NotebookSyncManifest manifest = NotebookSyncManifest::load(bundlePath);
    ok &= check(manifest.pdfs.size() == 1,
                QStringLiteral("sync.json carries exactly one PDF mapping"));
    if (manifest.pdfs.size() != 1) return false;
    const QString key = manifest.pdfs.constBegin().key();
    const QString remoteName = manifest.pdfs.constBegin().value().remoteName;

    // Manifest key helper: current formats key by source UUID, legacy
    // single-PDF sync.json by "primary".
    ok &= check(cloudPdfManifestKey(manifest, key, key == QStringLiteral("primary")) == key,
                QStringLiteral("modern mapping resolves by source key"));
    {
        NotebookSyncManifest legacy;
        PdfMappingEntry legacyEntry;
        legacyEntry.sourceKey = QStringLiteral("primary");
        legacyEntry.remoteName = remoteName;
        legacy.pdfs.insert(QStringLiteral("primary"), legacyEntry);
        ok &= check(cloudPdfManifestKey(legacy, QStringLiteral("some-uuid"), true)
                        == QStringLiteral("primary"),
                    QStringLiteral("legacy mapping resolves via primary fallback"));
        ok &= check(cloudPdfManifestKey(legacy, QStringLiteral("some-uuid"), false).isEmpty(),
                    QStringLiteral("non-primary source must not borrow the primary mapping"));
        ok &= check(cloudPdfManifestKey(legacy, QStringLiteral("other"), false).isEmpty(),
                    QStringLiteral("unknown source has no manifest key"));
    }

    auto runFetch = [&bundlePath](const WebDavClient::Config& config, bool* finishedOut,
                                  bool* okOut, QMap<QString, QString>* pathsOut,
                                  QString* messageOut) {
        CloudPdfFetcher fetcher;
        QEventLoop loop;
        bool finished = false;
        bool okResult = false;
        bool started = false;
        QMap<QString, QString> paths;
        QString message;
        QObject::connect(&fetcher, &CloudPdfFetcher::finished, &loop,
                         [&](bool ok, const QMap<QString, QString>& p, const QString& m) {
                             finished = true;
                             okResult = ok;
                             paths = p;
                             message = m;
                             loop.quit();
                         });
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        started = fetcher.startWithConfig(bundlePath, config);
        if (!finished && started) loop.exec();
        *finishedOut = finished;
        *okOut = okResult;
        *pathsOut = paths;
        *messageOut = message;
        return started;
    };

    // Losing the managed copy must be recoverable by the on-demand button.
    ok &= check(QFile::remove(managedPath),
                QStringLiteral("managed PDF removed before fetch"));
    {
        bool finished = false, fetchOk = false;
        QMap<QString, QString> paths;
        QString message;
        ok &= check(runFetch(configFor(server), &finished, &fetchOk, &paths, &message),
                    QStringLiteral("fetch started"));
        ok &= check(finished, QStringLiteral("fetch finished"));
        ok &= check(fetchOk, QStringLiteral("fetch reported success: ") + message);
        const QString restored = paths.value(key);
        ok &= check(!restored.isEmpty() && QFileInfo::exists(restored),
                    QStringLiteral("missing PDF was restored: ") + restored);
        ok &= check(readFile(restored) == pdfBytes,
                    QStringLiteral("restored PDF bytes match the original"));
        ok &= check(QDir(pdfsDir()).absoluteFilePath(remoteName)
                        == QFileInfo(restored).absoluteFilePath(),
                    QStringLiteral("restored PDF lives at its managed name"));
        ok &= check(readJson(bundlePath + QStringLiteral("/document.json"))
                            .value(QStringLiteral("pdf_path")).toString()
                        == managedPath,
                    QStringLiteral("fetcher alone leaves document.json to the caller"));
    }

    // When the server no longer has it, report that clearly instead of
    // pretending to have restored something.
    ok &= check(QFile::remove(QDir(pdfsDir()).absoluteFilePath(remoteName)),
                QStringLiteral("managed copy removed for not-on-server case"));
    server.removeFixture(QStringLiteral("pdfs/") + remoteName);
    {
        bool finished = false, fetchOk = false;
        QMap<QString, QString> paths;
        QString message;
        runFetch(configFor(server), &finished, &fetchOk, &paths, &message);
        ok &= check(finished && fetchOk, QStringLiteral("not-on-server fetch finished"));
        ok &= check(paths.value(key).isEmpty(),
                    QStringLiteral("no local path is reported when the cloud copy is gone"));
        ok &= check(message.contains(QStringLiteral("Not on the server")),
                    QStringLiteral("message names the missing server copy: ") + message);
        ok &= check(!QFileInfo::exists(QDir(pdfsDir()).absoluteFilePath(remoteName)),
                    QStringLiteral("no partial PDF was left behind"));
    }
    return ok;
}

inline bool testStalePdfPathIsReboundWithoutDownload()
{
    qDebug() << "=== Integration: stale PDF path is rebound without a download ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("rebind.pdf"));
    writeFile(pdfPath, QByteArray("%PDF-1.4\nrebind without transfer\n%%EOF\n"));

    const QString documentId = QStringLiteral("88888888-8888-8888-8888-888888888888");
    const QString bundlePath = makeBundle(QStringLiteral("Rebind"), documentId, pdfPath);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("initial upload succeeded"));

    const QString documentPath = bundlePath + QStringLiteral("/document.json");
    const QString managedPath = readJson(documentPath)
                                    .value(QStringLiteral("pdf_path")).toString();
    ok &= check(QFileInfo::exists(managedPath), QStringLiteral("managed PDF exists"));

    // Simulate a download that finished but whose document.json rewrite was
    // interrupted, or a manual copy: the file is in place, the reference is not.
    QJsonObject staleDoc = readJson(documentPath);
    staleDoc[QStringLiteral("pdf_path")] =
        QStringLiteral("/old/device/path/rebind.pdf");
    writeFile(documentPath, QJsonDocument(staleDoc).toJson());

    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success,
                QStringLiteral("second sync succeeded: ") + second.summary.error);
    const QString repaired = readJson(documentPath)
                                 .value(QStringLiteral("pdf_path")).toString();
    ok &= check(repaired != staleDoc.value(QStringLiteral("pdf_path")).toString(),
                QStringLiteral("stale pdf_path was replaced"));
    ok &= check(QFileInfo(repaired).absoluteFilePath()
                    == QFileInfo(managedPath).absoluteFilePath(),
                QStringLiteral("pdf_path points at the managed copy again: ") + repaired);
    ok &= check(second.summary.pdfsDownloaded == 0,
                QStringLiteral("no download was needed for a file already on disk"));
    return ok;
}


inline bool testDeletedNotebookGoesToServerTrash()
{
    qDebug() << "=== Integration: deleted notebook is parked in the server trash ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("12121212-1212-1212-1212-121212121212");
    const QString bundlePath = makeBundle(QStringLiteral("Parked"), documentId);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("initial upload succeeded"));
    const QString remoteDir = QStringLiteral("notes/") + documentId;
    ok &= check(server.hasDir(remoteDir), QStringLiteral("remote notebook exists"));

    QDir(bundlePath).removeRecursively();
    const RunResult removed = runSync(configFor(server));
    ok &= check(removed.summary.success,
                QStringLiteral("delete sync succeeded: ") + removed.summary.error);
    ok &= check(!server.hasDir(remoteDir),
                QStringLiteral("notebook removed from notes/"));
    ok &= check(server.hasDir(QStringLiteral("trash")),
                QStringLiteral("trash folder created"));

    // Some entry under trash/ must hold the notebook, so a mistaken deletion can
    // be recovered by moving it back.
    const QStringList parked = server.filesUnder(QStringLiteral("trash"));
    bool found = false;
    for (const QString& path : parked) {
        if (path.contains(documentId)) {
            found = true;
            break;
        }
    }
    ok &= check(found, QStringLiteral("notebook parked under trash/"));

    // Stale entries are pruned automatically; recent ones are kept.
    server.putFixture(QStringLiteral("trash/1_forgotten/pages/page-1.json"), QByteArray("old"));
    const QString recent = QStringLiteral("trash/")
        + QString::number(QDateTime::currentMSecsSinceEpoch()) + QStringLiteral("_recent");
    server.putFixture(recent + QStringLiteral("/pages/page-1.json"), QByteArray("new"));

    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("pruning run succeeded"));
    ok &= check(!server.hasDir(QStringLiteral("trash/1_forgotten")),
                QStringLiteral("expired trash entry pruned"));
    ok &= check(server.hasDir(recent), QStringLiteral("recent trash entry kept"));
    return ok;
}

inline bool testWipedLibraryRestores()
{
    qDebug() << "=== Integration: a wiped library restores instead of deleting ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString idA = QStringLiteral("31313131-3131-3131-3131-313131313131");
    const QString idB = QStringLiteral("41414141-4141-4141-4141-414141414141");
    const QString bundleA = makeBundle(QStringLiteral("WipeA"), idA);
    const QString bundleB = makeBundle(QStringLiteral("WipeB"), idB);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("initial upload succeeded"));

    // A reinstall can drop the data container: the bundles and PDFs vanish while
    // the sync baseline survives. That must not be read as "delete everything".
    QDir(bundleA).removeRecursively();
    QDir(bundleB).removeRecursively();

    const RunResult restored = runSync(configFor(server));
    ok &= check(restored.summary.success,
                QStringLiteral("restore run succeeded: ") + restored.summary.error);
    ok &= check(server.hasDir(QStringLiteral("notes/") + idA)
                    && server.hasDir(QStringLiteral("notes/") + idB),
                QStringLiteral("server copies were not deleted"));
    ok &= check(restored.summary.downloaded > 0,
                QStringLiteral("notebooks downloaded back"));
    ok &= check(!bundleWithId(idA).isEmpty() && !bundleWithId(idB).isEmpty(),
                QStringLiteral("both notebooks are back on disk"));
    ok &= check(!restored.summary.warnings.isEmpty(),
                QStringLiteral("the user is told what happened"));
    return ok;
}


inline bool testFolderLayoutSyncs()
{
    qDebug() << "=== Integration: folder layout travels between devices ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("51515151-5151-5151-5151-515151515151");
    const QString bundlePath = makeBundle(QStringLiteral("Filed"), documentId);
    NotebookLibrary::instance()->addToRecent(bundlePath);
    NotebookLibrary::instance()->createStarredFolder(QStringLiteral("Math"));
    NotebookLibrary::instance()->setStarredFolder(bundlePath, QStringLiteral("Math"));

    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));
    ok &= check(server.has(QStringLiteral("folders.json")),
                QStringLiteral("folder layout uploaded"));
    const QJsonObject layout =
        QJsonDocument::fromJson(server.data(QStringLiteral("folders.json"))).object();
    ok &= check(layout.value(QStringLiteral("assignments")).toObject()
                    .value(documentId).toString() == QStringLiteral("Math"),
                QStringLiteral("assignment uploaded"));

    // A second device starts empty and must end up with the same folder.
    resetLocalData();
    NotebookLibrary::instance()->deleteStarredFolder(QStringLiteral("Math"));

    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success,
                QStringLiteral("second sync succeeded: ") + second.summary.error);
    ok &= check(NotebookLibrary::instance()->starredFolders().contains(QStringLiteral("Math")),
                QStringLiteral("folder created from the server layout"));
    const QString downloaded = bundleWithId(documentId);
    ok &= check(!downloaded.isEmpty(), QStringLiteral("notebook downloaded"));
    QString folder;
    for (const NotebookInfo& info : NotebookLibrary::instance()->recentNotebooks()) {
        if (info.bundlePath == downloaded) {
            folder = info.starredFolder;
        }
    }
    ok &= check(folder == QStringLiteral("Math"),
                QStringLiteral("downloaded notebook filed into its folder: ") + folder);
    return ok;
}


inline bool testFolderAssignmentWithoutLibraryId()
{
    qDebug() << "=== Integration: folder assignment uploads for a notebook without a library id ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    // Older bundles carry no notebook_id, so the library entry has none either.
    // ensureNotebookId() adds one during sync but does not refresh the library,
    // which used to drop the assignment on the floor.
    const QString documentId = QStringLiteral("61616161-6161-6161-6161-616161616161");
    const QString bundlePath =
        QDir(notebooksDir()).absoluteFilePath(QStringLiteral("Legacy.snb"));
    QDir(bundlePath).removeRecursively();
    QDir().mkpath(bundlePath);
    writeFile(bundlePath + QStringLiteral("/document.json"),
              QByteArray("{\"name\":\"Legacy\",\"mode\":\"paged\"}"));
    writeFile(bundlePath + QStringLiteral("/pages/page-1.json"),
              QByteArray("{\"page\":1}"));

    NotebookLibrary::instance()->addToRecent(bundlePath);
    NotebookLibrary::instance()->createStarredFolder(QStringLiteral("Reading"));
    NotebookLibrary::instance()->setStarredFolder(bundlePath,
                                                  QStringLiteral("Reading"));

    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("sync succeeded"));
    const QJsonObject layout =
        QJsonDocument::fromJson(server.data(QStringLiteral("folders.json"))).object();
    const QJsonObject assignments = layout.value(QStringLiteral("assignments")).toObject();
    ok &= check(assignments.size() == 1,
                QStringLiteral("one assignment uploaded, got %1").arg(assignments.size()));
    const QString uploadedId = readJson(bundlePath + QStringLiteral("/document.json"))
                                   .value(QStringLiteral("notebook_id")).toString();
    ok &= check(!uploadedId.isEmpty(), QStringLiteral("notebook got an id"));
    ok &= check(assignments.value(uploadedId).toString() == QStringLiteral("Reading"),
                QStringLiteral("assignment uses the id written to document.json"));
    Q_UNUSED(documentId);
    return ok;
}


inline bool testFolderDeletionPropagates()
{
    qDebug() << "=== Integration: deleting a folder propagates to other devices ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("71717171-7171-7171-7171-717171717171");
    const QString bundlePath = makeBundle(QStringLiteral("Filed"), documentId);
    NotebookLibrary::instance()->addToRecent(bundlePath);
    NotebookLibrary::instance()->createStarredFolder(QStringLiteral("Temporary"));
    NotebookLibrary::instance()->setStarredFolder(bundlePath, QStringLiteral("Temporary"));

    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));
    ok &= check(server.has(QStringLiteral("folders.json")),
                QStringLiteral("layout uploaded"));

    NotebookLibrary::instance()->deleteStarredFolder(QStringLiteral("Temporary"));
    const RunResult afterDelete = runSync(configFor(server));
    ok &= check(afterDelete.summary.success,
                QStringLiteral("delete sync succeeded: ") + afterDelete.summary.error);

    const QJsonObject layout =
        QJsonDocument::fromJson(server.data(QStringLiteral("folders.json"))).object();
    const QJsonArray names = layout.value(QStringLiteral("folders")).toArray();
    bool stillListed = false;
    for (const QJsonValue& value : names) {
        if (value.toString() == QStringLiteral("Temporary")) {
            stillListed = true;
        }
    }
    ok &= check(!stillListed, QStringLiteral("deleted folder removed from the layout"));
    ok &= check(layout.value(QStringLiteral("deleted")).toObject()
                    .contains(QStringLiteral("Temporary")),
                QStringLiteral("tombstone recorded"));

    // A second device must not resurrect it.
    resetLocalData();
    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("second device sync succeeded"));
    ok &= check(!NotebookLibrary::instance()->starredFolders()
                     .contains(QStringLiteral("Temporary")),
                QStringLiteral("deleted folder not recreated on the other device"));
    return ok;
}


inline bool testFolderDeletedBeforeFirstLayoutSync()
{
    qDebug() << "=== Integration: deleting a folder the server still lists ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("81818181-8181-8181-8181-818181818181");
    const QString bundlePath = makeBundle(QStringLiteral("Ghost"), documentId);
    NotebookLibrary::instance()->addToRecent(bundlePath);
    NotebookLibrary::instance()->createStarredFolder(QStringLiteral("GhostFolder"));
    NotebookLibrary::instance()->setStarredFolder(bundlePath,
                                                  QStringLiteral("GhostFolder"));
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));
    ok &= check(server.has(QStringLiteral("folders.json")),
                QStringLiteral("layout uploaded"));

    // The device loses its layout cache (fresh install, or the first run after
    // upgrading) and then deletes the folder. The server still lists it, so a
    // union merge would download it straight back.
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
         + QStringLiteral("/.sync-folders")).removeRecursively();
    NotebookLibrary::instance()->deleteStarredFolder(QStringLiteral("GhostFolder"));

    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success,
                QStringLiteral("delete sync succeeded: ") + second.summary.error);
    ok &= check(!NotebookLibrary::instance()->starredFolders()
                     .contains(QStringLiteral("GhostFolder")),
                QStringLiteral("deleted folder was not downloaded back"));

    const QJsonObject layout =
        QJsonDocument::fromJson(server.data(QStringLiteral("folders.json"))).object();
    const QJsonArray names = layout.value(QStringLiteral("folders")).toArray();
    for (const QJsonValue& value : names) {
        ok &= check(value.toString() != QStringLiteral("GhostFolder"),
                    QStringLiteral("server layout no longer lists the folder"));
    }
    ok &= check(layout.value(QStringLiteral("deleted")).toObject()
                    .contains(QStringLiteral("GhostFolder")),
                QStringLiteral("tombstone uploaded"));

    // Re-creating the name must win over the tombstone that is still on the
    // server, or the folder would keep disappearing on every sync.
    NotebookLibrary::instance()->createStarredFolder(QStringLiteral("GhostFolder"));
    const RunResult third = runSync(configFor(server));
    ok &= check(third.summary.success,
                QStringLiteral("re-create sync succeeded: ") + third.summary.error);
    ok &= check(NotebookLibrary::instance()->starredFolders()
                    .contains(QStringLiteral("GhostFolder")),
                QStringLiteral("re-created folder survived the sync"));
    const QJsonObject afterRevive =
        QJsonDocument::fromJson(server.data(QStringLiteral("folders.json"))).object();
    ok &= check(!afterRevive.value(QStringLiteral("deleted")).toObject()
                     .contains(QStringLiteral("GhostFolder")),
                QStringLiteral("server tombstone dropped for the re-created folder"));
    return ok;
}

inline bool testNestedFoldersTravel()
{
    qDebug() << "=== Integration: nested folders travel and delete as a subtree ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("72727272-7272-7272-7272-727272727272");
    const QString bundlePath = makeBundle(QStringLiteral("Nested"), documentId);
    NotebookLibrary::instance()->addToRecent(bundlePath);
    NotebookLibrary::instance()->createStarredFolder(QStringLiteral("Study"));
    NotebookLibrary::instance()->createStarredFolder(QStringLiteral("Study/Algebra"));
    NotebookLibrary::instance()->setStarredFolder(bundlePath,
                                                  QStringLiteral("Study/Algebra"));

    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));

    // A second device must see the same tree, not a flattened name.
    resetLocalData();
    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("second sync succeeded"));
    ok &= check(NotebookLibrary::instance()->starredFolders()
                    .contains(QStringLiteral("Study")),
                QStringLiteral("parent folder downloaded"));
    ok &= check(NotebookLibrary::instance()->starredFolders()
                    .contains(QStringLiteral("Study/Algebra")),
                QStringLiteral("child folder downloaded"));
    QString folder;
    const QString downloaded = bundleWithId(documentId);
    for (const NotebookInfo& info : NotebookLibrary::instance()->recentNotebooks()) {
        if (info.bundlePath == downloaded) {
            folder = info.starredFolder;
        }
    }
    ok &= check(folder == QStringLiteral("Study/Algebra"),
                QStringLiteral("note filed into the nested folder: ") + folder);

    // Deleting the parent takes the whole subtree away everywhere.
    NotebookLibrary::instance()->deleteStarredFolder(QStringLiteral("Study"));
    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("delete sync succeeded"));
    const QJsonObject layout =
        QJsonDocument::fromJson(server.data(QStringLiteral("folders.json"))).object();
    const QJsonArray names = layout.value(QStringLiteral("folders")).toArray();
    for (const QJsonValue& value : names) {
        ok &= check(!value.toString().startsWith(QStringLiteral("Study")),
                    QStringLiteral("server layout dropped the subtree: ") + value.toString());
    }

    resetLocalData();
    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("third sync succeeded"));
    ok &= check(!NotebookLibrary::instance()->starredFolders()
                     .contains(QStringLiteral("Study/Algebra")),
                QStringLiteral("child folder does not come back on a new device"));
    return ok;
}

inline bool testAppDeletionBeatsWipeProtection()
{
    qDebug() << "=== Integration: deleting a whole batch in the app deletes it on the server ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString first = QStringLiteral("91919191-9191-9191-9191-919191919191");
    const QString second = QStringLiteral("92929292-9292-9292-9292-929292929292");
    const QString firstPath = makeBundle(QStringLiteral("First"), first);
    const QString secondPath = makeBundle(QStringLiteral("Second"), second);
    NotebookLibrary::instance()->addToRecent(firstPath);
    NotebookLibrary::instance()->addToRecent(secondPath);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));
    ok &= check(bundleWithId(first).isEmpty() == false,
                QStringLiteral("first notebook uploaded"));

    // Delete both in the app (the library records the ids) and remove the files,
    // the same way Launcher::deleteNotebooks does.
    for (const QString& bundle : {firstPath, secondPath}) {
        const QString id =
            readJson(bundle + QStringLiteral("/document.json"))
                .value(QStringLiteral("notebook_id")).toString();
        NotebookLibrary::instance()->recordNotebookDeletion(id);
        NotebookLibrary::instance()->removeFromRecent(bundle);
        QDir(bundle).removeRecursively();
    }

    const RunResult second2 = runSync(configFor(server));
    ok &= check(second2.summary.success,
                QStringLiteral("delete sync succeeded: ") + second2.summary.error);
    ok &= check(second2.summary.deletedRemote == 2,
                QStringLiteral("both notebooks removed from the server, got %1")
                    .arg(second2.summary.deletedRemote));
    ok &= check(bundleWithId(first).isEmpty() && bundleWithId(second).isEmpty(),
                QStringLiteral("nothing was downloaded back"));
    ok &= check(NotebookLibrary::instance()->deletedNotebookIds().isEmpty(),
                QStringLiteral("deletion records cleared after the sync"));
    return ok;
}

inline bool testWipeProtectionStillRestores()
{
    qDebug() << "=== Integration: a library that vanishes on disk is still restored ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString first = QStringLiteral("93939393-9393-9393-9393-939393939393");
    const QString second = QStringLiteral("94949494-9494-9494-9494-949494949494");
    const QString firstPath = makeBundle(QStringLiteral("WipeOne"), first);
    const QString secondPath = makeBundle(QStringLiteral("WipeTwo"), second);
    NotebookLibrary::instance()->addToRecent(firstPath);
    NotebookLibrary::instance()->addToRecent(secondPath);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));

    // Files disappear without the app recording a delete, so this is the case
    // the protection exists for.
    QDir(firstPath).removeRecursively();
    QDir(secondPath).removeRecursively();
    NotebookLibrary::instance()->removeFromRecent(firstPath);
    NotebookLibrary::instance()->removeFromRecent(secondPath);

    const RunResult restored = runSync(configFor(server));
    ok &= check(restored.summary.success,
                QStringLiteral("restore sync succeeded: ") + restored.summary.error);
    ok &= check(restored.summary.deletedRemote == 0,
                QStringLiteral("server copies were kept"));
    ok &= check(!bundleWithId(first).isEmpty() && !bundleWithId(second).isEmpty(),
                QStringLiteral("both notebooks were downloaded back"));
    return ok;
}

inline bool testLibraryAdoptsOrphanedBundle()
{
    qDebug() << "=== Integration: a bundle on disk with no library entry is adopted ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("95959595-9595-9595-9595-959595959595");
    const QString bundlePath = makeBundle(QStringLiteral("Orphan"), documentId);
    NotebookLibrary::instance()->addToRecent(bundlePath);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("first sync succeeded"));

    // What an iPadOS reinstall looks like: the notebook folder survives, the
    // library file does not.
    NotebookLibrary::instance()->removeFromRecent(bundlePath);
    ok &= check(NotebookLibrary::instance()->recentNotebooks().isEmpty(),
                QStringLiteral("library is empty again"));

    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success,
                QStringLiteral("repair sync succeeded: ") + second.summary.error);
    bool found = false;
    for (const NotebookInfo& info : NotebookLibrary::instance()->recentNotebooks()) {
        if (QFileInfo(info.bundlePath).absoluteFilePath()
            == QFileInfo(bundlePath).absoluteFilePath()) {
            found = true;
        }
    }
    ok &= check(found, QStringLiteral("bundle was added back to the library"));
    ok &= check(second.summary.uploaded == 0,
                QStringLiteral("nothing was re-uploaded, got %1")
                    .arg(second.summary.uploaded));
    return ok;
}

inline bool testPdfLibraryFindsOrphans()
{
    qDebug() << "=== Integration: unused PDFs can be moved to trash/pdfs ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("keep.pdf"));
    writeFile(pdfPath, QByteArray("%PDF-1.4\npdf library test\n%%EOF\n"));

    const QString documentId = QStringLiteral("96969696-9696-9696-9696-969696969696");
    const QString bundlePath = makeBundle(QStringLiteral("WithPdf"), documentId, pdfPath);
    NotebookLibrary::instance()->addToRecent(bundlePath);

    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("upload succeeded"));
    const QStringList remotePdfs = server.filesUnder(QStringLiteral("pdfs"));
    ok &= check(remotePdfs.size() == 1,
                QStringLiteral("one PDF on the server, got %1").arg(remotePdfs.size()));
    if (remotePdfs.isEmpty()) {
        return false;
    }
    const QString remoteName =
        QFileInfo(remotePdfs.first()).fileName();

    // While the notebook exists the PDF counts as used.
    QHash<QString, Sync::PdfReference> refs =
        Sync::countPdfReferences(NotebookLibrary::instance()->recentNotebooks());
    ok &= check(refs.value(remoteName).count == 1,
                QStringLiteral("referenced once while the notebook exists"));

    // Delete the notebook in the app: the PDF is now unused but stays on the
    // server, which is what the PDF library surfaces.
    NotebookLibrary::instance()->recordNotebookDeletion(documentId);
    NotebookLibrary::instance()->removeFromRecent(bundlePath);
    QDir(bundlePath).removeRecursively();
    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("delete sync succeeded"));
    ok &= check(server.has(QStringLiteral("pdfs/") + remoteName),
                QStringLiteral("PDF is kept after the notebook is deleted"));

    refs = Sync::countPdfReferences(NotebookLibrary::instance()->recentNotebooks());
    ok &= check(refs.value(remoteName).count == 0,
                QStringLiteral("no notebook references it any more"));

    // Moving it parks the file under trash/pdfs/ (no trailing slash: servers
    // reject MOVE with one for a file).
    Sync::WebDavClient client;
    client.setConfig(configFor(server));
    const QString parked = QStringLiteral("trash/pdfs/1_") + remoteName;
    QEventLoop loop;
    bool moved = false;
    client.makeCollection(QStringLiteral("trash/pdfs"), [&](bool, const QString&, int) {
        client.moveFile(QStringLiteral("pdfs/") + remoteName, parked,
                        [&](bool okMove, const QString& error, int) {
            moved = okMove;
            if (!okMove) {
                qDebug() << "move failed:" << error;
            }
            loop.quit();
        });
    });
    QTimer::singleShot(10000, &loop, [&loop]() { loop.quit(); });
    loop.exec();

    ok &= check(moved, QStringLiteral("PDF moved to trash/pdfs"));
    ok &= check(!server.has(QStringLiteral("pdfs/") + remoteName),
                QStringLiteral("PDF gone from pdfs/"));
    ok &= check(server.has(parked), QStringLiteral("PDF parked in trash/pdfs/"));
    return ok;
}

inline bool testEmptyRemotePdfIsRepaired()
{
    qDebug() << "=== Integration: a 0-byte PDF on the server is fixed, not copied ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("big.pdf"));
    writeFile(pdfPath, QByteArray("%PDF-1.4\npdf body that must survive\n%%EOF\n"));

    const QString documentId = QStringLiteral("97979797-9797-9797-9797-979797979797");
    const QString bundlePath = makeBundle(QStringLiteral("WithBrokenPdf"), documentId, pdfPath);
    NotebookLibrary::instance()->addToRecent(bundlePath);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("upload succeeded"));

    const QStringList pdfs = server.filesUnder(QStringLiteral("pdfs"));
    ok &= check(pdfs.size() == 1, QStringLiteral("one PDF uploaded"));
    if (pdfs.isEmpty()) {
        return false;
    }
    const QString remotePath = pdfs.first();

    // Simulate the corrupted copy seen in the wild: empty file on the server.
    server.putFixture(remotePath, QByteArray());
    ok &= check(server.data(remotePath).isEmpty(), QStringLiteral("server copy is empty"));

    const RunResult repaired = runSync(configFor(server));
    ok &= check(repaired.summary.success,
                QStringLiteral("repair sync succeeded: ") + repaired.summary.error);
    ok &= check(server.data(remotePath).size() > 0,
                QStringLiteral("empty server copy was uploaded again"));
    ok &= check(repaired.summary.pdfsUploaded >= 1,
                QStringLiteral("the repair counted as an upload"));
    return ok;
}

inline bool testRemoteEditPullsDown()
{
    qDebug() << "=== Integration: remote edit downloads ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("22222222-2222-2222-2222-222222222222");
    const QString bundlePath = makeBundle(QStringLiteral("RemoteEdit"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    ok &= check(runSync(configFor(server)).summary.success, QStringLiteral("initial upload succeeded"));

    const QByteArray remoteContent("{\"page\":1,\"editedRemotely\":true}");
    server.putFixture(QStringLiteral("notes/") + documentId + QStringLiteral("/pages/page-1.json"),
                      remoteContent);

    const RunResult result = runSync(configFor(server));
    ok &= check(result.summary.success,
                QStringLiteral("pull sync succeeded: ") + result.summary.error);
    ok &= check(result.summary.downloaded >= 1, QStringLiteral("remote edit downloaded"));
    ok &= check(result.summary.uploaded == 0, QStringLiteral("unchanged files not re-uploaded"));
    ok &= check(readFile(bundlePath + QStringLiteral("/pages/page-1.json")) == remoteContent,
                QStringLiteral("local file matches the server content"));
    return ok;
}

inline bool testRenamedTitlePropagatesToLibrary()
{
    qDebug() << "=== Integration: renamed title propagates to library ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("44444444-4444-4444-4444-444444444444");
    const QString bundlePath = makeBundle(QStringLiteral("OldTitle"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));

    // The library records the original name, like an iPad that already has the
    // notebook in its launcher before the rename happens on another device.
    NotebookLibrary::instance()->addToRecent(bundlePath);
    auto nameInLibrary = [&bundlePath]() -> QString {
        for (const NotebookInfo& info : NotebookLibrary::instance()->recentNotebooks()) {
            if (info.bundlePath == bundlePath) {
                return info.name;
            }
        }
        return QString();
    };
    ok &= check(nameInLibrary() == QStringLiteral("OldTitle"),
                QStringLiteral("library starts with the original name"));

    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("initial upload succeeded"));

    // Another device renames the notebook: document.json's "name" changes and
    // is uploaded. The page content stays byte-identical, so the only thing
    // that must change on this device is the displayed name.
    const QByteArray remoteManifest =
        server.data(QStringLiteral("notes/") + documentId + QStringLiteral("/document.json"));
    QJsonDocument remoteDoc = QJsonDocument::fromJson(remoteManifest);
    QJsonObject remoteObj = remoteDoc.object();
    remoteObj[QStringLiteral("name")] = QStringLiteral("NewTitle");
    remoteDoc.setObject(remoteObj);
    server.putFixture(QStringLiteral("notes/") + documentId + QStringLiteral("/document.json"),
                      remoteDoc.toJson(QJsonDocument::Indented));

    const RunResult result = runSync(configFor(server));
    ok &= check(result.summary.success,
                QStringLiteral("rename sync succeeded: ") + result.summary.error);
    ok &= check(result.summary.downloaded >= 1,
                QStringLiteral("renamed document.json downloaded"));
    ok &= check(readJson(bundlePath + QStringLiteral("/document.json"))
                    .value(QStringLiteral("name"))
                    .toString() == QStringLiteral("NewTitle"),
                QStringLiteral("local manifest carries the new name"));
    ok &= check(nameInLibrary() == QStringLiteral("NewTitle"),
                QStringLiteral("library display name refreshed to the new name"));
    return ok;
}

inline bool testConflictKeepBoth()
{
    qDebug() << "=== Integration: conflict resolved by keeping both ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("33333333-3333-3333-3333-333333333333");
    const QString bundlePath = makeBundle(QStringLiteral("Conflict"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    ok &= check(runSync(configFor(server)).summary.success, QStringLiteral("initial upload succeeded"));

    const QByteArray localContent("{\"page\":1,\"side\":\"local\"}");
    const QByteArray remoteContent("{\"page\":1,\"side\":\"remote\"}");
    writeFile(bundlePath + QStringLiteral("/pages/page-1.json"), localContent);
    server.putFixture(QStringLiteral("notes/") + documentId + QStringLiteral("/pages/page-1.json"),
                      remoteContent);

    const RunResult result = runSync(configFor(server), chooseAll(ConflictChoice::KeepBoth));
    ok &= check(result.finished && !result.timedOut, QStringLiteral("conflict sync finished"));
    ok &= check(result.conflicts.size() == 1, QStringLiteral("one conflict reported"));
    ok &= check(result.summary.conflictsResolved == 1, QStringLiteral("conflict resolved"));
    ok &= check(localBundles().size() == 2, QStringLiteral("server copy kept next to the original"));
    ok &= check(readFile(bundlePath + QStringLiteral("/pages/page-1.json")) == localContent,
                QStringLiteral("original keeps the local content"));
    ok &= check(server.data(QStringLiteral("notes/") + documentId
                            + QStringLiteral("/pages/page-1.json"))
                == localContent,
                QStringLiteral("server now holds the local version"));

    QString serverCopyId;
    for (const QString& entry : localBundles()) {
        const QString path = QDir(notebooksDir()).absoluteFilePath(entry);
        const QJsonObject doc = readJson(path + QStringLiteral("/document.json"));
        const QString id = doc.value(QStringLiteral("notebook_id")).toString();
        if (id == documentId) {
            continue;
        }
        serverCopyId = id;
        ok &= check(doc.value(QStringLiteral("name")).toString().contains(
                        QStringLiteral("server copy")),
                    QStringLiteral("copy is labelled as a server copy"));
        ok &= check(readFile(path + QStringLiteral("/pages/page-1.json")) == remoteContent,
                    QStringLiteral("copy contains the server content"));
    }
    ok &= check(!serverCopyId.isEmpty() && serverCopyId != documentId,
                QStringLiteral("copy has a new notebook id"));
    return ok;
}

inline bool testConflictKeepRemote()
{
    qDebug() << "=== Integration: conflict resolved by keeping the server ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("44444444-4444-4444-4444-444444444444");
    const QString bundlePath = makeBundle(QStringLiteral("KeepRemote"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    ok &= check(runSync(configFor(server)).summary.success, QStringLiteral("initial upload succeeded"));

    writeFile(bundlePath + QStringLiteral("/pages/page-1.json"), QByteArray("{\"side\":\"local\"}"));
    const QByteArray remoteContent("{\"side\":\"remote\"}");
    server.putFixture(QStringLiteral("notes/") + documentId + QStringLiteral("/pages/page-1.json"),
                      remoteContent);

    const RunResult result = runSync(configFor(server), chooseAll(ConflictChoice::KeepRemote));
    ok &= check(result.finished && !result.timedOut, QStringLiteral("conflict sync finished"));
    ok &= check(result.summary.conflictsResolved == 1, QStringLiteral("conflict resolved"));
    ok &= check(localBundles().size() == 1, QStringLiteral("no extra notebook created"));
    ok &= check(readFile(bundlePath + QStringLiteral("/pages/page-1.json")) == remoteContent,
                QStringLiteral("local file replaced by the server content"));
    ok &= check(server.data(QStringLiteral("notes/") + documentId
                            + QStringLiteral("/pages/page-1.json"))
                == remoteContent,
                QStringLiteral("server content untouched"));
    return ok;
}

inline bool testAuthFailure()
{
    qDebug() << "=== Integration: authentication failure ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    server.requireAuth(QStringLiteral("alice"), QStringLiteral("secret"));
    resetLocalData();
    makeBundle(QStringLiteral("Auth"), QStringLiteral("55555555-5555-5555-5555-555555555555"));

    const RunResult result = runSync(configFor(server, QStringLiteral("alice"),
                                               QStringLiteral("wrong-password")));
    bool ok = check(result.finished && !result.timedOut, QStringLiteral("sync finished"));
    ok &= check(!result.summary.success, QStringLiteral("sync reports failure"));
    ok &= check(!result.summary.error.isEmpty(), QStringLiteral("failure carries a message"));
    ok &= check(localBundles().size() == 1, QStringLiteral("local notebook untouched"));
    return ok;
}

inline bool testHostilePdfReference()
{
    qDebug() << "=== Integration: hostile PDF reference is ignored ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("66666666-6666-6666-6666-666666666666");
    const QString remoteDir = QStringLiteral("notes/") + documentId + QLatin1Char('/');
    server.putFixture(remoteDir + QStringLiteral("document.json"),
                      QByteArray("{\"name\":\"Hostile\",\"notebook_id\":\"")
                          + documentId.toUtf8() + QByteArray("\",\"mode\":\"paged\"}"));
    server.putFixture(remoteDir + QStringLiteral("pages/page-1.json"), QByteArray("{\"page\":1}"));
    server.putFixture(remoteDir + QStringLiteral("sync.json"),
                      QByteArray("{\"format\":1,\"document_id\":\"") + documentId.toUtf8()
                          + QByteArray("\",\"pdfs\":{\"primary\":{\"remote_name\":"
                                       "\"../escaped.pdf\",\"sha256\":\"deadbeef\","
                                       "\"size\":1,\"file_name\":\"escaped.pdf\"}}}"));

    const RunResult result = runSync(configFor(server));
    bool ok = check(result.finished && !result.timedOut, QStringLiteral("sync finished"));
    ok &= check(result.summary.success,
                QStringLiteral("notebook still downloads: ") + result.summary.error);
    ok &= check(!bundleWithId(documentId).isEmpty(), QStringLiteral("notebook downloaded"));
    const QString escaped = QFileInfo(pdfsDir()).absolutePath() + QStringLiteral("/escaped.pdf");
    ok &= check(!QFileInfo::exists(escaped), QStringLiteral("no file written outside the pdfs folder"));

    bool warned = false;
    for (const QString& warning : result.summary.warnings) {
        if (warning.contains(QStringLiteral("unsafe"), Qt::CaseInsensitive)) {
            warned = true;
        }
    }
    ok &= check(warned, QStringLiteral("unsafe PDF reference reported as a warning"));
    return ok;
}

inline bool testHostileRemotePath()
{
    qDebug() << "=== Integration: hostile remote path is ignored ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("77777777-7777-7777-7777-777777777777");
    makeBundle(QStringLiteral("HostilePath"), documentId);
    bool ok = check(runSync(configFor(server)).summary.success,
                    QStringLiteral("initial upload succeeded"));
    server.addHostileListing(QStringLiteral("notes/") + documentId
                             + QStringLiteral("/../../escaped.json"));

    resetLocalData();
    const RunResult result = runSync(configFor(server));
    ok &= check(result.finished && !result.timedOut, QStringLiteral("sync finished"));
    ok &= check(result.summary.success,
                QStringLiteral("notebook still downloads: ") + result.summary.error);
    ok &= check(!bundleWithId(documentId).isEmpty(), QStringLiteral("notebook downloaded"));

    const QString appData = QFileInfo(notebooksDir()).absolutePath();
    const QString escapedOutside =
        QDir(notebooksDir()).absoluteFilePath(QStringLiteral("../escaped.json"));
    ok &= check(!QFileInfo::exists(appData + QStringLiteral("/escaped.json")),
                QStringLiteral("no file escaped the notebooks folder"));
    ok &= check(!QFileInfo::exists(escapedOutside),
                QStringLiteral("no file escaped into the app data folder"));

    bool warned = false;
    for (const QString& warning : result.summary.warnings) {
        if (warning.contains(QStringLiteral("unsafe"), Qt::CaseInsensitive)) {
            warned = true;
        }
    }
    ok &= check(warned, QStringLiteral("unsafe remote path reported as a warning"));
    return ok;
}

inline bool testFailedUploadRetries()
{
    qDebug() << "=== Integration: failed upload retries on the next run ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("88888888-8888-8888-8888-888888888888");
    const QString bundlePath = makeBundle(QStringLiteral("Retry"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    writeFile(bundlePath + QStringLiteral("/pages/page-2.json"), QByteArray("{\"page\":2}"));
    server.failNextPut(QStringLiteral("notes/") + documentId + QStringLiteral("/pages/page-2.json"));

    const RunResult first = runSync(configFor(server));
    ok &= check(first.finished && !first.timedOut, QStringLiteral("first sync finished"));
    ok &= check(!server.has(QStringLiteral("notes/") + documentId
                            + QStringLiteral("/pages/page-2.json")),
                QStringLiteral("failed upload is missing on the server"));
    ok &= check(!first.summary.warnings.isEmpty(), QStringLiteral("failure reported as a warning"));

    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success,
                QStringLiteral("retry succeeded: ") + second.summary.error);
    ok &= check(server.has(QStringLiteral("notes/") + documentId
                           + QStringLiteral("/pages/page-2.json")),
                QStringLiteral("retry uploaded the missing file"));
    ok &= check(server.data(QStringLiteral("notes/") + documentId
                            + QStringLiteral("/pages/page-2.json"))
                == QByteArray("{\"page\":2}"),
                QStringLiteral("retried file has the right content"));

    const RunResult third = runSync(configFor(server));
    ok &= check(third.summary.success && third.summary.uploaded == 0,
                QStringLiteral("converged run uploads nothing"));
    return ok;
}

inline bool testFailedDeleteRetries()
{
    qDebug() << "=== Integration: failed remote delete retries and is not resurrected ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("99999999-9999-9999-9999-999999999999");
    const QString bundlePath = makeBundle(QStringLiteral("DeleteRetry"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    ok &= check(runSync(configFor(server)).summary.success, QStringLiteral("initial upload succeeded"));
    ok &= check(server.hasDir(QStringLiteral("notes/") + documentId),
                QStringLiteral("remote notebook exists"));

    QDir(bundlePath).removeRecursively();
    const QString remoteDir = QStringLiteral("notes/") + documentId;
    server.failNextDelete(remoteDir);

    const RunResult second = runSync(configFor(server));
    ok &= check(second.finished && !second.timedOut, QStringLiteral("delete sync finished"));
    ok &= check(server.hasDir(remoteDir), QStringLiteral("delete failure left the server copy"));
    ok &= check(localBundles().isEmpty(), QStringLiteral("notebook not resurrected locally"));

    const RunResult third = runSync(configFor(server));
    ok &= check(third.summary.success,
                QStringLiteral("delete retry succeeded: ") + third.summary.error);
    ok &= check(!server.hasDir(remoteDir), QStringLiteral("remote notebook deleted on retry"));
    ok &= check(localBundles().isEmpty(), QStringLiteral("no local notebook reappeared"));
    return ok;
}

inline bool testCrossHostRedirectRejected()
{
    qDebug() << "=== Integration: cross-host redirect is rejected ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();
    makeBundle(QStringLiteral("Redirect"), QStringLiteral("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"));
    server.redirectNextRequestTo(QUrl(QStringLiteral("http://example.invalid/dav/")));

    const RunResult result = runSync(configFor(server));
    bool ok = check(result.finished && !result.timedOut, QStringLiteral("sync finished"));
    ok &= check(!result.summary.success, QStringLiteral("redirect aborts the sync"));
    ok &= check(!result.summary.error.isEmpty(), QStringLiteral("redirect failure has a message"));
    return ok;
}

inline bool testRemoteDeleteRemovesLocal()
{
    qDebug() << "=== Integration: remote deletion removes the local notebook ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("dededede-dede-dede-dede-dededededede");
    const QString bundlePath = makeBundle(QStringLiteral("RemoteDelete"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    ok &= check(runSync(configFor(server)).summary.success,
                QStringLiteral("initial upload succeeded"));

    // The server copy disappears while the local copy is untouched.
    server.removeFixture(QStringLiteral("notes/") + documentId);
    ok &= check(!server.hasDir(QStringLiteral("notes/") + documentId),
                QStringLiteral("remote notebook removed"));

    const RunResult result = runSync(configFor(server));
    ok &= check(result.summary.success,
                QStringLiteral("sync succeeded: ") + result.summary.error);
    ok &= check(result.summary.deletedLocal == 1, QStringLiteral("local copy deleted"));
    ok &= check(!QDir(bundlePath).exists(),
                QStringLiteral("local bundle is gone from its folder"));
    return ok;
}

inline bool testAutoSyncAfterSave()
{
    qDebug() << "=== Integration: saving a notebook triggers a sync ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("f0f0f0f0-f0f0-f0f0-f0f0-f0f0f0f0f0f0");
    const QString bundlePath = makeBundle(QStringLiteral("AutoSave"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("local bundle created"));
    NotebookLibrary::instance()->addToRecent(bundlePath);

    WebDavSettings settings;
    settings.enabled = true;
    settings.url = server.baseUrl();
    settings.allowInsecure = true;
    settings.syncAfterChanges = true;
    settings.syncOnStartup = false;
    settings.intervalMinutes = 0;
    auto* manager = WebDavSyncManager::instance();
    manager->saveSettings(settings);

    QEventLoop loop;
    SyncSummary summary;
    bool finished = false;
    QObject::connect(manager, &WebDavSyncManager::syncFinished, &loop,
                     [&summary, &finished, &loop](const SyncSummary& result) {
                         // Ignore the immediate error we would emit if the
                         // manager refused the run.
                         summary = result;
                         finished = true;
                         loop.quit();
                     });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&loop]() { loop.quit(); });
    // Debounce (15 s) plus transfer time.
    timeout.start(40000);

    NotebookLibrary::instance()->notifyNotebookSaved(bundlePath);
    if (!finished) {
        loop.exec();
    }

    ok &= check(finished, QStringLiteral("automatic sync ran after the save"));
    ok &= check(summary.success,
                QStringLiteral("automatic sync succeeded: ") + summary.error);
    ok &= check(server.has(QStringLiteral("notes/") + documentId
                           + QStringLiteral("/document.json")),
                QStringLiteral("saved notebook reached the server without pressing Sync"));

    // Leave the singleton disabled so later tests are unaffected.
    manager->saveSettings(WebDavSettings());
    return ok;
}

inline bool testConcurrentNotebookPlans()
{
    qDebug() << "=== Integration: notebook plans run through one concurrent pool ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();
    server.setResponseDelayMs(25);

    const int count = 6;
    for (int i = 0; i < count; ++i) {
        const QString id = QStringLiteral("c%1-0000-0000-0000-%2")
                               .arg(i, 7, 10, QLatin1Char('0'))
                               .arg(i, 12, 10, QLatin1Char('0'));
        const QString bundle = makeBundle(QStringLiteral("Parallel %1").arg(i), id);
        if (!check(!bundle.isEmpty(), QStringLiteral("parallel bundle created"))) {
            return false;
        }
    }

    const RunResult first = runSync(configFor(server), Resolver(), 30000);
    bool ok = check(first.summary.success,
                    QStringLiteral("parallel upload succeeded: ") + first.summary.error);
    ok &= check(first.summary.uploaded == count * 3,
                QStringLiteral("all files uploaded: %1").arg(first.summary.uploaded));
    // Several notebooks and their folders now share the pool, so more than one
    // request per notebook batch is in flight at the same time.
    ok &= check(server.peakConcurrentRequests() >= 5,
                QStringLiteral("pool kept many requests in flight (peak %1)")
                    .arg(server.peakConcurrentRequests()));

    const RunResult second = runSync(configFor(server), Resolver(), 30000);
    ok &= check(second.summary.success && second.summary.uploaded == 0
                    && second.summary.downloaded == 0,
                QStringLiteral("parallel rerun is a no-op"));
    return ok;
}

inline bool testBaselineSkipsPropfind()
{
    qDebug() << "=== Integration: baseline refresh does not PROPFIND after upload ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("d0000000-0000-0000-0000-000000000001");
    const QString bundlePath = makeBundle(QStringLiteral("Baseline"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("bundle created"));

    const RunResult first = runSync(configFor(server));
    ok &= check(first.summary.success,
                QStringLiteral("upload succeeded: ") + first.summary.error);
    // stat + notes listing (404) + pdfs listing (404) + trash listing (404);
    // the old engine added a recursive PROPFIND for the notebook folder after
    // the upload.
    ok &= check(server.propfindCount() == 4,
                QStringLiteral("upload listing only issued %1 PROPFINDs")
                    .arg(server.propfindCount()));

    // Touch one page and sync again: an Update plan should rely on the PUT
    // response identity and the startup listing instead of re-listing the
    // notebook folder after uploading.
    writeFile(bundlePath + QStringLiteral("/pages/page-1.json"),
              QByteArray("{\"page\":1,\"strokes\":[{\"changed\":true}]}"));
    server.resetCounters();
    const RunResult second = runSync(configFor(server));
    ok &= check(second.summary.success && second.summary.uploaded == 1,
                QStringLiteral("single-file update uploaded: %1")
                    .arg(second.summary.uploaded));
    // stat + recursive notes tree (notes, notebook folder, pages) + pdfs 404 +
    // trash 404.
    ok &= check(server.propfindCount() == 6,
                QStringLiteral("update issued %1 PROPFINDs, expected 6")
                    .arg(server.propfindCount()));

    server.resetCounters();
    const RunResult third = runSync(configFor(server));
    ok &= check(third.summary.success && third.summary.uploaded == 0,
                QStringLiteral("converged run uploads nothing"));
    ok &= check(server.propfindCount() == 6,
                QStringLiteral("no-op listing issued %1 PROPFINDs")
                    .arg(server.propfindCount()));
    return ok;
}

inline bool testThrottledUploadRetries()
{
    qDebug() << "=== Integration: 503 on PUT backs off and retries on the next run ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    const QString documentId = QStringLiteral("e0000000-0000-0000-0000-000000000001");
    const QString bundlePath = makeBundle(QStringLiteral("Throttled"), documentId);
    bool ok = check(!bundlePath.isEmpty(), QStringLiteral("bundle created"));
    const QString rel = QStringLiteral("pages/page-2.json");
    writeFile(bundlePath + QLatin1Char('/') + rel, QByteArray("{\"page\":2}"));
    server.failNextPutWithStatus(QStringLiteral("notes/") + documentId + QLatin1Char('/') + rel,
                                 503);

    const RunResult first = runSync(configFor(server), Resolver(), 30000);
    ok &= check(first.finished && !first.timedOut, QStringLiteral("throttled sync finished"));
    ok &= check(!server.has(QStringLiteral("notes/") + documentId + QLatin1Char('/') + rel),
                QStringLiteral("throttled PUT left the file missing"));
    ok &= check(!first.summary.warnings.isEmpty(),
                QStringLiteral("throttle reported as a warning"));

    const RunResult second = runSync(configFor(server), Resolver(), 30000);
    ok &= check(second.summary.success,
                QStringLiteral("retry succeeded: ") + second.summary.error);
    ok &= check(server.has(QStringLiteral("notes/") + documentId + QLatin1Char('/') + rel),
                QStringLiteral("retry uploaded the throttled file"));

    const RunResult third = runSync(configFor(server), Resolver(), 30000);
    ok &= check(third.summary.success && third.summary.uploaded == 0,
                QStringLiteral("converged run uploads nothing"));
    return ok;
}

inline bool testSyncLatencyBenchmark()
{
    qDebug() << "=== Integration: many-notebook + large-PDF latency benchmark ===";
    SyncTest::WebDavTestServer server;
    if (!check(server.listen(), QStringLiteral("test server listens"))) {
        return false;
    }
    resetLocalData();

    // Artificial think time on every request so serial waiting dominates the
    // same way it does on a real WebDAV server. The numbers below are printed
    // for before/after comparisons of the sync engine's concurrency work.
    const int delayMs = 12;
    server.setResponseDelayMs(delayMs);

    QTemporaryDir sourceDir;
    const QString pdfPath = sourceDir.filePath(QStringLiteral("bench.pdf"));
    QByteArray pdfBytes;
    pdfBytes.reserve(1024 * 1024);
    pdfBytes.append("%PDF-1.4\n");
    for (int i = 0; i < 1024 * 1024 - 9; ++i) {
        pdfBytes.append(char('A' + (i % 26)));
    }
    writeFile(pdfPath, pdfBytes);

    const int notebookCount = 20;
    const int filesPerNotebook = 5;  // document.json, 3 pages, sync.json
    QStringList ids;
    for (int i = 0; i < notebookCount; ++i) {
        const QString id = QStringLiteral("b%1-0000-0000-0000-%2")
                               .arg(i, 7, 10, QLatin1Char('0'))
                               .arg(i, 12, 10, QLatin1Char('0'));
        ids.append(id);
        const QString bundlePath = makeBundle(QStringLiteral("Bench %1").arg(i), id, pdfPath);
        if (!check(!bundlePath.isEmpty(), QStringLiteral("bench bundle created"))) {
            return false;
        }
        for (int page = 3; page <= 3; ++page) {
            writeFile(bundlePath + QStringLiteral("/pages/page-%1.json").arg(page),
                      QByteArray("{\"page\":3,\"strokes\":[]}"));
        }
    }

    QElapsedTimer timer;
    timer.start();
    const RunResult upload = runSync(configFor(server), Resolver(), 60000);
    const qint64 uploadMs = timer.elapsed();
    const int uploadRequests = server.requestCount();
    const int uploadPeak = server.peakConcurrentRequests();
    const int uploadMkcol = server.mkcolCount();
    bool ok = check(upload.summary.success,
                    QStringLiteral("bench upload succeeded: ") + upload.summary.error);
    ok &= check(upload.summary.uploaded == notebookCount * filesPerNotebook,
                QStringLiteral("bench uploaded all files: %1")
                    .arg(upload.summary.uploaded));
    ok &= check(upload.summary.pdfsUploaded == 1,
                QStringLiteral("bench uploaded the PDF once"));

    server.resetCounters();
    timer.restart();
    const RunResult noop = runSync(configFor(server), Resolver(), 60000);
    const qint64 noopMs = timer.elapsed();
    const int noopRequests = server.requestCount();
    ok &= check(noop.summary.success && noop.summary.uploaded == 0
                    && noop.summary.downloaded == 0,
                QStringLiteral("bench no-op rerun is clean: success=%1 up=%2 down=%3 "
                               "pdfUp=%4 pdfDown=%5 warnings=%6 progress=%7")
                    .arg(noop.summary.success)
                    .arg(noop.summary.uploaded)
                    .arg(noop.summary.downloaded)
                    .arg(noop.summary.pdfsUploaded)
                    .arg(noop.summary.pdfsDownloaded)
                    .arg(noop.summary.warnings.join(QStringLiteral(" | ")))
                    .arg(noop.progress.size()));

    resetLocalData();
    server.resetCounters();
    timer.restart();
    const RunResult download = runSync(configFor(server), Resolver(), 60000);
    const qint64 downloadMs = timer.elapsed();
    const int downloadRequests = server.requestCount();
    const int downloadPeak = server.peakConcurrentRequests();
    ok &= check(download.summary.success,
                QStringLiteral("bench download succeeded: ") + download.summary.error);
    ok &= check(download.summary.downloaded == notebookCount * filesPerNotebook,
                QStringLiteral("bench downloaded all files: %1")
                    .arg(download.summary.downloaded));
    ok &= check(download.summary.pdfsDownloaded == 1,
                QStringLiteral("bench downloaded the PDF once"));

    qDebug().noquote()
        << QStringLiteral("SYNC_BENCH notebooks=%1 delay_ms=%2 "
                          "upload_ms=%3 upload_requests=%4 upload_peak=%5 upload_mkcol=%6 "
                          "noop_ms=%7 noop_requests=%8 "
                          "download_ms=%9 download_requests=%10 download_peak=%11")
               .arg(notebookCount)
               .arg(delayMs)
               .arg(uploadMs)
               .arg(uploadRequests)
               .arg(uploadPeak)
               .arg(uploadMkcol)
               .arg(noopMs)
               .arg(noopRequests)
               .arg(downloadMs)
               .arg(downloadRequests)
               .arg(downloadPeak);
    return ok;
}

inline bool runAllTests()
{
    qDebug() << "\n========================================";
    qDebug() << "Running WebDAV Sync Integration Tests";
    qDebug() << "========================================";

    QCoreApplication::setApplicationName(QStringLiteral("SpeedyNote-SyncIntegrationTests"));
    QStandardPaths::setTestModeEnabled(true);
    QNetworkProxyFactory::setUseSystemConfiguration(false);

    // Make sure a configured auto-sync from the developer's settings cannot
    // start mid-test.
    WebDavSyncManager::instance()->saveSettings(WebDavSettings());

    resetLocalData();

    bool success = true;
    success &= testUploadDownloadRoundtrip();
    success &= testManyFilesTransfer();
    success &= testNotebookOutsideManagedFolder();
    success &= testTemporaryBundlesIgnored();
    success &= testLegacyBundleGetsId();
    success &= testRelocatedNotebook();
    success &= testSharedPdf();
    success &= testPdfStaysAvailableAfterRoundtrip();
    success &= testCloudPdfFetchRestoresMissingPdf();
    success &= testStalePdfPathIsReboundWithoutDownload();
    success &= testDeletedNotebookGoesToServerTrash();
    success &= testWipedLibraryRestores();
    success &= testFolderLayoutSyncs();
    success &= testFolderAssignmentWithoutLibraryId();
    success &= testFolderDeletionPropagates();
    success &= testFolderDeletedBeforeFirstLayoutSync();
    success &= testNestedFoldersTravel();
    success &= testAppDeletionBeatsWipeProtection();
    success &= testWipeProtectionStillRestores();
    success &= testLibraryAdoptsOrphanedBundle();
    success &= testPdfLibraryFindsOrphans();
    success &= testEmptyRemotePdfIsRepaired();
    success &= testRemoteEditPullsDown();
    success &= testRenamedTitlePropagatesToLibrary();
    success &= testConflictKeepBoth();
    success &= testConflictKeepRemote();
    success &= testAuthFailure();
    success &= testHostilePdfReference();
    success &= testHostileRemotePath();
    success &= testFailedUploadRetries();
    success &= testFailedDeleteRetries();
    success &= testCrossHostRedirectRejected();
    success &= testRemoteDeleteRemovesLocal();
    success &= testAutoSyncAfterSave();
    success &= testConcurrentNotebookPlans();
    success &= testBaselineSkipsPropfind();
    success &= testThrottledUploadRetries();
    success &= testSyncLatencyBenchmark();

    if (!success) {
        qDebug() << "--- webdav_sync.log (tail) ---";
        QFile logFile(logFilePath());
        if (logFile.open(QIODevice::ReadOnly)) {
            const QList<QByteArray> lines = logFile.readAll().split('\n');
            for (const QByteArray& line : lines.mid(qMax<int>(0, lines.size() - 80))) {
                qDebug().noquote() << line;
            }
        }
    }

    resetLocalData();
    QDir(notebooksDir()).removeRecursively();
    QDir(pdfsDir()).removeRecursively();
    QFile::remove(stateFilePath());
    // Drop the whole test-mode app data folder; its name is unique to this
    // test binary, so no real settings or notebooks are touched.
    QDir(QFileInfo(notebooksDir()).absolutePath()).removeRecursively();
    QStandardPaths::setTestModeEnabled(false);

    qDebug() << "========================================";
    qDebug() << (success ? "All sync integration tests PASSED"
                         : "Some sync integration tests FAILED");
    qDebug() << "========================================\n";
    return success;
}

}  // namespace SyncIntegrationTests

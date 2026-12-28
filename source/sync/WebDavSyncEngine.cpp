#include "WebDavSyncEngine.h"

#include "SyncPlanner.h"
#include "../core/NotebookLibrary.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

namespace Sync {

namespace {

/// No progress event for this long means the server is gone, not slow: fail
/// the run instead of leaving the UI waiting forever.
constexpr int kInactivityTimeoutMs = 180 * 1000;

/// Steps that touch different files are independent, so several transfers run
/// at once. Each request is RTT-bound, and a bundle is many small page files,
/// so this is what makes a sync feel fast on a remote server. The pool is
/// shared across every notebook plan; it shrinks when the server throttles.
constexpr int kMaxParallelTransfers = 6;
constexpr int kMaxConcurrentNotebooks = 6;

/// Backoff applied after a 429/503: the pool pauses briefly, then resumes at
/// half the concurrency and ramps back up once requests succeed again.
constexpr int kBackoffInitialMs = 300;
constexpr int kBackoffMaxMs = 4000;
constexpr int kSuccessRamp = 8;

/// Deleted notebooks are parked under trash/ on the server; this keeps that
/// folder from growing without the user ever having to clean it up.
constexpr int kTrashRetentionDays = 30;
constexpr int kTrashMaxEntries = 20;

struct ManifestInfo {
    QString id;
    QString name;
    bool valid = false;
};

ManifestInfo readNotebookManifest(const QString& bundlePath)
{
    ManifestInfo info;
    QFile file(QDir(bundlePath).absoluteFilePath(QStringLiteral("document.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        return info;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return info;
    }
    const QJsonObject obj = doc.object();
    info.id = obj.value("notebook_id").toString();
    info.name = obj.value("name").toString();
    info.valid = !info.id.isEmpty();
    return info;
}

bool isValidDocumentId(const QString& id)
{
    if (id.size() != 36) {
        return false;
    }
    static const QRegularExpression pattern(
        QStringLiteral("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-"
                       "[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    return pattern.match(id).hasMatch();
}

QStringList splitPath(const QString& path)
{
    return path.split('/', Qt::SkipEmptyParts);
}

QString joinedPath(const QStringList& parts, int fromIndex)
{
    QString result;
    for (int i = fromIndex; i < parts.size(); ++i) {
        if (!result.isEmpty()) {
            result += '/';
        }
        result += parts.at(i);
    }
    return result;
}

void collectParentDirs(const QString& relPath, QSet<QString>* dirs)
{
    const QStringList parts = splitPath(relPath);
    QString current;
    for (int i = 0; i < parts.size() - 1; ++i) {
        current = current.isEmpty() ? parts.at(i) : current + '/' + parts.at(i);
        dirs->insert(current);
    }
}

bool isIgnoredNoiseFile(const QString& fileName)
{
    return fileName == QLatin1String(".DS_Store")
        || fileName == QLatin1String("Thumbs.db")
        || fileName == QLatin1String("desktop.ini");
}

bool writeJsonFile(const QString& path, const QJsonObject& obj)
{
    const QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Indented);

    // Rewriting identical content would bump the mtime and make the file look
    // locally modified on the next sync.
    QFile existing(path);
    if (existing.open(QIODevice::ReadOnly)) {
        const bool same = existing.readAll() == data;
        existing.close();
        if (same) {
            return true;
        }
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    if (file.write(data) < 0) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

LocalNotebookSnapshot scanNotebookAt(const QString& bundlePath)
{
    LocalNotebookSnapshot snapshot;
    snapshot.bundlePath = QDir(bundlePath).absolutePath();

    const ManifestInfo info = readNotebookManifest(bundlePath);
    if (!info.valid) {
        return snapshot;
    }
    snapshot.documentId = info.id;
    snapshot.name = info.name;

    QDir bundleDir(bundlePath);
    QDirIterator it(bundlePath, QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString filePath = it.next();
        const QFileInfo fileInfo(filePath);
        if (isIgnoredNoiseFile(fileInfo.fileName())) {
            continue;
        }
        LocalFileInfo entry;
        entry.mtimeMs = fileInfo.lastModified().toMSecsSinceEpoch();
        entry.size = fileInfo.size();
        snapshot.files.insert(bundleDir.relativeFilePath(filePath), entry);
    }
    return snapshot;
}

bool ensureNotebookIdAt(const QString& bundlePath, QString* idOut, bool* assigned)
{
    if (assigned) {
        *assigned = false;
    }
    const QString manifestPath =
        QDir(bundlePath).absoluteFilePath(QStringLiteral("document.json"));
    QFile file(manifestPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();
    if (!doc.isObject()) {
        return false;
    }

    QJsonObject obj = doc.object();
    QString id = obj.value(QStringLiteral("notebook_id")).toString();
    if (id.isEmpty()) {
        // Legacy bundles used "id"; reuse it when it is already a UUID so both
        // devices agree on the identity and the server does not collect copies.
        const QString legacy = obj.value(QStringLiteral("id")).toString();
        if (isValidDocumentId(legacy)) {
            id = legacy;
        }
    }
    if (id.isEmpty()) {
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        obj[QStringLiteral("notebook_id")] = id;
        if (!writeJsonFile(manifestPath, obj)) {
            return false;
        }
        if (assigned) {
            *assigned = true;
        }
    }

    *idOut = id;
    return true;
}

struct LocalScanOutcome {
    QString originalPath;
    QString bundlePath;
    bool relocated = false;
    bool skipped = false;
    bool temporary = false;
    bool idOk = false;
    bool idAssigned = false;
    LocalNotebookSnapshot snapshot;
};

struct PdfSourceTask {
    QString key;
    QString absolutePath;     ///< resolved local source file
    QString displayedPath;    ///< path shown in warnings
};

struct PdfSourceOutcome {
    QString key;
    QString displayedPath;
    bool ok = false;
    bool missing = false;
    bool hashFailed = false;
    bool managedCopyFailed = false;
    QString warning;
    QString logLine;
    QString absoluteSourcePath;
    QString remoteName;
    QString sha256;
    QString fileName;
    QString localPath;
    qint64 size = 0;
    qint64 mtimeMs = 0;
    bool copiedToManaged = false;
};

PdfSourceOutcome preparePdfSource(const PdfSourceTask& task,
                                  const QString& pdfsRoot,
                                  const QMap<QString, PdfSyncState>& hashCache)
{
    PdfSourceOutcome out;
    out.key = task.key;
    out.displayedPath = task.displayedPath;
    const QFileInfo info(task.absolutePath);
    if (!info.exists() || !info.isFile()) {
        out.missing = true;
        return out;
    }
    out.absoluteSourcePath = info.absoluteFilePath();
    out.size = info.size();
    out.mtimeMs = info.lastModified().toMSecsSinceEpoch();
    out.fileName = info.fileName();

    QString sha;
    const auto cached = hashCache.constFind(out.absoluteSourcePath);
    if (cached != hashCache.constEnd() && cached.value().sourceMtimeMs == out.mtimeMs
        && !cached.value().sha256.isEmpty()) {
        sha = cached.value().sha256;
    } else {
        sha = sha256OfFile(out.absoluteSourcePath);
    }
    if (sha.isEmpty()) {
        out.hashFailed = true;
        return out;
    }
    out.sha256 = sha;

    QString remoteName = sha.left(32) + QLatin1Char('_') + sanitizeFileName(info.fileName());
    const QString pdfsCanonical = QFileInfo(pdfsRoot).canonicalFilePath();
    if (!pdfsCanonical.isEmpty()
        && QFileInfo(info.absolutePath()).canonicalFilePath() == pdfsCanonical
        && info.fileName().startsWith(sha.left(32) + QLatin1Char('_'))) {
        remoteName = info.fileName();
    }
    out.remoteName = remoteName;

    // Keep one managed copy of every PDF, outside the notebook bundle, so a
    // notebook never points at wherever the user happened to open the file.
    const QString managedRoot = QFileInfo(pdfsRoot).canonicalFilePath();
    if (!managedRoot.isEmpty()
        && QFileInfo(info.absolutePath()).canonicalFilePath() == managedRoot) {
        out.localPath = out.absoluteSourcePath;
        out.ok = true;
        return out;
    }
    QDir().mkpath(pdfsRoot);
    const QString target = QDir(pdfsRoot).absoluteFilePath(remoteName);
    // Several notebooks can share one PDF and their workers run concurrently.
    // Publishing the managed copy has to be serialized: two workers renaming
    // their temp files onto the same target can expose a partially written
    // copy to a reader (document.json then records the wrong hash/size and the
    // next sync thinks the file changed).
    static QMutex s_managedPdfMutex;
    QMutexLocker locker(&s_managedPdfMutex);
    if (QFileInfo::exists(target) && QFileInfo(target).size() > 0) {
        // A previously downloaded copy or another notebook's worker already
        // holds these bytes; document.json still needs to point at it.
        out.localPath = target;
        out.copiedToManaged = true;
        out.ok = true;
        return out;
    }
    if (QFileInfo::exists(target)) {
        // A broken 0-byte leftover would otherwise block every retry.
        QFile::remove(target);
    }
    const QString temp = target + QStringLiteral(".tmp-")
        + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (QFile::copy(out.absoluteSourcePath, temp) && QFile::rename(temp, target)) {
        out.localPath = target;
        out.copiedToManaged = true;
        out.logLine = QStringLiteral("managed PDF copy %1 -> %2")
                          .arg(out.absoluteSourcePath, target);
        out.ok = true;
        return out;
    }
    if (QFileInfo::exists(target) && QFileInfo(target).size() > 0) {
        // Another notebook's worker copied the same content-addressed PDF.
        QFile::remove(temp);
        out.localPath = target;
        out.copiedToManaged = true;
        out.ok = true;
        return out;
    }
    QFile::remove(temp);
    out.managedCopyFailed = true;
    out.localPath = out.absoluteSourcePath;
    out.ok = true;
    return out;
}

}  // namespace

WebDavSyncEngine::WebDavSyncEngine(QObject* parent)
    : QObject(parent)
{
}

WebDavSyncEngine::~WebDavSyncEngine()
{
    // Background scanners may still be reading the filesystem; let them finish
    // before the captured data they reference goes away.
    for (QFutureWatcherBase* watcher : m_bgWatchers) {
        watcher->waitForFinished();
    }
}

void WebDavSyncEngine::runBackground(std::function<void()> work,
                                     std::function<void()> done)
{
    auto* watcher = new QFutureWatcher<void>(this);
    m_bgWatchers.append(watcher);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, done = std::move(done)]() {
                m_bgWatchers.removeOne(watcher);
                watcher->deleteLater();
                if (!m_cancelled && !m_completed) {
                    done();
                }
            });
    watcher->setFuture(QtConcurrent::run(std::move(work)));
}

void WebDavSyncEngine::start(const WebDavClient::Config& config, Trigger trigger)
{
    if (m_running) {
        return;
    }

    m_running = true;
    m_completed = false;
    m_cancelled = false;
    m_awaitingConflicts = false;
    m_planIndex = 0;
    m_plansInFlight = 0;
    m_afterPlansStarted = false;
    m_activeTransfers = 0;
    m_parallelLimit = kMaxParallelTransfers;
    m_backoffMs = 0;
    m_successStreak = 0;
    m_backoffActive = false;
    m_pumpingSlots = false;
    m_slotQueue.clear();
    m_pdfDownloadBusy = false;
    m_pdfDownloadQueue.clear();
    m_creatingDirs.clear();
    m_dirWaiters.clear();
    m_trigger = trigger;
    m_config = config;
    m_summary = SyncSummary();
    m_summary.trigger = trigger;
    m_local.clear();
    m_remote.clear();
    m_remotePdfs.clear();
    m_uploadedPdfNames.clear();
    m_failedOps.clear();
    m_localPaths.clear();
    m_choices.clear();
    m_remoteDirs.clear();

    QDir().mkpath(notebooksDir());
    QDir().mkpath(pdfsDir());
    QDir().mkpath(QFileInfo(stateFilePath()).absolutePath());

    m_state = SyncState();
    m_state.load(stateFilePath());

    appendLog(QStringLiteral("=== sync start (trigger=%1) %2")
                  .arg(trigger == Trigger::Manual ? QStringLiteral("manual")
                       : trigger == Trigger::Timer ? QStringLiteral("timer")
                                                   : QStringLiteral("startup"))
                  .arg(m_config.baseUrl.toString()));

    if (m_config.baseUrl.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0
        && !QSslSocket::supportsSsl()) {
        // A missing TLS backend would otherwise leave the first request
        // pending until the transfer timeout, which reads as a frozen app.
        fail(tr("This build has no TLS support, so https:// cannot be used. "
                "Use a build that bundles OpenSSL, or switch to http:// with "
                "the insecure option enabled."));
        return;
    }

    if (!m_inactivityTimer) {
        m_inactivityTimer = new QTimer(this);
        m_inactivityTimer->setSingleShot(true);
        m_inactivityTimer->setInterval(kInactivityTimeoutMs);
        connect(m_inactivityTimer, &QTimer::timeout, this, [this]() {
            if (!m_running || m_completed) {
                return;
            }
            m_summary.error =
                tr("The WebDAV server stopped responding for %1 seconds. "
                   "Check the connection and try again.")
                    .arg(kInactivityTimeoutMs / 1000);
            appendLog(QStringLiteral("inactivity timeout"));
            if (m_client) {
                m_client->abort();
            }
            complete();
        });
    }

    m_client = std::make_unique<WebDavClient>();
    m_client->setConfig(m_config);
    touchActivity();

    emitProgress(QStringLiteral("scan"), tr("Scanning local notebooks..."));
    scanLocalNotebooks([this]() {
        if (m_cancelled || m_completed) {
            return;
        }
        m_summary.localNotebooks = m_local.size();
        appendLog(QStringLiteral("scanned %1 local notebook(s)").arg(m_local.size()));
        for (auto it = m_local.constBegin(); it != m_local.constEnd(); ++it) {
            appendLog(QStringLiteral("  local %1 -> %2")
                          .arg(it.key(), it.value().bundlePath));
        }

        emitProgress(QStringLiteral("list"), tr("Reading remote notebook list..."));
        listRemoteTree();
    });
}

void WebDavSyncEngine::scanLocalNotebooks(std::function<void()> done)
{
    // SpeedyNote lets the user keep a notebook anywhere, and the library
    // tracks those paths. Scanning only the managed folder would silently find
    // nothing for anyone who saved their notebooks elsewhere.
    QStringList candidates;

    QDir dir(notebooksDir());
    const QStringList entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& entry : entries) {
        if (!entry.endsWith(QLatin1String(".snb"), Qt::CaseInsensitive)
            || entry.startsWith(QLatin1String(".sync-"))) {
            continue;
        }
        candidates.append(dir.absoluteFilePath(entry));
    }

    const QList<NotebookInfo> library = NotebookLibrary::instance()->recentNotebooks();
    for (const NotebookInfo& info : library) {
        if (!info.bundlePath.isEmpty()) {
            candidates.append(info.bundlePath);
        }
    }

    QSet<QString> libraryPaths;
    for (const NotebookInfo& info : library) {
        if (!info.bundlePath.isEmpty()) {
            libraryPaths.insert(QDir(info.bundlePath).absolutePath());
        }
    }

    // Reading every bundle can take a while on a large library; do it off the
    // GUI thread. Only filesystem access happens here, followed by the library
    // updates on the GUI thread once the scan finishes.
    auto outcomes = std::make_shared<QVector<LocalScanOutcome>>();
    runBackground(
        [candidates, outcomes]() {
            for (const QString& candidate : candidates) {
                LocalScanOutcome o;
                o.originalPath = QDir(candidate).absolutePath();
                QString bundlePath = o.originalPath;
                const QString relocated = relocateStaleBundlePath(bundlePath);
                if (relocated != bundlePath) {
                    o.relocated = true;
                    bundlePath = relocated;
                }
                o.bundlePath = bundlePath;
                if (!QDir(bundlePath).exists() || isTemporaryBundle(bundlePath)) {
                    o.skipped = true;
                    outcomes->append(o);
                    continue;
                }
                QString notebookId;
                bool assigned = false;
                if (!ensureNotebookIdAt(bundlePath, &notebookId, &assigned)) {
                    o.idOk = false;
                    outcomes->append(o);
                    continue;
                }
                o.idAssigned = assigned;
                o.snapshot = scanNotebookAt(bundlePath);
                o.idOk = o.snapshot.isValid();
                outcomes->append(o);
            }
        },
        [this, outcomes, libraryPaths, done]() {
            QStringList adopted;
            QSet<QString> seenPaths;
            for (const LocalScanOutcome& outcome : *outcomes) {
                // Scanning a large library is local work; it must not look like
                // a silent server to the inactivity watchdog.
                touchActivity();
                QString bundlePath = outcome.bundlePath;
                if (outcome.relocated) {
                    appendLog(QStringLiteral("relocated %1 -> %2")
                                  .arg(outcome.originalPath, bundlePath));
                    NotebookLibrary::instance()->updateBundlePath(outcome.originalPath, bundlePath);
                }
                if (outcome.skipped) {
                    // Library entries survive a bundle being deleted or moved.
                    continue;
                }
                if (seenPaths.contains(bundlePath)) {
                    continue;
                }
                seenPaths.insert(bundlePath);
                if (!outcome.idOk) {
                    addWarning(tr("Skipped notebook without a valid document.json: %1")
                                   .arg(bundlePath));
                    continue;
                }
                if (outcome.idAssigned) {
                    appendLog(QStringLiteral("assigned notebook id %1 to %2")
                                  .arg(outcome.snapshot.documentId, bundlePath));
                }

                const LocalNotebookSnapshot& snapshot = outcome.snapshot;
                auto existing = m_local.constFind(snapshot.documentId);
                if (existing != m_local.constEnd()) {
                    // Copies of a notebook keep its notebook_id. Sync only the first,
                    // preferring the copy the previous sync tracked, so we never
                    // overwrite a notebook the user just duplicated.
                    auto stateIt = m_state.notebooks.constFind(snapshot.documentId);
                    const bool replacesTracked =
                        stateIt != m_state.notebooks.constEnd()
                        && QFileInfo(stateIt.value().localPath).absoluteFilePath()
                            == QFileInfo(bundlePath).absoluteFilePath();
                    if (replacesTracked) {
                        m_local.insert(snapshot.documentId, snapshot);
                    } else {
                        addWarning(tr("Skipped duplicate notebook ID %1: %2")
                                       .arg(snapshot.documentId, bundlePath));
                    }
                    continue;
                }
                m_local.insert(snapshot.documentId, snapshot);

                // The bundle exists on disk but the library does not list it. That is
                // what a reinstall looks like on iPadOS when notebooks survive but
                // notebook_library.json does not: sync reports everything up to date
                // while the launcher shows an empty library. Adopt the bundle back so
                // the two views agree again.
                if (!libraryPaths.contains(bundlePath)) {
                    NotebookLibrary::instance()->addToRecent(bundlePath);
                    adopted.append(bundlePath);
                }
            }

            if (!adopted.isEmpty()) {
                appendLog(QStringLiteral("adopted %1 notebook(s) found on disk but missing from "
                                         "the library").arg(adopted.size()));
            }
            done();
        });
}

bool WebDavSyncEngine::isTemporaryBundle(const QString& bundlePath)
{
    const QString fileName = QFileInfo(bundlePath).fileName();
    if (fileName.startsWith(QLatin1String(".sync-"))) {
        return true;
    }
    // Scratch bundles (session temp copies, conflict downloads) must not sync.
    const QString appData = QDir(QStandardPaths::writableLocation(
                                     QStandardPaths::AppDataLocation))
                                .absolutePath();
    const QString absolute = QDir(bundlePath).absolutePath();
    return absolute.startsWith(appData + QLatin1String("/temp_session/"))
        || absolute.contains(QLatin1String("/.sync-"));
}

QString WebDavSyncEngine::relocateStaleBundlePath(const QString& bundlePath)
{
    // Shared with NotebookLibrary::load(): an updated app receives a new
    // container UUID, so both the library file and sync state point at paths
    // that no longer exist until they are re-rooted under the current sandbox.
    return NotebookLibrary::relocateBundlePath(bundlePath);
}

bool WebDavSyncEngine::ensureNotebookId(const QString& bundlePath, QString* idOut,
                                        bool* assigned)
{
    return ensureNotebookIdAt(bundlePath, idOut, assigned);
}

LocalNotebookSnapshot WebDavSyncEngine::scanNotebook(const QString& bundlePath)
{
    return scanNotebookAt(bundlePath);
}

void WebDavSyncEngine::listRemoteTree()
{
    emitProgress(QStringLiteral("list"), tr("Checking the WebDAV folder..."));
    m_client->stat(QString(),
                   [this](bool ok, const QString& error, int status) {
        if (!ok) {
            if (status == 404) {
                fail(tr("The configured WebDAV folder does not exist. "
                        "Create it on the server first."));
            } else {
                fail(error);
            }
            return;
        }
        listNotesAndPdfs();
    });
}

void WebDavSyncEngine::listNotesAndPdfs()
{
    // The three startup listings are independent; running them together turns
    // three round-trip chains into one.
    struct Join {
        int pending = 3;
        bool failed = false;
        std::function<void()> finish;
    };
    auto join = std::make_shared<Join>();
    join->finish = [this, join]() {
        if (m_cancelled || m_completed || join->failed) {
            return;
        }
        if (--join->pending == 0) {
            buildAndRunPlan();
        }
    };
    auto failOnce = [this, join](const QString& error) {
        if (m_cancelled || m_completed || join->failed) {
            return;
        }
        join->failed = true;
        fail(error);
    };

    emitProgress(QStringLiteral("list"), tr("Reading remote notebook list..."));
    m_client->list(QStringLiteral("notes"), true,
                   [this, join, failOnce](bool ok, const QVector<WebDavEntry>& entries,
                                          const QString& error, int status) {
        if (m_cancelled || m_completed || join->failed) {
            return;
        }
        if (!ok) {
            if (status == 404) {
                // Nothing synced yet.
                m_remote.clear();
            } else {
                failOnce(error);
                return;
            }
        } else {
            m_remote.clear();
            m_remoteDirs.insert(QStringLiteral("notes"));
            for (const WebDavEntry& entry : entries) {
                if (entry.isDir) {
                    // Remembering the directories lets collectionSteps skip a
                    // MKCOL for folders that are already there.
                    m_remoteDirs.insert(entry.relPath);
                    continue;
                }
                if (isIgnoredNoiseFile(QFileInfo(entry.relPath).fileName())) {
                    continue;
                }
                const QStringList parts = splitPath(entry.relPath);
                if (parts.size() < 3 || parts.at(0) != QLatin1String("notes")) {
                    continue;
                }
                const QString documentId = parts.at(1);
                if (!isValidDocumentId(documentId)) {
                    continue;
                }
                auto it = m_remote.find(documentId);
                if (it == m_remote.end()) {
                    RemoteNotebookSnapshot snapshot;
                    snapshot.documentId = documentId;
                    snapshot.remoteDir = QStringLiteral("notes/") + documentId;
                    it = m_remote.insert(documentId, snapshot);
                }
                RemoteFileInfo info;
                info.mtimeMs = entry.mtimeMs;
                info.size = entry.size;
                info.etag = entry.etag;
                const QString relPathInBundle = joinedPath(parts, 2);
                if (!isSafeRelativePath(relPathInBundle)) {
                    addWarning(tr("Ignored an unsafe remote path: %1").arg(entry.relPath));
                    continue;
                }
                it.value().files.insert(relPathInBundle, info);
            }
        }
        join->finish();
    });

    emitProgress(QStringLiteral("list"), tr("Reading remote PDF list..."));
    m_client->list(QStringLiteral("pdfs"), false,
                   [this, join, failOnce](bool ok2, const QVector<WebDavEntry>& pdfEntries,
                                          const QString& error2, int status2) {
        if (m_cancelled || m_completed || join->failed) {
            return;
        }
        if (!ok2) {
            if (status2 != 404) {
                failOnce(error2);
                return;
            }
            m_remotePdfs.clear();
        } else {
            m_remotePdfs.clear();
            m_remoteDirs.insert(QStringLiteral("pdfs"));
            for (const WebDavEntry& entry : pdfEntries) {
                if (entry.isDir) {
                    continue;
                }
                const QStringList parts = splitPath(entry.relPath);
                if (parts.size() != 2 || parts.at(0) != QLatin1String("pdfs")) {
                    continue;
                }
                if (!isSafeFileName(parts.at(1))) {
                    addWarning(tr("Ignored an unsafe remote path: %1").arg(entry.relPath));
                    continue;
                }
                m_remotePdfs.insert(parts.at(1), entry);
            }
        }
        join->finish();
    });

    emitProgress(QStringLiteral("list"), tr("Reading folder layout..."));
    syncFolderStructure([join]() { join->finish(); });
}

void WebDavSyncEngine::syncFolderStructure(std::function<void()> done)
{
    // Folders are library metadata, so they cannot travel inside a notebook.
    // One small JSON file at the root keeps the same structure on every device.
    const QString tempDir =
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
            .absoluteFilePath(QStringLiteral(".sync-folders"));
    QDir().mkpath(tempDir);
    const QString tempPath = tempDir + QStringLiteral("/folders.json");

    auto localAndLocalAssignments = [this]() {
        NotebookLibrary* library = NotebookLibrary::instance();
        QJsonArray folders;
        for (const QString& folder : library->starredFolders()) {
            folders.append(folder);
        }

        // Library entries written by older builds can lack a notebook id, and
        // ensureNotebookId() writes the id into document.json without
        // refreshing them. The scan of this run always has the real id, so map
        // folder -> bundle path -> id from there.
        QHash<QString, QString> folderByPath;
        for (const NotebookInfo& info : library->recentNotebooks()) {
            if (!info.starredFolder.isEmpty()) {
                folderByPath.insert(QFileInfo(info.bundlePath).absoluteFilePath(),
                                    info.starredFolder);
            }
        }

        QJsonObject assignments;
        for (auto it = m_local.constBegin(); it != m_local.constEnd(); ++it) {
            const QString folder =
                folderByPath.value(QFileInfo(it.value().bundlePath).absoluteFilePath());
            if (!folder.isEmpty()) {
                assignments[it.key()] = folder;
            }
        }
        return qMakePair(folders, assignments);
    };

    m_client->downloadFile(QStringLiteral("folders.json"), tempPath,
                           byteProgress(QStringLiteral("list"),
                                        tr("Reading folder layout...")),
                           [this, tempDir, tempPath, done, localAndLocalAssignments](
                               bool ok, const QString&, int status) {
        QJsonArray folders;
        QJsonObject assignments;
        std::tie(folders, assignments) = localAndLocalAssignments();

        QJsonObject remote;
        if (ok) {
            const QJsonDocument doc = QJsonDocument::fromJson(
                [&tempPath]() {
                    QFile file(tempPath);
                    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
                }());
            if (doc.isObject()) {
                remote = doc.object();
            }
        } else if (status != 404 && !m_cancelled) {
            addWarning(tr("Could not read the folder layout from the server (status %1).")
                           .arg(status));
        }

        // Deletions need a record: a name that simply disappears locally is
        // otherwise re-added by the next union. Compare against the layout this
        // device saw last time, and keep tombstones on the server so a deletion
        // wins everywhere.
        const QString cachePath = tempDir + QStringLiteral("/cache.json");
        QJsonObject cache;
        {
            QFile cacheFile(cachePath);
            if (cacheFile.open(QIODevice::ReadOnly)) {
                const QJsonDocument doc = QJsonDocument::fromJson(cacheFile.readAll());
                if (doc.isObject()) {
                    cache = doc.object();
                }
            }
        }

        QSet<QString> localNames;
        for (const QJsonValue& value : folders) {
            localNames.insert(value.toString());
        }

        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        const qint64 tombstoneCutoff = nowMs - qint64(90) * 24 * 60 * 60 * 1000;
        QJsonObject tombstones = remote.value(QStringLiteral("deleted")).toObject();
        for (auto it = tombstones.begin(); it != tombstones.end();) {
            if (qint64(it.value().toDouble()) < tombstoneCutoff) {
                it = tombstones.erase(it);
            } else {
                ++it;
            }
        }
        bool newTombstone = false;
        for (const QJsonValue& value : cache.value(QStringLiteral("folders")).toArray()) {
            const QString name = value.toString();
            if (!name.isEmpty() && !localNames.contains(name)
                && !tombstones.contains(name)) {
                tombstones.insert(name, double(nowMs));
                newTombstone = true;
            }
        }

        // Deletions recorded when the user removed the folder. Inferring them
        // from the cache only works after a first sync with this code; a record
        // written at delete time closes that gap.
        const QMap<QString, qint64> localDeletions =
            NotebookLibrary::instance()->deletedFolders();
        QStringList handledDeletions = localDeletions.keys();

        // A folder the user deleted and then re-created must win over the older
        // server tombstone, otherwise it would keep disappearing on every sync.
        const QMap<QString, qint64> revived =
            NotebookLibrary::instance()->revivedFolders();
        QStringList handledRevivals;
        for (auto it = revived.constBegin(); it != revived.constEnd(); ++it) {
            if (it.key().isEmpty()) {
                continue;
            }
            if (tombstones.contains(it.key())
                && qint64(tombstones.value(it.key()).toDouble()) <= it.value()) {
                tombstones.remove(it.key());
            }
            handledRevivals.append(it.key());
        }
        for (auto it = localDeletions.constBegin(); it != localDeletions.constEnd(); ++it) {
            if (!it.key().isEmpty()) {
                tombstones.insert(it.key(), double(it.value()));
            }
        }

        // Folder names are paths ("Math/Algebra"). A tombstone for a parent hides
        // everything below it, which is what a device that predates nested
        // folders (and therefore only deletes the parent) expects.
        auto tombstoned = [&tombstones](const QString& name) {
            if (tombstones.contains(name)) {
                return true;
            }
            for (qsizetype i = name.indexOf(QLatin1Char('/')); i > 0;
                 i = name.indexOf(QLatin1Char('/'), i + 1)) {
                if (tombstones.contains(name.left(i))) {
                    return true;
                }
            }
            return false;
        };

        QJsonArray mergedFolders;
        QSet<QString> seen;
        for (const QJsonValue& value : remote.value(QStringLiteral("folders")).toArray()) {
            const QString name = value.toString();
            if (!name.isEmpty() && !tombstoned(name) && !seen.contains(name)) {
                mergedFolders.append(name);
                seen.insert(name);
            }
        }
        for (const QJsonValue& value : folders) {
            const QString name = value.toString();
            if (!name.isEmpty() && !tombstoned(name) && !seen.contains(name)) {
                mergedFolders.append(name);
                seen.insert(name);
            }
        }

        QJsonObject mergedAssignments = remote.value(QStringLiteral("assignments")).toObject();
        for (auto it = mergedAssignments.begin(); it != mergedAssignments.end();) {
            if (tombstoned(it.value().toString())) {
                it = mergedAssignments.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = assignments.constBegin(); it != assignments.constEnd(); ++it) {
            if (tombstoned(it.value().toString())) {
                continue;
            }
            if (!mergedAssignments.contains(it.key())) {
                mergedAssignments.insert(it.key(), it.value());
            }
        }

        m_folderAssignments.clear();
        for (auto it = mergedAssignments.constBegin(); it != mergedAssignments.constEnd(); ++it) {
            m_folderAssignments.insert(it.key(), it.value().toString());
        }

        // Reflect the merged layout in the local library: add the folders it is
        // missing, and drop the ones deleted elsewhere.
        NotebookLibrary* library = NotebookLibrary::instance();
        QStringList toCreate;
        for (const QJsonValue& value : mergedFolders) {
            const QString name = value.toString();
            if (!name.isEmpty() && !library->starredFolders().contains(name)) {
                toCreate.append(name);
            }
        }
        // Shallowest first: a child is only created inside an existing parent.
        std::sort(toCreate.begin(), toCreate.end(),
                  [](const QString& a, const QString& b) {
                      return a.count(QLatin1Char('/')) < b.count(QLatin1Char('/'));
                  });
        for (const QString& name : toCreate) {
            library->createStarredFolder(name);
        }
        for (const QString& name : library->starredFolders()) {
            if (tombstones.contains(name)) {
                library->deleteStarredFolder(name);
                // Applying someone else's deletion must not create a pending one
                // here, or a folder the user re-creates later dies on next sync.
                handledDeletions.append(name);
            }
        }
        // Apply by bundle path: the baseline may not know this notebook yet
        // (never synced here), but the scan of this run does.
        QHash<QString, QString> pathById;
        for (auto it = m_local.constBegin(); it != m_local.constEnd(); ++it) {
            pathById.insert(QFileInfo(it.value().bundlePath).absoluteFilePath(), it.key());
        }
        for (const NotebookInfo& info : library->recentNotebooks()) {
            const QString id = pathById.value(QFileInfo(info.bundlePath).absoluteFilePath());
            if (id.isEmpty() || !m_folderAssignments.contains(id)) {
                continue;
            }
            const QString folder = m_folderAssignments.value(id);
            if (!folder.isEmpty() && info.starredFolder != folder) {
                library->setStarredFolder(info.bundlePath, folder);
            }
        }
        appendLog(QStringLiteral("folders: %1 folder(s), %2 assignment(s)")
                      .arg(mergedFolders.size())
                      .arg(m_folderAssignments.size()));

        QJsonObject merged;
        merged[QStringLiteral("version")] = 1;
        merged[QStringLiteral("folders")] = mergedFolders;
        merged[QStringLiteral("assignments")] = mergedAssignments;
        merged[QStringLiteral("deleted")] = tombstones;

        // Remember what this device has seen, so a folder disappearing locally
        // can be recognised as a deletion next time.
        QFile cacheOut(cachePath);
        if (cacheOut.open(QIODevice::WriteOnly)) {
            cacheOut.write(QJsonDocument(merged).toJson(QJsonDocument::Compact));
        }

        if (merged == remote) {
            // The server already carries these tombstones; they can be forgotten
            // locally.
            library->clearDeletedFolders(handledDeletions);
            library->clearRevivedFolders(handledRevivals);
            done();
            return;
        }

        QFile out(tempPath);
        if (!out.open(QIODevice::WriteOnly)) {
            done();
            return;
        }
        out.write(QJsonDocument(merged).toJson(QJsonDocument::Indented));
        out.close();
        m_client->uploadFile(QStringLiteral("folders.json"), tempPath,
                             byteProgress(QStringLiteral("upload"),
                                          tr("Saving folder layout...")),
                             [this, done, handledDeletions, handledRevivals](
                                 bool ok, const QString& error, int) {
            if (ok) {
                NotebookLibrary::instance()->clearDeletedFolders(handledDeletions);
                NotebookLibrary::instance()->clearRevivedFolders(handledRevivals);
            }
            if (!ok) {
                // Losing this silently would leave the user believing folders
                // travel between devices when they do not.
                addWarning(tr("Could not save the folder layout on the server: %1")
                               .arg(error));
            }
            done();
        });
    });
}

void WebDavSyncEngine::buildAndRunPlan()
{
    // Forget notebooks that no longer exist on either side.
    for (auto it = m_state.notebooks.begin(); it != m_state.notebooks.end();) {
        if (!m_local.contains(it.key()) && !m_remote.contains(it.key())) {
            it = m_state.notebooks.erase(it);
        } else {
            ++it;
        }
    }

    m_summary.remoteNotebooks = m_remote.size();
    appendLog(QStringLiteral("found %1 remote notebook(s)").arg(m_remote.size()));

    m_plan = SyncPlanner::buildPlan(m_local, m_remote, m_state);

    // Losing the whole library at once (a wiped app container, a reinstall with
    // a different signing identity) looks exactly like "the user deleted every
    // notebook". Deleting the server copies then destroys the only remaining
    // data, and the run would still report success.
    // Deletions the user made in the app are intentional and must never be
    // turned into downloads, however many of them happen at once.
    QStringList explicitDeletions;
    {
        const QMap<QString, qint64> recorded =
            NotebookLibrary::instance()->deletedNotebookIds();
        // An id that is present locally again (restored, or the delete failed)
        // no longer needs to be remembered as deleted.
        QStringList alive;
        for (auto it = recorded.constBegin(); it != recorded.constEnd(); ++it) {
            if (m_local.contains(it.key()) || m_localPaths.contains(it.key())) {
                alive.append(it.key());
            } else {
                explicitDeletions.append(it.key());
            }
        }
        if (!alive.isEmpty()) {
            NotebookLibrary::instance()->clearDeletedNotebookIds(alive);
        }
    }

    int deleteRemotePlans = 0;
    int unintentionalDeletes = 0;
    for (const NotebookPlan& plan : m_plan) {
        if (plan.action != NotebookAction::DeleteRemote) {
            continue;
        }
        ++deleteRemotePlans;
        if (!explicitDeletions.contains(plan.documentId)) {
            ++unintentionalDeletes;
        }
    }
    if (unintentionalDeletes >= 2 && deleteRemotePlans * 2 >= m_state.notebooks.size()) {
        for (NotebookPlan& plan : m_plan) {
            if (plan.action == NotebookAction::DeleteRemote
                && !explicitDeletions.contains(plan.documentId)) {
                plan.action = NotebookAction::DownloadNew;
                plan.localPath.clear();
            }
        }
        addWarning(tr("%1 notebooks are missing locally and were restored from the "
                      "server instead of being deleted there. If you deleted them in "
                      "the app they are deleted on the server on the next sync; if they "
                      "really vanished by accident, keep the restore.")
                       .arg(unintentionalDeletes));
        appendLog(QStringLiteral("bulk local loss: %1 deletion(s) turned into downloads")
                      .arg(unintentionalDeletes));
    }

    m_planTotal = m_plan.size();
    m_planIndex = 0;

    m_conflicts = SyncPlanner::conflictsFromPlan(m_plan);
    if (!m_conflicts.isEmpty()) {
        m_awaitingConflicts = true;
        emit conflictsDetected(m_conflicts);
        return;
    }

    runNextPlan();
}

void WebDavSyncEngine::resolveConflicts(const QVector<ConflictResolution>& resolutions)
{
    if (!m_awaitingConflicts) {
        return;
    }
    m_choices.clear();
    for (const ConflictResolution& resolution : resolutions) {
        m_choices.insert(resolution.documentId, resolution.choice);
    }
    m_awaitingConflicts = false;
    runNextPlan();
}

void WebDavSyncEngine::runNextPlan()
{
    if (m_cancelled || m_completed || m_awaitingConflicts) {
        return;
    }

    while (m_plansInFlight < kMaxConcurrentNotebooks && m_planIndex < m_planTotal) {
        const NotebookPlan plan = m_plan.at(m_planIndex++);
        if (plan.action == NotebookAction::UpToDate) {
            continue;
        }

        const QString label = plan.notebookName.isEmpty() ? plan.documentId
                                                          : plan.notebookName;
        emitProgress(QStringLiteral("notebook"), label, m_planIndex, m_planTotal);
        appendLog(QStringLiteral("plan %1: action=%2 files=%3")
                      .arg(label)
                      .arg(static_cast<int>(plan.action))
                      .arg(plan.files.size()));
        ++m_plansInFlight;
        startPlan(plan);
    }

    if (m_planIndex >= m_planTotal && m_plansInFlight == 0 && !m_afterPlansStarted) {
        m_afterPlansStarted = true;
        repairDamagedPdfs([this]() {
            downloadMissingPdfs([this]() { pruneTrash([this]() { complete(); }); });
        });
    }
}

void WebDavSyncEngine::startPlan(const NotebookPlan& plan)
{
    auto ctx = std::make_shared<PlanContext>();
    auto remoteIt = m_remote.constFind(plan.documentId);
    if (remoteIt != m_remote.constEnd()) {
        ctx->remoteFiles = remoteIt.value().files;
    }

    auto release = [this]() {
        if (m_plansInFlight > 0) {
            --m_plansInFlight;
        }
        if (!m_cancelled && !m_completed) {
            // Queue the next launch so plan callbacks never recurse into the
            // scheduler while it is still iterating.
            QTimer::singleShot(0, this, [this]() { runNextPlan(); });
        }
    };
    auto done = [this, plan, ctx, release](bool ok) {
        if (!ok) {
            ctx->baselineComplete = false;
        }
        if (!ok && (ctx->keepBaselineOnFailure
                    || plan.action == NotebookAction::DeleteRemote
                    || plan.action == NotebookAction::DeleteLocal)) {
            // Keep the previous baseline so the next run retries the deletion
            // instead of resurrecting the notebook from the surviving side.
            release();
            return;
        }
        const QString bundlePath = m_localPaths.value(plan.documentId, plan.localPath);
        refreshBaseline(plan.documentId, bundlePath, ctx, [release]() { release(); });
    };

    if (plan.action == NotebookAction::Conflict) {
        const ConflictChoice choice =
            m_choices.value(plan.documentId, ConflictChoice::KeepLocal);

        // Deletion conflicts have only one surviving side, so "keep both"
        // is meaningless; treat it as keeping the side that still exists.
        if (plan.reason == ConflictReason::LocalDeletedRemoteChanged) {
            NotebookPlan effective = plan;
            effective.action = (choice == ConflictChoice::KeepLocal)
                                   ? NotebookAction::DeleteRemote
                                   : NotebookAction::DownloadNew;
            if (effective.action == NotebookAction::DownloadNew) {
                effective.localPath.clear();
            } else {
                ctx->keepBaselineOnFailure = true;
            }
            executePlan(effective, ctx, done);
            return;
        }
        if (plan.reason == ConflictReason::RemoteDeletedLocalChanged) {
            NotebookPlan effective = plan;
            effective.action = (choice == ConflictChoice::KeepRemote)
                                   ? NotebookAction::DeleteLocal
                                   : NotebookAction::UploadNew;
            if (effective.action == NotebookAction::DeleteLocal) {
                ctx->keepBaselineOnFailure = true;
            }
            executePlan(effective, ctx, done);
            return;
        }

        switch (choice) {
        case ConflictChoice::KeepRemote:
            ctx->baselineComplete = false;
            executeKeepRemote(plan, ctx, done);
            break;
        case ConflictChoice::KeepBoth:
            ctx->baselineComplete = false;
            executeKeepBoth(plan, ctx, done);
            break;
        case ConflictChoice::KeepLocal:
        default:
            executeKeepLocal(plan, ctx, done);
            break;
        }
        return;
    }

    executePlan(plan, ctx, done);
}

void WebDavSyncEngine::repairDamagedPdfs(std::function<void()> done)
{
    // Runs every sync, not only when a notebook is uploaded: a copy that was
    // truncated (0 bytes on the server) otherwise stays "present" forever and
    // every other device downloads the broken file.
    QVector<PdfTransfer> transfers;
    QStringList bundles;
    for (auto it = m_local.constBegin(); it != m_local.constEnd(); ++it) {
        bundles.append(it.value().bundlePath);
    }
    for (const QString& bundlePath : bundles) {
        if (!QDir(bundlePath).exists()) {
            continue;
        }
        const NotebookSyncManifest manifest = NotebookSyncManifest::load(bundlePath);
        for (auto it = manifest.pdfs.constBegin(); it != manifest.pdfs.constEnd(); ++it) {
            const PdfMappingEntry& entry = it.value();
            if (entry.remoteName.isEmpty() || !isSafeFileName(entry.remoteName)) {
                continue;
            }
            const QString localPath = localPdfForEntry(entry);
            if (localPath.isEmpty()) {
                continue; // nothing good locally to repair with
            }
            const auto remote = m_remotePdfs.constFind(entry.remoteName);
            const qint64 localSize = QFileInfo(localPath).size();
            const bool missing = remote == m_remotePdfs.constEnd();
            const bool wrongSize = !missing && localSize > 0
                && remote.value().size != localSize;
            if ((missing || wrongSize) && !m_uploadedPdfNames.contains(entry.remoteName)) {
                m_uploadedPdfNames.insert(entry.remoteName);
                PdfTransfer transfer;
                transfer.remoteName = entry.remoteName;
                transfer.localPath = localPath;
                transfers.append(transfer);
                appendLog(QStringLiteral("pdf repair queued %1 (server %2 bytes, local %3)")
                              .arg(entry.remoteName)
                              .arg(missing ? -1 : remote.value().size)
                              .arg(localSize));
            }
        }
    }

    if (transfers.isEmpty()) {
        done();
        return;
    }

    // Uploads happen outside the progress bar's plan steps, so announce them.
    addWarning(tr("Repairing %1 PDF(s) whose server copy was missing or truncated.")
                   .arg(transfers.size()));
    runStepsConcurrent(pdfUploadSteps(transfers), [done](bool) { done(); });
}

void WebDavSyncEngine::downloadMissingPdfs(std::function<void()> done)
{
    // PDFs are content addressed, so a final pass over every local notebook
    // retries downloads that failed earlier and fetches PDFs of notebooks that
    // were already up to date.
    QSet<QString> queuedPdfNames;
    QVector<PdfTransfer> transfers;
    QStringList bundles;
    for (auto it = m_local.constBegin(); it != m_local.constEnd(); ++it) {
        bundles.append(it.value().bundlePath);
    }
    for (auto it = m_localPaths.constBegin(); it != m_localPaths.constEnd(); ++it) {
        if (!bundles.contains(it.value())) {
            bundles.append(it.value());
        }
    }
    for (const QString& bundlePath : bundles) {
        if (!QDir(bundlePath).exists()) {
            continue;
        }
        const QVector<PdfTransfer> missing = preparePdfDownloads(bundlePath);
        for (const PdfTransfer& transfer : missing) {
            if (queuedPdfNames.contains(transfer.remoteName)) {
                continue;
            }
            queuedPdfNames.insert(transfer.remoteName);
            transfers.append(transfer);
        }
    }

    // Always rebind, even when there is nothing to download. A PDF can be on
    // disk already (manual copy, previous interrupted run, or a download that
    // succeeded but whose document.json write was interrupted) while the
    // notebook still points at a path from another device. Without this pass
    // preparePdfDownloads() sees the file, queues no transfer, and the user
    // has to re-attach the PDF by hand.
    auto rebindAll = [this, bundles, done]() {
        for (const QString& bundlePath : bundles) {
            if (QDir(bundlePath).exists()) {
                patchPdfPaths(bundlePath);
            }
        }
        done();
    };

    if (transfers.isEmpty()) {
        rebindAll();
        return;
    }

    runStepsConcurrent(pdfDownloadSteps(transfers), [rebindAll](bool ok) {
        Q_UNUSED(ok);
        rebindAll();
    });
}

void WebDavSyncEngine::ensureDirAsync(const QString& dir, std::function<void(bool)> done)
{
    if (m_remoteDirs.contains(dir)) {
        done(true);
        return;
    }
    auto waitersIt = m_dirWaiters.find(dir);
    if (waitersIt != m_dirWaiters.end()) {
        waitersIt->append(std::move(done));
        return;
    }
    m_dirWaiters.insert(dir, {std::move(done)});
    m_creatingDirs.insert(dir);
    acquireTransferSlot([this, dir]() {
        if (m_cancelled || m_completed) {
            releaseTransferSlot();
            finishDir(dir, false);
            return;
        }
        m_client->makeCollection(dir, [this, dir](bool ok, const QString& error, int status) {
            noteHttpStatus(status);
            if (!ok) {
                addWarning(error);
            } else {
                m_remoteDirs.insert(dir);
            }
            releaseTransferSlot();
            finishDir(dir, ok);
        });
    });
}

void WebDavSyncEngine::finishDir(const QString& dir, bool ok)
{
    m_creatingDirs.remove(dir);
    const QList<std::function<void(bool)>> waiters = m_dirWaiters.take(dir);
    for (const auto& waiter : waiters) {
        waiter(ok);
    }
}

void WebDavSyncEngine::ensureCollectionsAsync(const QString& remoteDir,
                                             const QSet<QString>& fileRelPaths,
                                             const QString& extraDir,
                                             std::function<void(bool)> done)
{
    // Parent collections of the notebook folder (base-relative, e.g. "notes"),
    // the notebook folder itself, anything inside the bundle ("pages"), and
    // optional extra top-level folders such as "pdfs".
    QSet<QString> wanted;
    collectParentDirs(remoteDir, &wanted);
    wanted.insert(remoteDir);
    if (!extraDir.isEmpty()) {
        wanted.insert(extraDir);
    }
    for (const QString& relPath : fileRelPaths) {
        QSet<QString> parents;
        collectParentDirs(relPath, &parents);
        for (const QString& parent : parents) {
            wanted.insert(remoteDir + '/' + parent);
        }
    }

    QMap<int, QStringList> byDepth;
    for (const QString& dir : wanted) {
        if (dir.isEmpty() || m_remoteDirs.contains(dir)) {
            // The listing already proved this folder exists; MKCOL would only
            // cost a round trip (and a 405) on every sync.
            continue;
        }
        byDepth[splitPath(dir).size()].append(dir);
    }
    if (byDepth.isEmpty()) {
        done(true);
        return;
    }

    struct Level {
        int pending = 0;
        bool failed = false;
        std::function<void()> startNext;
    };
    auto depths = std::make_shared<QList<int>>(byDepth.keys());
    auto groups = std::make_shared<QMap<int, QStringList>>(byDepth);
    auto index = std::make_shared<int>(0);
    auto nextLevel = std::make_shared<std::function<void()>>();
    *nextLevel = [this, depths, groups, index, nextLevel, done]() {
        if (*index >= depths->size()) {
            done(true);
            return;
        }
        const int depth = depths->at((*index)++);
        const QStringList dirs = groups->value(depth);
        // Folders at the same depth are independent, so create them together;
        // deeper levels wait until their parents exist.
        auto level = std::make_shared<Level>();
        level->pending = dirs.size();
        level->startNext = [nextLevel]() { (*nextLevel)(); };
        if (dirs.isEmpty()) {
            (*nextLevel)();
            return;
        }
        for (const QString& dir : dirs) {
            ensureDirAsync(dir, [level, done](bool ok) {
                if (!ok) {
                    level->failed = true;
                }
                if (--level->pending == 0) {
                    if (level->failed) {
                        done(false);
                    } else {
                        level->startNext();
                    }
                }
            });
        }
    };
    (*nextLevel)();
}

QVector<WebDavSyncEngine::Step> WebDavSyncEngine::uploadSteps(
    const QString& remoteDir, const QString& localDir, const QVector<QString>& relPaths,
    std::shared_ptr<PlanContext> ctx)
{
    QVector<Step> steps;
    int index = 0;
    for (const QString& relPath : relPaths) {
        ++index;
        steps.append([this, remoteDir, localDir, relPath, index,
                      ctx](std::function<void(bool)> next) {
            emitProgress(QStringLiteral("upload"), relPath, index, 0);
            const QString key = remoteDir + '/' + relPath;
            const QString localPath = QDir(localDir).absoluteFilePath(relPath);
            m_client->uploadFile(
                key, localPath, byteProgress(QStringLiteral("upload"), relPath),
                [this, next, relPath, key, localPath, ctx](
                    const WebDavClient::UploadResult& result) {
                    noteHttpStatus(result.status);
                    if (result.ok) {
                        ++m_summary.uploaded;
                        m_failedOps.remove(key);
                        appendLog(QStringLiteral("uploaded ") + key);
                        if (ctx) {
                            if (!result.etag.isEmpty() || result.mtimeMs > 0) {
                                RemoteFileInfo info;
                                info.etag = result.etag;
                                info.mtimeMs = result.mtimeMs;
                                info.size = QFileInfo(localPath).size();
                                ctx->remoteFiles.insert(relPath, info);
                            } else {
                                // No identity headers: a PROPFIND is needed to
                                // record a baseline that matches the server.
                                ctx->baselineComplete = false;
                            }
                        }
                    } else {
                        if (ctx) {
                            ctx->baselineComplete = false;
                        }
                        m_failedOps.insert(key, FailedOp::Upload);
                        addWarning(tr("Upload failed for %1: %2")
                                       .arg(relPath, result.error));
                    }
                    next(result.ok);
                });
        });
    }
    return steps;
}

QVector<WebDavSyncEngine::Step> WebDavSyncEngine::downloadSteps(
    const QString& remoteDir, const QVector<QString>& relPaths, const QString& localDir)
{
    QVector<Step> steps;
    int index = 0;
    for (const QString& relPath : relPaths) {
        ++index;
        steps.append([this, remoteDir, localDir, relPath, index](std::function<void(bool)> next) {
            emitProgress(QStringLiteral("download"), relPath, index, 0);
            const QString target = QDir(localDir).absoluteFilePath(relPath);
            const QString key = remoteDir + '/' + relPath;
            m_client->downloadFile(key, target,
                                   byteProgress(QStringLiteral("download"), relPath),
                                   [this, next, relPath, key](bool ok, const QString& error,
                                                              int status) {
                noteHttpStatus(status);
                if (ok) {
                    ++m_summary.downloaded;
                    m_failedOps.remove(key);
                    appendLog(QStringLiteral("downloaded ") + key);
                } else {
                    m_failedOps.insert(key, FailedOp::Download);
                    addWarning(tr("Download failed for %1: %2").arg(relPath, error));
                }
                next(ok);
            });
        });
    }
    return steps;
}

QVector<WebDavSyncEngine::Step> WebDavSyncEngine::pdfUploadSteps(
    const QVector<PdfTransfer>& transfers)
{
    QVector<Step> steps;
    for (const PdfTransfer& transfer : transfers) {
        steps.append([this, transfer](std::function<void(bool)> next) {
            const QString remotePath = QStringLiteral("pdfs/") + transfer.remoteName;
            const QString sizeLabel = tr("%1 MB")
                .arg(QString::number(QFileInfo(transfer.localPath).size() / (1024.0 * 1024.0),
                                     'f', 1));
            emitProgress(QStringLiteral("pdf"),
                         tr("Uploading PDF %1 (%2)").arg(transfer.remoteName, sizeLabel));
            appendLog(QStringLiteral("pdf upload start %1 (%2 bytes)")
                          .arg(remotePath)
                          .arg(QFileInfo(transfer.localPath).size()));
            m_client->uploadFile(remotePath, transfer.localPath,
                                 byteProgress(QStringLiteral("pdf"),
                                              tr("Uploading PDF %1").arg(transfer.remoteName)),
                                 [this, next, remotePath](bool ok, const QString& error, int status) {
                noteHttpStatus(status);
                if (ok) {
                    ++m_summary.pdfsUploaded;
                    appendLog(QStringLiteral("pdf uploaded ") + remotePath);
                } else {
                    appendLog(QStringLiteral("pdf upload failed %1: %2").arg(remotePath, error));
                    addWarning(tr("PDF upload failed: %1").arg(error));
                }
                next(ok);
            });
        });
    }
    return steps;
}

QVector<WebDavSyncEngine::Step> WebDavSyncEngine::pdfDownloadSteps(
    const QVector<PdfTransfer>& transfers)
{
    QVector<Step> steps;
    for (const PdfTransfer& transfer : transfers) {
        steps.append([this, transfer](std::function<void(bool)> next) {
            const QString remotePath = QStringLiteral("pdfs/") + transfer.remoteName;
            emitProgress(QStringLiteral("pdf"),
                         tr("Downloading PDF %1").arg(transfer.remoteName));
            appendLog(QStringLiteral("pdf download start ") + remotePath);
            m_client->downloadFile(remotePath, transfer.localPath,
                                   byteProgress(QStringLiteral("pdf"),
                                                tr("Downloading PDF %1").arg(transfer.remoteName)),
                                   [this, next, remotePath, transfer](bool ok,
                                                                      const QString& error,
                                                                      int status) {
                noteHttpStatus(status);
                if (ok) {
                    const qint64 expectedSize =
                        m_remotePdfs.value(transfer.remoteName).size;
                    const qint64 actualSize = QFileInfo(transfer.localPath).size();
                    if (expectedSize > 0 && actualSize != expectedSize) {
                        QFile::remove(transfer.localPath);
                        addWarning(tr("PDF download was incomplete (%1 bytes instead of "
                                      "%2); it will be retried.")
                                       .arg(actualSize)
                                       .arg(expectedSize));
                        appendLog(QStringLiteral("pdf download size mismatch %1: %2 vs %3")
                                      .arg(remotePath)
                                      .arg(actualSize)
                                      .arg(expectedSize));
                        next(false);
                        return;
                    }
                    ++m_summary.pdfsDownloaded;
                    appendLog(QStringLiteral("pdf downloaded ") + remotePath);
                } else {
                    appendLog(QStringLiteral("pdf download failed %1: %2").arg(remotePath, error));
                    addWarning(tr("PDF download failed: %1").arg(error));
                }
                next(ok);
            });
        });
    }
    return steps;
}

void WebDavSyncEngine::executePlan(const NotebookPlan& plan,
                                   std::shared_ptr<PlanContext> ctx,
                                   std::function<void(bool)> done)
{
    switch (plan.action) {
    case NotebookAction::UploadNew: {
        const QString bundlePath = plan.localPath;
        if (bundlePath.isEmpty()) {
            addWarning(tr("Notebook has no local path: %1").arg(plan.documentId));
            done(false);
            return;
        }
        preparePdfUploadsAsync(
            bundlePath,
            [this, plan, bundlePath, ctx, done](bool manifestChanged,
                                               const QVector<Step>& pdfSteps) {
                Q_UNUSED(manifestChanged);
                if (m_cancelled || m_completed) {
                    return;
                }
                auto freshOutcome = std::make_shared<LocalNotebookSnapshot>();
                runBackground(
                    [bundlePath, freshOutcome]() { *freshOutcome = scanNotebook(bundlePath); },
                    [this, plan, bundlePath, pdfSteps, freshOutcome, ctx, done]() {
                        const LocalNotebookSnapshot fresh = *freshOutcome;
                        QStringList relPaths = fresh.files.keys();
                        QVector<QString> relPathVector;
                        QSet<QString> relPathSet;
                        for (const QString& relPath : relPaths) {
                            relPathVector.append(relPath);
                            relPathSet.insert(relPath);
                        }
                        ensureCollectionsAsync(
                            plan.remoteDir, relPathSet,
                            pdfSteps.isEmpty() ? QString() : QStringLiteral("pdfs"),
                            [this, plan, bundlePath, relPathVector, pdfSteps, ctx, done](
                                bool collectionsOk) {
                                if (m_cancelled || m_completed) {
                                    return;
                                }
                                if (!collectionsOk) {
                                    addWarning(tr("Notebook upload incomplete: %1")
                                                   .arg(plan.notebookName));
                                    done(false);
                                    return;
                                }
                                QVector<Step> transfers =
                                    uploadSteps(plan.remoteDir, bundlePath, relPathVector, ctx);
                                transfers += pdfSteps;
                                runStepsConcurrent(
                                    transfers,
                                    [this, plan, done](bool transferOk) {
                                        if (m_cancelled || m_completed) {
                                            return;
                                        }
                                        if (!transferOk) {
                                            addWarning(tr("Notebook upload incomplete: %1")
                                                           .arg(plan.notebookName));
                                        }
                                        done(transferOk);
                                    });
                            });
                    });
            });
        return;
    }
    case NotebookAction::Update: {
        const QString bundlePath = plan.localPath;
        QStringList uploads;
        QStringList downloads;
        QStringList deletesRemote;
        QStringList deletesLocal;
        for (const FileAction& action : plan.files) {
            switch (action.type) {
            case FileActionType::Upload:
                uploads.append(action.relPath);
                break;
            case FileActionType::Download:
                downloads.append(action.relPath);
                break;
            case FileActionType::DeleteRemote:
                deletesRemote.append(action.relPath);
                break;
            case FileActionType::DeleteLocal:
                deletesLocal.append(action.relPath);
                break;
            default:
                break;
            }
        }

        auto runUpdate = [this, plan, bundlePath, uploads, downloads, deletesRemote,
                          deletesLocal, ctx, done](bool manifestChanged,
                                                   QVector<Step> pdfUploads) mutable {
            if (m_cancelled || m_completed) {
                return;
            }
            // sync.json may have been rewritten above; make sure the latest
            // copy travels even if the file-level diff missed it.
            if (manifestChanged && !uploads.contains(QStringLiteral("sync.json"))) {
                uploads.append(QStringLiteral("sync.json"));
            }

            QSet<QString> uploadSet;
            for (const QString& relPath : uploads) {
                uploadSet.insert(relPath);
            }
            QVector<QString> uploadVector;
            for (const QString& relPath : uploads) {
                uploadVector.append(relPath);
            }
            QVector<QString> downloadVector;
            for (const QString& relPath : downloads) {
                downloadVector.append(relPath);
            }
            QVector<Step> transfers =
                uploadSteps(plan.remoteDir, bundlePath, uploadVector, ctx);
            transfers += downloadSteps(plan.remoteDir, downloadVector, bundlePath);

            for (const QString& relPath : deletesRemote) {
                transfers.append([this, plan, relPath, ctx](std::function<void(bool)> next) {
                    const QString key = plan.remoteDir + '/' + relPath;
                    m_client->remove(key, [this, next, relPath, key, ctx](
                                              bool ok, const QString& error, int status) {
                        noteHttpStatus(status);
                        if (ok) {
                            ++m_summary.deletedRemote;
                            m_failedOps.remove(key);
                            if (ctx) {
                                ctx->remoteFiles.remove(relPath);
                            }
                        } else {
                            m_failedOps.insert(key, FailedOp::DeleteRemote);
                            addWarning(tr("Could not delete remote file %1: %2")
                                           .arg(relPath, error));
                        }
                        next(ok);
                    });
                });
            }
            for (const QString& relPath : deletesLocal) {
                transfers.append([this, bundlePath, relPath, plan](
                                     std::function<void(bool)> next) {
                    const QString target = QDir(bundlePath).absoluteFilePath(relPath);
                    const QString key = plan.remoteDir + '/' + relPath;
                    if (!QFileInfo::exists(target)) {
                        m_failedOps.remove(key);
                        next(true);
                        return;
                    }
                    if (QFile::remove(target)) {
                        ++m_summary.deletedLocal;
                        m_failedOps.remove(key);
                        next(true);
                    } else {
                        m_failedOps.insert(key, FailedOp::DeleteLocal);
                        addWarning(tr("Could not delete local file: %1").arg(target));
                        next(false);
                    }
                });
            }
            transfers += pdfUploads;

            ensureCollectionsAsync(
                plan.remoteDir, uploadSet,
                pdfUploads.isEmpty() ? QString() : QStringLiteral("pdfs"),
                [this, plan, bundlePath, transfers, downloads, done](bool collectionsOk) {
                    if (m_cancelled || m_completed) {
                        return;
                    }
                    if (!collectionsOk) {
                        addWarning(tr("Update incomplete: %1").arg(plan.notebookName));
                        done(false);
                        return;
                    }
                    runStepsConcurrent(
                        transfers,
                        [this, plan, bundlePath, downloads, done](bool transferOk) {
                            if (m_cancelled || m_completed) {
                                return;
                            }
                            if (!transferOk) {
                                addWarning(tr("Update incomplete: %1").arg(plan.notebookName));
                                done(false);
                                return;
                            }
                            runPdfDownloadPhase(
                                bundlePath,
                                [this, bundlePath, downloads, done](bool pdfOk) {
                                    if (m_cancelled || m_completed) {
                                        return;
                                    }
                                    if (!pdfOk) {
                                        addWarning(
                                            tr("Some PDFs could not be downloaded."));
                                    }
                                    patchPdfPaths(bundlePath);
                                    // A rename on another device arrives as a new document.json
                                    // downloaded into the existing (old-named) bundle folder.
                                    // The library cache still holds the old name, so the launcher
                                    // would keep showing it. Refresh the display name from the
                                    // manifest we just downloaded. Library-only metadata (star,
                                    // folder, access history) is preserved by this refresh.
                                    if (downloads.contains(QStringLiteral("document.json"))) {
                                        NotebookLibrary::instance()->refreshNotebookName(bundlePath);
                                    }
                                    done(pdfOk);
                                });
                        });
                });
        };

        if (!uploads.isEmpty()) {
            preparePdfUploadsAsync(
                bundlePath,
                [runUpdate](bool changed, const QVector<Step>& pdfSteps) mutable {
                    runUpdate(changed, pdfSteps);
                });
        } else {
            runUpdate(false, QVector<Step>());
        }
        return;
    }
    case NotebookAction::DownloadNew: {
        const QString tempDir =
            QDir(notebooksDir()).absoluteFilePath(QStringLiteral(".sync-") + plan.documentId);
        QDir(tempDir).removeRecursively();
        if (!QDir().mkpath(tempDir)) {
            addWarning(tr("Cannot create local folder for %1").arg(plan.documentId));
            done(false);
            return;
        }

        QStringList relPaths;
        auto remoteIt = m_remote.constFind(plan.documentId);
        if (remoteIt != m_remote.constEnd()) {
            relPaths = remoteIt.value().files.keys();
        }
        QVector<QString> relVector;
        for (const QString& relPath : relPaths) {
            relVector.append(relPath);
        }

        QVector<Step> steps = downloadSteps(plan.remoteDir, relVector, tempDir);
        runStepsConcurrent(steps, [this, plan, tempDir, done](bool ok) {
            if (m_cancelled || m_completed) {
                return;
            }
            if (!ok) {
                addWarning(tr("Download incomplete: %1").arg(plan.notebookName));
                QDir(tempDir).removeRecursively();
                done(false);
                return;
            }
            runPdfDownloadPhase(tempDir, [this, plan, tempDir, done](bool pdfOk) {
                Q_UNUSED(pdfOk);
                if (m_cancelled || m_completed) {
                    return;
                }
                patchPdfPaths(tempDir);
                const ManifestInfo info = readNotebookManifest(tempDir);
                const QString displayName =
                    info.name.isEmpty() ? plan.documentId.left(8) : info.name;
                const QString target = uniqueBundlePath(displayName);
                const bool moved = QDir().rename(tempDir, target);
                if (!moved) {
                    addWarning(tr("Could not move downloaded notebook into place: %1")
                                   .arg(target));
                    QDir(tempDir).removeRecursively();
                } else {
                    m_localPaths.insert(plan.documentId, target);
                    NotebookLibrary::instance()->addToRecent(target);
                    // The folder layout came from another device; file it here
                    // too so the library looks the same everywhere.
                    const QString folder = m_folderAssignments.value(plan.documentId);
                    if (!folder.isEmpty()) {
                        NotebookLibrary::instance()->setStarredFolder(target, folder);
                    }
                }
                done(moved);
            });
        });
        return;
    }
    case NotebookAction::DeleteRemote:
        runSteps({[this, plan, done](std::function<void(bool)> next) {
                      // Keep the server copy recoverable: move it aside instead
                      // of deleting it. pruneTrash() clears old entries later.
                      const QString parked = QStringLiteral("trash/")
                          + QString::number(QDateTime::currentMSecsSinceEpoch())
                          + QLatin1Char('_') + plan.documentId;
                      m_client->makeCollection(QStringLiteral("trash"),
                                               [this, plan, parked, next, done](bool, const QString&, int status) {
                          noteHttpStatus(status);
                          m_client->moveCollection(plan.remoteDir, parked,
                                                   [this, plan, next, done, parked](
                                                       bool moved, const QString& error, int moveStatus) {
                              noteHttpStatus(moveStatus);
                              if (moved) {
                                  ++m_summary.deletedRemote;
                                  appendLog(QStringLiteral("parked deleted notebook in ") + parked);
                                  m_state.notebooks.remove(plan.documentId);
                                  saveState();
                                  // The deletion is done; forget the intent so a later
                                  // restore of the same id is not deleted again.
                                  NotebookLibrary::instance()->clearDeletedNotebookIds(
                                      {plan.documentId});
                                  next(true);
                                  return;
                              }
                              // Never fall back to DELETE: a failed move must
                              // leave the data where it is, and the next run
                              // retries once the server cooperates.
                              addWarning(tr("Could not move a deleted notebook to the "
                                            "server trash (%1); it was left in place.")
                                             .arg(error));
                              next(false);
                          });
                      });
                  }},
                 [done](bool ok) { done(ok); });
        return;
    case NotebookAction::DeleteLocal: {
        const QString bundlePath = plan.localPath;
        bool removed = true;
        if (!bundlePath.isEmpty() && QDir(bundlePath).exists()) {
            // Automatic syncs can reach this path with the user not looking, so
            // prefer the trash over an unrecoverable delete.
            removed = QFile::moveToTrash(bundlePath);
            if (removed) {
                appendLog(QStringLiteral("moved deleted notebook to trash: ") + bundlePath);
            } else {
                removed = QDir(bundlePath).removeRecursively();
            }
            if (removed) {
                ++m_summary.deletedLocal;
            } else {
                addWarning(tr("Could not delete local notebook: %1").arg(bundlePath));
            }
        }
        if (removed) {
            if (!bundlePath.isEmpty()) {
                NotebookLibrary::instance()->removeFromRecent(bundlePath);
            }
            m_state.notebooks.remove(plan.documentId);
            saveState();
        }
        done(removed);
        return;
    }
    case NotebookAction::UpToDate:
    case NotebookAction::Conflict:
        done(true);
        return;
    }
}

void WebDavSyncEngine::executeKeepLocal(const NotebookPlan& plan,
                                        std::shared_ptr<PlanContext> ctx,
                                        std::function<void(bool)> done)
{
    const QString bundlePath = plan.localPath;
    if (bundlePath.isEmpty()) {
        addWarning(tr("Notebook has no local path: %1").arg(plan.documentId));
        done(false);
        return;
    }

    preparePdfUploadsAsync(
        bundlePath,
        [this, plan, bundlePath, ctx, done](bool manifestChanged,
                                           const QVector<Step>& pdfSteps) {
            Q_UNUSED(manifestChanged);
            if (m_cancelled || m_completed) {
                return;
            }
            auto freshOutcome = std::make_shared<LocalNotebookSnapshot>();
            runBackground(
                [bundlePath, freshOutcome]() { *freshOutcome = scanNotebook(bundlePath); },
                [this, plan, bundlePath, pdfSteps, freshOutcome, ctx, done]() {
                    const LocalNotebookSnapshot fresh = *freshOutcome;
                    QVector<QString> relVector;
                    QSet<QString> localRelPaths;
                    for (auto it = fresh.files.constBegin(); it != fresh.files.constEnd();
                         ++it) {
                        relVector.append(it.key());
                        localRelPaths.insert(it.key());
                    }

                    QStringList remoteOnly;
                    auto remoteIt = m_remote.constFind(plan.documentId);
                    if (remoteIt != m_remote.constEnd()) {
                        for (auto it = remoteIt.value().files.constBegin();
                             it != remoteIt.value().files.constEnd(); ++it) {
                            if (!localRelPaths.contains(it.key())) {
                                remoteOnly.append(it.key());
                            }
                        }
                    }

                    ensureCollectionsAsync(
                        plan.remoteDir, localRelPaths,
                        pdfSteps.isEmpty() ? QString() : QStringLiteral("pdfs"),
                        [this, plan, bundlePath, relVector, remoteOnly, pdfSteps, ctx,
                         done](bool collectionsOk) {
                            if (m_cancelled || m_completed) {
                                return;
                            }
                            if (!collectionsOk) {
                                done(false);
                                return;
                            }
                            QVector<Step> transfers =
                                uploadSteps(plan.remoteDir, bundlePath, relVector, ctx);
                            for (const QString& relPath : remoteOnly) {
                                transfers.append([this, plan, relPath, ctx](
                                                     std::function<void(bool)> next) {
                                    const QString key = plan.remoteDir + '/' + relPath;
                                    m_client->remove(
                                        key, [this, next, key, relPath, ctx](
                                                 bool ok, const QString& error, int status) {
                                            noteHttpStatus(status);
                                            if (ok) {
                                                ++m_summary.deletedRemote;
                                                m_failedOps.remove(key);
                                                if (ctx) {
                                                    ctx->remoteFiles.remove(relPath);
                                                }
                                            } else {
                                                m_failedOps.insert(key,
                                                                   FailedOp::DeleteRemote);
                                                addWarning(error);
                                            }
                                            next(ok);
                                        });
                                });
                            }
                            transfers += pdfSteps;
                            runStepsConcurrent(
                                transfers,
                                [this, done](bool transferOk) {
                                    if (m_cancelled || m_completed) {
                                        return;
                                    }
                                    if (transferOk) {
                                        ++m_summary.conflictsResolved;
                                    }
                                    done(transferOk);
                                });
                        });
                });
        });
}

void WebDavSyncEngine::executeKeepRemote(const NotebookPlan& plan,
                                         std::shared_ptr<PlanContext> ctx,
                                         std::function<void(bool)> done)
{
    const QString bundlePath = plan.localPath;
    if (bundlePath.isEmpty() || !QDir(bundlePath).exists()) {
        done(false);
        return;
    }

    auto remoteIt = m_remote.constFind(plan.documentId);
    if (remoteIt == m_remote.constEnd()) {
        done(false);
        return;
    }

    QVector<QString> relVector;
    QSet<QString> remoteRelPaths;
    for (auto it = remoteIt.value().files.constBegin();
         it != remoteIt.value().files.constEnd(); ++it) {
        relVector.append(it.key());
        remoteRelPaths.insert(it.key());
    }

    auto localOutcome = std::make_shared<LocalNotebookSnapshot>();
    runBackground(
        [bundlePath, localOutcome]() { *localOutcome = scanNotebook(bundlePath); },
        [this, plan, bundlePath, relVector, remoteRelPaths, localOutcome, ctx, done]() {
            const LocalNotebookSnapshot local = *localOutcome;
            QStringList localOnly;
            for (auto it = local.files.constBegin(); it != local.files.constEnd(); ++it) {
                if (!remoteRelPaths.contains(it.key())) {
                    localOnly.append(it.key());
                }
            }

            QVector<Step> steps = downloadSteps(plan.remoteDir, relVector, bundlePath);
            for (const QString& relPath : localOnly) {
                steps.append([this, bundlePath, relPath, plan](std::function<void(bool)> next) {
                    const QString target = QDir(bundlePath).absoluteFilePath(relPath);
                    const QString key = plan.remoteDir + '/' + relPath;
                    if (!QFileInfo::exists(target)) {
                        m_failedOps.remove(key);
                        next(true);
                        return;
                    }
                    if (QFile::remove(target)) {
                        ++m_summary.deletedLocal;
                        m_failedOps.remove(key);
                        next(true);
                    } else {
                        m_failedOps.insert(key, FailedOp::DeleteLocal);
                        addWarning(tr("Could not delete local file: %1").arg(target));
                        next(false);
                    }
                });
            }

            runStepsConcurrent(steps, [this, plan, bundlePath, ctx, done](bool ok) {
                if (m_cancelled || m_completed) {
                    return;
                }
                if (!ok) {
                    done(false);
                    return;
                }
                runPdfDownloadPhase(bundlePath, [this, bundlePath, ctx, done](bool pdfOk) {
                    if (m_cancelled || m_completed) {
                        return;
                    }
                    Q_UNUSED(pdfOk);
                    patchPdfPaths(bundlePath);
                    ++m_summary.conflictsResolved;
                    if (!pdfOk) {
                        ctx->baselineComplete = false;
                    }
                    done(true);
                });
            });
        });
}

void WebDavSyncEngine::executeKeepBoth(const NotebookPlan& plan,
                                       std::shared_ptr<PlanContext> ctx,
                                       std::function<void(bool)> done)
{
    auto remoteIt = m_remote.constFind(plan.documentId);
    if (remoteIt == m_remote.constEnd() || plan.localPath.isEmpty()) {
        executeKeepLocal(plan, ctx, done);
        return;
    }

    const QString tempDir = QDir(notebooksDir())
                                .absoluteFilePath(QStringLiteral(".sync-copy-")
                                                  + plan.documentId + QLatin1Char('-')
                                                  + QString::number(QDateTime::currentMSecsSinceEpoch()));
    QDir(tempDir).removeRecursively();
    if (!QDir().mkpath(tempDir)) {
        addWarning(tr("Cannot create a conflict copy folder."));
        executeKeepLocal(plan, ctx, done);
        return;
    }

    QVector<QString> relVector;
    for (auto it = remoteIt.value().files.constBegin();
         it != remoteIt.value().files.constEnd(); ++it) {
        relVector.append(it.key());
    }

    QVector<Step> steps = downloadSteps(plan.remoteDir, relVector, tempDir);
    runStepsConcurrent(steps, [this, plan, tempDir, ctx, done](bool ok) {
        if (m_cancelled || m_completed) {
            return;
        }
        if (!ok) {
            QDir(tempDir).removeRecursively();
            executeKeepLocal(plan, ctx, done);
            return;
        }
        runPdfDownloadPhase(tempDir, [this, plan, tempDir, ctx, done](bool pdfOk) {
            Q_UNUSED(pdfOk);
            if (m_cancelled || m_completed) {
                return;
            }
            patchPdfPaths(tempDir);

            // The copy needs its own identity so both notebooks can sync.
            QFile file(QDir(tempDir).absoluteFilePath(QStringLiteral("document.json")));
            if (file.open(QIODevice::ReadOnly)) {
                const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
                file.close();
                if (doc.isObject()) {
                    QJsonObject obj = doc.object();
                    obj["notebook_id"] =
                        QUuid::createUuid().toString(QUuid::WithoutBraces);
                    const QString baseName =
                        obj.value("name").toString(plan.notebookName);
                    obj["name"] = baseName + tr(" (server copy)");
                    writeJsonFile(QDir(tempDir).absoluteFilePath(QStringLiteral("document.json")),
                                  obj);
                }
            }

            const ManifestInfo info = readNotebookManifest(tempDir);
            const QString displayName =
                info.name.isEmpty() ? tr("Notebook (server copy)") : info.name;
            const QString target = uniqueBundlePath(displayName);
            if (QDir().rename(tempDir, target)) {
                NotebookLibrary::instance()->addToRecent(target);
            } else {
                addWarning(tr("Could not move the server copy into place."));
            }

            executeKeepLocal(plan, ctx, done);
        });
    });
}

void WebDavSyncEngine::pruneTrash(std::function<void()> done)
{
    m_client->list(QStringLiteral("trash"), false,
                   [this, done](bool ok, const QVector<WebDavEntry>& entries,
                                const QString&, int) {
        if (!ok) {
            // No trash folder yet (or the server refuses the listing): nothing
            // to prune, and this must never fail the sync.
            done();
            return;
        }

        struct Item {
            QString path;
            qint64 stamp;
        };
        QVector<Item> items;
        for (const WebDavEntry& entry : entries) {
            if (!entry.isDir) {
                continue;
            }
            const QString name = QFileInfo(entry.relPath).fileName();
            const int separator = name.indexOf(QLatin1Char('_'));
            bool parsed = false;
            const qint64 stamp =
                separator > 0 ? name.left(separator).toLongLong(&parsed) : 0;
            items.append({entry.relPath, parsed ? stamp : entry.mtimeMs});
        }
        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            return a.stamp > b.stamp;
        });

        const qint64 cutoff = QDateTime::currentMSecsSinceEpoch()
            - qint64(kTrashRetentionDays) * 24 * 60 * 60 * 1000;
        QStringList doomed;
        for (int i = 0; i < items.size(); ++i) {
            if (i >= kTrashMaxEntries || (items.at(i).stamp > 0 && items.at(i).stamp < cutoff)) {
                doomed.append(items.at(i).path);
            }
        }
        if (doomed.isEmpty()) {
            pruneTrashPdfs(done);
            return;
        }

        auto index = std::make_shared<int>(0);
        auto next = std::make_shared<std::function<void()>>();
        *next = [this, doomed, index, next, done]() {
            if (m_cancelled || *index >= doomed.size()) {
                pruneTrashPdfs(done);
                return;
            }
            const QString path = doomed.at((*index)++);
            m_client->remove(path, [this, path, next](bool removed, const QString& error, int) {
                if (removed) {
                    appendLog(QStringLiteral("trash pruned ") + path);
                } else {
                    addWarning(tr("Could not prune the server trash entry %1: %2")
                                   .arg(path, error));
                }
                (*next)();
            });
        };
        (*next)();
    });
}

void WebDavSyncEngine::pruneTrashPdfs(std::function<void()> done)
{
    // PDFs deleted through the PDF library are parked as flat files under
    // trash/pdfs/, so they need their own pass with the same limits.
    m_client->list(QStringLiteral("trash/pdfs"), false,
                   [this, done](bool ok, const QVector<WebDavEntry>& entries,
                                const QString&, int) {
        if (!ok) {
            done();
            return;
        }
        struct Item {
            QString path;
            qint64 stamp;
        };
        QVector<Item> items;
        for (const WebDavEntry& entry : entries) {
            if (entry.isDir) {
                continue;
            }
            const QString name = QFileInfo(entry.relPath).fileName();
            const int separator = name.indexOf(QLatin1Char('_'));
            bool parsed = false;
            const qint64 stamp =
                separator > 0 ? name.left(separator).toLongLong(&parsed) : 0;
            items.append({entry.relPath, parsed ? stamp : entry.mtimeMs});
        }
        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            return a.stamp > b.stamp;
        });

        const qint64 cutoff = QDateTime::currentMSecsSinceEpoch()
            - qint64(kTrashRetentionDays) * 24 * 60 * 60 * 1000;
        QStringList doomed;
        for (int i = 0; i < items.size(); ++i) {
            if (i >= kTrashMaxEntries || (items.at(i).stamp > 0 && items.at(i).stamp < cutoff)) {
                doomed.append(items.at(i).path);
            }
        }
        if (doomed.isEmpty()) {
            done();
            return;
        }

        auto index = std::make_shared<int>(0);
        auto next = std::make_shared<std::function<void()>>();
        *next = [this, doomed, index, next, done]() {
            if (m_cancelled || *index >= doomed.size()) {
                done();
                return;
            }
            const QString path = doomed.at((*index)++);
            m_client->remove(path, [this, path, next](bool removed, const QString& error, int) {
                if (removed) {
                    appendLog(QStringLiteral("trash pdf pruned ") + path);
                } else {
                    addWarning(tr("Could not prune the trashed PDF %1: %2").arg(path, error));
                }
                (*next)();
            });
        };
        (*next)();
    });
}

void WebDavSyncEngine::runSteps(const QVector<Step>& steps,
                                std::function<void(bool)> done)
{
    if (steps.isEmpty()) {
        done(true);
        return;
    }

    auto index = std::make_shared<int>(0);
    auto runner = std::make_shared<std::function<void(bool)>>();
    *runner = [this, steps, done, index, runner](bool ok) {
        if (m_cancelled || !ok) {
            done(ok);
            return;
        }
        if (*index >= steps.size()) {
            done(true);
            return;
        }
        const Step step = steps.at((*index)++);
        step([runner](bool stepOk) { (*runner)(stepOk); });
    };
    (*runner)(true);
}

void WebDavSyncEngine::runPdfDownloadPhase(const QString& bundlePath,
                                           std::function<void(bool)> done)
{
    m_pdfDownloadQueue.append([this, bundlePath, done]() {
        const QVector<PdfTransfer> downloads = preparePdfDownloads(bundlePath);
        const QVector<Step> steps = pdfDownloadSteps(downloads);
        runStepsConcurrent(steps, [this, done](bool ok) {
            done(ok);
            m_pdfDownloadBusy = false;
            pumpPdfDownloadQueue();
        });
    });
    pumpPdfDownloadQueue();
}

void WebDavSyncEngine::pumpPdfDownloadQueue()
{
    if (m_pdfDownloadBusy || m_cancelled || m_completed) {
        return;
    }
    if (m_pdfDownloadQueue.isEmpty()) {
        return;
    }
    auto task = m_pdfDownloadQueue.takeFirst();
    m_pdfDownloadBusy = true;
    task();
}

void WebDavSyncEngine::acquireTransferSlot(std::function<void()> start)
{
    if (m_cancelled || m_completed) {
        return;
    }
    m_slotQueue.append(std::move(start));
    pumpTransferSlots();
}

void WebDavSyncEngine::releaseTransferSlot()
{
    if (m_activeTransfers > 0) {
        --m_activeTransfers;
    }
    pumpTransferSlots();
}

void WebDavSyncEngine::pumpTransferSlots()
{
    if (m_pumpingSlots || m_cancelled || m_completed || m_backoffActive) {
        return;
    }
    m_pumpingSlots = true;
    while (!m_cancelled && !m_completed && !m_backoffActive
           && m_activeTransfers < m_parallelLimit && !m_slotQueue.isEmpty()) {
        const std::function<void()> start = m_slotQueue.takeFirst();
        ++m_activeTransfers;
        start();
    }
    m_pumpingSlots = false;
}

void WebDavSyncEngine::noteHttpStatus(int status)
{
    if (status == 429 || status == 503) {
        // The server is throttling: halve the pool and pause new starts so the
        // rest of the queue does not pile on while the server recovers.
        m_parallelLimit = qMax(1, m_parallelLimit / 2);
        m_successStreak = 0;
        startBackoff();
        return;
    }
    if (status >= 200 && status < 300) {
        if (++m_successStreak >= kSuccessRamp) {
            m_successStreak = 0;
            if (m_parallelLimit < kMaxParallelTransfers) {
                ++m_parallelLimit;
            }
            pumpTransferSlots();
        }
    }
}

void WebDavSyncEngine::startBackoff()
{
    m_backoffMs = m_backoffMs <= 0 ? kBackoffInitialMs
                                   : qMin(kBackoffMaxMs, m_backoffMs * 2);
    m_backoffActive = true;
    if (!m_backoffTimer) {
        m_backoffTimer = new QTimer(this);
        m_backoffTimer->setSingleShot(true);
        connect(m_backoffTimer, &QTimer::timeout, this, [this]() {
            m_backoffActive = false;
            pumpTransferSlots();
        });
    }
    m_backoffTimer->start(m_backoffMs);
}

void WebDavSyncEngine::runStepsConcurrent(const QVector<Step>& steps,
                                          std::function<void(bool)> done)
{
    if (steps.isEmpty()) {
        done(true);
        return;
    }

    struct Shared {
        QVector<Step> steps;
        std::function<void(bool)> done;
        int next = 0;
        int active = 0;
        int failures = 0;
        bool stopped = false;
        bool finished = false;
        std::function<void()> pump;
    };
    auto shared = std::make_shared<Shared>();
    shared->steps = steps;
    shared->done = std::move(done);

    shared->pump = [this, shared]() {
        if (shared->finished || shared->stopped) {
            return;
        }
        if (m_cancelled || m_completed) {
            shared->finished = true;
            shared->stopped = true;
            shared->done(false);
            return;
        }

        while (shared->failures == 0 && shared->next < shared->steps.size()) {
            const Step step = shared->steps.at(shared->next++);
            ++shared->active;
            acquireTransferSlot([this, step, shared]() {
                if (shared->finished || shared->stopped || m_cancelled || m_completed) {
                    // The batch failed or was cancelled while this step waited
                    // for a transfer slot; it must not start any more work.
                    if (shared->active > 0) {
                        --shared->active;
                    }
                    releaseTransferSlot();
                    if (!shared->finished && shared->failures > 0
                        && shared->active == 0) {
                        shared->finished = true;
                        shared->done(false);
                    }
                    return;
                }
                step([this, shared](bool ok) {
                    if (shared->active > 0) {
                        --shared->active;
                    }
                    if (!ok && !shared->finished) {
                        ++shared->failures;
                        shared->stopped = true;
                    }
                    // Free the permit before chaining, so the next stage or
                    // another notebook can start immediately.
                    releaseTransferSlot();
                    if (shared->finished) {
                        return;
                    }
                    if (shared->failures > 0) {
                        // In-flight transfers still finish; nothing new starts.
                        if (shared->active == 0) {
                            shared->finished = true;
                            shared->done(false);
                        }
                        return;
                    }
                    if (shared->next >= shared->steps.size() && shared->active == 0) {
                        shared->finished = true;
                        shared->done(true);
                        return;
                    }
                    shared->pump();
                });
            });
        }

        if (shared->failures == 0 && shared->next >= shared->steps.size()
            && shared->active == 0 && !shared->finished) {
            shared->finished = true;
            shared->done(true);
        }
    };

    shared->pump();
}

QString WebDavSyncEngine::localPdfForEntry(const PdfMappingEntry& entry) const
{
    if (entry.remoteName.isEmpty() || !isSafeFileName(entry.remoteName)) {
        return QString();
    }
    const QFileInfo managed(QDir(pdfsDir()).absoluteFilePath(entry.remoteName));
    if (managed.exists() && managed.size() > 0) {
        return managed.absoluteFilePath();
    }
    // The file this device uploaded from still satisfies the mapping; pointing
    // the notebook at it is better than downloading a second copy.
    const auto known = m_state.pdfs.constFind(entry.sha256);
    if (known != m_state.pdfs.constEnd()) {
        const QFileInfo source(known.value().sourcePath);
        if (source.exists() && source.isFile() && source.size() > 0) {
            return source.absoluteFilePath();
        }
    }
    return QString();
}

void WebDavSyncEngine::preparePdfUploadsAsync(
    const QString& bundlePath,
    std::function<void(bool manifestChanged, const QVector<Step>& pdfSteps)> done)
{
    QFile manifestFile(QDir(bundlePath).absoluteFilePath(QStringLiteral("document.json")));
    if (!manifestFile.open(QIODevice::ReadOnly)) {
        done(false, QVector<Step>());
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(manifestFile.readAll());
    manifestFile.close();
    if (!doc.isObject()) {
        done(false, QVector<Step>());
        return;
    }
    const QJsonObject root = doc.object();
    const bool hasSources = root.value("pdf_sources").isArray();

    struct SourceRef {
        QString key;
        QString path;
        QString relativePath;
        bool bundled = false;
    };
    QVector<SourceRef> sources;

    if (hasSources) {
        const QJsonArray array = root.value("pdf_sources").toArray();
        for (const QJsonValue& value : array) {
            const QJsonObject source = value.toObject();
            SourceRef ref;
            ref.key = source.value("id").toString();
            if (ref.key.isEmpty()) {
                ref.key = QStringLiteral("primary");
            }
            ref.path = source.value("path").toString();
            ref.relativePath = source.value("relative_path").toString();
            ref.bundled = source.value("bundled").toBool(false);
            sources.append(ref);
        }
    } else {
        SourceRef ref;
        ref.key = QStringLiteral("primary");
        ref.path = root.value("pdf_path").toString();
        ref.relativePath = root.value("pdf_relative_path").toString();
        sources.append(ref);
    }

    QVector<PdfSourceTask> tasks;
    for (const SourceRef& source : sources) {
        if (source.bundled) {
            continue;
        }
        // A notebook without a PDF has an empty pdf_path; that is normal and
        // must not be reported as a missing file.
        if (source.path.isEmpty() && source.relativePath.isEmpty()) {
            continue;
        }
        QString resolved = source.path;
        if (resolved.isEmpty() || !QFileInfo::exists(resolved)) {
            if (!source.relativePath.isEmpty()) {
                resolved = QDir(bundlePath).absoluteFilePath(source.relativePath);
            }
        }
        PdfSourceTask task;
        task.key = source.key;
        task.absolutePath = resolved.isEmpty() ? resolved
                                               : QFileInfo(resolved).absoluteFilePath();
        task.displayedPath = source.path.isEmpty() ? source.relativePath : source.path;
        tasks.append(task);
    }

    const QString bundleName = QFileInfo(bundlePath).fileName();
    const QString documentId = root.value("notebook_id").toString();
    const QString pdfsRoot = pdfsDir();
    const QMap<QString, PdfSyncState> hashCache = m_state.pdfHashes;
    auto outcomes = std::make_shared<QVector<PdfSourceOutcome>>();

    runBackground(
        [tasks, pdfsRoot, hashCache, outcomes]() {
            outcomes->reserve(tasks.size());
            for (const PdfSourceTask& task : tasks) {
                outcomes->append(preparePdfSource(task, pdfsRoot, hashCache));
            }
        },
        [this, done, outcomes, documentId, bundlePath, bundleName]() {
            NotebookSyncManifest manifest;
            manifest.format = 1;
            manifest.documentId = documentId;
            QVector<PdfTransfer> transfers;
            bool copiedToManaged = false;

            for (const PdfSourceOutcome& o : *outcomes) {
                // Hashing a large PDF can take a while; that is still progress.
                touchActivity();
                if (o.missing) {
                    addWarning(tr("The PDF for notebook %1 is missing: %2")
                                   .arg(bundleName, o.displayedPath));
                    continue;
                }
                if (o.hashFailed) {
                    addWarning(tr("Cannot hash PDF: %1").arg(o.displayedPath));
                    continue;
                }
                if (!o.ok) {
                    continue;
                }
                if (o.managedCopyFailed) {
                    addWarning(tr("Could not keep a managed copy of the PDF %1")
                                   .arg(o.fileName));
                }
                if (!o.logLine.isEmpty()) {
                    appendLog(o.logLine);
                }

                PdfMappingEntry entry;
                entry.sourceKey = o.key;
                entry.remoteName = o.remoteName;
                entry.sha256 = o.sha256;
                entry.size = o.size;
                entry.fileName = o.fileName;
                manifest.pdfs.insert(entry.sourceKey, entry);

                if (o.copiedToManaged) {
                    copiedToManaged = true;
                }

                PdfSyncState pdfState;
                pdfState.remoteName = entry.remoteName;
                pdfState.sha256 = o.sha256;
                pdfState.size = o.size;
                pdfState.sourcePath = o.localPath;
                pdfState.sourceMtimeMs = o.mtimeMs;
                m_state.pdfs.insert(o.sha256, pdfState);

                PdfSyncState hashState;
                hashState.remoteName = entry.remoteName;
                hashState.sha256 = o.sha256;
                hashState.size = o.size;
                hashState.sourcePath = o.absoluteSourcePath;
                hashState.sourceMtimeMs = o.mtimeMs;
                m_state.pdfHashes.insert(o.absoluteSourcePath, hashState);

                // Presence is not enough: a half-written or 0-byte copy on the server
                // used to look "already uploaded", so every device kept downloading
                // the broken file while sync reported everything as up to date.
                const auto remotePdf = m_remotePdfs.constFind(entry.remoteName);
                const bool missingRemote = remotePdf == m_remotePdfs.constEnd();
                const bool damagedRemote =
                    !missingRemote && o.size > 0 && remotePdf.value().size != o.size;
                if (damagedRemote) {
                    addWarning(tr("The server copy of %1 has the wrong size (%2 bytes instead of "
                                  "%3); uploading it again.")
                                   .arg(entry.remoteName)
                                   .arg(remotePdf.value().size)
                                   .arg(o.size));
                    appendLog(QStringLiteral("pdf size mismatch on the server: %1 (%2 vs %3)")
                                  .arg(entry.remoteName)
                                  .arg(remotePdf.value().size)
                                  .arg(o.size));
                }
                if ((missingRemote || damagedRemote)
                    && !m_uploadedPdfNames.contains(entry.remoteName)) {
                    m_uploadedPdfNames.insert(entry.remoteName);
                    PdfTransfer transfer;
                    transfer.remoteName = entry.remoteName;
                    transfer.localPath = o.localPath;
                    transfers.append(transfer);
                }
            }

            const NotebookSyncManifest existing = NotebookSyncManifest::load(bundlePath);
            const bool changed = existing.toJson() != manifest.toJson();
            const QString manifestPath =
                QDir(bundlePath).absoluteFilePath(QStringLiteral("sync.json"));
            if (manifest.pdfs.isEmpty()) {
                // The notebook has no PDF: drop a manifest left by an older build so
                // the bundle does not carry a meaningless file around.
                if (QFileInfo::exists(manifestPath)) {
                    const NotebookSyncManifest previous =
                        NotebookSyncManifest::load(bundlePath);
                    if (previous.pdfs.isEmpty() && QFile::remove(manifestPath)) {
                        appendLog(QStringLiteral("removed empty sync.json from ")
                                  + bundlePath);
                    }
                }
                done(false, QVector<Step>());
                return;
            }

            bool manifestChanged = false;
            if (changed) {
                if (manifest.save(bundlePath)) {
                    manifestChanged = true;
                } else {
                    addWarning(tr("Could not write sync.json for %1")
                                   .arg(QFileInfo(bundlePath).fileName()));
                }
            }
            if (copiedToManaged) {
                // document.json still names the user's original file; point it at the
                // managed copy so every device sees the same, portable reference.
                patchPdfPaths(bundlePath);
            }
            QVector<Step> pdfSteps;
            if (!transfers.isEmpty()) {
                pdfSteps = pdfUploadSteps(transfers);
            }
            done(manifestChanged, pdfSteps);
        });
}

QVector<WebDavSyncEngine::PdfTransfer> WebDavSyncEngine::preparePdfDownloads(
    const QString& bundlePath)
{
    QVector<PdfTransfer> transfers;
    const NotebookSyncManifest manifest = NotebookSyncManifest::load(bundlePath);
    for (auto it = manifest.pdfs.constBegin(); it != manifest.pdfs.constEnd(); ++it) {
        const PdfMappingEntry& entry = it.value();
        if (entry.remoteName.isEmpty()) {
            continue;
        }
        if (!isSafeFileName(entry.remoteName)) {
            addWarning(tr("Ignored an unsafe PDF reference: %1").arg(entry.remoteName));
            continue;
        }
        if (!localPdfForEntry(entry).isEmpty()) {
            // Already here: either the managed copy or the file this device
            // uploaded from. patchPdfPaths() points the notebook at it.
            continue;
        }
        const auto remotePdf = m_remotePdfs.constFind(entry.remoteName);
        if (remotePdf == m_remotePdfs.constEnd()) {
            addWarning(tr("PDF not found on the server: %1").arg(entry.remoteName));
            continue;
        }
        if (remotePdf.value().size <= 0) {
            // Copying a 0-byte file around turns one broken upload into a
            // broken library on every device, and the notebook then cannot be
            // opened at all.
            addWarning(tr("The server copy of %1 is empty (0 bytes) and was not "
                          "downloaded. Sync from a device that still has the PDF to "
                          "restore it.")
                           .arg(entry.remoteName));
            appendLog(QStringLiteral("skipped empty remote pdf: ") + entry.remoteName);
            continue;
        }
        PdfTransfer transfer;
        transfer.remoteName = entry.remoteName;
        transfer.localPath = QDir(pdfsDir()).absoluteFilePath(entry.remoteName);
        transfers.append(transfer);
    }
    return transfers;
}

void WebDavSyncEngine::patchPdfPaths(const QString& bundlePath)
{
    const NotebookSyncManifest manifest = NotebookSyncManifest::load(bundlePath);
    if (manifest.pdfs.isEmpty()) {
        return;
    }

    const QString manifestPath = QDir(bundlePath).absoluteFilePath(QStringLiteral("document.json"));
    QFile file(manifestPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();
    if (!doc.isObject()) {
        return;
    }

    QJsonObject root = doc.object();
    const bool hasSources = root.value("pdf_sources").isArray();
    QJsonArray sources = root.value("pdf_sources").toArray();
    const QString primaryId = root.value("pdf_primary_id").toString();

    auto updateSourceObject = [](QJsonObject& source, const QString& path,
                                 const QString& relativePath, qint64 size,
                                 const QString& identityHash) {
        source["path"] = path;
        source["relative_path"] = relativePath;
        source["size"] = static_cast<double>(size);
        if (!identityHash.isEmpty()) {
            source["hash"] = identityHash;
        }
    };

    for (auto it = manifest.pdfs.constBegin(); it != manifest.pdfs.constEnd(); ++it) {
        const PdfMappingEntry& entry = it.value();
        if (!isSafeFileName(entry.remoteName)) {
            continue;
        }
        const QString target = localPdfForEntry(entry);
        if (target.isEmpty()) {
            continue;
        }
        const QString relativePath = QDir(bundlePath).relativeFilePath(target);
        const qint64 size = QFileInfo(target).size();
        const QString identityHash = pdfIdentityHash(target);

        if (entry.sourceKey == QLatin1String("primary")) {
            if (hasSources && !sources.isEmpty()) {
                int index = -1;
                if (!primaryId.isEmpty()) {
                    for (int i = 0; i < sources.size(); ++i) {
                        if (sources.at(i).toObject().value("id").toString() == primaryId) {
                            index = i;
                            break;
                        }
                    }
                }
                if (index < 0) {
                    index = 0;
                }
                QJsonObject source = sources.at(index).toObject();
                updateSourceObject(source, target, relativePath, size, identityHash);
                sources[index] = source;
            }
            root["pdf_path"] = target;
            root["pdf_relative_path"] = relativePath;
            root["pdf_size"] = static_cast<double>(size);
            if (!identityHash.isEmpty()) {
                root["pdf_hash"] = identityHash;
            }
            continue;
        }

        if (hasSources) {
            bool updatedPrimary = false;
            for (int i = 0; i < sources.size(); ++i) {
                QJsonObject source = sources.at(i).toObject();
                if (source.value("id").toString() != entry.sourceKey) {
                    continue;
                }
                updateSourceObject(source, target, relativePath, size, identityHash);
                sources[i] = source;
                if (entry.sourceKey == primaryId) {
                    root["pdf_path"] = target;
                    root["pdf_relative_path"] = relativePath;
                    root["pdf_size"] = static_cast<double>(size);
                    if (!identityHash.isEmpty()) {
                        root["pdf_hash"] = identityHash;
                    }
                    updatedPrimary = true;
                }
                break;
            }
            Q_UNUSED(updatedPrimary);
        }
    }

    if (hasSources) {
        root["pdf_sources"] = sources;
    }
    if (!writeJsonFile(manifestPath, root)) {
        addWarning(tr("Could not update PDF paths for %1").arg(
            QFileInfo(bundlePath).fileName()));
    }
}

void WebDavSyncEngine::refreshBaseline(const QString& documentId,
                                       const QString& bundlePath,
                                       std::shared_ptr<PlanContext> ctx,
                                       std::function<void()> done)
{
    if (bundlePath.isEmpty() || !QDir(bundlePath).exists()) {
        m_state.notebooks.remove(documentId);
        saveState();
        done();
        return;
    }

    auto localOutcome = std::make_shared<LocalNotebookSnapshot>();
    runBackground(
        [bundlePath, localOutcome]() { *localOutcome = scanNotebook(bundlePath); },
        [this, documentId, bundlePath, localOutcome, ctx, done]() {
            const LocalNotebookSnapshot local = *localOutcome;
            if (!local.isValid()) {
                m_state.notebooks.remove(documentId);
                saveState();
                done();
                return;
            }
            if (ctx && ctx->baselineComplete) {
                // Every operation reported the server-side identity of the
                // files it touched (PUT response headers or the listing used
                // for the plan), so the baseline is recorded without another
                // full PROPFIND of the notebook.
                applyBaseline(documentId, local, ctx->remoteFiles, done);
                return;
            }

            m_client->list(QStringLiteral("notes/") + documentId, true,
                           [this, documentId, local, done](
                               bool ok, const QVector<WebDavEntry>& entries,
                               const QString& error, int status) {
                if (m_cancelled || m_completed) {
                    return;
                }
                if (!ok && status != 404) {
                    addWarning(tr("Could not refresh sync state for %1: %2")
                                   .arg(local.name, error));
                    done();
                    return;
                }

                QMap<QString, RemoteFileInfo> remoteFiles;
                const QString prefix = QStringLiteral("notes/") + documentId + '/';
                for (const WebDavEntry& entry : entries) {
                    if (entry.isDir || !entry.relPath.startsWith(prefix)
                        || isIgnoredNoiseFile(QFileInfo(entry.relPath).fileName())) {
                        continue;
                    }
                    RemoteFileInfo info;
                    info.mtimeMs = entry.mtimeMs;
                    info.size = entry.size;
                    info.etag = entry.etag;
                    const QString relPathInBundle = entry.relPath.mid(prefix.size());
                    if (!isSafeRelativePath(relPathInBundle)) {
                        continue;
                    }
                    remoteFiles.insert(relPathInBundle, info);
                }
                applyBaseline(documentId, local, remoteFiles, done);
            });
        });
}

void WebDavSyncEngine::applyBaseline(const QString& documentId,
                                     const LocalNotebookSnapshot& local,
                                     const QMap<QString, RemoteFileInfo>& remoteFiles,
                                     std::function<void()> done)
{
    NotebookSyncState newState;
    newState.documentId = documentId;
    newState.localPath = local.bundlePath;
    newState.name = local.name;

    const QString prefix = QStringLiteral("notes/") + documentId + '/';
    const NotebookSyncState previous = m_state.notebooks.value(documentId);
    auto record = [this, &previous, &newState, &prefix](const QString& relPath,
                                                        const LocalFileInfo& localInfo,
                                                        const RemoteFileInfo& remoteInfo) {
        SyncedFile synced;
        synced.local = localInfo;
        synced.remote = remoteInfo;

        auto failed = m_failedOps.constFind(prefix + relPath);
        if (failed != m_failedOps.constEnd()) {
            const auto old = previous.files.constFind(relPath);
            switch (failed.value()) {
            case FailedOp::Upload:
                // Pretend the old local copy is still what the server has,
                // so the next plan uploads the current file again.
                synced.local = old != previous.files.constEnd() ? old.value().local
                                                                : LocalFileInfo();
                break;
            case FailedOp::Download:
                // Pretend the old remote version is still there, so the
                // next plan downloads the current server copy again.
                synced.remote = old != previous.files.constEnd() ? old.value().remote
                                                                 : RemoteFileInfo();
                break;
            case FailedOp::DeleteRemote:
            case FailedOp::DeleteLocal:
                if (old != previous.files.constEnd()) {
                    synced = old.value();
                }
                break;
            }
        }
        newState.files.insert(relPath, synced);
    };

    for (auto it = local.files.constBegin(); it != local.files.constEnd(); ++it) {
        auto remoteIt = remoteFiles.constFind(it.key());
        if (remoteIt == remoteFiles.constEnd()) {
            continue;
        }
        record(it.key(), it.value(), remoteIt.value());
    }

    // Keep entries for deletions that failed, even though the file now
    // exists on only one side; dropping them would look like a fresh file
    // and could resurrect it.
    for (auto it = previous.files.constBegin(); it != previous.files.constEnd(); ++it) {
        if (newState.files.contains(it.key())) {
            continue;
        }
        auto failed = m_failedOps.constFind(prefix + it.key());
        if (failed != m_failedOps.constEnd()
            && (failed.value() == FailedOp::DeleteRemote
                || failed.value() == FailedOp::DeleteLocal)) {
            newState.files.insert(it.key(), it.value());
        }
    }
    m_state.notebooks.insert(documentId, newState);
    m_localPaths.insert(documentId, local.bundlePath);
    saveState();
    done();
}

QString WebDavSyncEngine::uniqueBundlePath(const QString& displayName) const
{
    const QString base = sanitizeFileName(displayName);
    QDir dir(notebooksDir());
    QString candidate = dir.absoluteFilePath(base + QStringLiteral(".snb"));
    if (!QFileInfo::exists(candidate)) {
        return candidate;
    }
    for (int i = 1; i < 1000; ++i) {
        candidate = dir.absoluteFilePath(base + QStringLiteral(" (") + QString::number(i)
                                         + QStringLiteral(").snb"));
        if (!QFileInfo::exists(candidate)) {
            return candidate;
        }
    }
    return dir.absoluteFilePath(base + QStringLiteral(" (copy).snb"));
}

void WebDavSyncEngine::saveState()
{
    QDir().mkpath(QFileInfo(stateFilePath()).absolutePath());
    if (!m_state.save(stateFilePath())) {
        addWarning(tr("Could not save the sync state file."));
    }
}

void WebDavSyncEngine::fail(const QString& error)
{
    if (m_completed) {
        return;
    }
    m_summary.success = false;
    m_summary.error = error;
    complete();
}

void WebDavSyncEngine::complete()
{
    if (m_completed) {
        return;
    }
    m_completed = true;
    m_running = false;
    if (m_inactivityTimer) {
        m_inactivityTimer->stop();
    }
    if (m_backoffTimer) {
        m_backoffTimer->stop();
    }
    m_backoffActive = false;
    m_slotQueue.clear();
    m_pdfDownloadBusy = false;
    m_pdfDownloadQueue.clear();
    m_creatingDirs.clear();
    m_dirWaiters.clear();
    m_summary.cancelled = m_cancelled;
    m_summary.success = !m_cancelled && m_summary.error.isEmpty();
    appendLog(QStringLiteral(
                  "=== sync finish: success=%1 cancelled=%2 error=%3 "
                  "local=%4 remote=%5 up=%6 down=%7 delRemote=%8 delLocal=%9 "
                  "pdfUp=%10 pdfDown=%11 warnings=%12")
                  .arg(m_summary.success ? "yes" : "no")
                  .arg(m_summary.cancelled ? "yes" : "no")
                  .arg(m_summary.error.isEmpty() ? "-" : m_summary.error)
                  .arg(m_summary.localNotebooks)
                  .arg(m_summary.remoteNotebooks)
                  .arg(m_summary.uploaded)
                  .arg(m_summary.downloaded)
                  .arg(m_summary.deletedRemote)
                  .arg(m_summary.deletedLocal)
                  .arg(m_summary.pdfsUploaded)
                  .arg(m_summary.pdfsDownloaded)
                  .arg(m_summary.warnings.size()));
    saveState();
    emitProgress(QStringLiteral("done"), QString());
    emit finished(m_summary);
    if (m_client) {
        m_client->abort();
        // complete() can run from a reply callback; deleting the manager (and
        // the reply being processed) synchronously would be unsafe.
        WebDavClient* client = m_client.release();
        client->deleteLater();
    }
}

void WebDavSyncEngine::cancel()
{
    if (!m_running || m_completed) {
        return;
    }
    m_cancelled = true;
    if (m_client) {
        m_client->abort();
    }
    complete();
}

void WebDavSyncEngine::emitProgress(const QString& stage, const QString& detail,
                                    int current, int total)
{
    touchActivity();

    SyncProgress info;
    info.stage = stage;
    info.detail = detail;
    info.current = current;
    info.total = total;
    emit progress(info);
}

WebDavClient::ProgressFn WebDavSyncEngine::byteProgress(const QString& stage,
                                                        const QString& label)
{
    auto lastPercent = std::make_shared<int>(-1);
    auto lastEmit = std::make_shared<QElapsedTimer>();
    lastEmit->start();
    return [this, stage, label, lastPercent, lastEmit](qint64 received, qint64 total) {
        touchActivity();
        if (total <= 0) {
            // Unknown length: still report the bytes received so a small JSON
            // file that is slow to answer does not look like a frozen sync.
            if (received > 0 && lastEmit->elapsed() >= 1000) {
                lastEmit->restart();
                emitProgress(stage, tr("%1 (%2 KB)").arg(label)
                                        .arg(received / 1024));
            } else if (received <= 0) {
                emitProgress(stage, label);
            }
            return;
        }
        const int percent = static_cast<int>((received * 100) / total);
        if (percent == *lastPercent && lastEmit->elapsed() < 1000) {
            return;
        }
        *lastPercent = percent;
        lastEmit->restart();
        // Percent plus byte count: makes progress visible on both tiny JSON
        // files and large PDFs without adding a per-packet rate calculation.
        emitProgress(stage, tr("%1 (%2%, %3/%4 KB)")
                                .arg(label).arg(percent)
                                .arg(received / 1024).arg(total / 1024));
    };
}

void WebDavSyncEngine::touchActivity()
{
    if (m_inactivityTimer && m_running) {
        m_inactivityTimer->start();
    }
}

void WebDavSyncEngine::addWarning(const QString& warning)
{
    if (!warning.isEmpty() && !m_summary.warnings.contains(warning)) {
        m_summary.warnings.append(warning);
        appendLog(QStringLiteral("WARNING: ") + warning);
    }
}

}  // namespace Sync

#pragma once

// ============================================================================
// WebDavSyncEngine - Executes a WebDAV two-way sync
// ============================================================================
// Lifecycle:
//   start(config, trigger)
//     -> scan local notebooks
//     -> list remote notes/ and pdfs/
//     -> SyncPlanner::buildPlan()
//     -> if conflicts: conflictsDetected(), wait for resolveConflicts()
//     -> execute notebook plans sequentially, refreshing the baseline as it goes
//     -> finished(SyncSummary)
//
// The engine is single-use: create a new one for each sync run.
// ============================================================================

#include "SyncTypes.h"
#include "WebDavClient.h"

#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

class QFileInfo;
class QTimer;

namespace Sync {

class WebDavSyncEngine : public QObject {
    Q_OBJECT

public:
    explicit WebDavSyncEngine(QObject* parent = nullptr);
    ~WebDavSyncEngine() override;

    bool isRunning() const { return m_running; }

    /**
     * @brief Begin a sync. The state file is loaded from Sync::stateFilePath().
     */
    void start(const WebDavClient::Config& config, Trigger trigger);

    /**
     * @brief Supply the user's decisions for the conflicts just reported.
     *
     * Unlisted notebooks default to KeepLocal.
     */
    void resolveConflicts(const QVector<ConflictResolution>& resolutions);

    /// Abort in-flight transfers. The engine then finishes with cancelled=true.
    void cancel();

signals:
    void progress(const SyncProgress& progress);
    void conflictsDetected(const QVector<SyncConflict>& conflicts);
    void finished(const SyncSummary& summary);

private:
    using Step = std::function<void(std::function<void(bool)>)>;

    struct PdfTransfer {
        QString remoteName;
        QString localPath;
    };

    /// File-level operation that failed during the current run. Used by
    /// refreshBaseline() so the next run retries instead of recording a
    /// half-applied state as synced.
    enum class FailedOp { Upload, Download, DeleteRemote, DeleteLocal };

    void fail(const QString& error);
    void complete();
    void emitProgress(const QString& stage, const QString& detail, int current = 0,
                      int total = 0);
    /// Byte-level progress for one transfer, throttled to whole percentages.
    WebDavClient::ProgressFn byteProgress(const QString& stage, const QString& label);
    /// Restart the inactivity watchdog; called for every sign of life.
    void touchActivity();
    void addWarning(const QString& warning);

    void scanLocalNotebooks();
    void listRemoteTree();
    void listNotesAndPdfs();
    void buildAndRunPlan();
    void runNextPlan();
    void executePlan(const NotebookPlan& plan);
    void repairDamagedPdfs(std::function<void()> done);
    void downloadMissingPdfs(std::function<void()> done);
    /// Merge the folder layout with the one on the server (folders.json).
    void syncFolderStructure(std::function<void()> done);
    /// Delete notebooks into trash/ and drop entries that aged out.
    void pruneTrash(std::function<void()> done);
    void pruneTrashPdfs(std::function<void()> done);
    void executeKeepLocal(const NotebookPlan& plan, std::function<void(bool)> done);
    void executeKeepRemote(const NotebookPlan& plan, std::function<void(bool)> done);
    void executeKeepBoth(const NotebookPlan& plan, std::function<void(bool)> done);
    void runSteps(const QVector<Step>& steps, std::function<void(bool)> done);
    /// Run steps that touch different files at the same time, up to
    /// kMaxParallelTransfers in flight. Order is not preserved.
    void runStepsConcurrent(const QVector<Step>& steps, std::function<void(bool)> done);

    QVector<Step> collectionSteps(const QString& remoteDir,
                                  const QSet<QString>& fileRelPaths);
    QVector<Step> uploadSteps(const QString& remoteDir, const QString& localDir,
                              const QVector<QString>& relPaths);
    QVector<Step> downloadSteps(const QString& remoteDir, const QVector<QString>& relPaths,
                                const QString& localDir);
    QVector<Step> pdfUploadSteps(const QVector<PdfTransfer>& transfers);
    QVector<Step> pdfDownloadSteps(const QVector<PdfTransfer>& transfers);

    QVector<PdfTransfer> preparePdfUploads(const QString& bundlePath,
                                           bool* manifestChanged,
                                           QVector<Step>* uploadSteps);
    QVector<PdfTransfer> preparePdfDownloads(const QString& bundlePath);
    void patchPdfPaths(const QString& bundlePath);
    /// Path of a local file that can satisfy this PDF mapping, or empty.
    ///
    /// Prefers the managed copy under pdfs/ and falls back to the file this
    /// device uploaded from, so a notebook that came back from another device
    /// keeps working instead of pointing at that device's absolute path.
    QString localPdfForEntry(const PdfMappingEntry& entry) const;
    /// Copy a source PDF into the managed pdfs/ folder; returns the copy.
    QString ensureManagedPdfCopy(const QFileInfo& source, const QString& remoteName);
    void saveState();

    LocalNotebookSnapshot scanNotebook(const QString& bundlePath) const;
    static bool isTemporaryBundle(const QString& bundlePath);
    /// Find a notebook whose recorded absolute path moved: iOS and Android can
    /// relocate the app container (app update, device transfer), which
    /// invalidates every path stored in the library.
    static QString relocateStaleBundlePath(const QString& bundlePath);
    /// Make sure document.json carries a notebook_id; every notebook must be
    /// syncable, including bundles written by older versions.
    bool ensureNotebookId(const QString& bundlePath, QString* idOut);
    void refreshBaseline(const QString& documentId, const QString& bundlePath,
                         std::function<void()> done);

    QString uniqueBundlePath(const QString& displayName) const;
    QString fullHashForFile(const QString& path);

    QTimer* m_inactivityTimer = nullptr;  ///< Fails the run if the server goes silent
    WebDavClient::Config m_config;
    Trigger m_trigger = Trigger::Manual;
    std::unique_ptr<WebDavClient> m_client;
    SyncState m_state;
    SyncSummary m_summary;

    QMap<QString, LocalNotebookSnapshot> m_local;
    QMap<QString, RemoteNotebookSnapshot> m_remote;
    QMap<QString, WebDavEntry> m_remotePdfs;  ///< remote name (without "pdfs/") -> entry
    QSet<QString> m_remoteDirs;  ///< Directories the listing proved exist
    QMap<QString, QString> m_folderAssignments;  ///< documentId -> folder name
    QSet<QString> m_uploadedPdfNames;
    QMap<QString, FailedOp> m_failedOps;  ///< "notes/<id>/<rel>" -> failed operation
    QMap<QString, QString> m_localPaths;  ///< documentId -> bundle path chosen this run

    QVector<NotebookPlan> m_plan;
    QVector<SyncConflict> m_conflicts;
    QMap<QString, ConflictChoice> m_choices;
    bool m_awaitingConflicts = false;

    int m_planIndex = 0;
    int m_planTotal = 0;
    bool m_running = false;
    bool m_cancelled = false;
    bool m_completed = false;
};

}  // namespace Sync

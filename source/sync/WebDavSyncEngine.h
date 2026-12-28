#pragma once

// ============================================================================
// WebDavSyncEngine - Executes a WebDAV two-way sync
// ============================================================================
// Lifecycle:
//   start(config, trigger)
//     -> scan local notebooks (background thread)
//     -> list remote notes/, pdfs/ and folders.json concurrently
//     -> SyncPlanner::buildPlan()
//     -> if conflicts: conflictsDetected(), wait for resolveConflicts()
//     -> execute notebook plans concurrently through one global transfer pool
//     -> finish post passes (repair, missing PDFs, trash) and finish
//     -> finished(SyncSummary)
//
// The engine is single-use: create a new one for each sync run.
// ============================================================================

#include "SyncTypes.h"
#include "WebDavClient.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QList>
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

    /// Per-plan bookkeeping so the baseline can be recorded without a
    /// follow-up PROPFIND once every operation has reported its result.
    struct PlanContext {
        bool baselineComplete = true;
        bool keepBaselineOnFailure = false;
        QMap<QString, RemoteFileInfo> remoteFiles;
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

    /// Run @p work on a worker thread and @p done back on the GUI thread.
    /// Cancelled/completed runs drop the completion callback.
    void runBackground(std::function<void()> work, std::function<void()> done);

    void scanLocalNotebooks(std::function<void()> done);
    void listRemoteTree();
    void listNotesAndPdfs();
    void buildAndRunPlan();
    void runNextPlan();
    void startPlan(const NotebookPlan& plan);
    void executePlan(const NotebookPlan& plan, std::shared_ptr<PlanContext> ctx,
                     std::function<void(bool)> done);
    void repairDamagedPdfs(std::function<void()> done);
    void downloadMissingPdfs(std::function<void()> done);
    /// Merge the folder layout with the one on the server (folders.json).
    void syncFolderStructure(std::function<void()> done);
    /// Delete notebooks into trash/ and drop entries that aged out.
    void pruneTrash(std::function<void()> done);
    void pruneTrashPdfs(std::function<void()> done);
    void executeKeepLocal(const NotebookPlan& plan, std::shared_ptr<PlanContext> ctx,
                          std::function<void(bool)> done);
    void executeKeepRemote(const NotebookPlan& plan, std::shared_ptr<PlanContext> ctx,
                           std::function<void(bool)> done);
    void executeKeepBoth(const NotebookPlan& plan, std::shared_ptr<PlanContext> ctx,
                         std::function<void(bool)> done);
    void runSteps(const QVector<Step>& steps, std::function<void(bool)> done);
    /// Run steps that touch different files at the same time. Every started
    /// step takes one permit from the engine-wide transfer pool.
    void runStepsConcurrent(const QVector<Step>& steps, std::function<void(bool)> done);
    /// Download the PDFs a bundle is missing. Bundles share the content
    /// addressed pdfs/ folder, so this phase is serialised across plans to
    /// avoid downloading the same PDF twice at once.
    void runPdfDownloadPhase(const QString& bundlePath, std::function<void(bool)> done);
    void pumpPdfDownloadQueue();

    // Global transfer pool: a fixed number of permits shared by every
    // notebook plan and phase, with backoff when the server throttles.
    void acquireTransferSlot(std::function<void()> start);
    void releaseTransferSlot();
    void pumpTransferSlots();
    void noteHttpStatus(int status);
    void startBackoff();

    /// Create the remote folders needed for @p fileRelPaths (and @p extraDir)
    /// level by level; folders at the same depth are created concurrently.
    void ensureCollectionsAsync(const QString& remoteDir,
                                const QSet<QString>& fileRelPaths,
                                const QString& extraDir,
                                std::function<void(bool)> done);
    /// Create one missing collection; concurrent callers for the same folder
    /// share the single MKCOL and all resume when it finishes.
    void ensureDirAsync(const QString& dir, std::function<void(bool)> done);
    void finishDir(const QString& dir, bool ok);
    QVector<Step> uploadSteps(const QString& remoteDir, const QString& localDir,
                              const QVector<QString>& relPaths,
                              std::shared_ptr<PlanContext> ctx);
    QVector<Step> downloadSteps(const QString& remoteDir, const QVector<QString>& relPaths,
                                const QString& localDir);
    QVector<Step> pdfUploadSteps(const QVector<PdfTransfer>& transfers);
    QVector<Step> pdfDownloadSteps(const QVector<PdfTransfer>& transfers);

    /// Hash PDF sources and copy them into the managed folder on a worker
    /// thread, then update the manifest/steps on the GUI thread.
    void preparePdfUploadsAsync(const QString& bundlePath,
                                std::function<void(bool manifestChanged,
                                                   const QVector<Step>& pdfSteps)> done);
    QVector<PdfTransfer> preparePdfDownloads(const QString& bundlePath);
    void patchPdfPaths(const QString& bundlePath);
    /// Path of a local file that can satisfy this PDF mapping, or empty.
    ///
    /// Prefers the managed copy under pdfs/ and falls back to the file this
    /// device uploaded from, so a notebook that came back from another device
    /// keeps working instead of pointing at that device's absolute path.
    QString localPdfForEntry(const PdfMappingEntry& entry) const;
    void saveState();

    static LocalNotebookSnapshot scanNotebook(const QString& bundlePath);
    static bool isTemporaryBundle(const QString& bundlePath);
    /// Find a notebook whose recorded absolute path moved: iOS and Android can
    /// relocate the app container (app update, device transfer), which
    /// invalidates every path stored in the library.
    static QString relocateStaleBundlePath(const QString& bundlePath);
    /// Make sure document.json carries a notebook_id; every notebook must be
    /// syncable, including bundles written by older versions.
    static bool ensureNotebookId(const QString& bundlePath, QString* idOut,
                                 bool* assigned);
    void refreshBaseline(const QString& documentId, const QString& bundlePath,
                         std::shared_ptr<PlanContext> ctx, std::function<void()> done);
    void applyBaseline(const QString& documentId, const LocalNotebookSnapshot& local,
                       const QMap<QString, RemoteFileInfo>& remoteFiles,
                       std::function<void()> done);

    QString uniqueBundlePath(const QString& displayName) const;

    QTimer* m_inactivityTimer = nullptr;  ///< Fails the run if the server goes silent
    QTimer* m_backoffTimer = nullptr;     ///< Re-opens the transfer pool after 429/503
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
    int m_plansInFlight = 0;
    bool m_afterPlansStarted = false;
    bool m_running = false;
    bool m_cancelled = false;
    bool m_completed = false;

    QList<QFutureWatcherBase*> m_bgWatchers;

    int m_activeTransfers = 0;
    int m_parallelLimit = 6;
    int m_backoffMs = 0;
    int m_successStreak = 0;
    bool m_backoffActive = false;
    bool m_pumpingSlots = false;
    QList<std::function<void()>> m_slotQueue;
    bool m_pdfDownloadBusy = false;
    QList<std::function<void()>> m_pdfDownloadQueue;
    QSet<QString> m_creatingDirs;
    QHash<QString, QList<std::function<void(bool)>>> m_dirWaiters;
};

}  // namespace Sync

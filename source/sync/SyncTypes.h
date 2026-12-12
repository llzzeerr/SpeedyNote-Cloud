#pragma once

// ============================================================================
// SyncTypes - Shared data types for WebDAV notebook synchronisation
// ============================================================================
// The sync engine keeps a three-way baseline for every notebook:
//   local files at last sync, remote files at last sync, and what is on disk
//   now. SyncPlanner turns that into a plan; WebDavSyncEngine executes it.
//
// Remote layout (relative to the configured WebDAV base URL):
//   notes/<notebook_id>/...             the .snb bundle tree
//   pdfs/<sha256-prefix>_<name>.pdf     full-size PDFs, content addressed
//
// PDFs are kept outside the notebook tree so large files are uploaded once
// and shared by every notebook that references them. The source-id to remote
// file mapping lives in <bundle>/sync.json, which also travels with the
// notebook.
// ============================================================================

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace Sync {

/**
 * @brief Per-file fingerprint of a local bundle file.
 */
struct LocalFileInfo {
    qint64 mtimeMs = 0;
    qint64 size = 0;

    bool operator==(const LocalFileInfo& other) const {
        return mtimeMs == other.mtimeMs && size == other.size;
    }
    bool operator!=(const LocalFileInfo& other) const { return !(*this == other); }
};

/**
 * @brief Per-file metadata reported by a WebDAV PROPFIND.
 */
struct RemoteFileInfo {
    qint64 mtimeMs = 0;
    qint64 size = 0;
    QString etag;

    bool sameVersionAs(const RemoteFileInfo& other) const {
        // ETags are authoritative, but not every server returns them.
        if (!etag.isEmpty() && !other.etag.isEmpty()) {
            return etag == other.etag;
        }
        return mtimeMs == other.mtimeMs && size == other.size;
    }
};

/**
 * @brief One notebook as found on disk.
 */
struct LocalNotebookSnapshot {
    QString documentId;
    QString bundlePath;
    QString name;
    QMap<QString, LocalFileInfo> files;  ///< bundle-relative path -> fingerprint

    bool isValid() const { return !documentId.isEmpty() && !bundlePath.isEmpty(); }

    qint64 latestMtimeMs() const {
        qint64 latest = 0;
        for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
            latest = qMax(latest, it.value().mtimeMs);
        }
        return latest;
    }
};

/**
 * @brief One notebook as found on the WebDAV server.
 */
struct RemoteNotebookSnapshot {
    QString documentId;
    QString remoteDir;  ///< Relative dir, always "notes/<documentId>"
    QMap<QString, RemoteFileInfo> files;

    qint64 latestMtimeMs() const {
        qint64 latest = 0;
        for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
            latest = qMax(latest, it.value().mtimeMs);
        }
        return latest;
    }
};

/**
 * @brief Baseline entry for one file, captured when the file was last synced.
 */
struct SyncedFile {
    LocalFileInfo local;
    RemoteFileInfo remote;
};

/**
 * @brief Baseline for one notebook.
 */
struct NotebookSyncState {
    QString documentId;
    QString localPath;
    QString name;
    QMap<QString, SyncedFile> files;
};

/**
 * @brief Baseline for one content-addressed PDF.
 */
struct PdfSyncState {
    QString remoteName;
    QString sha256;
    qint64 size = 0;
    QString sourcePath;        ///< Last local path the hash was computed from
    qint64 sourceMtimeMs = 0;  ///< Last local mtime the hash was computed from
};

/**
 * @brief The whole persisted sync state.
 */
struct SyncState {
    int version = 1;
    QMap<QString, NotebookSyncState> notebooks;  ///< documentId -> baseline
    QMap<QString, PdfSyncState> pdfs;            ///< sha256 -> remote copy
    QMap<QString, PdfSyncState> pdfHashes;       ///< absolute path -> hash cache

    QJsonObject toJson() const;
    static SyncState fromJson(const QJsonObject& obj);

    bool load(const QString& path);
    bool save(const QString& path) const;
};

/**
 * @brief Mapping stored inside a notebook bundle as sync.json.
 *
 * Tells a downloading device which remote PDF belongs to which PDF source.
 * sourceKey is the PdfSource UUID, or "primary" for documents written before
 * the multi-source format (no pdf_sources[] array).
 */
struct PdfMappingEntry {
    QString sourceKey;
    QString remoteName;
    QString sha256;
    qint64 size = 0;
    QString fileName;
};

struct NotebookSyncManifest {
    int format = 1;
    QString documentId;
    QMap<QString, PdfMappingEntry> pdfs;  ///< sourceKey -> entry

    QJsonObject toJson() const;
    static NotebookSyncManifest fromJson(const QJsonObject& obj);
    static NotebookSyncManifest load(const QString& bundlePath);
    bool save(const QString& bundlePath) const;
};

/**
 * @brief What has to happen to one notebook.
 */
enum class NotebookAction {
    UpToDate,
    UploadNew,
    DownloadNew,
    Update,
    DeleteRemote,
    DeleteLocal,
    Conflict
};

enum class FileActionType {
    None,
    Upload,
    Download,
    DeleteRemote,
    DeleteLocal,
    Conflict
};

struct FileAction {
    QString relPath;
    FileActionType type = FileActionType::None;
};

enum class ConflictReason {
    None,
    BothChanged,
    NoBaseline,
    LocalDeletedRemoteChanged,
    RemoteDeletedLocalChanged
};

/**
 * @brief Planned work for one notebook.
 */
struct NotebookPlan {
    QString documentId;
    QString notebookName;
    QString localPath;
    QString remoteDir;  ///< "notes/<documentId>"
    NotebookAction action = NotebookAction::UpToDate;
    QVector<FileAction> files;
    ConflictReason reason = ConflictReason::None;
    bool localNewer = false;
    qint64 localMtimeMs = 0;
    qint64 remoteMtimeMs = 0;
};

/**
 * @brief A conflict surfaced to the user.
 */
struct SyncConflict {
    QString documentId;
    QString notebookName;
    ConflictReason reason = ConflictReason::None;
    bool localNewer = false;
    qint64 localMtimeMs = 0;
    qint64 remoteMtimeMs = 0;
};

enum class ConflictChoice {
    KeepLocal,
    KeepRemote,
    KeepBoth
};

struct ConflictResolution {
    QString documentId;
    ConflictChoice choice = ConflictChoice::KeepLocal;
};

enum class Trigger {
    Manual,
    Timer,
    Startup,
    Change  ///< A notebook was saved; synced automatically after a short delay
};

struct SyncProgress {
    QString stage;   ///< scan / list / plan / upload / download / delete / pdf
    QString detail;  ///< human-readable item currently being processed
    int current = 0;
    int total = 0;
};

struct SyncSummary {
    Trigger trigger = Trigger::Manual;
    bool success = false;
    bool cancelled = false;
    QString error;
    int uploaded = 0;
    int downloaded = 0;
    int deletedRemote = 0;
    int deletedLocal = 0;
    int conflictsResolved = 0;
    int pdfsUploaded = 0;
    int pdfsDownloaded = 0;
    int localNotebooks = 0;   ///< Notebooks scanned in the local library
    int remoteNotebooks = 0;  ///< Notebooks found on the server
    QStringList warnings;
};

// === Paths ===

/// Directory holding managed .snb bundles.
QString notebooksDir();
/// Directory holding downloaded external PDFs.
QString pdfsDir();
/// Persisted sync baseline.
QString stateFilePath();

/// Append-only diagnostic log next to the sync state.
QString logFilePath();
void appendLog(const QString& line);

/// Make a user-supplied name safe to use as a single path segment.
QString sanitizeFileName(const QString& name);

/// True when a server-provided relative path can be appended to a local root.
/// Rejects empty paths, "." / ".." / empty segments, backslashes (a separator
/// on Windows) and NULs, so a hostile server cannot escape the target folder.
bool isSafeRelativePath(const QString& relPath);

/// True when name is a single, safe path segment (no separators or "..").
bool isSafeFileName(const QString& name);

/// Uncompressed SHA-256 of a file, or empty on failure.
QString sha256OfFile(const QString& path);

/// Hash format used by Document for PDF identity ("sha256:<hex of first 1MB>").
QString pdfIdentityHash(const QString& path);

QString conflictReasonText(ConflictReason reason);

}  // namespace Sync

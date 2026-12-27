#include "NotebookLibrary.h"

#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QFileInfo>
#include <QSet>
#include <algorithm>

// Static singleton instance
NotebookLibrary* NotebookLibrary::s_instance = nullptr;

namespace {

QString notebookIdAt(const QString& bundlePath)
{
    QFile file(bundlePath + QStringLiteral("/document.json"));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString();
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return QString();
    }
    const QJsonObject obj = doc.object();
    // Legacy bundles stored the identity under "id".
    const QString id = obj.value(QStringLiteral("notebook_id")).toString();
    return id.isEmpty() ? obj.value(QStringLiteral("id")).toString() : id;
}

bool looksLikeBundle(const QString& bundlePath)
{
    return QFileInfo(bundlePath).isDir()
        && QFileInfo::exists(bundlePath + QStringLiteral("/document.json"));
}

QString cleanRoot(QString root)
{
    while (root.size() > 1 && root.endsWith(QLatin1Char('/'))) {
        root.chop(1);
    }
    return root;
}

}  // namespace

QString NotebookLibrary::relocateBundlePath(const QString& storedPath,
                                            const QString& expectedDocumentId)
{
    if (storedPath.isEmpty() || QDir(storedPath).exists()) {
        return storedPath;
    }

    const QString cleanStored = QDir::cleanPath(storedPath);
    const QString appData = cleanRoot(
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    const QString documents = cleanRoot(
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    if (appData.isEmpty() && documents.isEmpty()) {
        return storedPath;
    }

    auto acceptable = [&expectedDocumentId](const QString& candidate) {
        if (!looksLikeBundle(candidate)) {
            return false;
        }
        if (!expectedDocumentId.isEmpty()
            && notebookIdAt(candidate) != expectedDocumentId) {
            return false;
        }
        return true;
    };

    QStringList roots;
    if (!appData.isEmpty()) {
        roots.append(appData);
    }
    if (!documents.isEmpty() && documents != appData) {
        roots.append(documents);
    }

    // 1. The old path still names the root it lived under. Re-root that exact
    //    tail first; it stays unambiguous even when two roots hold notebooks
    //    with the same folder name.
    QString supportRoot;
    const QString supportSuffix = QStringLiteral("/Library/Application Support");
    if (!appData.isEmpty()) {
        const int idx = appData.indexOf(supportSuffix);
        if (idx >= 0) {
            supportRoot = appData.left(idx + supportSuffix.size());
        }
    }

    struct Mapping {
        QString marker;
        QString root;
    };
    const QList<Mapping> mappings = {
        {QStringLiteral("/Documents/"), documents},
        {QStringLiteral("/Library/Application Support/"), supportRoot},
        {QStringLiteral("/App/notebooks/"),
         appData.isEmpty() ? QString() : appData + QStringLiteral("/notebooks")},
    };
    for (const Mapping& mapping : mappings) {
        if (mapping.root.isEmpty()) {
            continue;
        }
        const int idx = cleanStored.lastIndexOf(mapping.marker);
        if (idx < 0) {
            continue;
        }
        const QString tail = cleanStored.mid(idx + mapping.marker.size());
        if (tail.isEmpty()) {
            continue;
        }
        const QString candidate =
            QDir::cleanPath(mapping.root + QLatin1Char('/') + tail);
        if (acceptable(candidate)) {
            return candidate;
        }
    }

    // 2. Generic container re-rooting: the app container is a generated prefix
    //    in front of the same relative location. Try each suffix of at least
    //    two components (folder + bundle) under the current roots, most
    //    specific first. This also covers custom folders and layouts that do
    //    not use today's AppData suffix.
    const QStringList parts =
        cleanStored.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (int i = 0; i <= parts.size() - 2; ++i) {
        const QString suffix = parts.mid(i).join(QLatin1Char('/'));
        for (const QString& root : roots) {
            const QString candidate =
                QDir::cleanPath(root + QLatin1Char('/') + suffix);
            if (acceptable(candidate)) {
                return candidate;
            }
        }
    }

    return storedPath;
}

NotebookLibrary::NotebookLibrary(QObject* parent)
    : QObject(parent)
{
    // Set up paths for library data (persistent) and thumbnail cache (clearable)
    QString dataPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QString cachePath = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    
    m_libraryFilePath = dataPath + "/notebook_library.json";
    m_thumbnailCachePath = cachePath + "/thumbnails";
    
    // Ensure directories exist
    QDir().mkpath(dataPath);
    QDir().mkpath(m_thumbnailCachePath);
    
    // Set up debounced save timer
    m_saveTimer.setSingleShot(true);
    connect(&m_saveTimer, &QTimer::timeout, this, &NotebookLibrary::save);
    
    // Load existing library data
    load();

    // Enforce the cache ceiling once per run. Without this call the limit below was
    // never applied to anything -- and on Android, iOS and HarmonyOS the user cannot
    // open the cache directory to clear it by hand.
    cleanupThumbnailCache();
}

NotebookLibrary* NotebookLibrary::instance()
{
    if (!s_instance) {
        s_instance = new NotebookLibrary();
    }
    return s_instance;
}

// === Recent Management ===

QList<NotebookInfo> NotebookLibrary::recentNotebooks() const
{
    // Return copy sorted by lastAccessed (newest first)
    QList<NotebookInfo> sorted = m_notebooks;
    std::sort(sorted.begin(), sorted.end(), [](const NotebookInfo& a, const NotebookInfo& b) {
        return a.lastAccessed > b.lastAccessed;
    });
    return sorted;
}

void NotebookLibrary::notifyNotebookSaved(const QString& bundlePath)
{
    if (!bundlePath.isEmpty()) {
        emit notebookSaved(bundlePath);
    }
}

void NotebookLibrary::addToRecent(const QString& bundlePath)
{
    // Check if already exists
    NotebookInfo* existing = findNotebook(bundlePath);
    if (existing) {
        // Update lastAccessed and refresh metadata
        existing->lastAccessed = QDateTime::currentDateTime();
        
        // Re-read lastModified from document.json (not the folder!)
        // Folder mtime only changes when files are added/removed, not modified
        QFileInfo docJsonInfo(bundlePath + "/document.json");
        existing->lastModified = docJsonInfo.lastModified();
        
        markDirty();
        return;
    }
    
    // Read metadata from document.json
    QString docJsonPath = bundlePath + "/document.json";
    QFile docFile(docJsonPath);
    if (!docFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qWarning() << "NotebookLibrary: Cannot read" << docJsonPath;
        return;
    }
    
    QByteArray data = docFile.readAll();
    docFile.close();
    
    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        qWarning() << "NotebookLibrary: JSON parse error in" << docJsonPath;
        return;
    }
    
    QJsonObject obj = doc.object();
    
    // Create new NotebookInfo
    NotebookInfo nb;
    nb.bundlePath = bundlePath;
    nb.name = obj["name"].toString();
    nb.documentId = obj["notebook_id"].toString();
    nb.lastAccessed = QDateTime::currentDateTime();
    
    // Get lastModified from document.json file (not the folder!)
    // Folder mtime only changes when files are added/removed, not modified
    QFileInfo docJsonInfo(bundlePath + "/document.json");
    nb.lastModified = docJsonInfo.lastModified();
    
    // Determine type from mode field
    QString mode = obj["mode"].toString();
    nb.isEdgeless = (mode == "edgeless");
    
    // Check if PDF-based
    QString pdfPath = obj["pdf_path"].toString();
    nb.isPdfBased = !pdfPath.isEmpty();
    if (nb.isPdfBased) {
        // Extract just the filename from the path
        QFileInfo pdfInfo(pdfPath);
        nb.pdfFileName = pdfInfo.fileName();
    }
    
    // Add to list
    m_notebooks.append(nb);
    markDirty();
}

bool NotebookLibrary::updateBundlePath(const QString& oldPath, const QString& newPath)
{
    if (oldPath.isEmpty() || newPath.isEmpty()) {
        return false;
    }

    // A second record at the destination would make the path key ambiguous.
    if (oldPath != newPath && findNotebook(newPath)) {
        qWarning() << "NotebookLibrary: Cannot update bundle path; destination is already tracked:"
                   << newPath;
        return false;
    }

    NotebookInfo* notebook = findNotebook(oldPath);
    if (!notebook) {
        // The bundle may not have been in the recent library yet. Track it at
        // its new location so a successful filesystem rename is still visible.
        addToRecent(newPath);
        return findNotebook(newPath) != nullptr;
    }

    notebook->bundlePath = newPath;

    // Refresh only rename-dependent metadata. Library state that is not stored
    // in document.json (star/folder/access history) and stable document
    // identity remain attached to the existing NotebookInfo.
    const QString manifestPath = newPath + "/document.json";
    QFile manifestFile(manifestPath);
    if (manifestFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QJsonParseError parseError;
        const QJsonDocument document =
            QJsonDocument::fromJson(manifestFile.readAll(), &parseError);
        if (parseError.error == QJsonParseError::NoError && document.isObject()) {
            const QJsonValue nameValue = document.object().value("name");
            if (nameValue.isString()) {
                notebook->name = nameValue.toString();
            }
        } else {
            qWarning() << "NotebookLibrary: JSON parse error in" << manifestPath;
        }
    } else {
        qWarning() << "NotebookLibrary: Cannot read" << manifestPath;
    }

    notebook->lastModified = QFileInfo(manifestPath).lastModified();
    markDirty();
    return true;
}

bool NotebookLibrary::refreshNotebookName(const QString& bundlePath)
{
    NotebookInfo* notebook = findNotebook(bundlePath);
    if (!notebook) {
        return false;
    }

    const QString manifestPath = bundlePath + "/document.json";
    QFile manifestFile(manifestPath);
    if (!manifestFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return false;
    }
    const QJsonDocument document =
        QJsonDocument::fromJson(manifestFile.readAll());
    manifestFile.close();
    if (!document.isObject()) {
        return false;
    }

    const QJsonValue nameValue = document.object().value("name");
    if (!nameValue.isString()) {
        return false;
    }
    const QString newName = nameValue.toString();
    if (newName.isEmpty() || newName == notebook->name) {
        return false;
    }

    notebook->name = newName;
    notebook->lastModified = QFileInfo(manifestPath).lastModified();
    // markDirty() emits libraryChanged so the launcher models reload, and
    // schedules a debounced save so the new name survives a restart.
    markDirty();
    return true;
}

void NotebookLibrary::removeFromRecent(const QString& bundlePath)
{
    for (int i = 0; i < m_notebooks.size(); ++i) {
        if (m_notebooks[i].bundlePath == bundlePath) {
            m_notebooks.removeAt(i);
            markDirty();
            return;
        }
    }
}

void NotebookLibrary::updateLastAccessed(const QString& bundlePath)
{
    NotebookInfo* nb = findNotebook(bundlePath);
    if (nb) {
        nb->lastAccessed = QDateTime::currentDateTime();
        markDirty();
    }
}

// === Starred Management ===

QList<NotebookInfo> NotebookLibrary::starredNotebooks() const
{
    // Collect starred notebooks grouped by folder
    // Order: folders in m_starredFolderOrder, then unfiled (empty folder)
    QList<NotebookInfo> result;
    
    // First, add notebooks in each folder (in folder order)
    for (const QString& folder : m_starredFolderOrder) {
        for (const auto& nb : m_notebooks) {
            if (nb.isStarred && nb.starredFolder == folder) {
                result.append(nb);
            }
        }
    }
    
    // Then, add unfiled starred notebooks (empty starredFolder)
    for (const auto& nb : m_notebooks) {
        if (nb.isStarred && nb.starredFolder.isEmpty()) {
            result.append(nb);
        }
    }
    
    return result;
}

void NotebookLibrary::setStarred(const QString& bundlePath, bool starred)
{
    NotebookInfo* nb = findNotebook(bundlePath);
    if (!nb) {
        return;
    }
    
    if (nb->isStarred == starred) {
        return; // No change
    }
    
    nb->isStarred = starred;
    
    // Clear folder assignment when unstarring
    if (!starred) {
        nb->starredFolder.clear();
    }
    
    markDirty();
}

void NotebookLibrary::setStarredFolder(const QString& bundlePath, const QString& folder)
{
    NotebookInfo* nb = findNotebook(bundlePath);
    if (!nb) {
        return;
    }
    
    // Auto-star if assigning to a folder
    if (!folder.isEmpty() && !nb->isStarred) {
        nb->isStarred = true;
    }
    
    // Validate folder exists (unless unfiled)
    if (!folder.isEmpty() && !m_starredFolderOrder.contains(folder)) {
        qWarning() << "NotebookLibrary: Folder" << folder << "does not exist";
        return;
    }
    
    nb->starredFolder = folder;
    markDirty();
}

QStringList NotebookLibrary::starredFolders() const
{
    return m_starredFolderOrder;
}

QStringList NotebookLibrary::recentFolders() const
{
    // Filter to only include folders that still exist
    QStringList result;
    for (const QString& folder : m_recentFolders) {
        if (m_starredFolderOrder.contains(folder)) {
            result.append(folder);
        }
    }
    return result;
}

void NotebookLibrary::recordFolderUsage(const QString& folder)
{
    if (folder.isEmpty()) {
        return;  // Don't track "Unfiled"
    }
    
    // Remove if already in list (will re-add at front)
    m_recentFolders.removeAll(folder);
    
    // Add to front
    m_recentFolders.prepend(folder);
    
    // Trim to max size
    while (m_recentFolders.size() > MAX_RECENT_FOLDERS) {
        m_recentFolders.removeLast();
    }
    
    // Save (no need to emit libraryChanged - UI doesn't depend on this)
    scheduleSave();
}

// -----------------------------------------------------------------------------
// Bulk Operations (L-007)
// -----------------------------------------------------------------------------

void NotebookLibrary::starNotebooks(const QStringList& bundlePaths)
{
    if (bundlePaths.isEmpty()) {
        return;
    }
    
    bool anyChanged = false;
    
    for (const QString& path : bundlePaths) {
        NotebookInfo* nb = findNotebook(path);
        if (nb && !nb->isStarred) {
            nb->isStarred = true;
            anyChanged = true;
        }
    }
    
    if (anyChanged) {
        markDirty();
    }
}

void NotebookLibrary::unstarNotebooks(const QStringList& bundlePaths)
{
    if (bundlePaths.isEmpty()) {
        return;
    }
    
    bool anyChanged = false;
    
    for (const QString& path : bundlePaths) {
        NotebookInfo* nb = findNotebook(path);
        if (nb && nb->isStarred) {
            nb->isStarred = false;
            nb->starredFolder.clear();  // Clear folder assignment when unstarring
            anyChanged = true;
        }
    }
    
    if (anyChanged) {
        markDirty();
    }
}

void NotebookLibrary::moveNotebooksToFolder(const QStringList& bundlePaths, const QString& folder)
{
    if (bundlePaths.isEmpty()) {
        return;
    }
    
    // Validate folder exists (unless unfiled)
    if (!folder.isEmpty() && !m_starredFolderOrder.contains(folder)) {
        qWarning() << "NotebookLibrary: Folder" << folder << "does not exist";
        return;
    }
    
    bool anyChanged = false;
    
    for (const QString& path : bundlePaths) {
        NotebookInfo* nb = findNotebook(path);
        if (!nb) {
            continue;
        }
        
        // Auto-star if assigning to a folder
        if (!folder.isEmpty() && !nb->isStarred) {
            nb->isStarred = true;
            anyChanged = true;
        }
        
        if (nb->starredFolder != folder) {
            nb->starredFolder = folder;
            anyChanged = true;
        }
    }
    
    if (anyChanged) {
        // Record folder usage for recent folders tracking (L-008)
        if (!folder.isEmpty()) {
            recordFolderUsage(folder);
        }
        markDirty();
    }
}

void NotebookLibrary::removeNotebooksFromFolder(const QStringList& bundlePaths)
{
    if (bundlePaths.isEmpty()) {
        return;
    }
    
    bool anyChanged = false;
    
    for (const QString& path : bundlePaths) {
        NotebookInfo* nb = findNotebook(path);
        if (nb && !nb->starredFolder.isEmpty()) {
            nb->starredFolder.clear();  // Move to unfiled
            anyChanged = true;
        }
    }
    
    if (anyChanged) {
        markDirty();
    }
}

namespace {

/// Folder names double as paths: "Math/Algebra" is the folder "Algebra" inside
/// "Math". Reject anything that would make a path ambiguous.
bool isUsableFolderPath(const QString& name)
{
    return !name.isEmpty() && !name.startsWith(QLatin1Char('/'))
        && !name.endsWith(QLatin1Char('/'))
        && !name.contains(QStringLiteral("//"));
}

QString parentFolderOf(const QString& path)
{
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    return slash > 0 ? path.left(slash) : QString();
}

QString leafFolderName(const QString& path)
{
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    return slash >= 0 ? path.mid(slash + 1) : path;
}

}  // namespace

void NotebookLibrary::createStarredFolder(const QString& name)
{
    if (!isUsableFolderPath(name)) {
        qWarning() << "NotebookLibrary: Invalid folder path:" << name;
        return;
    }
    
    if (m_starredFolderOrder.contains(name)) {
        qWarning() << "NotebookLibrary: Folder" << name << "already exists";
        return;
    }

    const QString parent = parentFolderOf(name);
    if (!parent.isEmpty() && !m_starredFolderOrder.contains(parent)) {
        // Sync creates folders shallowest first, and the UI only offers "new
        // folder" inside an existing one, so this means stale data.
        qWarning() << "NotebookLibrary: Parent folder" << parent << "does not exist";
        return;
    }
    
    m_starredFolderOrder.append(name);
    // A created name beats an older deletion, here or on the server. Without
    // this, re-creating a deleted folder would remove it again on the next sync
    // (the server tombstone lingers for 90 days).
    m_deletedFolders.remove(name);
    m_revivedFolders.insert(name, QDateTime::currentMSecsSinceEpoch());
    markDirty();
}

void NotebookLibrary::deleteStarredFolder(const QString& name)
{
    if (!m_starredFolderOrder.contains(name)) {
        return; // Folder doesn't exist
    }

    // A folder takes its children with it, the way a file manager would.
    const QString prefix = name + QLatin1Char('/');
    QStringList doomed;
    for (const QString& folder : m_starredFolderOrder) {
        if (folder == name || folder.startsWith(prefix)) {
            doomed.append(folder);
        }
    }

    // Move all notebooks in this subtree to unfiled
    for (int i = 0; i < m_notebooks.size(); ++i) {
        if (doomed.contains(m_notebooks[i].starredFolder)) {
            m_notebooks[i].starredFolder.clear();
        }
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const QString& folder : doomed) {
        m_starredFolderOrder.removeAll(folder);
        // Remember every removed path so sync can propagate it even on a device
        // that has never seen the shared layout (no cache to compare against).
        m_deletedFolders.insert(folder, now);
        m_revivedFolders.remove(folder);
    }
    markDirty();
}

bool NotebookLibrary::renameStarredFolder(const QString& oldPath, const QString& newPath)
{
    if (oldPath == newPath) {
        return true;
    }
    if (!m_starredFolderOrder.contains(oldPath) || !isUsableFolderPath(newPath)
        || m_starredFolderOrder.contains(newPath)) {
        return false;
    }
    const QString newParent = parentFolderOf(newPath);
    if (!newParent.isEmpty() && !m_starredFolderOrder.contains(newParent)) {
        return false;
    }

    const QString prefix = oldPath + QLatin1Char('/');
    QStringList affected;
    for (const QString& folder : m_starredFolderOrder) {
        if (folder == oldPath || folder.startsWith(prefix)) {
            affected.append(folder);
        }
    }

    QHash<QString, QString> moved;
    for (const QString& folder : affected) {
        moved.insert(folder, newPath + folder.mid(oldPath.size()));
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (QString& folder : m_starredFolderOrder) {
        if (moved.contains(folder)) {
            // Renaming is a create + delete for sync purposes: the old paths
            // must not come back from a device that still has them.
            m_deletedFolders.insert(folder, now);
            m_revivedFolders.remove(folder);
            folder = moved.value(folder);
        }
    }
    for (NotebookInfo& info : m_notebooks) {
        if (moved.contains(info.starredFolder)) {
            info.starredFolder = moved.value(info.starredFolder);
        }
    }
    if (!m_recentFolders.isEmpty()) {
        for (QString& folder : m_recentFolders) {
            if (moved.contains(folder)) {
                folder = moved.value(folder);
            }
        }
    }

    // The new paths exist as of now; an older tombstone for them must lose.
    for (auto it = moved.constBegin(); it != moved.constEnd(); ++it) {
        m_deletedFolders.remove(it.value());
        m_revivedFolders.insert(it.value(), now);
    }
    markDirty();
    return true;
}

void NotebookLibrary::clearDeletedFolders(const QStringList& names)
{
    bool changed = false;
    for (const QString& name : names) {
        if (m_deletedFolders.remove(name) > 0) {
            changed = true;
        }
    }
    if (changed) {
        markDirty();
    }
}

void NotebookLibrary::clearRevivedFolders(const QStringList& names)
{
    bool changed = false;
    for (const QString& name : names) {
        if (m_revivedFolders.remove(name) > 0) {
            changed = true;
        }
    }
    if (changed) {
        markDirty();
    }
}

void NotebookLibrary::recordNotebookDeletion(const QString& documentId)
{
    if (documentId.isEmpty()) {
        return;
    }
    m_deletedNotebookIds.insert(documentId, QDateTime::currentMSecsSinceEpoch());
    markDirty();
}

void NotebookLibrary::clearDeletedNotebookIds(const QStringList& documentIds)
{
    bool changed = false;
    for (const QString& id : documentIds) {
        if (m_deletedNotebookIds.remove(id) > 0) {
            changed = true;
        }
    }
    if (changed) {
        markDirty();
    }
}

void NotebookLibrary::reorderStarredFolder(const QString& name, int newIndex)
{
    qsizetype currentIndex = m_starredFolderOrder.indexOf(name);
    if (currentIndex < 0) {
        return; // Folder doesn't exist
    }
    
    // Clamp newIndex to valid range
    newIndex = qBound(0, newIndex, static_cast<int>(m_starredFolderOrder.size()) - 1);
    
    if (currentIndex == newIndex) {
        return; // No change
    }
    
    // Remove and reinsert at new position
    m_starredFolderOrder.removeAt(currentIndex);
    m_starredFolderOrder.insert(newIndex, name);
    markDirty();
}

// === Search ===

QList<NotebookInfo> NotebookLibrary::search(const QString& query) const
{
    if (query.isEmpty()) {
        return {};
    }
    
    QString lowerQuery = query.toLower();
    
    // Collect matches with scores: 2 = exact match, 1 = contains
    QList<QPair<int, NotebookInfo>> scored;
    
    for (const auto& nb : m_notebooks) {
        int score = 0;
        
        // Check display name
        QString lowerName = nb.displayName().toLower();
        if (lowerName == lowerQuery) {
            score = 2; // Exact match
        } else if (lowerName.contains(lowerQuery)) {
            score = 1; // Contains
        }
        
        // Check PDF filename (if PDF-based and not already exact match)
        if (nb.isPdfBased && !nb.pdfFileName.isEmpty() && score < 2) {
            QString lowerPdf = nb.pdfFileName.toLower();
            if (lowerPdf == lowerQuery) {
                score = 2; // Exact match
            } else if (lowerPdf.contains(lowerQuery) && score < 1) {
                score = 1; // Contains (only if name didn't already match)
            }
        }
        
        if (score > 0) {
            scored.append({score, nb});
        }
    }
    
    // Sort by score descending, then by lastAccessed descending
    std::sort(scored.begin(), scored.end(), 
        [](const QPair<int, NotebookInfo>& a, const QPair<int, NotebookInfo>& b) {
            if (a.first != b.first) {
                return a.first > b.first; // Higher score first
            }
            return a.second.lastAccessed > b.second.lastAccessed; // More recent first
        });
    
    // Extract results
    QList<NotebookInfo> results;
    results.reserve(scored.size());
    for (const auto& pair : scored) {
        results.append(pair.second);
    }
    
    return results;
}

QStringList NotebookLibrary::searchStarredFolders(const QString& query) const
{
    if (query.isEmpty()) {
        return {};
    }
    
    QString lowerQuery = query.toLower();
    QStringList results;
    
    // Case-insensitive substring match on folder names
    for (const QString& folder : m_starredFolderOrder) {
        if (folder.toLower().contains(lowerQuery)) {
            results.append(folder);
        }
    }
    
    return results;
}

// === Thumbnails ===

QString NotebookLibrary::thumbnailPathFor(const QString& bundlePath) const
{
    // Find the notebook to get its documentId
    const NotebookInfo* nb = findNotebook(bundlePath);
    if (!nb || nb->documentId.isEmpty()) {
        return QString();
    }
    
    QString cachePath = m_thumbnailCachePath + "/" + nb->documentId + ".png";
    
    // Only return path if file exists
    if (QFileInfo::exists(cachePath)) {
        return cachePath;
    }
    
    return QString();
}

void NotebookLibrary::saveThumbnail(const QString& bundlePath, const QPixmap& thumbnail)
{
    if (thumbnail.isNull()) {
        return;
    }
    
    // Find the notebook to get its documentId
    const NotebookInfo* nb = findNotebook(bundlePath);
    if (!nb || nb->documentId.isEmpty()) {
        qWarning() << "NotebookLibrary: Cannot save thumbnail - notebook not found or no ID";
        return;
    }
    
    // Ensure cache directory exists
    QDir().mkpath(m_thumbnailCachePath);
    
    QString cachePath = m_thumbnailCachePath + "/" + nb->documentId + ".png";
    
    if (!thumbnail.save(cachePath, "PNG")) {
        qWarning() << "NotebookLibrary: Failed to save thumbnail to" << cachePath;
        return;
    }
    
    // Emit signal for UI update
    emit thumbnailUpdated(bundlePath);
    
    // Check if cache cleanup is needed
    cleanupThumbnailCache();
}

void NotebookLibrary::invalidateThumbnail(const QString& bundlePath)
{
    // Find the notebook to get its documentId
    const NotebookInfo* nb = findNotebook(bundlePath);
    if (!nb || nb->documentId.isEmpty()) {
        return;
    }
    
    QString cachePath = m_thumbnailCachePath + "/" + nb->documentId + ".png";
    
    if (QFile::exists(cachePath)) {
        QFile::remove(cachePath);
        emit thumbnailUpdated(bundlePath);
    }
}

void NotebookLibrary::cleanupThumbnailCache()
{
    QDir cacheDir(m_thumbnailCachePath);
    if (!cacheDir.exists()) {
        return;
    }
    
    // Get all PNG files with their info
    QFileInfoList files = cacheDir.entryInfoList({"*.png"}, QDir::Files);
    
    // Calculate total size
    qint64 totalSize = 0;
    for (const auto& fileInfo : files) {
        totalSize += fileInfo.size();
    }
    
    // If under limit, no cleanup needed
    if (totalSize <= MAX_CACHE_SIZE_BYTES) {
        return;
    }
    
    // Sort by last modified time (oldest first for LRU eviction)
    std::sort(files.begin(), files.end(), 
        [](const QFileInfo& a, const QFileInfo& b) {
            return a.lastModified() < b.lastModified();
        });
    
    // Delete oldest files until under limit
    for (const auto& fileInfo : files) {
        if (totalSize <= MAX_CACHE_SIZE_BYTES) {
            break;
        }
        
        qint64 fileSize = fileInfo.size();
        if (QFile::remove(fileInfo.absoluteFilePath())) {
            totalSize -= fileSize;
            // CR-P.2: Removed qDebug for production code
        }
    }
}

qint64 NotebookLibrary::thumbnailCacheSizeBytes() const
{
    QDir cacheDir(m_thumbnailCachePath);
    if (!cacheDir.exists())
        return 0;
    qint64 total = 0;
    for (const QFileInfo& info
         : cacheDir.entryInfoList({"*.png"}, QDir::Files)) {
        total += info.size();
    }
    return total;
}

int NotebookLibrary::clearThumbnailCache()
{
    QDir cacheDir(m_thumbnailCachePath);
    if (!cacheDir.exists())
        return 0;
    int removed = 0;
    for (const QFileInfo& info
         : cacheDir.entryInfoList({"*.png"}, QDir::Files)) {
        if (QFile::remove(info.absoluteFilePath()))
            ++removed;
    }
    return removed;
}

// === Persistence ===

void NotebookLibrary::save()
{
    // Stop any pending save timer
    m_saveTimer.stop();
    
    // Build JSON structure
    QJsonObject root;
    root["version"] = LIBRARY_VERSION;
    
    // Serialize notebooks
    QJsonArray notebooksArray;
    for (const auto& nb : m_notebooks) {
        QJsonObject nbObj;
        nbObj["path"] = nb.bundlePath;
        nbObj["name"] = nb.name;
        nbObj["documentId"] = nb.documentId;
        nbObj["lastModified"] = nb.lastModified.toString(Qt::ISODate);
        nbObj["lastAccessed"] = nb.lastAccessed.toString(Qt::ISODate);
        nbObj["isStarred"] = nb.isStarred;
        nbObj["starredFolder"] = nb.starredFolder;
        nbObj["isPdfBased"] = nb.isPdfBased;
        nbObj["isEdgeless"] = nb.isEdgeless;
        nbObj["pdfFileName"] = nb.pdfFileName;
        notebooksArray.append(nbObj);
    }
    root["notebooks"] = notebooksArray;
    
    // Serialize starred folder order
    QJsonArray foldersArray;
    for (const auto& folder : m_starredFolderOrder) {
        foldersArray.append(folder);
    }
    root["starredFolders"] = foldersArray;
    
    // Serialize recent folders (L-008)
    QJsonArray recentFoldersArray;
    for (const auto& folder : m_recentFolders) {
        recentFoldersArray.append(folder);
    }
    root["recentFolders"] = recentFoldersArray;

    if (!m_deletedFolders.isEmpty()) {
        QJsonObject deleted;
        for (auto it = m_deletedFolders.constBegin(); it != m_deletedFolders.constEnd(); ++it) {
            deleted[it.key()] = static_cast<double>(it.value());
        }
        root["deletedFolders"] = deleted;
    }

    if (!m_deletedNotebookIds.isEmpty()) {
        QJsonObject deletedNotes;
        for (auto it = m_deletedNotebookIds.constBegin(); it != m_deletedNotebookIds.constEnd(); ++it) {
            deletedNotes[it.key()] = static_cast<double>(it.value());
        }
        root["deletedNotebooks"] = deletedNotes;
    }

    if (!m_revivedFolders.isEmpty()) {
        QJsonObject revived;
        for (auto it = m_revivedFolders.constBegin(); it != m_revivedFolders.constEnd(); ++it) {
            revived[it.key()] = static_cast<double>(it.value());
        }
        root["revivedFolders"] = revived;
    }
    
    // Write to file
    QFile file(m_libraryFilePath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QJsonDocument doc(root);
        file.write(doc.toJson(QJsonDocument::Indented));
        file.close();
    } else {
        qWarning() << "NotebookLibrary: Failed to save to" << m_libraryFilePath;
    }
}

void NotebookLibrary::load()
{
    m_notebooks.clear();
    m_starredFolderOrder.clear();
    m_recentFolders.clear();
    m_deletedFolders.clear();
    m_revivedFolders.clear();
    m_deletedNotebookIds.clear();
    
    QFile file(m_libraryFilePath);
    if (!file.exists()) {
        return; // No library file yet, start fresh
    }
    
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qWarning() << "NotebookLibrary: Failed to open" << m_libraryFilePath;
        return;
    }
    
    QByteArray data = file.readAll();
    file.close();
    
    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        qWarning() << "NotebookLibrary: JSON parse error:" << parseError.errorString();
        return;
    }
    
    QJsonObject root = doc.object();
    
    // Check version for future compatibility
    int version = root["version"].toInt(1);
    if (version > LIBRARY_VERSION) {
        qWarning() << "NotebookLibrary: File version" << version 
                   << "is newer than supported version" << LIBRARY_VERSION;
    }
    
    // Load starred folders first (order matters)
    QJsonArray foldersArray = root["starredFolders"].toArray();
    for (const auto& folderVal : foldersArray) {
        m_starredFolderOrder.append(folderVal.toString());
    }
    
    // Load recent folders (L-008)
    QJsonArray recentFoldersArray = root["recentFolders"].toArray();
    for (const auto& folderVal : recentFoldersArray) {
        QString folder = folderVal.toString();
        // Only add if folder still exists
        if (m_starredFolderOrder.contains(folder)) {
            m_recentFolders.append(folder);
        }
    }
    
    const QJsonObject deletedObj = root["deletedFolders"].toObject();
    for (auto it = deletedObj.constBegin(); it != deletedObj.constEnd(); ++it) {
        m_deletedFolders.insert(it.key(),
                                static_cast<qint64>(it.value().toDouble()));
    }
    const QJsonObject deletedNotesObj = root["deletedNotebooks"].toObject();
    for (auto it = deletedNotesObj.constBegin(); it != deletedNotesObj.constEnd(); ++it) {
        m_deletedNotebookIds.insert(it.key(),
                                    static_cast<qint64>(it.value().toDouble()));
    }
    const QJsonObject revivedObj = root["revivedFolders"].toObject();
    for (auto it = revivedObj.constBegin(); it != revivedObj.constEnd(); ++it) {
        // A folder that exists again cannot still be pending deletion.
        if (!m_starredFolderOrder.contains(it.key())) {
            continue;
        }
        m_revivedFolders.insert(it.key(),
                                static_cast<qint64>(it.value().toDouble()));
    }

    // Load notebooks, validating that paths still exist
    QJsonArray notebooksArray = root["notebooks"].toArray();
    int staleCount = 0;
    int relocatedCount = 0;
    QSet<QString> seenPaths;

    for (const auto& nbVal : notebooksArray) {
        QJsonObject nbObj = nbVal.toObject();
        QString path = nbObj["path"].toString();
        const QString documentId = nbObj["documentId"].toString();

        // iOS and Android give an updated/reinstalled app a new sandbox
        // container UUID. The notebooks move with it, but every absolute path
        // saved in this file still says the old container. Re-root before
        // treating the entry as stale: without this the first launch after a
        // sideloaded update shows an empty library and this load overwrites
        // the file, losing stars/folders until a manual sync adopts the
        // bundles all over again.
        const QString relocated = relocateBundlePath(path, documentId);
        if (relocated != path) {
            path = relocated;
            relocatedCount++;
        }

        const QString cleanPath = QDir::cleanPath(path);
        if (seenPaths.contains(cleanPath)) {
            // Two records can collapse onto one bundle after re-rooting.
            staleCount++;
            continue;
        }

        // Validate path exists (is a directory with .snb_marker or document.json)
        QFileInfo pathInfo(path);
        if (!pathInfo.exists() || !pathInfo.isDir()) {
            staleCount++;
            continue; // Skip stale entries
        }
        
        // Check for .snb_marker or document.json to confirm it's a valid bundle
        if (!QFileInfo::exists(path + "/.snb_marker") && 
            !QFileInfo::exists(path + "/document.json")) {
            staleCount++;
            continue; // Not a valid .snb bundle
        }
        seenPaths.insert(cleanPath);
        
        NotebookInfo nb;
        nb.bundlePath = cleanPath;
        nb.name = nbObj["name"].toString();
        nb.documentId = documentId;
        nb.lastModified = QDateTime::fromString(nbObj["lastModified"].toString(), Qt::ISODate);
        nb.lastAccessed = QDateTime::fromString(nbObj["lastAccessed"].toString(), Qt::ISODate);
        nb.isStarred = nbObj["isStarred"].toBool();
        nb.starredFolder = nbObj["starredFolder"].toString();
        nb.isPdfBased = nbObj["isPdfBased"].toBool();
        nb.isEdgeless = nbObj["isEdgeless"].toBool();
        nb.pdfFileName = nbObj["pdfFileName"].toString();
        
        m_notebooks.append(nb);
    }
    
    if (relocatedCount > 0) {
        // Persist the rewritten paths immediately: this runs once after an
        // app update, and the next launch should not have to relocate again.
        save();
    } else if (staleCount > 0) {
        #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "NotebookLibrary: Removed" << staleCount << "stale entries";
        #endif
        // Save to remove stale entries from disk
        scheduleSave();
    }
}

void NotebookLibrary::scheduleSave()
{
    // Restart the timer (debounce)
    m_saveTimer.start(SAVE_DEBOUNCE_MS);
}

void NotebookLibrary::markDirty()
{
    emit libraryChanged();
    scheduleSave();
}

// === Private Helpers ===

NotebookInfo* NotebookLibrary::findNotebook(const QString& bundlePath)
{
    for (int i = 0; i < m_notebooks.size(); ++i) {
        if (m_notebooks[i].bundlePath == bundlePath) {
            return &m_notebooks[i];
        }
    }
    return nullptr;
}

const NotebookInfo* NotebookLibrary::findNotebook(const QString& bundlePath) const
{
    for (const auto& nb : m_notebooks) {
        if (nb.bundlePath == bundlePath) {
            return &nb;
        }
    }
    return nullptr;
}


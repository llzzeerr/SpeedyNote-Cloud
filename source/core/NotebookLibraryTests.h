#pragma once

#include "NotebookLibrary.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace NotebookLibraryTests {

inline bool check(bool condition, const QString& message)
{
    if (!condition) {
        qCritical() << "FAIL:" << message;
    }
    return condition;
}

inline bool writeManifest(const QString& bundlePath, const QString& name,
                          const QString& documentId)
{
    QJsonObject manifest;
    manifest["name"] = name;
    manifest["notebook_id"] = documentId;
    manifest["mode"] = "paged";

    QFile file(bundlePath + "/document.json");
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }

    file.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented));
    return true;
}

inline QString createBundle(const QString& rootPath, const QString& directoryName,
                            const QString& displayName, const QString& documentId)
{
    QDir root(rootPath);
    if (!root.mkdir(directoryName)) {
        return QString();
    }

    const QString bundlePath = root.filePath(directoryName);
    if (!writeManifest(bundlePath, displayName, documentId)) {
        return QString();
    }
    return bundlePath;
}

inline QString renameBundle(const QString& rootPath, const QString& oldDirectoryName,
                            const QString& newDirectoryName, const QString& newDisplayName,
                            const QString& documentId)
{
    QDir root(rootPath);
    if (!root.rename(oldDirectoryName, newDirectoryName)) {
        return QString();
    }

    const QString newPath = root.filePath(newDirectoryName);
    if (!writeManifest(newPath, newDisplayName, documentId)) {
        return QString();
    }
    return newPath;
}

inline NotebookInfo notebookAtPath(NotebookLibrary* library, const QString& path)
{
    for (const NotebookInfo& notebook : library->recentNotebooks()) {
        if (notebook.bundlePath == path) {
            return notebook;
        }
    }
    return NotebookInfo();
}

inline bool listContainsPath(const QList<NotebookInfo>& notebooks, const QString& path)
{
    for (const NotebookInfo& notebook : notebooks) {
        if (notebook.bundlePath == path) {
            return true;
        }
    }
    return false;
}

inline bool persistedEntryMatches(const QString& libraryFilePath, const QString& path,
                                  bool isStarred, const QString& starredFolder)
{
    QFile file(libraryFilePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return false;
    }

    const QJsonArray notebooks = document.object().value("notebooks").toArray();
    for (const QJsonValue& value : notebooks) {
        const QJsonObject notebook = value.toObject();
        if (notebook.value("path").toString() == path) {
            return notebook.value("isStarred").toBool() == isStarred
                && notebook.value("starredFolder").toString() == starredFolder;
        }
    }
    return false;
}

inline bool testBundlePathMigration()
{
    qDebug() << "=== Test: Notebook library bundle path migration ===";

    QTemporaryDir bundles;
    if (!check(bundles.isValid(), "Could not create temporary bundle directory")) {
        return false;
    }

    const QString folderOldPath =
        createBundle(bundles.path(), "FolderStarred.snb", "Folder Starred", "folder-id");
    const QString unfiledOldPath =
        createBundle(bundles.path(), "Unfiled.snb", "Unfiled", "unfiled-id");
    const QString plainOldPath =
        createBundle(bundles.path(), "Plain.snb", "Plain", "plain-id");

    bool success = true;
    success &= check(!folderOldPath.isEmpty(), "Could not create folder-starred bundle");
    success &= check(!unfiledOldPath.isEmpty(), "Could not create unfiled-starred bundle");
    success &= check(!plainOldPath.isEmpty(), "Could not create non-starred bundle");
    if (!success) {
        return false;
    }

    NotebookLibrary* library = NotebookLibrary::instance();
    library->addToRecent(folderOldPath);
    library->addToRecent(unfiledOldPath);
    library->addToRecent(plainOldPath);

    const QString folderName = "Migration Test Folder";
    library->createStarredFolder(folderName);
    library->setStarredFolder(folderOldPath, folderName);
    library->setStarred(unfiledOldPath, true);

    const NotebookInfo folderBefore = notebookAtPath(library, folderOldPath);
    const NotebookInfo unfiledBefore = notebookAtPath(library, unfiledOldPath);
    const NotebookInfo plainBefore = notebookAtPath(library, plainOldPath);

    const QString folderNewPath =
        renameBundle(bundles.path(), "FolderStarred.snb", "FolderStarredRenamed.snb",
                     "Folder Starred Renamed", "folder-id");
    const QString unfiledNewPath =
        renameBundle(bundles.path(), "Unfiled.snb", "UnfiledRenamed.snb",
                     "Unfiled Renamed", "unfiled-id");
    const QString plainNewPath =
        renameBundle(bundles.path(), "Plain.snb", "PlainRenamed.snb",
                     "Plain Renamed", "plain-id");

    success &= check(!folderNewPath.isEmpty(), "Could not rename folder-starred bundle");
    success &= check(!unfiledNewPath.isEmpty(), "Could not rename unfiled-starred bundle");
    success &= check(!plainNewPath.isEmpty(), "Could not rename non-starred bundle");
    if (!success) {
        return false;
    }

    success &= check(library->updateBundlePath(folderOldPath, folderNewPath),
                     "Folder-starred path migration failed");
    success &= check(library->updateBundlePath(unfiledOldPath, unfiledNewPath),
                     "Unfiled-starred path migration failed");
    success &= check(library->updateBundlePath(plainOldPath, plainNewPath),
                     "Non-starred path migration failed");

    const NotebookInfo folderAfter = notebookAtPath(library, folderNewPath);
    const NotebookInfo unfiledAfter = notebookAtPath(library, unfiledNewPath);
    const NotebookInfo plainAfter = notebookAtPath(library, plainNewPath);

    success &= check(!notebookAtPath(library, folderOldPath).isValid(),
                     "Old folder-starred path is still tracked");
    success &= check(!notebookAtPath(library, unfiledOldPath).isValid(),
                     "Old unfiled-starred path is still tracked");
    success &= check(!notebookAtPath(library, plainOldPath).isValid(),
                     "Old non-starred path is still tracked");

    success &= check(folderAfter.isStarred, "Folder-assigned notebook lost its star");
    success &= check(folderAfter.starredFolder == folderName,
                     "Folder-assigned notebook lost its starred folder");
    success &= check(folderAfter.documentId == folderBefore.documentId,
                     "Folder-assigned notebook document ID changed");
    success &= check(folderAfter.lastAccessed == folderBefore.lastAccessed,
                     "Folder-assigned notebook access timestamp changed");
    success &= check(folderAfter.displayName() == "Folder Starred Renamed",
                     "Folder-assigned notebook name was not refreshed");
    success &= check(folderAfter.lastModified
                         == QFileInfo(folderNewPath + "/document.json").lastModified(),
                     "Folder-assigned notebook modified timestamp was not refreshed");

    success &= check(unfiledAfter.isStarred, "Unfiled notebook lost its star");
    success &= check(unfiledAfter.starredFolder.isEmpty(),
                     "Unfiled notebook gained a starred folder");
    success &= check(unfiledAfter.documentId == unfiledBefore.documentId,
                     "Unfiled notebook document ID changed");
    success &= check(unfiledAfter.lastAccessed == unfiledBefore.lastAccessed,
                     "Unfiled notebook access timestamp changed");
    success &= check(unfiledAfter.displayName() == "Unfiled Renamed",
                     "Unfiled notebook name was not refreshed");

    success &= check(!plainAfter.isStarred, "Non-starred notebook became starred");
    success &= check(plainAfter.starredFolder.isEmpty(),
                     "Non-starred notebook gained a starred folder");
    success &= check(plainAfter.documentId == plainBefore.documentId,
                     "Non-starred notebook document ID changed");
    success &= check(plainAfter.lastAccessed == plainBefore.lastAccessed,
                     "Non-starred notebook access timestamp changed");

    const QList<NotebookInfo> starred = library->starredNotebooks();
    success &= check(listContainsPath(starred, folderNewPath),
                     "Folder-assigned notebook is missing from starred notebooks");
    success &= check(listContainsPath(starred, unfiledNewPath),
                     "Unfiled notebook is missing from starred notebooks");
    success &= check(!listContainsPath(starred, plainNewPath),
                     "Non-starred notebook appears in starred notebooks");

    library->save();
    const QString libraryFilePath =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + "/notebook_library.json";
    success &= check(persistedEntryMatches(libraryFilePath, folderNewPath, true, folderName),
                     "Folder-assigned starred state was not persisted");
    success &= check(persistedEntryMatches(libraryFilePath, unfiledNewPath, true, QString()),
                     "Unfiled starred state was not persisted");
    success &= check(persistedEntryMatches(libraryFilePath, plainNewPath, false, QString()),
                     "Non-starred state was not persisted");

    library->removeFromRecent(folderNewPath);
    library->removeFromRecent(unfiledNewPath);
    library->removeFromRecent(plainNewPath);
    library->deleteStarredFolder(folderName);
    library->save();

    return success;
}

inline bool testNestedFolders()
{
    qDebug() << "\n=== Test: nested folder paths ===";
    bool ok = true;

    const QString root =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    NotebookLibrary* library = NotebookLibrary::instance();

    const QString bundle =
        createBundle(root, QStringLiteral("Nested.snb"), QStringLiteral("Nested"),
                     QStringLiteral("0a0a0a0a-0a0a-0a0a-0a0a-0a0a0a0a0a0a"));
    ok &= check(!bundle.isEmpty(), QStringLiteral("bundle created"));
    library->addToRecent(bundle);

    // A child needs its parent: "/" is the level separator, not part of a name.
    library->createStarredFolder(QStringLiteral("Study/Algebra"));
    ok &= check(!library->starredFolders().contains(QStringLiteral("Study/Algebra")),
                QStringLiteral("child folder refused without a parent"));
    library->createStarredFolder(QStringLiteral("Study"));
    library->createStarredFolder(QStringLiteral("Study/Algebra"));
    library->createStarredFolder(QStringLiteral("Study/Algebra/Chapter 1"));
    ok &= check(library->starredFolders().contains(QStringLiteral("Study/Algebra/Chapter 1")),
                QStringLiteral("nested folder created"));

    library->setStarredFolder(bundle, QStringLiteral("Study/Algebra/Chapter 1"));
    ok &= check(library->starredFolders().contains(QStringLiteral("Study/Algebra")),
                QStringLiteral("parent still present"));

    // Renaming a folder takes its subtree and its notes with it.
    ok &= check(library->renameStarredFolder(QStringLiteral("Study/Algebra"),
                                             QStringLiteral("Study/Linear Algebra")),
                QStringLiteral("rename succeeded"));
    ok &= check(library->starredFolders().contains(QStringLiteral("Study/Linear Algebra/Chapter 1")),
                QStringLiteral("child followed the rename"));
    ok &= check(!library->starredFolders().contains(QStringLiteral("Study/Algebra/Chapter 1")),
                QStringLiteral("old child path is gone"));
    QString folderOfNote;
    for (const NotebookInfo& info : library->recentNotebooks()) {
        if (info.bundlePath == bundle) {
            folderOfNote = info.starredFolder;
        }
    }
    ok &= check(folderOfNote == QStringLiteral("Study/Linear Algebra/Chapter 1"),
                QStringLiteral("note followed the rename: ") + folderOfNote);

    // Deleting a parent removes the whole subtree and unfiles its notes.
    library->deleteStarredFolder(QStringLiteral("Study"));
    ok &= check(library->starredFolders().isEmpty(),
                QStringLiteral("subtree deleted"));
    folderOfNote.clear();
    for (const NotebookInfo& info : library->recentNotebooks()) {
        if (info.bundlePath == bundle) {
            folderOfNote = info.starredFolder;
        }
    }
    ok &= check(folderOfNote.isEmpty(), QStringLiteral("note unfiled after delete"));
    ok &= check(library->deletedFolders().contains(QStringLiteral("Study/Linear Algebra/Chapter 1")),
                QStringLiteral("every removed path is recorded for sync"));

    library->removeFromRecent(bundle);
    return ok;
}

inline bool testRelocatesStaleContainerPaths()
{
    qDebug() << "=== Test: stale app container paths relocate on load ===";
    bool ok = true;

    const QString appData =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(appData + "/notebooks");
    const QString bundle =
        createBundle(appData + "/notebooks", "Relocated.snb", "Relocated",
                     "relocated-id");
    ok &= check(!bundle.isEmpty(), "relocated bundle created");
    if (!ok) {
        return false;
    }
    const QString currentPath = QDir::cleanPath(bundle);

    // What a sideloaded update leaves behind: the bundle moved with the new
    // container, the library still records the old container's prefix.
    const QString stale =
        QStringLiteral("/var/mobile/Containers/Data/Application/OLD-CONTAINER-UUID"
                       "/Library/Application Support/SpeedyNote/App/notebooks/Relocated.snb");
    ok &= check(
        NotebookLibrary::relocateBundlePath(stale, "relocated-id") == currentPath,
        "stale container path was re-rooted onto the current bundle");
    ok &= check(NotebookLibrary::relocateBundlePath(stale, "different-id") == stale,
                "a different document ID must not adopt another notebook's bundle");

    NotebookLibrary* library = NotebookLibrary::instance();
    library->addToRecent(bundle);
    library->createStarredFolder("Relocated Folder");
    library->setStarredFolder(bundle, "Relocated Folder");
    library->save();

    // Rewrite the manifest on disk so the recorded path points at the old
    // container, then reload as the next launch after the update would.
    const QString libraryFilePath = appData + "/notebook_library.json";
    {
        QFile file(libraryFilePath);
        ok &= check(file.open(QIODevice::ReadOnly | QIODevice::Text),
                    "library file readable");
        QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        QJsonArray notebooks = root["notebooks"].toArray();
        for (int i = 0; i < notebooks.size(); ++i) {
            QJsonObject entry = notebooks.at(i).toObject();
            if (QDir::cleanPath(entry["path"].toString()) == currentPath) {
                entry["path"] = stale;
                notebooks[i] = entry;
            }
        }
        root["notebooks"] = notebooks;
        QFile out(libraryFilePath);
        ok &= check(out.open(QIODevice::WriteOnly | QIODevice::Text),
                    "library file writable");
        out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    }

    library->load();
    const NotebookInfo loaded = notebookAtPath(library, currentPath);
    ok &= check(loaded.isValid(), "relocated notebook is still listed after load");
    ok &= check(loaded.isStarred && loaded.starredFolder == "Relocated Folder",
                "star and folder assignment survived container relocation");
    ok &= check(notebookAtPath(library, stale).isValid() == false,
                "the stale path is no longer tracked");
    ok &= check(persistedEntryMatches(libraryFilePath, currentPath, true,
                                      "Relocated Folder"),
                "rewritten path and metadata were saved back to disk");

    library->removeFromRecent(bundle);
    library->deleteStarredFolder("Relocated Folder");
    library->save();
    QDir(bundle).removeRecursively();
    return ok;
}

inline bool runAllTests()
{
    qDebug() << "\n========================================";
    qDebug() << "Running NotebookLibrary Unit Tests";
    qDebug() << "========================================";

    QCoreApplication::setApplicationName("SpeedyNote-NotebookLibraryTests");
    QStandardPaths::setTestModeEnabled(true);

    const QString dataPath =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString cachePath =
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir(dataPath).removeRecursively();
    QDir(cachePath).removeRecursively();

    bool success = testBundlePathMigration();
    success &= testNestedFolders();
    success &= testRelocatesStaleContainerPaths();

    QDir(dataPath).removeRecursively();
    QDir(cachePath).removeRecursively();

    qDebug() << "========================================";
    qDebug() << (success ? "All NotebookLibrary tests PASSED"
                         : "Some NotebookLibrary tests FAILED");
    qDebug() << "========================================\n";
    return success;
}

} // namespace NotebookLibraryTests

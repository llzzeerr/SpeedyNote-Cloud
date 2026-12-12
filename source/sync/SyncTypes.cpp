#include "SyncTypes.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

namespace Sync {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("Sync", text);
}

constexpr qint64 PDF_IDENTITY_CHUNK = 1024 * 1024;  // matches Document::computePdfHash

QJsonObject localFileToJson(const LocalFileInfo& info)
{
    QJsonObject obj;
    obj["mtime_ms"] = static_cast<double>(info.mtimeMs);
    obj["size"] = static_cast<double>(info.size);
    return obj;
}

LocalFileInfo localFileFromJson(const QJsonObject& obj)
{
    LocalFileInfo info;
    info.mtimeMs = static_cast<qint64>(obj.value("mtime_ms").toDouble());
    info.size = static_cast<qint64>(obj.value("size").toDouble());
    return info;
}

QJsonObject remoteFileToJson(const RemoteFileInfo& info)
{
    QJsonObject obj;
    obj["mtime_ms"] = static_cast<double>(info.mtimeMs);
    obj["size"] = static_cast<double>(info.size);
    obj["etag"] = info.etag;
    return obj;
}

RemoteFileInfo remoteFileFromJson(const QJsonObject& obj)
{
    RemoteFileInfo info;
    info.mtimeMs = static_cast<qint64>(obj.value("mtime_ms").toDouble());
    info.size = static_cast<qint64>(obj.value("size").toDouble());
    info.etag = obj.value("etag").toString();
    return info;
}

}  // namespace

namespace {

// Sync keeps its own data dir so a test run (or a portable install) can be
// pointed elsewhere without touching the user's real state.
QString syncHomeDir()
{
    const QString override = qEnvironmentVariable("SPEEDYNOTE_SYNC_HOME");
    if (!override.isEmpty()) {
        return override;
    }
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

}  // namespace

QString notebooksDir()
{
    return syncHomeDir() + QStringLiteral("/notebooks");
}

QString pdfsDir()
{
    return syncHomeDir() + QStringLiteral("/pdfs");
}

QString stateFilePath()
{
    return syncHomeDir() + QStringLiteral("/webdav_sync_state.json");
}

QString logFilePath()
{
    return syncHomeDir() + QStringLiteral("/webdav_sync.log");
}

void appendLog(const QString& line)
{
    const QString path = logFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());

    // Keep the log bounded: one rotation is enough to diagnose a stuck sync.
    QFile existing(path);
    if (existing.size() > 512 * 1024) {
        existing.close();
        QFile::remove(path + QStringLiteral(".1"));
        QFile::rename(path, path + QStringLiteral(".1"));
    }

    QFile file(path);
    if (!file.open(QIODevice::Append | QIODevice::WriteOnly)) {
        return;
    }
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    file.write(stamp.toUtf8() + QByteArray(" ") + line.toUtf8() + QByteArray("\n"));
}

QString sanitizeFileName(const QString& name)
{
    QString safe = name;
    safe.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]")),
                 QStringLiteral("_"));
    safe = safe.trimmed();
    while (safe.startsWith('.')) {
        safe.remove(0, 1);
    }
    if (safe.size() > 120) {
        safe.truncate(120);
    }
    // Windows silently strips trailing dots, which would make the on-disk name
    // differ from what the sync state recorded.
    while (safe.endsWith('.')) {
        safe.chop(1);
    }
    if (safe.isEmpty()) {
        safe = QStringLiteral("untitled");
    }
    return safe;
}

bool isSafeRelativePath(const QString& relPath)
{
    if (relPath.isEmpty() || relPath.contains('\\') || relPath.contains(QChar('\0'))) {
        return false;
    }
    const QStringList parts = relPath.split('/');
    for (const QString& part : parts) {
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String("..")) {
            return false;
        }
        // Characters that are illegal on Windows, and ':' in particular: a
        // drive-relative path such as "C:x" would resolve outside the target
        // folder there.
        for (const QChar c : part) {
            if (QStringLiteral(":*?\"<>|").contains(c)) {
                return false;
            }
        }
    }
    return true;
}

bool isSafeFileName(const QString& name)
{
    return !name.isEmpty() && !name.contains('/') && isSafeRelativePath(name);
}

QString sha256OfFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) {
        return QString();
    }
    return QString::fromLatin1(hash.result().toHex());
}

QString pdfIdentityHash(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    const QByteArray data = file.read(PDF_IDENTITY_CHUNK);
    if (data.isEmpty()) {
        return QString();
    }
    return QStringLiteral("sha256:")
        + QString::fromLatin1(
              QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString conflictReasonText(ConflictReason reason)
{
    switch (reason) {
    case ConflictReason::BothChanged:
        return tr("Changed on both this device and the server");
    case ConflictReason::NoBaseline:
        return tr("Notebook exists locally and on the server with no sync history");
    case ConflictReason::LocalDeletedRemoteChanged:
        return tr("Deleted locally, but changed on the server");
    case ConflictReason::RemoteDeletedLocalChanged:
        return tr("Deleted on the server, but changed locally");
    case ConflictReason::None:
        break;
    }
    return QString();
}

// ============================================================================
// SyncState
// ============================================================================

QJsonObject SyncState::toJson() const
{
    QJsonObject root;
    root["version"] = version;

    QJsonObject notebooksObj;
    for (auto it = notebooks.constBegin(); it != notebooks.constEnd(); ++it) {
        const NotebookSyncState& nb = it.value();
        QJsonObject nbObj;
        nbObj["local_path"] = nb.localPath;
        nbObj["name"] = nb.name;
        QJsonObject filesObj;
        for (auto f = nb.files.constBegin(); f != nb.files.constEnd(); ++f) {
            QJsonObject fileObj;
            fileObj["local"] = localFileToJson(f.value().local);
            fileObj["remote"] = remoteFileToJson(f.value().remote);
            filesObj[f.key()] = fileObj;
        }
        nbObj["files"] = filesObj;
        notebooksObj[it.key()] = nbObj;
    }
    root["notebooks"] = notebooksObj;

    QJsonObject pdfsObj;
    for (auto it = pdfs.constBegin(); it != pdfs.constEnd(); ++it) {
        const PdfSyncState& pdf = it.value();
        QJsonObject pdfObj;
        pdfObj["remote_name"] = pdf.remoteName;
        pdfObj["sha256"] = pdf.sha256;
        pdfObj["size"] = static_cast<double>(pdf.size);
        pdfObj["source_path"] = pdf.sourcePath;
        pdfObj["source_mtime_ms"] = static_cast<double>(pdf.sourceMtimeMs);
        pdfsObj[it.key()] = pdfObj;
    }
    root["pdfs"] = pdfsObj;

    QJsonObject hashesObj;
    for (auto it = pdfHashes.constBegin(); it != pdfHashes.constEnd(); ++it) {
        const PdfSyncState& pdf = it.value();
        QJsonObject hashObj;
        hashObj["sha256"] = pdf.sha256;
        hashObj["size"] = static_cast<double>(pdf.size);
        hashObj["source_mtime_ms"] = static_cast<double>(pdf.sourceMtimeMs);
        hashesObj[it.key()] = hashObj;
    }
    root["pdf_hashes"] = hashesObj;

    return root;
}

SyncState SyncState::fromJson(const QJsonObject& obj)
{
    SyncState state;
    state.version = obj.value("version").toInt(1);

    const QJsonObject notebooksObj = obj.value("notebooks").toObject();
    for (auto it = notebooksObj.constBegin(); it != notebooksObj.constEnd(); ++it) {
        const QJsonObject nbObj = it.value().toObject();
        NotebookSyncState nb;
        nb.documentId = it.key();
        nb.localPath = nbObj.value("local_path").toString();
        nb.name = nbObj.value("name").toString();
        const QJsonObject filesObj = nbObj.value("files").toObject();
        for (auto f = filesObj.constBegin(); f != filesObj.constEnd(); ++f) {
            const QJsonObject fileObj = f.value().toObject();
            SyncedFile synced;
            synced.local = localFileFromJson(fileObj.value("local").toObject());
            synced.remote = remoteFileFromJson(fileObj.value("remote").toObject());
            nb.files.insert(f.key(), synced);
        }
        state.notebooks.insert(it.key(), nb);
    }

    const QJsonObject pdfsObj = obj.value("pdfs").toObject();
    for (auto it = pdfsObj.constBegin(); it != pdfsObj.constEnd(); ++it) {
        const QJsonObject pdfObj = it.value().toObject();
        PdfSyncState pdf;
        pdf.remoteName = pdfObj.value("remote_name").toString();
        pdf.sha256 = pdfObj.value("sha256").toString();
        pdf.size = static_cast<qint64>(pdfObj.value("size").toDouble());
        pdf.sourcePath = pdfObj.value("source_path").toString();
        pdf.sourceMtimeMs = static_cast<qint64>(pdfObj.value("source_mtime_ms").toDouble());
        state.pdfs.insert(it.key(), pdf);
    }

    const QJsonObject hashesObj = obj.value("pdf_hashes").toObject();
    for (auto it = hashesObj.constBegin(); it != hashesObj.constEnd(); ++it) {
        const QJsonObject hashObj = it.value().toObject();
        PdfSyncState pdf;
        pdf.sha256 = hashObj.value("sha256").toString();
        pdf.size = static_cast<qint64>(hashObj.value("size").toDouble());
        pdf.sourceMtimeMs = static_cast<qint64>(hashObj.value("source_mtime_ms").toDouble());
        pdf.sourcePath = it.key();
        state.pdfHashes.insert(it.key(), pdf);
    }

    return state;
}

bool SyncState::load(const QString& path)
{
    QFile file(path);
    if (!file.exists()) {
        return false;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return false;
    }
    *this = fromJson(doc.object());
    return true;
}

bool SyncState::save(const QString& path) const
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    if (file.write(QJsonDocument(toJson()).toJson(QJsonDocument::Indented)) < 0) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

// ============================================================================
// NotebookSyncManifest (sync.json inside the bundle)
// ============================================================================

QJsonObject NotebookSyncManifest::toJson() const
{
    QJsonObject root;
    root["format"] = format;
    root["document_id"] = documentId;

    QJsonObject pdfsObj;
    for (auto it = pdfs.constBegin(); it != pdfs.constEnd(); ++it) {
        const PdfMappingEntry& entry = it.value();
        QJsonObject entryObj;
        entryObj["remote_name"] = entry.remoteName;
        entryObj["sha256"] = entry.sha256;
        entryObj["size"] = static_cast<double>(entry.size);
        entryObj["file_name"] = entry.fileName;
        pdfsObj[it.key()] = entryObj;
    }
    root["pdfs"] = pdfsObj;
    return root;
}

NotebookSyncManifest NotebookSyncManifest::fromJson(const QJsonObject& obj)
{
    NotebookSyncManifest manifest;
    manifest.format = obj.value("format").toInt(1);
    manifest.documentId = obj.value("document_id").toString();

    const QJsonObject pdfsObj = obj.value("pdfs").toObject();
    for (auto it = pdfsObj.constBegin(); it != pdfsObj.constEnd(); ++it) {
        const QJsonObject entryObj = it.value().toObject();
        PdfMappingEntry entry;
        entry.sourceKey = it.key();
        entry.remoteName = entryObj.value("remote_name").toString();
        entry.sha256 = entryObj.value("sha256").toString();
        entry.size = static_cast<qint64>(entryObj.value("size").toDouble());
        entry.fileName = entryObj.value("file_name").toString();
        manifest.pdfs.insert(it.key(), entry);
    }
    return manifest;
}

NotebookSyncManifest NotebookSyncManifest::load(const QString& bundlePath)
{
    QFile file(QDir(bundlePath).absoluteFilePath(QStringLiteral("sync.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        return NotebookSyncManifest();
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return NotebookSyncManifest();
    }
    return fromJson(doc.object());
}

bool NotebookSyncManifest::save(const QString& bundlePath) const
{
    const QString path = QDir(bundlePath).absoluteFilePath(QStringLiteral("sync.json"));
    const QByteArray data = QJsonDocument(toJson()).toJson(QJsonDocument::Indented);

    // Only touch the file when the mapping actually changed: rewriting it on
    // every sync would make every notebook look locally modified.
    QFile existing(path);
    if (existing.open(QIODevice::ReadOnly)) {
        if (existing.readAll() == data) {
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

}  // namespace Sync

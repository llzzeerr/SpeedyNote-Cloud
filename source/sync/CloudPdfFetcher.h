#pragma once

// ============================================================================
// CloudPdfFetcher - bring missing PDF sources back from the WebDAV server
// ============================================================================
// The sync engine already downloads PDFs that a notebook maps in sync.json,
// but only while a full sync runs. When a pane's missing-PDF banner offers
// "Download from Cloud", this small helper does just that part on demand:
//   1. load <bundle>/sync.json (PdfMappingEntry: sourceKey -> content-addressed
//      remote name under pdfs/);
//   2. reuse a managed local copy if one is already lying in pdfs/;
//   3. otherwise list pdfs/ once and download each still-missing entry into
//      pdfs/<remoteName> (size-checked, atomic rename from .part).
// It never calls a full sync, never uploads or deletes anything, and leaves
// document.json untouched: the caller relinks the open Document via
// Document::locateSource() using the returned sourceKey -> local path map.
// ============================================================================

#include "SyncTypes.h"
#include "WebDavClient.h"

#include <QMap>
#include <QObject>
#include <QString>
#include <QVector>
#include <QStringList>

#include <memory>

namespace Sync {

/**
 * @brief Manifest key for a Document source: the source UUID in current
 *        formats, or the legacy "primary" key when sync.json predates
 *        multi-source notebooks.
 */
inline QString cloudPdfManifestKey(const NotebookSyncManifest& manifest,
                                   const QString& sourceId, bool isPrimary)
{
    if (!sourceId.isEmpty() && manifest.pdfs.contains(sourceId)) {
        return sourceId;
    }
    if (isPrimary && manifest.pdfs.contains(QStringLiteral("primary"))) {
        return QStringLiteral("primary");
    }
    return QString();
}

class CloudPdfFetcher : public QObject {
    Q_OBJECT

public:
    explicit CloudPdfFetcher(QObject* parent = nullptr);
    ~CloudPdfFetcher() override;

    /// Start using the app's configured WebDAV sync settings.
    /// Returns false with error() set when sync is not configured or the
    /// notebook has no synced PDF index.
    bool start(const QString& bundlePath);

    /// Start with an explicit client config (used by tests).
    bool startWithConfig(const QString& bundlePath, const WebDavClient::Config& config);

    /// Abort in-flight requests. No finished() is emitted afterwards.
    void cancel();

    bool isRunning() const { return m_running; }
    QString error() const { return m_error; }

signals:
    void progress(const QString& detail);

    /**
     * @brief All requests finished.
     * @param ok false on a fatal transport/listing failure; "not on server"
     *           is reported through message with ok=true and an empty path.
     * @param sourcePaths manifest sourceKey -> existing local PDF path, for
     *                    every entry that is now available locally.
     * @param message     user-presentable details about skipped/failed PDFs.
     */
    void finished(bool ok, const QMap<QString, QString>& sourcePaths,
                  const QString& message);

private:
    struct Pending {
        QString key;
        QString remoteName;
        qint64 size = 0;
        QString localPath;
    };

    void beginList();
    void onListed(bool ok, const QVector<WebDavEntry>& entries,
                  const QString& error, int httpStatus);
    void downloadNext();
    void finish(bool ok, const QString& message);

    std::unique_ptr<WebDavClient> m_client;
    NotebookSyncManifest m_manifest;
    QVector<Pending> m_pending;
    QMap<QString, QString> m_paths;
    QStringList m_messages;
    QString m_error;
    bool m_running = false;
};

}  // namespace Sync

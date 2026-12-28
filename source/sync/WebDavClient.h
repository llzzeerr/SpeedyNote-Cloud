#pragma once

// ============================================================================
// WebDavClient - Minimal asynchronous WebDAV client for notebook sync
// ============================================================================
// Uses QNetworkAccessManager only (no extra dependency). Supports PROPFIND
// (Depth: 1 and recursive traversal), GET, PUT, MKCOL and DELETE, HTTP Basic
// and Digest authentication through QNetworkAccessManager's authenticator,
// optional self-signed certificates and manual redirect handling.
// ============================================================================

#include <QObject>
#include <QUrl>
#include <QVector>

#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;

namespace Sync {

/**
 * @brief One entry returned by a PROPFIND listing.
 */
struct WebDavEntry {
    QString relPath;  ///< Path relative to the configured base URL, no leading slash
    bool isDir = false;
    qint64 size = 0;
    qint64 mtimeMs = 0;
    QString etag;
};

class WebDavClient : public QObject {
    Q_OBJECT

public:
    struct Config {
        QUrl baseUrl;  ///< Normalised, always ends with '/'
        QString username;
        QString password;
        bool allowInsecure = false;  ///< Allow http:// and self-signed certificates
    };

    using Done = std::function<void(bool ok, const QString& error, int httpStatus)>;
    using ListDone = std::function<void(bool ok, const QVector<WebDavEntry>& entries,
                                        const QString& error, int httpStatus)>;
    using ProgressFn = std::function<void(qint64 received, qint64 total)>;

    /// Result of one PUT, including the identity headers the server reported
    /// so the sync baseline can be recorded without a follow-up PROPFIND.
    struct UploadResult {
        bool ok = false;
        QString error;
        int status = 0;
        QString etag;
        qint64 mtimeMs = 0;
    };

    explicit WebDavClient(QObject* parent = nullptr);

    void setConfig(const Config& config);
    Config config() const { return m_config; }

    /// Normalise a user-entered URL: http(s) scheme, no query/fragment, trailing '/'.
    static QUrl normaliseBaseUrl(const QUrl& url, QString* errorOut = nullptr);

    /**
     * @brief List a remote directory.
     * @param relDir Directory relative to the base URL (empty = base).
     * @param recursive Descend into subdirectories one PROPFIND per directory.
     * @param done Result callback; entries exclude the requested root itself.
     */
    void list(const QString& relDir, bool recursive, ListDone done);

    /// PROPFIND Depth:0 on a path (used to verify the configured root exists).
    void stat(const QString& relPath, Done done);

    void downloadFile(const QString& relPath, const QString& localPath,
                      ProgressFn progress, Done done);

    void uploadFile(const QString& relPath, const QString& localPath,
                    ProgressFn progress, Done done);

    /// Upload variant that also reports ETag / Last-Modified from the reply.
    void uploadFile(const QString& relPath, const QString& localPath,
                    ProgressFn progress, std::function<void(const UploadResult&)> done);

    /// Create one collection. Existing collections are treated as success.
    void makeCollection(const QString& relDir, Done done);

    /// Delete a file or collection (recursively, per WebDAV). Missing = success.
    void remove(const QString& relPath, Done done);

    /// Move a collection (used to park deleted notebooks in trash/).
    void moveCollection(const QString& fromRelDir, const QString& toRelDir, Done done);

    /// MOVE a single file. Same as moveCollection() but without the trailing
    /// slash, which servers reject for non-collections.
    void moveFile(const QString& fromRelPath, const QString& toRelPath, Done done);

    /// Abort every in-flight request. Pending callbacks are not invoked.
    void abort();

    bool isAborted() const { return m_aborted; }

signals:
    void authenticationFailed();

private:
    enum class Method { PropFind, Get, Put, MkCol, Delete };

    using ResponseHandler =
        std::function<void(QNetworkReply*, bool ok, const QString& error, int httpStatus)>;

    QUrl urlFor(const QString& relPath, bool asCollection) const;
    QNetworkRequest makeRequest(const QUrl& url) const;
    bool redirectAllowed(const QUrl& from, const QUrl& to) const;
    QString mapHrefToRelPath(const QString& href, bool* mapped) const;
    void send(Method method, const QUrl& url, const QByteArray& body,
              const QString& sourceFile, ProgressFn progress,
              std::function<void(QNetworkReply*)> onReadyRead,
              ResponseHandler handler, int redirectsLeft = 5, int propfindDepth = 1);
    void propfind(const QString& relDir, int depth, ListDone done);

    static QVector<WebDavEntry> parseMultiStatus(const QByteArray& data,
                                                 const std::function<QString(const QString&)>& mapHref,
                                                 QString* errorOut);

    QNetworkAccessManager* m_nam = nullptr;
    Config m_config;
    bool m_aborted = false;
};

}  // namespace Sync

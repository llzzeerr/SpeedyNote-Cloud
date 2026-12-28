#include "WebDavClient.h"

#include <QAuthenticator>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSettings>
#include <QSslError>
#include <QSet>
#include <QTimer>
#include <QXmlStreamReader>

#include <algorithm>
#include <memory>

namespace Sync {

namespace {

const char* kPropFindBody =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<d:propfind xmlns:d=\"DAV:\">"
    "<d:prop>"
    "<d:resourcetype/><d:getcontentlength/><d:getlastmodified/><d:getetag/>"
    "</d:prop>"
    "</d:propfind>";

constexpr int kMaxRedirects = 5;
constexpr int kTransferTimeoutMs = 60000;
/// A GET can stay "connected" while the server sends nothing at all. The
/// request-wide transfer timeout covers slow-but-moving transfers, but a
/// stalled connection otherwise hangs until the engine's 180s watchdog.
/// Reset this timer whenever bytes arrive so big PDFs over a slow link are
/// never killed just because one chunk took a while.
constexpr int kDownloadStallTimeoutMs = 45000;
/// A recursive listing issues one PROPFIND per directory. Walking the tree
/// one RTT at a time dominates the start of every sync on a remote server, so
/// several directories are listed at once. Kept small: more parallel requests
/// buy little and invite 429s from smaller hosts.
constexpr int kMaxParallelListings = 4;
const QString kUnmappedHref = QStringLiteral("\x01");

bool isRedirectStatus(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

int effectivePort(const QUrl& url)
{
    if (url.port() >= 0) {
        return url.port();
    }
    return url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0 ? 443 : 80;
}

QString httpErrorText(QNetworkReply* reply, int status)
{
    if (reply->error() == QNetworkReply::AuthenticationRequiredError || status == 401) {
        return WebDavClient::tr("Authentication failed. Check the username and password.");
    }
    if (status == 403) {
        return WebDavClient::tr("The server refused access (HTTP 403).");
    }
    if (status == 404) {
        return WebDavClient::tr("The remote path was not found (HTTP 404).");
    }
    if (status == 409) {
        return WebDavClient::tr("The remote parent folder does not exist (HTTP 409).");
    }
    if (status == 507) {
        return WebDavClient::tr("The WebDAV server is out of storage (HTTP 507).");
    }
    if (status > 0) {
        return WebDavClient::tr("WebDAV request failed (HTTP %1).").arg(status);
    }
    return reply->errorString();
}

QString unquoteEtag(QString etag)
{
    etag = etag.trimmed();
    if (etag.startsWith(QLatin1String("W/"))) {
        etag.remove(0, 2);
    }
    if (etag.size() >= 2 && etag.startsWith('"') && etag.endsWith('"')) {
        etag = etag.mid(1, etag.size() - 2);
    }
    return etag;
}

qint64 parseHttpDateMs(const QString& modified)
{
    if (modified.isEmpty()) {
        return 0;
    }
    QDateTime dt = QDateTime::fromString(modified, Qt::RFC2822Date);
    if (!dt.isValid()) {
        dt = QLocale::c().toDateTime(modified,
                                     QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
    }
    return dt.isValid() ? dt.toUTC().toMSecsSinceEpoch() : 0;
}

}  // namespace

WebDavClient::WebDavClient(QObject* parent)
    : QObject(parent)
    , m_nam(new QNetworkAccessManager(this))
{
    connect(m_nam, &QNetworkAccessManager::authenticationRequired, this,
            [this](QNetworkReply*, QAuthenticator* authenticator) {
                if (m_config.username.isEmpty()) {
                    emit authenticationFailed();
                    return;
                }
                authenticator->setUser(m_config.username);
                authenticator->setPassword(m_config.password);
            });

    connect(m_nam, &QNetworkAccessManager::sslErrors, this,
            [this](QNetworkReply* reply, const QList<QSslError>& errors) {
                if (m_config.allowInsecure) {
                    reply->ignoreSslErrors(errors);
                } else {
                    reply->abort();
                }
            });
}

void WebDavClient::setConfig(const Config& config)
{
    m_config = config;
    m_config.baseUrl = normaliseBaseUrl(config.baseUrl);
}

QUrl WebDavClient::normaliseBaseUrl(const QUrl& url, QString* errorOut)
{
    QUrl result = url;
    QString error;

    if (!result.isValid() || result.host().isEmpty()) {
        error = tr("Enter a valid WebDAV server URL, for example https://cloud.example.com/remote.php/dav/files/user/Notes/");
    } else if (result.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) != 0
               && result.scheme().compare(QLatin1String("http"), Qt::CaseInsensitive) != 0) {
        error = tr("The WebDAV server URL must start with https:// or http://.");
    } else {
        result.setQuery(QString());
        result.setFragment(QString());
        QString path = result.path();
        if (!path.endsWith('/')) {
            path += '/';
        }
        result.setPath(path);
    }

    if (errorOut) {
        *errorOut = error;
    }
    return error.isEmpty() ? result : QUrl();
}

QUrl WebDavClient::urlFor(const QString& relPath, bool asCollection) const
{
    QUrl url = m_config.baseUrl;
    QString basePath = url.path(QUrl::FullyDecoded);
    if (!basePath.endsWith('/')) {
        basePath += '/';
    }

    QString rel = relPath;
    while (rel.startsWith('/')) {
        rel.remove(0, 1);
    }

    QString full = basePath + rel;
    if (asCollection && !full.endsWith('/')) {
        full += '/';
    }
    url.setPath(full);
    return url;
}

QNetworkRequest WebDavClient::makeRequest(const QUrl& url) const
{
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("SpeedyNote/1.6 (WebDAV sync)"));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    request.setTransferTimeout(kTransferTimeoutMs);
#endif
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    // Some corporate/proxy networks negotiate HTTP/2 and then fail mid-stream.
    // No UI yet: set this only when that error actually recurs:
    //   QSettings SpeedyNote/App  webdav/forceHttp1 = true
    if (QSettings(QStringLiteral("SpeedyNote"), QStringLiteral("App"))
            .value(QStringLiteral("webdav/forceHttp1"), false).toBool()) {
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    }
#endif
    return request;
}

bool WebDavClient::redirectAllowed(const QUrl& from, const QUrl& to) const
{
    if (!to.isValid() || to.host().isEmpty()) {
        return false;
    }
    const bool fromHttps = from.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0;
    const bool toHttps = to.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0;
    const bool toHttp = to.scheme().compare(QLatin1String("http"), Qt::CaseInsensitive) == 0;
    if (!toHttps && !toHttp) {
        return false;
    }
    if (to.host().compare(from.host(), Qt::CaseInsensitive) != 0) {
        return false;
    }
    // Never hand credentials to another origin. Within the same host an
    // http -> https upgrade is fine; https -> http needs the insecure opt-in.
    if (fromHttps) {
        if (!toHttps) {
            return m_config.allowInsecure;
        }
        return effectivePort(from) == effectivePort(to);
    }
    if (toHttps) {
        return true;
    }
    return effectivePort(from) == effectivePort(to);
}

void WebDavClient::send(Method method, const QUrl& url, const QByteArray& body,
                        const QString& sourceFile, ProgressFn progress,
                        std::function<void(QNetworkReply*)> onReadyRead,
                        ResponseHandler handler, int redirectsLeft, int propfindDepth)
{
    if (m_aborted) {
        return;
    }

    const QNetworkRequest request = makeRequest(url);
    QNetworkReply* reply = nullptr;

    switch (method) {
    case Method::Get:
        reply = m_nam->get(request);
        break;
    case Method::Delete:
        reply = m_nam->deleteResource(request);
        break;
    case Method::PropFind: {
        QNetworkRequest propfindRequest = request;
        propfindRequest.setHeader(QNetworkRequest::ContentTypeHeader,
                                  QStringLiteral("application/xml; charset=utf-8"));
        propfindRequest.setRawHeader("Depth", QByteArray::number(propfindDepth));
        reply = m_nam->sendCustomRequest(propfindRequest, "PROPFIND", body);
        break;
    }
    case Method::MkCol:
        reply = m_nam->sendCustomRequest(request, "MKCOL");
        break;
    case Method::Put: {
        auto* file = new QFile(sourceFile);
        if (!file->open(QIODevice::ReadOnly)) {
            const QString error = tr("Cannot read local file: %1").arg(sourceFile);
            delete file;
            handler(nullptr, false, error, 0);
            return;
        }
        QNetworkRequest putRequest = request;
        putRequest.setHeader(QNetworkRequest::ContentTypeHeader,
                             QStringLiteral("application/octet-stream"));
        reply = m_nam->put(putRequest, file);
        file->setParent(reply);
        break;
    }
    }

    if (!reply) {
        handler(nullptr, false, tr("Could not create the WebDAV request."), 0);
        return;
    }

    // Stall guard for GETs. A reply whose peer stops sending bytes stays in
    // "connected" state forever; transferTimeout() only fires when the whole
    // request exceeds its budget. Abort on 45s of silence, but keep resetting
    // the timer while data is flowing so large downloads over slow links work.
    std::shared_ptr<QString> stallError;
    if (method == Method::Get) {
        stallError = std::make_shared<QString>();
        auto* stallTimer = new QTimer(reply);
        stallTimer->setSingleShot(true);
        stallTimer->setInterval(kDownloadStallTimeoutMs);
        connect(stallTimer, &QTimer::timeout, this,
                [reply, stallError]() {
                    *stallError = tr("Download stalled (no data for 45 seconds); "
                                     "it will be retried on the next sync.");
                    reply->abort();
                });
        connect(reply, &QNetworkReply::readyRead, this,
                [stallTimer]() { stallTimer->start(); });
        connect(reply, &QNetworkReply::downloadProgress, this,
                [stallTimer](qint64, qint64) { stallTimer->start(); });
        stallTimer->start();
    }

    if (progress) {
        if (method == Method::Put) {
            connect(reply, &QNetworkReply::uploadProgress, this, progress);
        } else if (method == Method::Get) {
            connect(reply, &QNetworkReply::downloadProgress, this, progress);
        }
    }
    if (onReadyRead) {
        connect(reply, &QNetworkReply::readyRead, this, [reply, onReadyRead]() {
            onReadyRead(reply);
        });
    }

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, method, body, sourceFile, progress, onReadyRead, handler,
             redirectsLeft, propfindDepth, stallError]() {
                if (m_aborted) {
                    reply->deleteLater();
                    return;
                }

                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

                if (isRedirectStatus(status) && redirectsLeft > 0) {
                    const QByteArray location = reply->rawHeader("Location");
                    if (!location.isEmpty()) {
                        const QUrl next = reply->url().resolved(QUrl(QString::fromUtf8(location)));
                        if (!redirectAllowed(reply->url(), next)) {
                            const QString error =
                                tr("Refusing to follow a redirect to %1. Sync only follows "
                                   "redirects within the configured server.")
                                    .arg(next.toString());
                            handler(reply, false, error, status);
                            reply->deleteLater();
                            return;
                        }
                        reply->deleteLater();
                        send(method, next, body, sourceFile, progress, onReadyRead, handler,
                             redirectsLeft - 1, propfindDepth);
                        return;
                    }
                }

                const bool httpOk = status >= 200 && status < 300;
                const bool ok = httpOk && reply->error() == QNetworkReply::NoError;
                QString error;
                if (!ok) {
                    error = httpErrorText(reply, status);
                    if (stallError && !stallError->isEmpty()) {
                        error = *stallError;
                    }
                }
                handler(reply, ok, error, status);
                reply->deleteLater();
            });
}

QString WebDavClient::mapHrefToRelPath(const QString& href, bool* mapped) const
{
    *mapped = false;
    if (href.isEmpty()) {
        return QString();
    }

    QUrl hrefUrl(href);
    QString path = hrefUrl.path(QUrl::FullyDecoded);
    if (path.isEmpty()) {
        path = href;
    }
    if (!path.startsWith('/')) {
        // Relative href (some servers) - already relative to the base.
        *mapped = true;
        return path;
    }

    QString basePath = m_config.baseUrl.path(QUrl::FullyDecoded);
    if (!basePath.endsWith('/')) {
        basePath += '/';
    }

    if (path == basePath) {
        *mapped = true;
        return QString();
    }
    if (path.startsWith(basePath)) {
        *mapped = true;
        return path.mid(basePath.size());
    }

    // A proxy may have rewritten the base path; match on the configured
    // base's final segment rather than dropping the listing entirely.
    QString baseTrim = basePath;
    while (baseTrim.endsWith('/')) {
        baseTrim.chop(1);
    }
    const int lastSlash = baseTrim.lastIndexOf('/');
    const QString leaf = lastSlash >= 0 ? baseTrim.mid(lastSlash + 1) : baseTrim;
    if (!leaf.isEmpty()) {
        const int idx = path.lastIndexOf('/' + leaf + '/');
        if (idx >= 0) {
            *mapped = true;
            return path.mid(idx + leaf.size() + 2);
        }
    }
    return QString();
}

QVector<WebDavEntry> WebDavClient::parseMultiStatus(
    const QByteArray& data, const std::function<QString(const QString&)>& mapHref,
    QString* errorOut)
{
    QVector<WebDavEntry> entries;
    QXmlStreamReader xml(data);

    while (!xml.atEnd()) {
        const QXmlStreamReader::TokenType token = xml.readNext();
        if (token != QXmlStreamReader::StartElement) {
            continue;
        }
        if (xml.name() != QLatin1String("response")) {
            // Descend into <multistatus>; never skip it, the responses live there.
            continue;
        }

        QString href;
        bool isCollection = false;
        qint64 size = 0;
        QString modified;
        QString etag;

        while (xml.readNextStartElement()) {
            if (xml.name() == QLatin1String("href")) {
                href = xml.readElementText();
            } else if (xml.name() == QLatin1String("propstat")) {
                while (xml.readNextStartElement()) {
                    if (xml.name() != QLatin1String("prop")) {
                        xml.skipCurrentElement();
                        continue;
                    }
                    while (xml.readNextStartElement()) {
                        if (xml.name() == QLatin1String("resourcetype")) {
                            while (xml.readNextStartElement()) {
                                if (xml.name() == QLatin1String("collection")) {
                                    isCollection = true;
                                }
                                xml.skipCurrentElement();
                            }
                        } else if (xml.name() == QLatin1String("getcontentlength")) {
                            size = xml.readElementText().toLongLong();
                        } else if (xml.name() == QLatin1String("getlastmodified")) {
                            modified = xml.readElementText();
                        } else if (xml.name() == QLatin1String("getetag")) {
                            etag = xml.readElementText();
                        } else {
                            xml.skipCurrentElement();
                        }
                    }
                }
            } else {
                xml.skipCurrentElement();
            }
        }

        const QString relPath = mapHref(href);
        if (relPath == kUnmappedHref || relPath.isEmpty()) {
            continue;
        }

        WebDavEntry entry;
        entry.relPath = relPath;
        entry.isDir = isCollection;
        entry.size = size;
        entry.etag = unquoteEtag(etag);
        if (!modified.isEmpty()) {
            QDateTime dt = QDateTime::fromString(modified, Qt::RFC2822Date);
            if (!dt.isValid()) {
                dt = QLocale::c().toDateTime(modified,
                                             QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
            }
            if (dt.isValid()) {
                entry.mtimeMs = dt.toUTC().toMSecsSinceEpoch();
            }
        }
        if (entry.isDir) {
            while (entry.relPath.endsWith('/')) {
                entry.relPath.chop(1);
            }
        }
        entries.append(entry);
    }

    if (xml.hasError() && errorOut) {
        *errorOut = tr("Cannot parse the WebDAV response: %1").arg(xml.errorString());
    }
    return entries;
}

void WebDavClient::propfind(const QString& relDir, int depth, ListDone done)
{
    const QUrl url = urlFor(relDir, true);
    QString rootDir = relDir;
    while (rootDir.endsWith('/')) {
        rootDir.chop(1);
    }
    send(Method::PropFind, url, QByteArray(kPropFindBody), QString(), nullptr, nullptr,
         [this, done, rootDir](QNetworkReply* reply, bool ok, const QString& error, int status) {
             if (!ok) {
                 done(false, {}, error, status);
                 return;
             }
             QString parseError;
             const QByteArray data = reply->readAll();
             auto mapHref = [this](const QString& href) -> QString {
                 bool mapped = false;
                 const QString mappedPath = mapHrefToRelPath(href, &mapped);
                 return mapped ? mappedPath : kUnmappedHref;
             };
             QVector<WebDavEntry> entries = parseMultiStatus(data, mapHref, &parseError);
             // PROPFIND Depth:1 reports the requested collection itself too.
             entries.erase(std::remove_if(entries.begin(), entries.end(),
                                          [&rootDir](const WebDavEntry& e) {
                                              return e.relPath == rootDir;
                                          }),
                           entries.end());
             if (!parseError.isEmpty()) {
                 done(false, {}, parseError, status);
                 return;
             }
             done(true, entries, QString(), status);
         },
         5, depth);
}

void WebDavClient::stat(const QString& relPath, Done done)
{
    propfind(relPath, 0,
             [done](bool ok, const QVector<WebDavEntry>&, const QString& error, int status) {
                 done(ok, error, status);
             });
}

void WebDavClient::list(const QString& relDir, bool recursive, ListDone done)
{
    struct Job {
        QStringList queue;
        QSet<QString> visited;
        QVector<WebDavEntry> entries;
        int inFlight = 0;
        bool failed = false;
        bool finished = false;
        std::function<void()> pump;
    };
    auto job = std::make_shared<Job>();
    job->queue.append(relDir);

    job->pump = [this, job, recursive, done]() {
        if (job->finished) {
            return;
        }
        if (m_aborted) {
            // abort() silences pending callbacks; the engine has already
            // finished or cancelled the run by this point.
            job->finished = true;
            return;
        }

        while (!job->failed && job->inFlight < kMaxParallelListings
               && !job->queue.isEmpty()) {
            const QString dir = job->queue.takeFirst();
            if (job->visited.contains(dir)) {
                continue;
            }
            job->visited.insert(dir);
            ++job->inFlight;

            propfind(dir, 1, [job, recursive, done](
                              bool ok, const QVector<WebDavEntry>& entries,
                              const QString& error, int status) {
                --job->inFlight;
                if (!ok) {
                    if (!job->failed) {
                        job->failed = true;
                        job->finished = true;
                        done(false, {}, error, status);
                    }
                    return;
                }
                for (const WebDavEntry& entry : entries) {
                    job->entries.append(entry);
                    if (recursive && entry.isDir) {
                        job->queue.append(entry.relPath);
                    }
                }
                if (job->queue.isEmpty() && job->inFlight == 0) {
                    job->finished = true;
                    done(true, job->entries, QString(), 207);
                    return;
                }
                job->pump();
            });
        }

        if (!job->failed && job->queue.isEmpty() && job->inFlight == 0) {
            job->finished = true;
            done(true, job->entries, QString(), 207);
        }
    };

    job->pump();
}

void WebDavClient::downloadFile(const QString& relPath, const QString& localPath,
                                ProgressFn progress, Done done)
{
    QFileInfo info(localPath);
    if (!info.absoluteDir().exists() && !QDir().mkpath(info.absolutePath())) {
        done(false, tr("Cannot create local folder: %1").arg(info.absolutePath()), 0);
        return;
    }

    auto file = std::make_shared<QSaveFile>(localPath);
    if (!file->open(QIODevice::WriteOnly)) {
        done(false, tr("Cannot write local file: %1").arg(localPath), 0);
        return;
    }

    send(Method::Get, urlFor(relPath, false), QByteArray(), QString(), progress,
         [file](QNetworkReply* reply) {
             const QByteArray chunk = reply->readAll();
             if (!chunk.isEmpty()) {
                 file->write(chunk);
             }
         },
         [file, localPath, done](QNetworkReply* reply, bool ok, const QString& error, int status) {
             if (!ok) {
                 file->cancelWriting();
                 done(false, error, status);
                 return;
             }
             const QByteArray tail = reply->readAll();
             if (!tail.isEmpty()) {
                 file->write(tail);
             }
             if (!file->commit()) {
                 done(false, tr("Cannot write local file: %1").arg(localPath), 0);
                 return;
             }
             done(true, QString(), status);
         });
}

void WebDavClient::uploadFile(const QString& relPath, const QString& localPath,
                              ProgressFn progress, Done done)
{
    QFileInfo info(localPath);
    if (!info.exists() || !info.isFile()) {
        done(false, tr("Local file is missing: %1").arg(localPath), 0);
        return;
    }

    send(Method::Put, urlFor(relPath, false), QByteArray(), localPath, progress, nullptr,
         [done](QNetworkReply*, bool ok, const QString& error, int status) {
             done(ok, error, status);
         });
}

void WebDavClient::uploadFile(const QString& relPath, const QString& localPath,
                              ProgressFn progress,
                              std::function<void(const UploadResult&)> done)
{
    QFileInfo info(localPath);
    if (!info.exists() || !info.isFile()) {
        UploadResult result;
        result.error = tr("Local file is missing: %1").arg(localPath);
        done(result);
        return;
    }

    send(Method::Put, urlFor(relPath, false), QByteArray(), localPath, progress, nullptr,
         [done](QNetworkReply* reply, bool ok, const QString& error, int status) {
             UploadResult result;
             result.ok = ok;
             result.error = error;
             result.status = status;
             if (reply) {
                 result.etag = unquoteEtag(QString::fromLatin1(reply->rawHeader("ETag")));
                 result.mtimeMs = parseHttpDateMs(
                     QString::fromLatin1(reply->rawHeader("Last-Modified")));
             }
             done(result);
         });
}

void WebDavClient::makeCollection(const QString& relDir, Done done)
{
    const QUrl url = urlFor(relDir, true);
    send(Method::MkCol, url, QByteArray(), QString(), nullptr, nullptr,
         [done](QNetworkReply* reply, bool ok, const QString& error, int status) {
             Q_UNUSED(reply);
             // 405 means the collection already exists on most servers.
             if (status == 405) {
                 done(true, QString(), status);
                 return;
             }
             done(ok, error, status);
         });
}

void WebDavClient::moveFile(const QString& fromRelPath, const QString& toRelPath, Done done)
{
    if (m_aborted) {
        return;
    }
    const QUrl from = urlFor(fromRelPath, false);
    const QUrl to = urlFor(toRelPath, false);
    QNetworkRequest request = makeRequest(from);
    request.setRawHeader("Destination", to.toString(QUrl::FullyEncoded).toUtf8());
    request.setRawHeader("Overwrite", "F");
    QNetworkReply* reply = m_nam->sendCustomRequest(request, "MOVE");
    if (!reply) {
        done(false, tr("Could not create the WebDAV request."), 0);
        return;
    }
    connect(reply, &QNetworkReply::finished, this, [this, reply, done]() {
        if (m_aborted) {
            reply->deleteLater();
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = status >= 200 && status < 300 && reply->error() == QNetworkReply::NoError;
        done(ok, ok ? QString() : httpErrorText(reply, status), status);
        reply->deleteLater();
    });
}

void WebDavClient::moveCollection(const QString& fromRelDir, const QString& toRelDir, Done done)
{
    if (m_aborted) {
        return;
    }
    // Renaming a collection keeps its contents, so a sync-propagation delete
    // stays recoverable on the server.
    const QUrl from = urlFor(fromRelDir, true);
    const QUrl to = urlFor(toRelDir, true);
    QNetworkRequest request = makeRequest(from);
    request.setRawHeader("Destination", to.toString(QUrl::FullyEncoded).toUtf8());
    request.setRawHeader("Overwrite", "F");
    QNetworkReply* reply = m_nam->sendCustomRequest(request, "MOVE");
    if (!reply) {
        done(false, tr("Could not create the WebDAV request."), 0);
        return;
    }
    connect(reply, &QNetworkReply::finished, this, [this, reply, done]() {
        if (m_aborted) {
            reply->deleteLater();
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = status >= 200 && status < 300 && reply->error() == QNetworkReply::NoError;
        done(ok, ok ? QString() : httpErrorText(reply, status), status);
        reply->deleteLater();
    });
}

void WebDavClient::remove(const QString& relPath, Done done)
{
    const QUrl url = urlFor(relPath, false);
    send(Method::Delete, url, QByteArray(), QString(), nullptr, nullptr,
         [done](QNetworkReply* reply, bool ok, const QString& error, int status) {
             Q_UNUSED(reply);
             if (status == 404) {
                 done(true, QString(), status);
                 return;
             }
             done(ok, error, status);
         });
}

void WebDavClient::abort()
{
    m_aborted = true;
    const QList<QNetworkReply*> replies = m_nam->findChildren<QNetworkReply*>();
    for (QNetworkReply* reply : replies) {
        reply->abort();
    }
}

}  // namespace Sync

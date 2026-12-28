#pragma once

// ============================================================================
// WebDavTestServer - Minimal in-process WebDAV server for integration tests
// ============================================================================
// Speaks just enough WebDAV for the sync engine: PROPFIND (Depth 0/1), MKCOL,
// PUT, GET and DELETE with HTTP Basic authentication. One request per
// connection, `Connection: close`, no chunked transfer encoding.
//
// It also provides fault injection (failed PUT/DELETE, redirects) and can list
// hostile hrefs so tests can prove that path traversal attempts are rejected.
// ============================================================================

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QXmlStreamWriter>

namespace SyncTest {

class WebDavTestServer : public QObject {
public:
    explicit WebDavTestServer(QObject* parent = nullptr)
        : QObject(parent)
    {
        Node root;
        root.isDir = true;
        m_nodes.insert(QString(), root);

        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket* socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this,
                        [this, socket]() { onReadyRead(socket); });
                connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
                    m_connections.remove(socket);
                    socket->deleteLater();
                });
            }
        });
    }

    bool listen()
    {
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    QUrl baseUrl() const
    {
        QUrl url;
        url.setScheme(QStringLiteral("http"));
        url.setHost(QStringLiteral("127.0.0.1"));
        url.setPort(m_server.serverPort());
        url.setPath(QStringLiteral("/dav/"));
        return url;
    }

    void requireAuth(const QString& user, const QString& password)
    {
        m_user = user;
        m_password = password;
        m_requireAuth = true;
    }

    // === Fixtures ===

    void putFixture(const QString& relPath, const QByteArray& data)
    {
        const QString path = normalize(relPath);
        ensureParents(path);
        Node node;
        node.data = data;
        node.mtimeMs = QDateTime::currentMSecsSinceEpoch();
        node.etag = ++m_etagCounter;
        m_nodes.insert(path, node);
    }

    void removeFixture(const QString& relPath)
    {
        const QString path = normalize(relPath);
        const QString prefix = path + QLatin1Char('/');
        const QStringList keys = m_nodes.keys();
        for (const QString& key : keys) {
            if (key == path || key.startsWith(prefix)) {
                m_nodes.remove(key);
            }
        }
    }

    void makeDir(const QString& relPath)
    {
        const QString path = normalize(relPath);
        ensureParents(path);
        Node node;
        node.isDir = true;
        m_nodes.insert(path, node);
    }

    bool has(const QString& relPath) const
    {
        const auto it = m_nodes.constFind(normalize(relPath));
        return it != m_nodes.constEnd() && !it.value().isDir;
    }

    bool hasDir(const QString& relPath) const
    {
        const auto it = m_nodes.constFind(normalize(relPath));
        return it != m_nodes.constEnd() && it.value().isDir;
    }

    QByteArray data(const QString& relPath) const
    {
        const auto it = m_nodes.constFind(normalize(relPath));
        return it == m_nodes.constEnd() ? QByteArray() : it.value().data;
    }

    /// File paths (not directories) below relDir, relative to the root.
    QStringList filesUnder(const QString& relDir) const
    {
        const QString prefix = normalize(relDir).isEmpty() ? QString()
                                                          : normalize(relDir) + QLatin1Char('/');
        QStringList result;
        for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
            if (it.key().isEmpty() || it.value().isDir || !it.key().startsWith(prefix)) {
                continue;
            }
            result.append(it.key());
        }
        result.sort();
        return result;
    }

    // === Fault injection ===

    void failNextPut(const QString& relPath) { m_failPut.insert(normalize(relPath)); }
    /// Answer the next PUT for @p relPath with a specific HTTP status (e.g.
    /// 429 or 503), so throttling behaviour can be tested.
    void failNextPutWithStatus(const QString& relPath, int status)
    {
        m_failPutStatus.insert(normalize(relPath), status);
    }
    void failNextDelete(const QString& relPath) { m_failDelete.insert(normalize(relPath)); }

    /// Answer the next request with 302 to @p url.
    void redirectNextRequestTo(const QUrl& url) { m_redirect = url; }

    /// Report an extra entry in the parent listing whose href is not a clean
    /// relative path. Used to verify that hostile listings are ignored.
    void addHostileListing(const QString& rawRelPath) { m_hostileHrefs.append(rawRelPath); }

    int requestCount() const { return m_requestCount; }
    /// Highest number of requests the server was working on at the same time.
    int peakConcurrentRequests() const { return m_peakConcurrent; }
    /// Artificial think time, so overlapping requests are observable.
    void setResponseDelayMs(int delayMs) { m_delayMs = delayMs; }
    /// MKCOL requests that actually tried to create a collection.
    int mkcolCount() const { return m_mkcolCount; }
    /// PROPFIND requests served.
    int propfindCount() const { return m_propfindCount; }
    /// Zero the counters so a benchmark can measure one phase at a time.
    void resetCounters()
    {
        m_requestCount = 0;
        m_mkcolCount = 0;
        m_propfindCount = 0;
        m_peakConcurrent = 0;
    }

private:
    struct Node {
        bool isDir = false;
        QByteArray data;
        qint64 mtimeMs = 0;
        int etag = 0;
    };

    struct Connection {
        QByteArray buffer;
        bool headersDone = false;
        bool sentContinue = false;
        QString method;
        QString path;
        QHash<QByteArray, QByteArray> headers;
        int contentLength = 0;
        int bodyOffset = 0;
    };

    static QString normalize(const QString& path)
    {
        QString result = path;
        while (result.startsWith(QLatin1Char('/'))) {
            result.remove(0, 1);
        }
        while (result.endsWith(QLatin1Char('/'))) {
            result.chop(1);
        }
        return result;
    }

    static QString parentOf(const QString& path)
    {
        const int slash = path.lastIndexOf(QLatin1Char('/'));
        return slash < 0 ? QString() : path.left(slash);
    }

    void ensureParents(const QString& path)
    {
        QStringList parts = path.split(QLatin1Char('/'));
        if (!parts.isEmpty()) {
            parts.removeLast();
        }
        QString current;
        for (const QString& part : parts) {
            current = current.isEmpty() ? part : current + QLatin1Char('/') + part;
            if (!m_nodes.contains(current)) {
                Node dir;
                dir.isDir = true;
                m_nodes.insert(current, dir);
            }
        }
    }

    void onReadyRead(QTcpSocket* socket)
    {
        Connection& conn = m_connections[socket];
        conn.buffer += socket->readAll();

        if (!conn.headersDone) {
            const int headerEnd = conn.buffer.indexOf("\r\n\r\n");
            if (headerEnd < 0) {
                return;
            }
            conn.bodyOffset = headerEnd + 4;
            const QByteArray headerBlock = conn.buffer.left(headerEnd);
            QList<QByteArray> lines = headerBlock.split('\n');
            if (lines.isEmpty()) {
                conn.headersDone = true;
                return;
            }
            const QList<QByteArray> requestLine = lines.takeFirst().trimmed().split(' ');
            if (requestLine.size() >= 2) {
                conn.method = QString::fromLatin1(requestLine.at(0));
                QString target = QString::fromLatin1(requestLine.at(1));
                if (target.startsWith(QLatin1String("http"), Qt::CaseInsensitive)) {
                    target = QUrl(target).path();
                }
                conn.path = target;
            }
            for (const QByteArray& line : lines) {
                const int colon = line.indexOf(':');
                if (colon <= 0) {
                    continue;
                }
                const QByteArray key = line.left(colon).trimmed().toLower();
                const QByteArray value = line.mid(colon + 1).trimmed();
                conn.headers.insert(key, value);
            }
            conn.contentLength = conn.headers.value("content-length", "0").toInt();
            conn.headersDone = true;

            if (conn.headers.value("expect").toLower().contains("100-continue")
                && !conn.sentContinue) {
                socket->write("HTTP/1.1 100 Continue\r\n\r\n");
                conn.sentContinue = true;
            }
        }

        if (conn.buffer.size() - conn.bodyOffset < conn.contentLength) {
            return;
        }

        const QString method = conn.method;
        const QString path = conn.path;
        const QHash<QByteArray, QByteArray> headers = conn.headers;
        const QByteArray body = conn.buffer.mid(conn.bodyOffset, conn.contentLength);
        m_connections.remove(socket);

        handleRequest(socket, method, path, headers, body);
    }

    static QByteArray statusText(int status)
    {
        switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 207: return "Multi-Status";
        case 302: return "Found";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "Status";
        }
    }

    static void respond(QTcpSocket* socket, int status, const QByteArray& body = QByteArray(),
                        const QByteArray& contentType = QByteArray(),
                        const QList<QPair<QByteArray, QByteArray>>& extra = {})
    {
        QByteArray head = "HTTP/1.1 " + QByteArray::number(status) + ' ' + statusText(status)
            + "\r\n";
        head += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        if (!contentType.isEmpty()) {
            head += "Content-Type: " + contentType + "\r\n";
        }
        for (const auto& header : extra) {
            head += header.first + ": " + header.second + "\r\n";
        }
        head += "Connection: close\r\n\r\n";
        socket->write(head);
        if (!body.isEmpty()) {
            socket->write(body);
        }
        socket->disconnectFromHost();
    }

    static QString decodeRelativePath(const QString& target, bool* ok)
    {
        *ok = false;
        const QString prefix = QStringLiteral("/dav");
        if (!target.startsWith(prefix)) {
            return QString();
        }
        QString rest = target.mid(prefix.size());
        rest = QUrl::fromPercentEncoding(rest.toUtf8());
        QStringList parts;
        const QStringList rawParts = rest.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (const QString& part : rawParts) {
            if (part == QLatin1String(".") || part == QLatin1String("..")) {
                return QString();
            }
            parts.append(part);
        }
        *ok = true;
        return parts.join(QLatin1Char('/'));
    }

    static QString hrefFor(const QString& relPath, bool isDir)
    {
        QString href = QStringLiteral("/dav/");
        if (!relPath.isEmpty()) {
            QStringList encoded;
            const QStringList parts = relPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
            for (const QString& part : parts) {
                encoded.append(QString::fromLatin1(QUrl::toPercentEncoding(part)));
            }
            href += encoded.join(QLatin1Char('/'));
            if (isDir) {
                href += QLatin1Char('/');
            }
        }
        return href;
    }

    void writeResponseXml(QXmlStreamWriter& xml, const QString& relPath, const Node& node)
    {
        xml.writeStartElement(QStringLiteral("d:response"));
        xml.writeTextElement(QStringLiteral("d:href"), hrefFor(relPath, node.isDir));
        xml.writeStartElement(QStringLiteral("d:propstat"));
        xml.writeStartElement(QStringLiteral("d:prop"));
        xml.writeStartElement(QStringLiteral("d:resourcetype"));
        if (node.isDir) {
            xml.writeEmptyElement(QStringLiteral("d:collection"));
        }
        xml.writeEndElement();  // resourcetype
        if (!node.isDir) {
            xml.writeTextElement(QStringLiteral("d:getcontentlength"),
                                 QString::number(node.data.size()));
            xml.writeTextElement(QStringLiteral("d:getetag"),
                                 QStringLiteral("\"%1\"").arg(node.etag));
        }
        if (node.mtimeMs > 0) {
            const QString stamp = QDateTime::fromMSecsSinceEpoch(node.mtimeMs)
                                      .toUTC()
                                      .toString(QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
            xml.writeTextElement(QStringLiteral("d:getlastmodified"), stamp);
        }
        xml.writeEndElement();  // prop
        xml.writeTextElement(QStringLiteral("d:status"), QStringLiteral("HTTP/1.1 200 OK"));
        xml.writeEndElement();  // propstat
        xml.writeEndElement();  // response
    }

    QByteArray multiStatus(const QString& relPath, const Node& node, int depth)
    {
        QByteArray xmlData;
        QXmlStreamWriter xml(&xmlData);
        xml.writeStartDocument();
        xml.writeStartElement(QStringLiteral("d:multistatus"));
        xml.writeAttribute(QStringLiteral("xmlns:d"), QStringLiteral("DAV:"));

        writeResponseXml(xml, relPath, node);

        if (depth > 0 && node.isDir) {
            const QString prefix = relPath.isEmpty() ? QString()
                                                     : relPath + QLatin1Char('/');
            QStringList childKeys;
            for (auto it = m_nodes.constBegin(); it != m_nodes.constEnd(); ++it) {
                if (it.key() == relPath || !it.key().startsWith(prefix)) {
                    continue;
                }
                QString child = it.key().mid(prefix.size());
                if (child.isEmpty()) {
                    continue;
                }
                // Direct children only, unless the entry is one of the hostile
                // hrefs added on purpose.
                if (child.contains(QLatin1Char('/'))
                    && !m_hostileHrefs.contains(it.key())) {
                    continue;
                }
                childKeys.append(it.key());
            }
            childKeys.sort();
            for (const QString& key : childKeys) {
                writeResponseXml(xml, key, m_nodes.value(key));
            }

            for (const QString& hostile : m_hostileHrefs) {
                if (!hostile.startsWith(prefix) || hostile == relPath) {
                    continue;
                }
                Node fake;
                fake.data = QByteArray("malicious");
                fake.mtimeMs = QDateTime::currentMSecsSinceEpoch();
                fake.etag = ++m_etagCounter;
                writeResponseXml(xml, hostile, fake);
            }
        }

        xml.writeEndElement();  // multistatus
        xml.writeEndDocument();
        return xmlData;
    }

    void handleRequest(QTcpSocket* socket, const QString& method, const QString& target,
                       const QHash<QByteArray, QByteArray>& headers, const QByteArray& body,
                       bool delayed = false)
    {
        ++m_inFlight;
        m_peakConcurrent = qMax(m_peakConcurrent, m_inFlight);

        if (m_delayMs > 0 && !delayed) {
            QTimer::singleShot(m_delayMs, this,
                               [this, socket, method, target, headers, body]() {
                                   handleRequest(socket, method, target, headers, body, true);
                               });
            return;
        }
        --m_inFlight;

        ++m_requestCount;

        if (m_redirect.isValid()) {
            const QUrl next = m_redirect;
            m_redirect = QUrl();
            respond(socket, 302, QByteArray(), QByteArray(),
                    {{"Location", next.toString().toUtf8()}});
            return;
        }

        if (m_requireAuth) {
            const QByteArray expected =
                "Basic " + (m_user + QLatin1Char(':') + m_password).toUtf8().toBase64();
            if (headers.value("authorization") != expected) {
                respond(socket, 401, QByteArray(), QByteArray(),
                        {{"WWW-Authenticate", "Basic realm=\"SpeedyNote Test\""}});
                return;
            }
        }

        bool pathOk = false;
        const QString relPath = decodeRelativePath(target, &pathOk);
        if (!pathOk) {
            respond(socket, 400);
            return;
        }

        if (method == QLatin1String("PROPFIND")) {
            ++m_propfindCount;
            const int depth = headers.value("depth", "1").toInt();
            auto it = m_nodes.constFind(relPath);
            if (it == m_nodes.constEnd()) {
                respond(socket, 404);
                return;
            }
            respond(socket, 207, multiStatus(relPath, it.value(), depth),
                    "application/xml; charset=utf-8");
            return;
        }

        if (method == QLatin1String("MKCOL")) {
            ++m_mkcolCount;
            if (m_nodes.contains(relPath)) {
                respond(socket, 405);
                return;
            }
            const QString parent = parentOf(relPath);
            if (!m_nodes.contains(parent) || !m_nodes.value(parent).isDir) {
                respond(socket, 409);
                return;
            }
            Node dir;
            dir.isDir = true;
            dir.mtimeMs = QDateTime::currentMSecsSinceEpoch();
            m_nodes.insert(relPath, dir);
            respond(socket, 201);
            return;
        }

        if (method == QLatin1String("PUT")) {
            const QString parent = parentOf(relPath);
            if (!m_nodes.contains(parent) || !m_nodes.value(parent).isDir) {
                respond(socket, 409);
                return;
            }
            if (m_failPut.remove(relPath)) {
                respond(socket, 500);
                return;
            }
            if (m_failPutStatus.contains(relPath)) {
                respond(socket, m_failPutStatus.take(relPath));
                return;
            }
            const bool existed = m_nodes.contains(relPath) && !m_nodes.value(relPath).isDir;
            Node node;
            node.data = body;
            node.mtimeMs = QDateTime::currentMSecsSinceEpoch();
            node.etag = ++m_etagCounter;
            m_nodes.insert(relPath, node);
            const QString stamp = QDateTime::fromMSecsSinceEpoch(node.mtimeMs)
                                      .toUTC()
                                      .toString(QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
            // Real WebDAV servers return the new identity on PUT so clients do
            // not need a follow-up PROPFIND.
            respond(socket, existed ? 204 : 201, QByteArray(), QByteArray(),
                    {{"ETag", QByteArray("\"") + QByteArray::number(node.etag) + QByteArray("\"")},
                     {"Last-Modified", stamp.toUtf8()}});
            return;
        }

        if (method == QLatin1String("GET")) {
            auto it = m_nodes.constFind(relPath);
            if (it == m_nodes.constEnd() || it.value().isDir) {
                respond(socket, 404);
                return;
            }
            const QString stamp = QDateTime::fromMSecsSinceEpoch(it.value().mtimeMs)
                                      .toUTC()
                                      .toString(QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
            respond(socket, 200, it.value().data, "application/octet-stream",
                    {{"ETag", QByteArray("\"") + QByteArray::number(it.value().etag)
                                  + QByteArray("\"")},
                     {"Last-Modified", stamp.toUtf8()}});
            return;
        }

        if (method == QLatin1String("MOVE")) {
            // Used by the engine to park a deleted notebook in trash/.
            const QByteArray destination = headers.value("destination");
            if (destination.isEmpty()) {
                respond(socket, 400);
                return;
            }
            QUrl destinationUrl(QString::fromLatin1(destination));
            bool decoded = false;
            const QString destinationPath =
                decodeRelativePath(destinationUrl.path(), &decoded);
            if (!decoded) {
                respond(socket, 400);
                return;
            }
            if (m_failDelete.remove(relPath)) {
                respond(socket, 500);
                return;
            }
            if (!m_nodes.contains(relPath)) {
                respond(socket, 404);
                return;
            }
            if (m_nodes.contains(destinationPath)
                && headers.value("overwrite").toUpper() == "F") {
                respond(socket, 412);
                return;
            }
            const QString prefix = relPath + QLatin1Char('/');
            const QString destinationPrefix = destinationPath + QLatin1Char('/');
            const QStringList keys = m_nodes.keys();
            QHash<QString, Node> moved;
            for (const QString& key : keys) {
                if (key == relPath || key.startsWith(prefix)) {
                    moved.insert(destinationPath + key.mid(relPath.size()),
                                 m_nodes.take(key));
                }
            }
            for (auto it = moved.constBegin(); it != moved.constEnd(); ++it) {
                m_nodes.insert(it.key(), it.value());
            }
            respond(socket, 201);
            return;
        }

        if (method == QLatin1String("DELETE")) {
            if (m_failDelete.remove(relPath)) {
                respond(socket, 500);
                return;
            }
            if (!m_nodes.contains(relPath)) {
                respond(socket, 404);
                return;
            }
            const QString prefix = relPath + QLatin1Char('/');
            const QStringList keys = m_nodes.keys();
            for (const QString& key : keys) {
                if (key == relPath || key.startsWith(prefix)) {
                    m_nodes.remove(key);
                }
            }
            respond(socket, 204);
            return;
        }

        respond(socket, 405);
    }

    QTcpServer m_server;
    QHash<QString, Node> m_nodes;
    QHash<QTcpSocket*, Connection> m_connections;
    QStringList m_hostileHrefs;
    QSet<QString> m_failPut;
    QHash<QString, int> m_failPutStatus;
    QSet<QString> m_failDelete;
    QUrl m_redirect;
    QString m_user;
    QString m_password;
    bool m_requireAuth = false;
    int m_etagCounter = 0;
    int m_requestCount = 0;
    int m_mkcolCount = 0;
    int m_propfindCount = 0;
    int m_delayMs = 0;
    int m_inFlight = 0;
    int m_peakConcurrent = 0;
};

}  // namespace SyncTest

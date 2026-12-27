#include "CloudPdfFetcher.h"

#include "WebDavSyncManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTimer>

namespace Sync {

CloudPdfFetcher::CloudPdfFetcher(QObject* parent)
    : QObject(parent)
{
}

CloudPdfFetcher::~CloudPdfFetcher()
{
    cancel();
}

void CloudPdfFetcher::cancel()
{
    m_running = false;
    if (m_client) {
        m_client->abort();
    }
}

bool CloudPdfFetcher::start(const QString& bundlePath)
{
    WebDavSyncManager* manager = WebDavSyncManager::instance();
    if (!manager || !manager->isConfigured()) {
        m_error = tr("Cloud sync is not configured. Set up WebDAV sync first.");
        return false;
    }
    return startWithConfig(bundlePath, manager->clientConfig());
}

bool CloudPdfFetcher::startWithConfig(const QString& bundlePath,
                                      const WebDavClient::Config& config)
{
    if (m_running) {
        m_error = tr("A download is already running.");
        return false;
    }
    m_error.clear();
    m_messages.clear();
    m_paths.clear();
    m_pending.clear();

    if (bundlePath.isEmpty() || !QDir(bundlePath).exists()) {
        m_error = tr("The notebook folder is unavailable.");
        return false;
    }
    if (config.baseUrl.isEmpty()) {
        m_error = tr("Cloud sync has no server address.");
        return false;
    }

    m_manifest = NotebookSyncManifest::load(bundlePath);
    if (m_manifest.pdfs.isEmpty()) {
        m_error = tr("This notebook has no cloud PDF index yet. Run a sync first.");
        return false;
    }

    const QDir pdfsRoot(pdfsDir());
    if (!pdfsRoot.exists() && !QDir().mkpath(pdfsDir())) {
        m_error = tr("Could not create the local PDF folder.");
        return false;
    }

    for (auto it = m_manifest.pdfs.constBegin(); it != m_manifest.pdfs.constEnd(); ++it) {
        const PdfMappingEntry& entry = it.value();
        if (entry.remoteName.isEmpty() || !isSafeFileName(entry.remoteName)) {
            continue;
        }
        const QString managedPath = pdfsRoot.absoluteFilePath(entry.remoteName);
        const QFileInfo managed(managedPath);
        if (managed.exists() && managed.isFile() && managed.size() > 0) {
            m_paths.insert(it.key(), managedPath);
            continue;
        }
        Pending pending;
        pending.key = it.key();
        pending.remoteName = entry.remoteName;
        pending.size = entry.size;
        pending.localPath = managedPath;
        m_pending.append(pending);
    }

    m_running = true;
    if (m_pending.isEmpty()) {
        // Every mapped PDF already has a usable local copy under pdfs/.
        QTimer::singleShot(0, this, [this]() {
            finish(true, QString());
        });
        return true;
    }

    m_client = std::make_unique<WebDavClient>(this);
    m_client->setConfig(config);
    beginList();
    return true;
}

void CloudPdfFetcher::beginList()
{
    emit progress(tr("Checking the cloud PDF folder..."));
    m_client->list(QStringLiteral("pdfs"), false,
                   [this](bool ok, const QVector<WebDavEntry>& entries,
                          const QString& error, int httpStatus) {
                       onListed(ok, entries, error, httpStatus);
                   });
}

void CloudPdfFetcher::onListed(bool ok, const QVector<WebDavEntry>& entries,
                               const QString& error, int httpStatus)
{
    if (!m_running) return;

    if (!ok) {
        m_messages.append(tr("Could not read the cloud PDF folder: %1")
                              .arg(error.isEmpty() ? QString::number(httpStatus) : error));
        finish(false, m_messages.join(QLatin1Char('\n')));
        return;
    }

    QHash<QString, qint64> remoteSizes;
    for (const WebDavEntry& entry : entries) {
        if (entry.isDir) continue;
        const QString name = entry.relPath.section(QLatin1Char('/'), -1);
        if (!name.isEmpty()) {
            remoteSizes.insert(name, entry.size);
        }
    }

    QVector<Pending> ready;
    for (const Pending& pending : m_pending) {
        const auto remote = remoteSizes.constFind(pending.remoteName);
        if (remote == remoteSizes.constEnd()) {
            m_messages.append(tr("Not on the server: %1").arg(pending.remoteName));
            continue;
        }
        if (remote.value() <= 0) {
            m_messages.append(tr("The server copy of %1 is empty and was not downloaded.")
                                  .arg(pending.remoteName));
            continue;
        }
        Pending withSize = pending;
        withSize.size = remote.value();
        ready.append(withSize);
    }
    m_pending = ready;
    downloadNext();
}

void CloudPdfFetcher::downloadNext()
{
    if (!m_running) return;
    if (m_pending.isEmpty()) {
        finish(true, m_messages.join(QLatin1Char('\n')));
        return;
    }

    const Pending pending = m_pending.takeFirst();
    const QString tempPath = pending.localPath + QStringLiteral(".part");
    QFile::remove(tempPath);
    emit progress(tr("Downloading %1...").arg(pending.remoteName));

    m_client->downloadFile(
        QStringLiteral("pdfs/") + pending.remoteName, tempPath,
        [](qint64, qint64) {},
        [this, pending, tempPath](bool ok, const QString& error, int httpStatus) {
            if (!m_running) return;

            bool accepted = ok;
            if (ok) {
                const qint64 actual = QFileInfo(tempPath).size();
                if (pending.size > 0 && actual != pending.size) {
                    accepted = false;
                    m_messages.append(tr("The download of %1 was incomplete (%2 bytes instead of %3).")
                                          .arg(pending.remoteName)
                                          .arg(actual)
                                          .arg(pending.size));
                }
            } else {
                m_messages.append(tr("Could not download %1: %2")
                                      .arg(pending.remoteName,
                                           error.isEmpty() ? QString::number(httpStatus) : error));
            }

            if (accepted) {
                QFile::remove(pending.localPath);
                if (QFile::rename(tempPath, pending.localPath)) {
                    m_paths.insert(pending.key, pending.localPath);
                } else {
                    m_messages.append(tr("Could not save the downloaded PDF %1.")
                                          .arg(pending.remoteName));
                    QFile::remove(tempPath);
                }
            } else {
                QFile::remove(tempPath);
            }
            downloadNext();
        });
}

void CloudPdfFetcher::finish(bool ok, const QString& message)
{
    if (!m_running) return;
    m_running = false;
    emit finished(ok, m_paths, message);
}

}  // namespace Sync

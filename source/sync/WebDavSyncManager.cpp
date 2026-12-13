#include "WebDavSyncManager.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>


#include "WebDavSyncEngine.h"
#include "../core/NotebookLibrary.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QSettings>
#include <QTimer>

namespace Sync {

namespace {

constexpr char kSettingsGroup[] = "webdav";
constexpr int kStartupSyncDelayMs = 3000;
constexpr char kObfuscationKey[] = "SpeedyNote.WebDAV.v1";

}  // namespace

WebDavSyncManager* WebDavSyncManager::instance()
{
    static WebDavSyncManager* manager = new WebDavSyncManager(QCoreApplication::instance());
    return manager;
}

WebDavSyncManager::WebDavSyncManager(QObject* parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
    , m_changeTimer(new QTimer(this))
{
    m_settings = loadSettings();
    m_timer->setSingleShot(false);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        if (m_settings.enabled && isConfigured()) {
            syncNow(Trigger::Timer);
        }
    });
    startTimer();

    // A notebook that was just saved is exactly the work the user expects to
    // reach the server, so sync shortly after saves instead of waiting for the
    // user to press Sync. Saves arrive in bursts while drawing, hence the
    // debounce.
    m_changeTimer->setSingleShot(true);
    connect(m_changeTimer, &QTimer::timeout, this, [this]() {
        if (m_settings.enabled && m_settings.syncAfterChanges && isConfigured()) {
            m_lastChangeSync.restart();
            syncNow(Trigger::Change);
        }
    });
    connect(NotebookLibrary::instance(), &NotebookLibrary::notebookSaved, this,
            [this](const QString&) { scheduleChangeSync(); });

    if (m_settings.enabled && m_settings.syncOnStartup && isConfigured()) {
        QTimer::singleShot(kStartupSyncDelayMs, this, [this]() {
            if (m_settings.enabled && isConfigured()) {
                syncNow(Trigger::Startup);
            }
        });
    }
}

namespace {

/// Settings live next to the notebook library, not in QSettings: replacing the
/// application bundle (an in-place update) can lose the platform settings
/// store, and the user then has to retype the WebDAV account and password.
QString settingsFilePath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    return dir + QStringLiteral("/webdav_settings.json");
}

QJsonObject settingsToJson(const WebDavSettings& settings, const QString& storedPassword)
{
    QJsonObject obj;
    obj[QStringLiteral("enabled")] = settings.enabled;
    obj[QStringLiteral("url")] = settings.url.toString();
    obj[QStringLiteral("username")] = settings.username;
    obj[QStringLiteral("save_password")] = settings.savePassword;
    obj[QStringLiteral("password")] = storedPassword;
    obj[QStringLiteral("allow_insecure")] = settings.allowInsecure;
    obj[QStringLiteral("interval_minutes")] = settings.intervalMinutes;
    obj[QStringLiteral("sync_on_startup")] = settings.syncOnStartup;
    obj[QStringLiteral("sync_after_changes")] = settings.syncAfterChanges;
    obj[QStringLiteral("conflict_policy")] = settings.conflictPolicy;
    return obj;
}

void writeSettingsFile(const WebDavSettings& settings, const QString& storedPassword)
{
    QFile file(settingsFilePath());
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(QJsonDocument(settingsToJson(settings, storedPassword))
                       .toJson(QJsonDocument::Indented));
        file.close();
    }
}

}  // namespace

WebDavSyncManager::~WebDavSyncManager() = default;

WebDavSettings WebDavSyncManager::settings() const
{
    return m_settings;
}

WebDavSettings WebDavSyncManager::loadSettings() const
{
    WebDavSettings settings;

    // Preferred location: the data directory, next to the notebook library.
    // QSettings on macOS lives in a preferences domain that an in-place update
    // can lose, which is why the WebDAV account and password had to be typed
    // again after every update.
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    QFile file(dir + QStringLiteral("/webdav_settings.json"));
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject obj = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        settings.enabled = obj.value(QStringLiteral("enabled")).toBool(false);
        settings.url = QUrl(obj.value(QStringLiteral("url")).toString());
        settings.username = obj.value(QStringLiteral("username")).toString();
        settings.savePassword =
            obj.value(QStringLiteral("save_password")).toBool(true);
        settings.allowInsecure =
            obj.value(QStringLiteral("allow_insecure")).toBool(false);
        settings.intervalMinutes =
            obj.value(QStringLiteral("interval_minutes")).toInt(0);
        settings.syncOnStartup =
            obj.value(QStringLiteral("sync_on_startup")).toBool(false);
        settings.syncAfterChanges =
            obj.value(QStringLiteral("sync_after_changes")).toBool(true);
        settings.conflictPolicy =
            obj.value(QStringLiteral("conflict_policy")).toString(QStringLiteral("ask"));
        settings.password = settings.savePassword
            ? deobfuscate(obj.value(QStringLiteral("password")).toString())
            : m_sessionPassword;
        return settings;
    }

    // First run of a build that predates the file: read QSettings once and
    // write it out, so this migration happens only on upgrade.
    QSettings store(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
    store.beginGroup(QLatin1String(kSettingsGroup));
    settings.enabled = store.value(QStringLiteral("enabled"), false).toBool();
    settings.url = QUrl(store.value(QStringLiteral("url")).toString());
    settings.username = store.value(QStringLiteral("username")).toString();
    settings.savePassword = store.value(QStringLiteral("save_password"), true).toBool();
    settings.allowInsecure = store.value(QStringLiteral("allow_insecure"), false).toBool();
    settings.intervalMinutes = store.value(QStringLiteral("interval_minutes"), 0).toInt();
    settings.syncOnStartup = store.value(QStringLiteral("sync_on_startup"), false).toBool();
    settings.syncAfterChanges =
        store.value(QStringLiteral("sync_after_changes"), true).toBool();
    settings.conflictPolicy =
        store.value(QStringLiteral("conflict_policy"), QStringLiteral("ask")).toString();
    if (settings.savePassword) {
        settings.password = deobfuscate(store.value(QStringLiteral("password")).toString());
    } else {
        settings.password = m_sessionPassword;
    }
    store.endGroup();

    if (!settings.url.isEmpty() || !settings.username.isEmpty()) {
        writeSettingsFile(settings,
                          settings.savePassword ? deobfuscate(settings.password)
                                                : QString());
    }
    return settings;
}


void WebDavSyncManager::saveSettings(const WebDavSettings& settings)
{
    m_settings = settings;
    m_sessionPassword = settings.savePassword ? QString() : settings.password;

    QSettings store(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
    store.beginGroup(QLatin1String(kSettingsGroup));
    store.setValue(QStringLiteral("enabled"), settings.enabled);
    store.setValue(QStringLiteral("url"), settings.url.toString());
    store.setValue(QStringLiteral("username"), settings.username);
    store.setValue(QStringLiteral("save_password"), settings.savePassword);
    store.setValue(QStringLiteral("password"),
                   settings.savePassword ? obfuscate(settings.password) : QString());
    store.setValue(QStringLiteral("allow_insecure"), settings.allowInsecure);
    store.setValue(QStringLiteral("interval_minutes"), settings.intervalMinutes);
    store.setValue(QStringLiteral("sync_on_startup"), settings.syncOnStartup);
    store.setValue(QStringLiteral("sync_after_changes"), settings.syncAfterChanges);
    store.setValue(QStringLiteral("conflict_policy"), settings.conflictPolicy);
    store.endGroup();
    store.sync();

    writeSettingsFile(settings,
                      settings.savePassword ? obfuscate(settings.password) : QString());

    startTimer();
    emit settingsChanged();
}

void WebDavSyncManager::reloadSettings()
{
    m_settings = loadSettings();
    startTimer();
    emit settingsChanged();
}

void WebDavSyncManager::scheduleChangeSync()
{
    if (!m_settings.enabled || !m_settings.syncAfterChanges || !isConfigured()) {
        return;
    }
    // Do not start a timer while a run is in flight: the save that landed
    // mid-sync is covered by the next periodic run, and restarting here would
    // pile up syncs behind long transfers.
    if (m_syncing || m_changeTimer->isActive()) {
        return;
    }
    // While the user is writing, autosave fires repeatedly. Keep automatic
    // syncs to at most one per kChangeSyncMinIntervalMs.
    if (m_lastChangeSync.isValid()
        && m_lastChangeSync.elapsed() < kChangeSyncMinIntervalMs) {
        m_changeTimer->start(int(kChangeSyncMinIntervalMs - m_lastChangeSync.elapsed()));
        return;
    }
    m_changeTimer->start(kChangeSyncDelayMs);
}

void WebDavSyncManager::startTimer()
{
    m_timer->stop();
    if (m_settings.enabled && m_settings.intervalMinutes > 0) {
        m_timer->start(m_settings.intervalMinutes * 60 * 1000);
    }
}

bool WebDavSyncManager::isConfigured() const
{
    QString error;
    return !m_settings.url.isEmpty()
        && WebDavClient::normaliseBaseUrl(m_settings.url, &error).isValid();
}

bool WebDavSyncManager::isEnabled() const
{
    return m_settings.enabled;
}

bool WebDavSyncManager::isSyncing() const
{
    return m_syncing;
}

WebDavClient::Config WebDavSyncManager::clientConfig() const
{
    WebDavClient::Config config;
    config.baseUrl = WebDavClient::normaliseBaseUrl(m_settings.url);
    config.username = m_settings.username;
    config.password = m_settings.password;
    config.allowInsecure = m_settings.allowInsecure;
    return config;
}

void WebDavSyncManager::syncNow(Trigger trigger)
{
    if (m_syncing) {
        return;
    }
    if (!m_settings.enabled) {
        if (trigger == Trigger::Manual) {
            finishWithError(trigger, tr("WebDAV sync is disabled."));
        }
        return;
    }

    QString urlError;
    const QUrl baseUrl = WebDavClient::normaliseBaseUrl(m_settings.url, &urlError);
    if (!baseUrl.isValid()) {
        finishWithError(trigger, urlError.isEmpty()
                                     ? tr("WebDAV is not configured.")
                                     : urlError);
        return;
    }

    WebDavClient::Config config = clientConfig();
    config.baseUrl = baseUrl;

    m_syncing = true;
    m_engine = new WebDavSyncEngine(this);

    connect(m_engine, &WebDavSyncEngine::progress, this,
            [this](const SyncProgress& progress) { emit syncProgress(progress); });
    connect(m_engine, &WebDavSyncEngine::finished, this,
            [this](const SyncSummary& summary) {
                m_syncing = false;
                if (m_engine) {
                    m_engine->deleteLater();
                    m_engine = nullptr;
                }
                emit syncFinished(summary);
            });
    connect(m_engine, &WebDavSyncEngine::conflictsDetected, this,
            [this](const QVector<SyncConflict>& conflicts) {
                // Let the engine's stack unwind before a modal dialog runs.
                QMetaObject::invokeMethod(
                    this,
                    [this, conflicts]() {
                        if (!m_engine) {
                            return;
                        }
                        QVector<ConflictResolution> resolutions;
                        if (m_settings.conflictPolicy == QLatin1String("newer")) {
                            resolutions = resolveWithPolicy(conflicts);
                        } else if (m_conflictHandler) {
                            resolutions = m_conflictHandler(conflicts);
                            if (resolutions.isEmpty()) {
                                m_engine->cancel();
                                return;
                            }
                        } else {
                            resolutions = resolveWithPolicy(conflicts);
                        }
                        m_engine->resolveConflicts(resolutions);
                    },
                    Qt::QueuedConnection);
            });

    emit syncStarted(trigger);
    m_engine->start(config, trigger);
}

void WebDavSyncManager::cancel()
{
    if (m_engine) {
        m_engine->cancel();
    }
}

void WebDavSyncManager::setConflictHandler(ConflictHandler handler)
{
    m_conflictHandler = std::move(handler);
}

void WebDavSyncManager::finishWithError(Trigger trigger, const QString& error)
{
    SyncSummary summary;
    summary.trigger = trigger;
    summary.success = false;
    summary.error = error;
    emit syncFinished(summary);
}

QVector<ConflictResolution> WebDavSyncManager::resolveWithPolicy(
    const QVector<SyncConflict>& conflicts) const
{
    QVector<ConflictResolution> resolutions;
    const bool preferNewer =
        m_settings.conflictPolicy == QLatin1String("newer");
    for (const SyncConflict& conflict : conflicts) {
        ConflictResolution resolution;
        resolution.documentId = conflict.documentId;
        if (preferNewer) {
            resolution.choice =
                conflict.localNewer ? ConflictChoice::KeepLocal : ConflictChoice::KeepRemote;
        } else {
            resolution.choice = ConflictChoice::KeepLocal;
        }
        resolutions.append(resolution);
    }
    return resolutions;
}

QString WebDavSyncManager::obfuscate(const QString& plaintext)
{
    // Not encryption: this only keeps the password out of casual view in the
    // settings file. Same threat model as most desktop applications.
    QByteArray data = plaintext.toUtf8();
    const QByteArray key(kObfuscationKey);
    for (int i = 0; i < data.size(); ++i) {
        data[i] = data.at(i) ^ key.at(i % key.size());
    }
    return QString::fromLatin1(data.toBase64());
}

QString WebDavSyncManager::deobfuscate(const QString& stored)
{
    QByteArray data = QByteArray::fromBase64(stored.toLatin1());
    const QByteArray key(kObfuscationKey);
    for (int i = 0; i < data.size(); ++i) {
        data[i] = data.at(i) ^ key.at(i % key.size());
    }
    return QString::fromUtf8(data);
}

}  // namespace Sync

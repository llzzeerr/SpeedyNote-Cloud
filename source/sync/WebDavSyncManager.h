#pragma once

// ============================================================================
// WebDavSyncManager - App-wide owner of WebDAV settings, timer and sync runs
// ============================================================================
// One singleton for the whole process:
//   - loads/saves settings (QSettings, password obfuscated at rest)
//   - owns the periodic QTimer
//   - runs one WebDavSyncEngine at a time
//   - asks a UI-supplied handler to resolve conflicts
// ============================================================================

#include "SyncTypes.h"
#include "WebDavClient.h"

#include <QElapsedTimer>
#include <QObject>
#include <QUrl>

#include <functional>

class QTimer;

namespace Sync {

class WebDavSyncEngine;

struct WebDavSettings {
    bool enabled = false;
    QUrl url;
    QString username;
    QString password;
    bool savePassword = true;
    bool allowInsecure = false;
    int intervalMinutes = 0;  ///< 0 = timer disabled
    bool syncOnStartup = false;
    bool syncAfterChanges = true;  ///< Sync shortly after a notebook is saved
    QString conflictPolicy = QStringLiteral("ask");  ///< "ask" or "newer"
};

class WebDavSyncManager : public QObject {
    Q_OBJECT

public:
    using ConflictHandler = std::function<QVector<ConflictResolution>(const QVector<SyncConflict>&)>;

    static WebDavSyncManager* instance();

    WebDavSettings settings() const;
    void saveSettings(const WebDavSettings& settings);
    void reloadSettings();

    /// Milliseconds between the last notebook save and the automatic sync.
    static constexpr int kChangeSyncDelayMs = 15000;
    /// Minimum spacing between automatic (save-triggered) syncs.
    static constexpr int kChangeSyncMinIntervalMs = 60000;

    bool isConfigured() const;
    bool isEnabled() const;
    bool isSyncing() const;

    /// Start a sync. Ignored while another sync is running.
    void syncNow(Trigger trigger = Trigger::Manual);
    void cancel();

    /**
     * @brief Install the UI callback that resolves conflicts.
     *
     * Returning an empty vector cancels the sync. When no handler is set, the
     * configured conflict policy is applied automatically.
     */
    void setConflictHandler(ConflictHandler handler);

    WebDavClient::Config clientConfig() const;

signals:
    void syncStarted(Sync::Trigger trigger);
    void syncProgress(const Sync::SyncProgress& progress);
    void syncFinished(const Sync::SyncSummary& summary);
    void settingsChanged();

private:
    explicit WebDavSyncManager(QObject* parent = nullptr);
    ~WebDavSyncManager() override;

    WebDavSettings loadSettings() const;
    void startTimer();
    void scheduleChangeSync();
    void finishWithError(Trigger trigger, const QString& error);
    QVector<ConflictResolution> resolveWithPolicy(const QVector<SyncConflict>& conflicts) const;

    static QString obfuscate(const QString& plaintext);
    static QString deobfuscate(const QString& stored);

    WebDavSettings m_settings;
    QString m_sessionPassword;  ///< Kept when the user opts out of saving it
    QTimer* m_timer = nullptr;
    QTimer* m_changeTimer = nullptr;  ///< Debounces syncs after notebook saves
    QElapsedTimer m_lastChangeSync;   ///< Rate-limits auto syncs while editing
    WebDavSyncEngine* m_engine = nullptr;
    ConflictHandler m_conflictHandler;
    bool m_syncing = false;
};

}  // namespace Sync

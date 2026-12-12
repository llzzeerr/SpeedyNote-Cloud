#pragma once

// ============================================================================
// SyncUiController - Binds WebDavSyncManager signals to user-facing UI
// ============================================================================
// Owned by the application (not by a window), so timer-driven syncs can still
// prompt for conflicts when neither the Launcher nor MainWindow is focused.
// ============================================================================

#include "../../sync/SyncTypes.h"

#include <QObject>

class QProgressDialog;
class QWidget;

class SyncUiController : public QObject {
    Q_OBJECT

public:
    explicit SyncUiController(QObject* parent = nullptr);

private:
    QWidget* bestParentWidget() const;
    void showProgressDialog();
    void closeProgressDialog();
    void onSyncStarted(Sync::Trigger trigger);
    void onProgress(const Sync::SyncProgress& progress);
    void onFinished(const Sync::SyncSummary& summary);
    QVector<Sync::ConflictResolution> askConflicts(const QVector<Sync::SyncConflict>& conflicts);

    QProgressDialog* m_progress = nullptr;
    Sync::Trigger m_trigger = Sync::Trigger::Manual;
};

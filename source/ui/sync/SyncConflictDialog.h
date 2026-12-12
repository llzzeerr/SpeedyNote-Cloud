#pragma once

// ============================================================================
// SyncConflictDialog - Ask the user how to resolve WebDAV notebook conflicts
// ============================================================================

#include "../../sync/SyncTypes.h"

#include <QDialog>
#include <QVector>

class QTableWidget;

class SyncConflictDialog : public QDialog {
    Q_OBJECT

public:
    explicit SyncConflictDialog(const QVector<Sync::SyncConflict>& conflicts,
                                QWidget* parent = nullptr);

    QVector<Sync::ConflictResolution> resolutions() const;

private slots:
    void selectNewerVersions();

private:
    QVector<Sync::SyncConflict> m_conflicts;
    QTableWidget* m_table = nullptr;
};
